#include "consensus/consensus.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "miner/miner.hpp"
#include "miner/rpc_client.hpp"
#include "pool/share_peer.hpp"
#include "pool/share_target.hpp"
#include "pool/sharechain.hpp"
#include "pool/stratum_protocol.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <openssl/rand.h>
#include <string>
#include <sys/select.h>
#include <sys/socket.h>
#include <thread>
#include <unordered_set>
#include <unistd.h>
#include <vector>

namespace {
using namespace q512;
constexpr std::size_t MAX_CONNECTIONS = 8;
constexpr std::size_t MAX_RECENT_STALE_JOBS = 16;
constexpr std::size_t MAX_DUPLICATES_PER_ACTIVE_JOB = 4096;
constexpr int SOCKET_TIMEOUT_SECONDS = 5;
std::atomic<bool> stopping{false};
void Stop(int) { stopping.store(true); }

std::string Hex(const Bytes& bytes)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const Byte byte : bytes) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0x0f]);
    }
    return result;
}

bool DecodeHex(const std::string& encoded, std::size_t maximum, Bytes& decoded)
{
    if ((encoded.size() & 1U) != 0 || encoded.size() / 2 > maximum) return false;
    Bytes result;
    result.reserve(encoded.size() / 2);
    for (std::size_t i = 0; i < encoded.size(); i += 2) {
        const auto digit = [](char c) {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        const int high = digit(encoded[i]);
        const int low = digit(encoded[i + 1]);
        if (high < 0 || low < 0) return false;
        result.push_back(static_cast<Byte>((high << 4) | low));
    }
    decoded = std::move(result);
    return true;
}

bool ParsePort(const std::string& text, std::uint16_t& port)
{
    if (text.empty()) return false;
    std::uint64_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<unsigned int>(c - '0');
        if (value > 65535) return false;
    }
    if (value == 0) return false;
    port = static_cast<std::uint16_t>(value);
    return true;
}

