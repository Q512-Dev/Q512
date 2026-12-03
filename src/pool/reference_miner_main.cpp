#include "consensus/consensus.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "pool/share_target.hpp"
#include "pool/stratum_protocol.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {
using namespace q512;

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket INVALID_Q512_SOCKET = INVALID_SOCKET;
constexpr int SEND_FLAGS = 0;
#elif defined(__APPLE__)
using Socket = int;
constexpr Socket INVALID_Q512_SOCKET = -1;
constexpr int SEND_FLAGS = 0;
#else
using Socket = int;
constexpr Socket INVALID_Q512_SOCKET = -1;
constexpr int SEND_FLAGS = MSG_NOSIGNAL;
#endif

constexpr std::size_t MAX_REFERENCE_MINER_THREADS = 64;

class SocketRuntime {
public:
    bool Initialize()
    {
#ifdef _WIN32
        WSADATA data{};
        initialized_ = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        return initialized_;
#else
        return true;
#endif
    }

    ~SocketRuntime()
    {
#ifdef _WIN32
        if (initialized_) WSACleanup();
#endif
    }

private:
    bool initialized_{false};
};

void CloseSocket(Socket descriptor)
{
    if (descriptor == INVALID_Q512_SOCKET) return;
#ifdef _WIN32
    closesocket(descriptor);
#else
    close(descriptor);
#endif
}

bool ConfigureNoSigPipe(Socket descriptor)
{
#ifdef __APPLE__
    const int enabled = 1;
    return setsockopt(
        descriptor, SOL_SOCKET, SO_NOSIGPIPE,
        &enabled, sizeof(enabled)) == 0;
#else
    (void)descriptor;
    return true;
#endif
}

class SocketGuard {
public:
    explicit SocketGuard(Socket descriptor) : descriptor_(descriptor) {}
    ~SocketGuard() { CloseSocket(descriptor_); }
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;

private:
    Socket descriptor_;
};

bool SetSocketTimeouts(Socket descriptor)
{
#ifdef _WIN32
    const DWORD timeout = 5000;
    return setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO,
               reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0 &&
        setsockopt(descriptor, SOL_SOCKET, SO_SNDTIMEO,
               reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0;
#else
    const timeval timeout{5, 0};
    return setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout,
               sizeof(timeout)) == 0 &&
        setsockopt(descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout,
               sizeof(timeout)) == 0;
#endif
}

int SelectReadable(Socket descriptor, timeval& timeout)
{
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(descriptor, &readable);
#ifdef _WIN32
    return select(0, &readable, nullptr, nullptr, &timeout);
#else
    return select(descriptor + 1, &readable, nullptr, nullptr, &timeout);
#endif
}

bool SendLine(Socket descriptor, const std::string& line)
{
    if (line.size() > stratum::MAX_MESSAGE_SIZE) return false;
    const std::string framed = line + '\n';
    std::size_t sent = 0;
    while (sent < framed.size()) {
        const int result = send(
            descriptor, framed.data() + sent,
            static_cast<int>(framed.size() - sent), SEND_FLAGS);
        if (result <= 0) return false;
        sent += static_cast<std::size_t>(result);
    }
    return true;
}

bool ReceiveLine(Socket descriptor, std::string& line)
{
    line.clear();
    char byte = 0;
    while (line.size() < stratum::MAX_MESSAGE_SIZE) {
        if (recv(descriptor, &byte, 1, 0) <= 0) return false;
        if (byte == '\n') return true;
        if (byte != '\r') line.push_back(byte);
    }
    return false;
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
        const int high = digit(encoded[i]), low = digit(encoded[i + 1]);
        if (high < 0 || low < 0) return false;
        result.push_back(static_cast<Byte>((high << 4) | low));
    }
    decoded = std::move(result);
    return true;
}

bool ReadObject(Socket descriptor, stratum::JsonObject& object)
{
    std::string line;
    return ReceiveLine(descriptor, line) &&
        stratum::ParseStrictTopLevelObject(line, object);
}

struct Job {
    std::string id;
    BlockHeader header;
    std::uint32_t bits{0};
    std::uint32_t share_bits{0};
};

bool ParseNotify(const stratum::JsonObject& object, std::uint32_t share_bits, Job& job)
{
    std::string method, header_hex, block_hex, job_id;
    std::uint64_t height = 0, bits = 0;
    bool clean = false;
    if (!stratum::ExactFields(object,
            {"method", "job_id", "height", "bits", "header", "block", "clean_jobs"}) ||
        !stratum::StringField(object, "method", 32, method) ||
        method != "mining.notify" ||
        !stratum::StringField(object, "job_id", stratum::JOB_ID_HEX_SIZE, job_id) ||
        !stratum::ValidJobId(job_id) ||
        !stratum::UnsignedField(object, "height", height) ||
        !stratum::UnsignedField(object, "bits", bits) || bits > UINT32_MAX ||
        !stratum::StringField(object, "header", 242, header_hex) ||
        !stratum::StringField(object, "block", 2 * MAX_BLOCK_SIZE, block_hex) ||
        !stratum::BooleanField(object, "clean_jobs", clean) || !clean) return false;
    Bytes header_bytes, block_bytes;
    if (!DecodeHex(header_hex, 121, header_bytes) ||
        !DecodeHex(block_hex, MAX_BLOCK_SIZE, block_bytes)) return false;
    BlockHeader header;
    std::size_t offset = 0;
    Block block;
    if (!DeserializeBlockHeader(header_bytes, offset, header) ||
        offset != header_bytes.size() || SerializeBlockHeader(header) != header_bytes ||
        !DeserializeBlock(block_bytes, block) || SerializeBlock(block) != block_bytes ||
        block.header.version != header.version ||
        block.header.previous_block != header.previous_block ||
        block.header.merkle_root != header.merkle_root ||
        block.header.timestamp != header.timestamp || block.header.bits != header.bits ||
        block.header.nonce != header.nonce ||
        block.header.merge_mining_format != header.merge_mining_format ||
        block.header.merge_mining_commitment != header.merge_mining_commitment ||
        header.bits != bits) return false;
    std::uint32_t expected_share_bits = 0;
    if (!pool::DeriveShareTargetBits(static_cast<std::uint32_t>(bits),
                                    expected_share_bits) ||
        expected_share_bits != share_bits) return false;
    job = {std::move(job_id), std::move(header),
           static_cast<std::uint32_t>(bits), share_bits};
    return true;
}