int CreateListener(const std::string& host, std::uint16_t port)
{
    if (host.empty() || host.size() > 255) return -1;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_NUMERICSERV;
    addrinfo* addresses = nullptr;
    const std::string service = std::to_string(port);
    if (getaddrinfo(host.c_str(), service.c_str(), &hints, &addresses) != 0)
        return -1;
    int listener = -1;
    for (const addrinfo* current = addresses; current; current = current->ai_next) {
        const int candidate = socket(
            current->ai_family, current->ai_socktype, current->ai_protocol);
        if (candidate < 0) continue;
        const int reuse = 1;
        setsockopt(candidate, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        if (bind(candidate, current->ai_addr, current->ai_addrlen) == 0 &&
            listen(candidate, static_cast<int>(MAX_CONNECTIONS)) == 0) {
            listener = candidate;
            break;
        }
        close(candidate);
    }
    freeaddrinfo(addresses);
    return listener;
}

bool SendLine(int descriptor, const std::string& line)
{
    if (line.size() > stratum::MAX_MESSAGE_SIZE) return false;
    const std::string framed = line + '\n';
    std::size_t sent = 0;
    while (sent < framed.size()) {
        const ssize_t result = send(descriptor, framed.data() + sent,
                                    framed.size() - sent, MSG_NOSIGNAL);
        if (result <= 0) return false;
        sent += static_cast<std::size_t>(result);
    }
    return true;
}

bool ReceiveLine(int descriptor, std::string& line)
{
    line.clear();
    char byte = 0;
    while (line.size() < stratum::MAX_MESSAGE_SIZE) {
        const ssize_t result = recv(descriptor, &byte, 1, 0);
        if (result <= 0) return false;
        if (byte == '\n') return true;
        if (byte != '\r') line.push_back(byte);
    }
    return false;
}

bool SecureJobId(std::string& job_id)
{
    unsigned char random[stratum::JOB_ID_BYTES]{};
    if (RAND_bytes(random, sizeof(random)) != 1) return false;
    job_id = Hex(Bytes(random, random + sizeof(random)));
    return true;
}

struct Job {
    std::string id;
    miner::Template block_template;
    Hash256 previous_share{};
    Hash256 base_ownership_commitment{};
    std::vector<Hash256> coinbase_merkle_branch;
    std::uint32_t share_bits{0};
    std::unordered_set<std::uint64_t> submitted_nonces;
    std::uint64_t generation{0};
};

struct SharedState {
    std::mutex mutex;
    std::shared_ptr<Job> active_job;
    std::deque<std::shared_ptr<Job>> recent_stale_jobs;
    std::uint64_t generation{0};
    std::mutex randomx_mutex;
    std::mutex submit_mutex;
    RandomXMiningContext randomx;
    pool::ShareChain sharechain;
    std::atomic<bool> refresh_requested{true};
};

void InvalidateActiveJob(SharedState& state)
{
    std::lock_guard<std::mutex> lock(state.mutex);
    if (state.active_job) {
        state.recent_stale_jobs.push_back(state.active_job);
        if (state.recent_stale_jobs.size() > MAX_RECENT_STALE_JOBS)
            state.recent_stale_jobs.pop_front();
        state.active_job.reset();
    }
    state.refresh_requested.store(true);
}

std::string SetTargetMessage(const Job& job)
{
    return "{\"method\":\"mining.set_target\",\"target_bits\":" +
        std::to_string(job.share_bits) + "}";
}

std::string NotifyMessage(const Job& job)
{
    const Block& block = job.block_template.block;
    return "{\"method\":\"mining.notify\",\"job_id\":\"" + job.id +
        "\",\"height\":" + std::to_string(job.block_template.height) +
        ",\"bits\":" + std::to_string(block.header.bits) +
        ",\"header\":\"" + Hex(SerializeBlockHeader(block.header)) +
        "\",\"block\":\"" + Hex(SerializeBlock(block)) +
        "\",\"clean_jobs\":true}";
}

bool SendJob(int descriptor, const std::shared_ptr<Job>& job)
{
    return job && SendLine(descriptor, SetTargetMessage(*job)) &&
        SendLine(descriptor, NotifyMessage(*job));
}

bool ParseMethod(const std::string& line, stratum::JsonObject& object,
                 std::string& method)
{
    return stratum::ParseStrictTopLevelObject(line, object) &&
        stratum::StringField(object, "method", 32, method);
}

bool SubscribeRequest(const stratum::JsonObject& object)
{
    std::uint64_t id = 0;
    return stratum::ExactFields(object, {"id", "method"}) &&
        stratum::UnsignedField(object, "id", id);
}

bool AuthorizeRequest(const stratum::JsonObject& object, std::string& worker)
{
    std::uint64_t id = 0;
    return stratum::ExactFields(object, {"id", "method", "worker"}) &&
        stratum::UnsignedField(object, "id", id) &&
        stratum::StringField(object, "worker", stratum::MAX_WORKER_NAME, worker) &&
        stratum::ValidWorkerName(worker);
}

bool ParseSubmit(const stratum::JsonObject& object, std::string& worker,
                 std::string& job_id, std::uint64_t& nonce)
{
    std::uint64_t id = 0;
    if (!stratum::ExactFields(
            object, {"id", "method", "worker", "job_id", "nonce"},
            {"result_hash"}) ||
        !stratum::UnsignedField(object, "id", id) ||
        !stratum::StringField(object, "worker", stratum::MAX_WORKER_NAME, worker) ||
        !stratum::ValidWorkerName(worker) ||
        !stratum::StringField(object, "job_id", stratum::JOB_ID_HEX_SIZE, job_id) ||
        !stratum::ValidJobId(job_id) ||
        !stratum::UnsignedField(object, "nonce", nonce)) return false;
    if (object.contains("result_hash")) {
        std::string ignored;
        if (!stratum::StringField(object, "result_hash", 64, ignored)) return false;
    }
    return true;
}

void HandleWorker(int descriptor, SharedState& state, miner::RpcClient& rpc,
                  pool::SharePeerManager& peers,
                  std::atomic<std::size_t>& connection_count)
{
    struct Cleanup {
        int descriptor;
        std::atomic<std::size_t>& count;
        ~Cleanup() { close(descriptor); count.fetch_sub(1); }
    } cleanup{descriptor, connection_count};
    const timeval timeout{SOCKET_TIMEOUT_SECONDS, 0};
    setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    std::string line, method, authorized_worker;
    stratum::JsonObject object;
    if (!ReceiveLine(descriptor, line) || !ParseMethod(line, object, method) ||
        method != "mining.subscribe" || !SubscribeRequest(object) ||
        !SendLine(descriptor,
            "{\"id\":1,\"result\":{\"protocol\":\"q512-stratum/1\"}}")) return;
    object.clear();
    if (!ReceiveLine(descriptor, line) || !ParseMethod(line, object, method) ||
        method != "mining.authorize" || !AuthorizeRequest(object, authorized_worker) ||
        !SendLine(descriptor, "{\"id\":2,\"result\":true}")) return;

    std::unique_ptr<RandomXMiningWorker> verifier;
    {
        std::lock_guard<std::mutex> lock(state.randomx_mutex);
        if (!state.randomx.CreateWorker(verifier)) return;
    }
    std::shared_ptr<Job> initial;
    for (int attempt = 0; attempt < 20 && !stopping.load() && !initial; ++attempt) {
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            initial = state.active_job;
        }
        if (!initial) std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    if (!SendJob(descriptor, initial)) return;
    std::uint64_t sent_generation = initial->generation;

    while (!stopping.load()) {
        std::shared_ptr<Job> replacement;
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            if (state.active_job && state.active_job->generation != sent_generation)
                replacement = state.active_job;
        }
        if (replacement) {
            if (!SendJob(descriptor, replacement)) return;
            sent_generation = replacement->generation;
        }
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(descriptor, &readable);
        timeval wait{0, 250000};
        const int selected = select(descriptor + 1, &readable, nullptr, nullptr, &wait);
        if (selected < 0) return;
        if (selected == 0) continue;
        if (!ReceiveLine(descriptor, line)) return;

        object.clear();
        if (!ParseMethod(line, object, method)) {
            SendLine(descriptor,
                "{\"method\":\"mining.result\",\"status\":\"malformed\"}");
            return;
        }
        if (method == "mining.ping") {
            std::uint64_t id = 0;
            if (!stratum::ExactFields(object, {"id", "method"}) ||
                !stratum::UnsignedField(object, "id", id) ||
                !SendLine(descriptor, "{\"method\":\"mining.pong\"}")) return;
            continue;
        }
        if (method != "mining.submit") {
            SendLine(descriptor,
                "{\"method\":\"mining.result\",\"status\":\"unsupported\"}");
            continue;
        }

        std::string worker, job_id;
        std::uint64_t nonce = 0;
        if (!ParseSubmit(object, worker, job_id, nonce) || worker != authorized_worker) {
            SendLine(descriptor,
                "{\"method\":\"mining.result\",\"status\":\"malformed\"}");
            continue;
        }

        std::shared_ptr<Job> submitted_job;
        std::uint64_t generation = 0;
        const char* preliminary_status = nullptr;
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            if (!state.active_job || state.active_job->id != job_id) {
                bool recent_duplicate = false;
                for (const auto& stale : state.recent_stale_jobs) {
                    if (stale->id == job_id && stale->submitted_nonces.contains(nonce)) {
                        recent_duplicate = true;
                        break;
                    }
                }
                preliminary_status = recent_duplicate ? "duplicate" : "stale";
            }
            else if (state.active_job->submitted_nonces.contains(nonce)) {
                preliminary_status = "duplicate";
            }
            // No active-job entry is evicted. Once this cap is reached, new
            // submissions fail closed until a clean job replaces the active job.
            else if (state.active_job->submitted_nonces.size() >=
                MAX_DUPLICATES_PER_ACTIVE_JOB) {
                preliminary_status = "capacity";
            }
            else {
                state.active_job->submitted_nonces.insert(nonce);
                submitted_job = state.active_job;
                generation = state.active_job->generation;
            }
        }
        if (preliminary_status) {
            if (!SendLine(descriptor,
                std::string("{\"method\":\"mining.result\",\"status\":\"") +
                preliminary_status + "\"}")) return;
            continue;
        }

        Block candidate = submitted_job->block_template.block;
        candidate.header.nonce = nonce;
        Hash256 calculated_hash{};
        if (!verifier->Hash(candidate.header, calculated_hash) ||
            !HashMeetsProofTarget(submitted_job->share_bits, calculated_hash)) {
            SendLine(descriptor,
                "{\"method\":\"mining.result\",\"status\":\"rejected\"}");
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            if (!state.active_job || state.active_job->generation != generation) {
                SendLine(descriptor,
                    "{\"method\":\"mining.result\",\"status\":\"stale\"}");
                continue;
            }
        }

        pool::Share share;
        share.previous_share = submitted_job->previous_share;
        share.block_height = submitted_job->block_template.height;
        share.header = candidate.header;
        share.coinbase = candidate.transactions.front();
        share.coinbase_merkle_branch = submitted_job->coinbase_merkle_branch;
        share.base_ownership_commitment = submitted_job->base_ownership_commitment;
        share.share_bits = submitted_job->share_bits;
        if (share.previous_share != state.sharechain.BestTip()) {
            if (!SendLine(descriptor,
                "{\"method\":\"mining.result\",\"status\":\"stale\"}")) return;
            continue;
        }
        const pool::ShareAddOutcome share_outcome = state.sharechain.Add(share);
        if (share_outcome.result != pool::ShareAddResult::Accepted) {
            const char* status = share_outcome.result == pool::ShareAddResult::Duplicate
                ? "duplicate" : "rejected";
            if (!SendLine(descriptor,
                std::string("{\"method\":\"mining.result\",\"status\":\"") +
                status + "\"}")) return;
            continue;
        }
        peers.BroadcastShare(share);
        if (share_outcome.best_changed) InvalidateActiveJob(state);
        if (!HashMeetsProofTarget(candidate.header.bits, calculated_hash)) {
            if (!SendLine(descriptor,
                "{\"method\":\"mining.result\",\"status\":\"share-accepted\"}"))
                return;
            std::cout << "share accepted hash="
                      << Hex(Bytes(share_outcome.hash.begin(), share_outcome.hash.end()))
                      << '\n' << std::flush;
            continue;
        }

        std::string response;
        miner::SubmitResult result = miner::SubmitResult::Error;
        {
            std::lock_guard<std::mutex> lock(state.submit_mutex);
            if (rpc.Call(miner::BuildSubmitRequest(candidate), response))
                result = miner::ClassifySubmitResponse(response);
        }
        const char* status = result == miner::SubmitResult::Accepted ? "accepted" :
            result == miner::SubmitResult::Duplicate ? "duplicate" : "rejected";
        if (!SendLine(descriptor,
            std::string("{\"method\":\"mining.result\",\"status\":\"") +
            status + "\"}")) return;
        if (result == miner::SubmitResult::Accepted)
            std::cout << "block accepted height="
                      << submitted_job->block_template.height << '\n'
                      << std::flush;
    }
}

struct WorkerThread {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;
};
} // namespace

int main(int argc, char** argv)
{
    std::string rpc_host = "127.0.0.1";
    std::string listen_host = "127.0.0.1";
    std::string share_listen_host = "127.0.0.1";
    std::uint16_t rpc_port = 51213, listen_port = 0, share_listen_port = 0;
    std::vector<pool::SharePeerEndpoint> share_peers;
    Bytes payout_commitment;
    bool payout_commitment_set = false;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument.rfind("--rpc-host=", 0) == 0)
            rpc_host = argument.substr(std::strlen("--rpc-host="));
        else if (argument.rfind("--rpc-port=", 0) == 0) {
            if (!ParsePort(argument.substr(std::strlen("--rpc-port=")), rpc_port)) return 1;
        } else if (argument.rfind("--listen-host=", 0) == 0) {
            listen_host = argument.substr(std::strlen("--listen-host="));
            if (listen_host.empty() || listen_host.size() > 255) return 1;
        } else if (argument.rfind("--listen-port=", 0) == 0) {
            if (!ParsePort(argument.substr(std::strlen("--listen-port=")), listen_port)) return 1;
        } else if (argument.rfind("--share-listen-host=", 0) == 0) {
            share_listen_host = argument.substr(std::strlen("--share-listen-host="));
            if (share_listen_host.empty() || share_listen_host.size() > 255) return 1;
        } else if (argument.rfind("--share-listen-port=", 0) == 0) {
            if (!ParsePort(argument.substr(std::strlen("--share-listen-port=")),
                           share_listen_port)) return 1;
        } else if (argument.rfind("--share-peer=", 0) == 0) {
            pool::SharePeerEndpoint endpoint;
            if (share_peers.size() >= pool::peer::MAX_PEERS ||
                !pool::ParseSharePeerEndpoint(
                    argument.substr(std::strlen("--share-peer=")), endpoint)) return 1;
            share_peers.push_back(std::move(endpoint));
        } else if (argument.rfind("--payout-commitment=", 0) == 0) {
            if (!DecodeHex(argument.substr(std::strlen("--payout-commitment=")), 32,
                           payout_commitment) || payout_commitment.size() != 32) return 1;
            payout_commitment_set = true;
        } else return 1;
    }
    // Upstream node RPC remains loopback-only. Stratum exposure requires an
    // explicit non-loopback --listen-host value.
    if (listen_port == 0 || rpc_host != "127.0.0.1") return 1;
    /*
     * P2Q512 share-weighted payouts are NOT implemented. Every block found by
     * this companion pays the single operator commitment given on the command
     * line; there is no placeholder default.
     */
    if (!payout_commitment_set) {
        std::cerr << "ERROR: --payout-commitment=<64 hex> is required; "
                  << "P2Q512 share payouts are disabled (not implemented)\n";
        return 1;
    }
    std::cerr << "WARNING: P2Q512 is experimental. Share-weighted payouts are disabled; "
              << "every found block pays the operator --payout-commitment.\n";
    std::signal(SIGINT, Stop);
    std::signal(SIGTERM, Stop);
    miner::RpcClient rpc(rpc_host, rpc_port);
    SharedState state;
    if (!state.randomx.Initialize()) return 1;
    const Hash256 sharechain_identity =
        pool::SharechainIdentity(MainnetParams().genesis_hash);
    pool::SharePeerManager peer_manager(
        state.sharechain, sharechain_identity,
        [&state] { InvalidateActiveJob(state); });
    if (!peer_manager.Start(share_listen_host, share_listen_port, share_peers)) return 1;

    Hash256 base_ownership_commitment{};
    std::copy(payout_commitment.begin(), payout_commitment.end(),
              base_ownership_commitment.begin());

    std::thread template_thread([&] {
        while (!stopping.load()) {
            std::string response, job_id;
            miner::Template block_template;
            const Hash256 parent = state.sharechain.BestTip();
            const Hash256 template_commitment =
                pool::DeriveParentOwnershipCommitment(
                    parent, base_ownership_commitment);
            const Bytes template_commitment_bytes(
                template_commitment.begin(), template_commitment.end());
            if (rpc.Call(miner::BuildTemplateRequest(template_commitment_bytes), response) &&
                miner::ParseTemplateResponse(response, block_template) &&
                !block_template.block.transactions.empty()) {
                std::uint32_t share_bits = 0;
                std::vector<Hash256> merkle_branch;
                if (!pool::DeriveShareTargetBits(
                        block_template.block.header.bits, share_bits) ||
                    !pool::AssembleCoinbaseMerkleBranch(
                        block_template.block.transactions, merkle_branch)) {
                    stopping.store(true);
                    break;
                }
                if (!SecureJobId(job_id)) { stopping.store(true); break; }
                auto next = std::make_shared<Job>();
                next->id = std::move(job_id);
                next->block_template = std::move(block_template);
                next->previous_share = parent;
                next->base_ownership_commitment = base_ownership_commitment;
                next->coinbase_merkle_branch = std::move(merkle_branch);
                next->share_bits = share_bits;
                std::lock_guard<std::mutex> lock(state.mutex);
                if (parent != state.sharechain.BestTip()) {
                    state.refresh_requested.store(true);
                    continue;
                }
                if (state.active_job) {
                    state.recent_stale_jobs.push_back(state.active_job);
                    if (state.recent_stale_jobs.size() > MAX_RECENT_STALE_JOBS)
                        state.recent_stale_jobs.pop_front();
                }
                next->generation = ++state.generation;
                state.active_job = std::move(next);
                state.refresh_requested.store(false);
            }
            for (int i = 0; i < 20 && !stopping.load() &&
                    !state.refresh_requested.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });

    const int listener = CreateListener(listen_host, listen_port);
    if (listener < 0) {
        stopping.store(true);
        if (listener >= 0) close(listener);
        template_thread.join();
        return 1;
    }
    std::cout << "q512-p2q512 listening " << listen_host << ':' << listen_port
              << '\n' << std::flush;

    std::atomic<std::size_t> connection_count{0};
    std::vector<WorkerThread> workers;
    while (!stopping.load()) {
        for (auto it = workers.begin(); it != workers.end();) {
            if (it->done->load()) {
                it->thread.join();
                it = workers.erase(it);
            } else ++it;
        }
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener, &readable);
        timeval wait{0, 250000};
        const int selected = select(listener + 1, &readable, nullptr, nullptr, &wait);
        if (selected <= 0) continue;
        const int descriptor = accept(listener, nullptr, nullptr);
        if (descriptor < 0) continue;
        if (connection_count.load() >= MAX_CONNECTIONS) {
            SendLine(descriptor,
                "{\"method\":\"mining.result\",\"status\":\"busy\"}");
            close(descriptor);
            continue;
        }
        connection_count.fetch_add(1);
        auto done = std::make_shared<std::atomic<bool>>(false);
        workers.push_back({std::thread([&, descriptor, done] {
            HandleWorker(descriptor, state, rpc, peer_manager, connection_count);
            done->store(true);
        }), done});
    }
    close(listener);
    peer_manager.Stop();
    template_thread.join();
    for (auto& worker : workers) worker.thread.join();
    return 0;
}