bool ReceiveNextJob(Socket descriptor, Job& job)
{
    std::uint32_t share_bits = 0;
    bool have_share_target = false;
    while (true) {
        stratum::JsonObject object;
        if (!ReadObject(descriptor, object)) return false;
        std::string method;
        if (!stratum::StringField(object, "method", 32, method)) return false;
        if (method == "mining.set_target") {
            std::uint64_t target = 0;
            if (!stratum::ExactFields(object, {"method", "target_bits"}) ||
                !stratum::UnsignedField(object, "target_bits", target) ||
                target > UINT32_MAX) return false;
            share_bits = static_cast<std::uint32_t>(target);
            have_share_target = true;
            continue;
        }
        return have_share_target && ParseNotify(object, share_bits, job);
    }
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 3 || argc > 4) return 1;
    const std::string destination_host = argv[1];
    if (destination_host.empty() || destination_host.size() > 255) return 1;
    std::uint64_t parsed_port = 0;
    for (const char c : std::string(argv[2])) {
        if (c < '0' || c > '9') return 1;
        parsed_port = parsed_port * 10 + static_cast<unsigned int>(c - '0');
        if (parsed_port > 65535) return 1;
    }
    if (parsed_port == 0) return 1;
    std::size_t thread_count = 1;
    if (argc == 4) {
        const std::string option = argv[3];
        constexpr const char* prefix = "--threads=";
        if (option.rfind(prefix, 0) != 0) return 1;
        const std::string value = option.substr(std::char_traits<char>::length(prefix));
        if (value.empty()) return 1;
        std::uint64_t parsed_threads = 0;
        for (const char c : value) {
            if (c < '0' || c > '9') return 1;
            parsed_threads = parsed_threads * 10 + static_cast<unsigned int>(c - '0');
            if (parsed_threads > MAX_REFERENCE_MINER_THREADS) return 1;
        }
        if (parsed_threads == 0) return 1;
        thread_count = static_cast<std::size_t>(parsed_threads);
    }

    SocketRuntime socket_runtime;
    if (!socket_runtime.Initialize()) return 1;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_NUMERICSERV;
    addrinfo* addresses = nullptr;
    const std::string service = std::to_string(parsed_port);
    if (getaddrinfo(destination_host.c_str(), service.c_str(), &hints,
                    &addresses) != 0) return 1;
    Socket descriptor = INVALID_Q512_SOCKET;
    for (int attempt = 0;
         attempt < 100 && descriptor == INVALID_Q512_SOCKET;
         ++attempt) {
        for (const addrinfo* current = addresses; current; current = current->ai_next) {
            const Socket candidate = socket(
                current->ai_family, current->ai_socktype, current->ai_protocol);
            if (candidate != INVALID_Q512_SOCKET &&
                ConfigureNoSigPipe(candidate) &&
                connect(candidate, current->ai_addr,
                        static_cast<int>(current->ai_addrlen)) == 0) {
                descriptor = candidate;
                break;
            }
            CloseSocket(candidate);
        }
        if (descriptor == INVALID_Q512_SOCKET)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    freeaddrinfo(addresses);
    if (descriptor == INVALID_Q512_SOCKET || !SetSocketTimeouts(descriptor)) {
        CloseSocket(descriptor);
        return 1;
    }
    SocketGuard socket_guard(descriptor);

    if (!SendLine(descriptor, "{\"id\":1,\"method\":\"mining.subscribe\"}")) return 1;
    stratum::JsonObject response;
    std::uint64_t id = 0;
    if (!ReadObject(descriptor, response) ||
        !stratum::ExactFields(response, {"id", "result"}) ||
        !stratum::UnsignedField(response, "id", id) || id != 1 ||
        response.at("result").type != stratum::JsonType::Object) return 1;
    if (!SendLine(descriptor,
        "{\"id\":2,\"method\":\"mining.authorize\",\"worker\":\"reference\"}"))
        return 1;
    response.clear();
    bool authorized = false;
    if (!ReadObject(descriptor, response) ||
        !stratum::ExactFields(response, {"id", "result"}) ||
        !stratum::UnsignedField(response, "id", id) || id != 2 ||
        !stratum::BooleanField(response, "result", authorized) || !authorized) return 1;

    RandomXMiningContext randomx;
    if (!randomx.Initialize()) return 1;
    std::vector<std::unique_ptr<RandomXMiningWorker>> mining_workers;
    mining_workers.reserve(thread_count);
    for (std::size_t i = 0; i < thread_count; ++i) {
        std::unique_ptr<RandomXMiningWorker> worker;
        if (!randomx.CreateWorker(worker)) return 1;
        mining_workers.push_back(std::move(worker));
    }
    Job job;
    if (!ReceiveNextJob(descriptor, job)) return 1;

    while (true) {
        std::atomic<bool> cancelled{false};
        std::atomic<bool> solved{false};
        std::atomic<bool> hash_failed{false};
        std::atomic<std::uint64_t> solved_nonce{0};
        std::vector<std::thread> threads;
        threads.reserve(thread_count);
        for (std::size_t i = 0; i < thread_count; ++i) {
            threads.emplace_back([&, i] {
                BlockHeader header = job.header;
                for (std::uint64_t nonce = i;
                     !cancelled.load(std::memory_order_relaxed);
                     nonce += thread_count) {
                    header.nonce = nonce;
                    Hash256 hash{};
                    if (!mining_workers[i]->Hash(header, hash)) {
                        hash_failed.store(true);
                        cancelled.store(true);
                        return;
                    }
                    if (HashMeetsProofTarget(job.share_bits, hash)) {
                        bool expected = false;
                        if (solved.compare_exchange_strong(expected, true))
                            solved_nonce.store(nonce);
                        cancelled.store(true);
                        return;
                    }
                }
            });
        }

        bool replacement_received = false;
        Job replacement;
        while (!solved.load() && !hash_failed.load()) {
            timeval poll{0, 50000};
            const int selected = SelectReadable(descriptor, poll);
            if (selected < 0) {
                cancelled.store(true);
                break;
            }
            if (selected > 0) {
                if (!ReceiveNextJob(descriptor, replacement)) {
                    hash_failed.store(true);
                    cancelled.store(true);
                    break;
                }
                replacement_received = true;
                cancelled.store(true);
                break;
            }
        }
        cancelled.store(true);
        for (auto& thread : threads) thread.join();
        if (hash_failed.load()) return 1;
        if (replacement_received) {
            job = std::move(replacement);
            continue;
        }
        if (!solved.load()) return 1;
        if (!SendLine(descriptor,
            "{\"id\":3,\"method\":\"mining.submit\",\"worker\":\"reference\","
            "\"job_id\":\"" + job.id + "\",\"nonce\":" +
            std::to_string(solved_nonce.load()) +
            ",\"result_hash\":\"ignored\"}")) return 1;

        Job pending_job;
        bool pending_job_received = false;
        std::uint32_t pending_target_bits = 0;
        bool have_pending_target = false;

        while (true) {
            response.clear();
            if (!ReadObject(descriptor, response)) return 1;
            std::string method;
            if (!stratum::StringField(response, "method", 32, method)) return 1;
            if (method == "mining.set_target") {
                std::uint64_t target_bits = 0;
                if (!stratum::ExactFields(response, {"method", "target_bits"}) ||
                    !stratum::UnsignedField(response, "target_bits", target_bits) ||
                    target_bits > UINT32_MAX) return 1;
                pending_target_bits = static_cast<std::uint32_t>(target_bits);
                have_pending_target = true;
                continue;
            }
            if (method == "mining.notify") {
                if (!have_pending_target ||
                    !ParseNotify(response, pending_target_bits, pending_job)) {
                    return 1;
                }
                pending_job_received = true;
                have_pending_target = false;
                continue;
            }
            std::string status;
            if (method != "mining.result" ||
                !stratum::ExactFields(response, {"method", "status"}) ||
                !stratum::StringField(response, "status", 32, status)) return 1;
            std::cout << "mining.result status=" << status << '\n';
            if (status == "accepted") return 0;
            if (status != "share-accepted" && status != "stale") return 1;

            if (!pending_job_received && have_pending_target) {
                stratum::JsonObject notify;
                if (!ReadObject(descriptor, notify) ||
                    !ParseNotify(notify, pending_target_bits, pending_job)) {
                    return 1;
                }
                pending_job_received = true;
                have_pending_target = false;
            }

            if (pending_job_received) {
                job = std::move(pending_job);
            }
            else if (!ReceiveNextJob(descriptor, job)) {
                return 1;
            }
            break;
        }
    }
}
