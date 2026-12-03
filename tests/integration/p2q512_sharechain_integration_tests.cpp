#include "../unit/test_require.hpp"

#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "miner/miner.hpp"
#include "miner/rpc_client.hpp"
#include "pool/share_target.hpp"
#include "pool/sharechain.hpp"
#include "pool/sharechain_protocol.hpp"
#include "pool/stratum_protocol.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <set>
#include <string>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using namespace q512;

class Child {
public:
    ~Child() { Stop(); }

    bool Start(const std::string& executable, const std::vector<std::string>& arguments,
               const std::string& log_path)
    {
        if (pid_ > 0) return false;
        pid_ = fork();
        if (pid_ < 0) return false;
        if (pid_ == 0) {
            if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 || getppid() == 1) _exit(126);
            const int log = open(log_path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
            if (log >= 0) {
                dup2(log, STDOUT_FILENO);
                dup2(log, STDERR_FILENO);
                close(log);
            }
            std::vector<std::string> storage = arguments;
            std::vector<char*> argv{const_cast<char*>(executable.c_str())};
            for (std::string& argument : storage) argv.push_back(argument.data());
            argv.push_back(nullptr);
            execv(executable.c_str(), argv.data());
            _exit(127);
        }
        return true;
    }

    bool Stop()
    {
        if (pid_ <= 0) return true;
        if (kill(pid_, SIGTERM) != 0 && errno != ESRCH) return false;
        int status = 0;
        while (waitpid(pid_, &status, 0) < 0) if (errno != EINTR) return false;
        pid_ = -1;
        return true;
    }

private:
    pid_t pid_{-1};
};

std::uint16_t UnusedLoopbackPort()
{
    static std::set<std::uint16_t> used;
    while (true) {
        const int descriptor = socket(AF_INET, SOCK_STREAM, 0);
        Q512_REQUIRE(descriptor >= 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        Q512_REQUIRE(bind(descriptor, reinterpret_cast<sockaddr*>(&address),
                            sizeof(address)) == 0);
        socklen_t size = sizeof(address);
        Q512_REQUIRE(getsockname(descriptor, reinterpret_cast<sockaddr*>(&address),
                                   &size) == 0);
        const std::uint16_t port = ntohs(address.sin_port);
        close(descriptor);
        if (port != 51213 && port != 51212 && port != 19000 && used.insert(port).second)
            return port;
    }
}

int Connect(std::uint16_t port)
{
    for (int attempt = 0; attempt < 100; ++attempt) {
        const int descriptor = socket(AF_INET, SOCK_STREAM, 0);
        if (descriptor < 0) return -1;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(port);
        if (connect(descriptor, reinterpret_cast<sockaddr*>(&address),
                    sizeof(address)) == 0) {
            const timeval timeout{5, 0};
            setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            setsockopt(descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
            return descriptor;
        }
        close(descriptor);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return -1;
}

int ConnectOnce(std::uint16_t port)
{
    const int descriptor = socket(AF_INET, SOCK_STREAM, 0);
    if (descriptor < 0) return -1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    if (connect(descriptor, reinterpret_cast<sockaddr*>(&address),
                sizeof(address)) != 0) {
        close(descriptor);
        return -1;
    }
    const timeval timeout{5, 0};
    setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    return descriptor;
}

bool SendAll(int descriptor, const Bytes& bytes)
{
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const ssize_t sent = send(descriptor, bytes.data() + offset,
                                  bytes.size() - offset, MSG_NOSIGNAL);
        if (sent <= 0) return false;
        offset += static_cast<std::size_t>(sent);
    }
    return true;
}

bool ReceiveAll(int descriptor, Byte* bytes, std::size_t size)
{
    std::size_t offset = 0;
    while (offset < size) {
        const ssize_t received = recv(descriptor, bytes + offset, size - offset, 0);
        if (received <= 0) return false;
        offset += static_cast<std::size_t>(received);
    }
    return true;
}

bool SendPeer(int descriptor, const pool::peer::Message& message)
{
    Bytes frame;
    return pool::peer::SerializeFrame(message, frame) && SendAll(descriptor, frame);
}

bool ReceivePeer(int descriptor, pool::peer::Message& message)
{
    Bytes frame(9);
    if (!ReceiveAll(descriptor, frame.data(), frame.size())) return false;
    const std::uint32_t size = static_cast<std::uint32_t>(frame[5]) |
        (static_cast<std::uint32_t>(frame[6]) << 8) |
        (static_cast<std::uint32_t>(frame[7]) << 16) |
        (static_cast<std::uint32_t>(frame[8]) << 24);
    if (size > pool::peer::MAX_FRAME_SIZE - frame.size()) return false;
    frame.resize(frame.size() + size);
    if (size != 0 && !ReceiveAll(descriptor, frame.data() + 9, size)) return false;
    return pool::peer::DeserializeFrame(frame, message);
}

bool PeerHandshake(int descriptor)
{
    pool::peer::Message local;
    local.type = pool::peer::MessageType::Handshake;
    local.identity = pool::SharechainIdentity(MainnetParams().genesis_hash);
    pool::peer::Message remote;
    return SendPeer(descriptor, local) && ReceivePeer(descriptor, remote) &&
        remote.type == pool::peer::MessageType::Handshake &&
        remote.identity == local.identity;
}

bool PeerTip(std::uint16_t port, Hash256& tip, std::vector<pool::Share>* shares = nullptr)
{
    const int descriptor = ConnectOnce(port);
    if (descriptor < 0 || !PeerHandshake(descriptor)) {
        if (descriptor >= 0) close(descriptor);
        return false;
    }
    bool found_tip = false;
    for (int i = 0; i < 4; ++i) {
        pool::peer::Message message;
        if (!ReceivePeer(descriptor, message)) break;
        if (message.type == pool::peer::MessageType::Tip) {
            tip = message.tip;
            found_tip = true;
            break;
        }
    }
    if (found_tip && shares != nullptr) {
        pool::peer::Message locator;
        locator.type = pool::peer::MessageType::Locator;
        if (!SendPeer(descriptor, locator)) found_tip = false;
        for (int i = 0; found_tip && i < 6; ++i) {
            pool::peer::Message message;
            if (!ReceivePeer(descriptor, message)) {
                found_tip = false;
                break;
            }
            if (message.type == pool::peer::MessageType::Batch) {
                *shares = std::move(message.shares);
                break;
            }
        }
    }
    close(descriptor);
    return found_tip;
}

bool WaitSameTip(std::uint16_t first_port, std::uint16_t second_port, Hash256& tip)
{
    for (int attempt = 0; attempt < 120; ++attempt) {
        Hash256 first{}, second{};
        if (PeerTip(first_port, first) && PeerTip(second_port, second) &&
            first == second && first != Hash256{}) {
            tip = first;
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

bool SendLine(int descriptor, const std::string& line)
{
    const std::string framed = line + '\n';
    return send(descriptor, framed.data(), framed.size(), MSG_NOSIGNAL) ==
        static_cast<ssize_t>(framed.size());
}

bool ReadObject(int descriptor, stratum::JsonObject& object)
{
    std::string line;
    char byte = 0;
    while (line.size() < stratum::MAX_MESSAGE_SIZE) {
        if (recv(descriptor, &byte, 1, 0) <= 0) return false;
        if (byte == '\n') return stratum::ParseStrictTopLevelObject(line, object);
        if (byte != '\r') line.push_back(byte);
    }
    return false;
}

bool Subscribe(int descriptor, const std::string& worker)
{
    if (!SendLine(descriptor, "{\"id\":1,\"method\":\"mining.subscribe\"}"))
        return false;
    stratum::JsonObject response;
    std::uint64_t id = 0;
    if (!ReadObject(descriptor, response) ||
        !stratum::UnsignedField(response, "id", id) || id != 1) return false;
    if (!SendLine(descriptor,
        "{\"id\":2,\"method\":\"mining.authorize\",\"worker\":\"" +
        worker + "\"}")) return false;
    response.clear();
    bool accepted = false;
    return ReadObject(descriptor, response) &&
        stratum::UnsignedField(response, "id", id) && id == 2 &&
        stratum::BooleanField(response, "result", accepted) && accepted;
}

Bytes DecodeHex(const std::string& hex)
{
    Q512_REQUIRE((hex.size() & 1U) == 0);
    Bytes decoded;
    decoded.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const auto digit = [](char c) {
            return c >= '0' && c <= '9' ? c - '0' :
                c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        };
        const int high = digit(hex[i]), low = digit(hex[i + 1]);
        Q512_REQUIRE(high >= 0 && low >= 0);
        decoded.push_back(static_cast<Byte>((high << 4) | low));
    }
    return decoded;
}

struct MiningJob {
    std::string id;
    BlockHeader header;
    std::uint32_t network_bits{0};
    std::uint32_t share_bits{0};
};

bool ReadJob(int descriptor, MiningJob& job)
{
    std::uint32_t share_bits = 0;
    bool have_target = false;
    while (true) {
        stratum::JsonObject object;
        if (!ReadObject(descriptor, object)) return false;
        std::string method;
        if (!stratum::StringField(object, "method", 32, method)) return false;
        if (method == "mining.set_target") {
            std::uint64_t value = 0;
            if (!stratum::UnsignedField(object, "target_bits", value) ||
                value > UINT32_MAX) return false;
            share_bits = static_cast<std::uint32_t>(value);
            have_target = true;
            continue;
        }
        if (method != "mining.notify" || !have_target) return false;
        std::string id, header_hex;
        std::uint64_t bits = 0;
        if (!stratum::StringField(object, "job_id", stratum::JOB_ID_HEX_SIZE, id) ||
            !stratum::StringField(object, "header", 242, header_hex) ||
            !stratum::UnsignedField(object, "bits", bits) || bits > UINT32_MAX)
            return false;
        Bytes header_bytes = DecodeHex(header_hex);
        BlockHeader header;
        std::size_t offset = 0;
        std::uint32_t expected = 0;
        if (!DeserializeBlockHeader(header_bytes, offset, header) ||
            offset != header_bytes.size() || header.bits != bits ||
            !pool::DeriveShareTargetBits(header.bits, expected) ||
            expected != share_bits) return false;
        job = {std::move(id), std::move(header),
               static_cast<std::uint32_t>(bits), share_bits};
        return true;
    }
}

bool ReadResult(int descriptor, std::string& status)
{
    while (true) {
        stratum::JsonObject object;
        std::string method;
        if (!ReadObject(descriptor, object) ||
            !stratum::StringField(object, "method", 32, method)) return false;
        if (method == "mining.set_target" || method == "mining.notify") continue;
        return method == "mining.result" &&
            stratum::StringField(object, "status", 32, status);
    }
}

bool FindSolution(RandomXMiningWorker& worker, MiningJob job, bool network,
                  std::uint64_t& nonce)
{
    for (std::uint64_t value = 0; value < 5'000'000; ++value) {
        job.header.nonce = value;
        Hash256 hash{};
        if (!worker.Hash(job.header, hash)) return false;
        const bool share = HashMeetsProofTarget(job.share_bits, hash);
        const bool block = HashMeetsProofTarget(job.network_bits, hash);
        if (share && block == network) {
            nonce = value;
            return true;
        }
    }
    return false;
}

std::string Submit(const std::string& worker, const MiningJob& job, std::uint64_t nonce)
{
    return "{\"id\":3,\"method\":\"mining.submit\",\"worker\":\"" + worker +
        "\",\"job_id\":\"" + job.id + "\",\"nonce\":" +
        std::to_string(nonce) + "}";
}

bool MineAndSubmit(
    int descriptor, const std::string& worker_name, RandomXMiningWorker& worker,
    MiningJob& job, bool network, const std::string& expected)
{
    for (int attempt = 0; attempt < 20; ++attempt) {
        std::uint64_t nonce = 0;
        if (!FindSolution(worker, job, network, nonce) ||
            !SendLine(descriptor, Submit(worker_name, job, nonce))) return false;
        std::string status;
        if (!ReadResult(descriptor, status)) return false;
        if (status == expected) return true;
        if (status != "stale" || !ReadJob(descriptor, job)) return false;
    }
    return false;
}

bool RpcUnsigned(const std::string& json, const std::string& key, std::uint64_t& value)
{
    const std::string marker = "\"" + key + "\":";
    std::size_t position = json.find(marker);
    if (position == std::string::npos) return false;
    position += marker.size();
    value = 0;
    bool any = false;
    while (position < json.size() && json[position] >= '0' && json[position] <= '9') {
        any = true;
        value = value * 10 + static_cast<unsigned int>(json[position++] - '0');
    }
    return any;
}

bool ChainHeight(const miner::RpcClient& rpc, std::uint64_t& height)
{
    std::string response;
    return rpc.Call("{\"method\":\"getblockchaininfo\"}", response) &&
        RpcUnsigned(response, "height", height);
}

bool WaitForRpc(const miner::RpcClient& rpc)
{
    for (int i = 0; i < 120; ++i) {
        std::uint64_t height = 0;
        if (ChainHeight(rpc, height)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

std::string Hex(const Bytes& bytes)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string text;
    text.reserve(bytes.size() * 2);
    for (Byte byte : bytes) {
        text.push_back(digits[byte >> 4]);
        text.push_back(digits[byte & 15]);
    }
    return text;
}

std::string TestTemplateResponse(miner::Template block_template)
{
    // The launched development chain currently uses its maximum compact target,
    // where no strictly easier share-only target exists. This test-only proxy
    // makes template work harder during the share-only phase; it never changes
    // q512d and never forwards these synthetic headers to submitblock.
    constexpr std::uint32_t TEST_NETWORK_BITS = 0x1f7fffffU;
    block_template.block.header.bits = TEST_NETWORK_BITS;
    const BlockHeader& header = block_template.block.header;
    return "{\"result\":{\"previousblockhash\":\"" +
        Hex(Bytes(header.previous_block.begin(), header.previous_block.end())) +
        "\",\"height\":" + std::to_string(block_template.height) +
        ",\"bits\":" + std::to_string(header.bits) +
        ",\"curtime\":" + std::to_string(header.timestamp) +
        ",\"merkleroot\":\"" +
        Hex(Bytes(header.merkle_root.begin(), header.merkle_root.end())) +
        "\",\"mergeminingformat\":" +
        std::to_string(static_cast<std::uint8_t>(header.merge_mining_format)) +
        ",\"mergeminingcommitment\":\"" +
        Hex(Bytes(header.merge_mining_commitment.begin(),
                  header.merge_mining_commitment.end())) +
        "\",\"nonce\":" + std::to_string(header.nonce) +
        ",\"header\":\"" + Hex(SerializeBlockHeader(header)) +
        "\",\"block\":\"" + Hex(SerializeBlock(block_template.block)) + "\"}}";
}

class TemplateProxy {
public:
    TemplateProxy(std::uint16_t listen_port, std::uint16_t upstream_port)
        : listen_port_(listen_port), upstream_("127.0.0.1", upstream_port) {}

    ~TemplateProxy() { Stop(); }

    bool Start()
    {
        listener_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listener_ < 0) return false;
        const int reuse = 1;
        setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(listen_port_);
        if (bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(listener_, 8) != 0) {
            close(listener_);
            listener_ = -1;
            return false;
        }
        thread_ = std::thread([this] { Loop(); });
        return true;
    }

    void UseRealTemplates() { synthetic_.store(false); }

    void Stop()
    {
        stopping_.store(true);
        if (listener_ >= 0) shutdown(listener_, SHUT_RDWR);
        if (thread_.joinable()) thread_.join();
        if (listener_ >= 0) close(listener_);
        listener_ = -1;
    }

private:
    static bool RequestBody(int descriptor, std::string& body)
    {
        std::string request;
        char buffer[4096];
        std::size_t header_end = std::string::npos;
        while (request.size() <= 3 * MAX_BLOCK_SIZE) {
            const ssize_t count = recv(descriptor, buffer, sizeof(buffer), 0);
            if (count <= 0) return false;
            request.append(buffer, static_cast<std::size_t>(count));
            header_end = request.find("\r\n\r\n");
            if (header_end != std::string::npos) break;
        }
        constexpr char marker[] = "Content-Length: ";
        const std::size_t length_at = request.find(marker);
        if (header_end == std::string::npos || length_at == std::string::npos ||
            length_at >= header_end) return false;
        std::size_t position = length_at + sizeof(marker) - 1;
        std::size_t length = 0;
        bool any = false;
        while (position < header_end && request[position] >= '0' &&
               request[position] <= '9') {
            any = true;
            length = length * 10 + static_cast<unsigned int>(request[position++] - '0');
            if (length > 2 * 1024 * 1024) return false;
        }
        const std::size_t body_at = header_end + 4;
        while (request.size() - body_at < length) {
            const ssize_t count = recv(descriptor, buffer, sizeof(buffer), 0);
            if (count <= 0) return false;
            request.append(buffer, static_cast<std::size_t>(count));
        }
        if (!any || request.size() - body_at != length) return false;
        body = request.substr(body_at, length);
        return true;
    }

    void Handle(int descriptor)
    {
        const timeval timeout{5, 0};
        setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        std::string request, response;
        if (!RequestBody(descriptor, request) || !upstream_.Call(request, response)) return;
        if (synthetic_.load() &&
            request.find("\"method\":\"getblocktemplate\"") != std::string::npos) {
            miner::Template parsed;
            if (!miner::ParseTemplateResponse(response, parsed)) return;
            response = TestTemplateResponse(std::move(parsed));
        }
        const std::string wire = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
            "Content-Length: " + std::to_string(response.size()) +
            "\r\nConnection: close\r\n\r\n" + response;
        SendAll(descriptor, Bytes(wire.begin(), wire.end()));
    }

    void Loop()
    {
        while (!stopping_.load()) {
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(listener_, &readable);
            timeval timeout{0, 250000};
            if (select(listener_ + 1, &readable, nullptr, nullptr, &timeout) <= 0)
                continue;
            const int descriptor = accept(listener_, nullptr, nullptr);
            if (descriptor < 0) continue;
            Handle(descriptor);
            close(descriptor);
        }
    }

    std::uint16_t listen_port_;
    miner::RpcClient upstream_;
    std::atomic<bool> synthetic_{true};
    std::atomic<bool> stopping_{false};
    int listener_{-1};
    std::thread thread_;
};

} // namespace

int main(int argc, char** argv)
{
    Q512_REQUIRE(argc == 3);
    char temporary[] = "/tmp/q512-sharechain-integration-XXXXXX";
    Q512_REQUIRE(mkdtemp(temporary) != nullptr);
    const std::string directory = temporary;
    const std::uint16_t p2p_port = UnusedLoopbackPort();
    const std::uint16_t rpc_port = UnusedLoopbackPort();
    const std::uint16_t proxy_port = UnusedLoopbackPort();
    const std::uint16_t stratum_a = UnusedLoopbackPort();
    const std::uint16_t stratum_b = UnusedLoopbackPort();
    const std::uint16_t peer_a = UnusedLoopbackPort();
    const std::uint16_t peer_b = UnusedLoopbackPort();

    Child node, pool_a, pool_b;
    Q512_REQUIRE(node.Start(argv[1], {
        "--data-dir=" + directory,
        "--p2p-port=" + std::to_string(p2p_port),
        "--rpc-port=" + std::to_string(rpc_port),
        "--development-allow-provisional-mainnet"}, directory + "/node.log"));
    miner::RpcClient rpc("127.0.0.1", rpc_port);
    Q512_REQUIRE(WaitForRpc(rpc));
    std::uint64_t height = 99;
    Q512_REQUIRE(ChainHeight(rpc, height) && height == 0);
    TemplateProxy proxy(proxy_port, rpc_port);
    Q512_REQUIRE(proxy.Start());

    Q512_REQUIRE(pool_a.Start(argv[2], {
        "--rpc-host=127.0.0.1", "--rpc-port=" + std::to_string(proxy_port),
        "--listen-port=" + std::to_string(stratum_a),
        "--share-listen-port=" + std::to_string(peer_a),
        "--payout-commitment=" + std::string(64, '1')}, directory + "/pool-a.log"));

    RandomXMiningContext randomx;
    std::unique_ptr<RandomXMiningWorker> worker;
    Q512_REQUIRE(randomx.Initialize() && randomx.CreateWorker(worker));
    const int miner_a = Connect(stratum_a);
    Q512_REQUIRE(miner_a >= 0 && Subscribe(miner_a, "pool-a-worker"));
    MiningJob job_a;
    Q512_REQUIRE(ReadJob(miner_a, job_a));
    for (int count = 0; count < 3; ++count) {
        Q512_REQUIRE(MineAndSubmit(
            miner_a, "pool-a-worker", *worker, job_a, false, "share-accepted"));
        Q512_REQUIRE(ChainHeight(rpc, height) && height == 0);
        Q512_REQUIRE(ReadJob(miner_a, job_a));
    }
    close(miner_a);
    Hash256 a_tip{};
    Q512_REQUIRE(PeerTip(peer_a, a_tip) && a_tip != Hash256{});

    Q512_REQUIRE(pool_b.Start(argv[2], {
        "--rpc-host=127.0.0.1", "--rpc-port=" + std::to_string(proxy_port),
        "--listen-port=" + std::to_string(stratum_b),
        "--share-listen-port=" + std::to_string(peer_b),
        "--share-peer=127.0.0.1:" + std::to_string(peer_a),
        "--payout-commitment=" + std::string(64, '2')}, directory + "/pool-b.log"));
    Hash256 synchronized{};
    Q512_REQUIRE(WaitSameTip(peer_a, peer_b, synchronized));
    Q512_REQUIRE(synchronized == a_tip);

    const int miner_b = Connect(stratum_b);
    Q512_REQUIRE(miner_b >= 0 && Subscribe(miner_b, "pool-b-worker"));
    MiningJob job_b;
    Q512_REQUIRE(ReadJob(miner_b, job_b));
    std::string status;
    Q512_REQUIRE(MineAndSubmit(
        miner_b, "pool-b-worker", *worker, job_b, false, "share-accepted"));
    Hash256 b_share_tip{};
    Q512_REQUIRE(WaitSameTip(peer_a, peer_b, b_share_tip));
    Q512_REQUIRE(b_share_tip != synchronized);
    Q512_REQUIRE(ChainHeight(rpc, height) && height == 0);
    close(miner_b);

    Q512_REQUIRE(pool_b.Stop());
    Q512_REQUIRE(pool_b.Start(argv[2], {
        "--rpc-host=127.0.0.1", "--rpc-port=" + std::to_string(proxy_port),
        "--listen-port=" + std::to_string(stratum_b),
        "--share-listen-port=" + std::to_string(peer_b),
        "--share-peer=127.0.0.1:" + std::to_string(peer_a),
        "--payout-commitment=" + std::string(64, '2')}, directory + "/pool-b-restart.log"));
    Hash256 resynchronized{};
    Q512_REQUIRE(WaitSameTip(peer_a, peer_b, resynchronized));
    Q512_REQUIRE(resynchronized == b_share_tip);

    std::vector<pool::Share> shares;
    Hash256 before_invalid{};
    Q512_REQUIRE(PeerTip(peer_a, before_invalid, &shares) && !shares.empty());
    pool::Share invalid = shares.front();
    invalid.coinbase.outputs.front().script[0] ^= 1;
    const int invalid_peer = Connect(peer_a);
    Q512_REQUIRE(invalid_peer >= 0 && PeerHandshake(invalid_peer));
    pool::peer::Message invalid_message;
    invalid_message.type = pool::peer::MessageType::Share;
    invalid_message.share = std::move(invalid);
    Q512_REQUIRE(SendPeer(invalid_peer, invalid_message));
    close(invalid_peer);
    const int oversized_peer = Connect(peer_a);
    Q512_REQUIRE(oversized_peer >= 0);
    Bytes oversized_header{'Q', '5', 'S', '1',
        static_cast<Byte>(pool::peer::MessageType::Share), 0xff, 0xff, 0xff, 0x7f};
    Q512_REQUIRE(SendAll(oversized_peer, oversized_header));
    close(oversized_peer);
    const int wrong_network_peer = Connect(peer_a);
    Q512_REQUIRE(wrong_network_peer >= 0);
    pool::peer::Message wrong_handshake;
    wrong_handshake.type = pool::peer::MessageType::Handshake;
    wrong_handshake.identity =
        pool::SharechainIdentity(MainnetParams().genesis_hash);
    wrong_handshake.identity[0] ^= 1;
    Q512_REQUIRE(SendPeer(wrong_network_peer, wrong_handshake));
    close(wrong_network_peer);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    Hash256 after_invalid{};
    Q512_REQUIRE(PeerTip(peer_a, after_invalid));
    Q512_REQUIRE(after_invalid == before_invalid);

    proxy.UseRealTemplates();
    int network_miner = -1;
    MiningJob network_job;
    for (int attempt = 0; attempt < 50; ++attempt) {
        network_miner = Connect(stratum_b);
        Q512_REQUIRE(network_miner >= 0 && Subscribe(network_miner, "block-worker"));
        Q512_REQUIRE(ReadJob(network_miner, network_job));
        if (network_job.network_bits == MainnetParams().pow_limit_bits) break;
        close(network_miner);
        network_miner = -1;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    Q512_REQUIRE(network_miner >= 0 &&
        network_job.network_bits == MainnetParams().pow_limit_bits);
    Q512_REQUIRE(MineAndSubmit(
        network_miner, "block-worker", *worker, network_job, true, "accepted"));
    close(network_miner);
    Q512_REQUIRE(ChainHeight(rpc, height) && height == 1);

    Q512_REQUIRE(pool_b.Stop());
    Q512_REQUIRE(pool_a.Stop());
    proxy.Stop();
    Q512_REQUIRE(node.Stop());

    std::cout << "Q512 decentralized sharechain integration\n"
              << "Pool A share-only count: 3\n"
              << "Late Pool B locator/batch sync: OK\n"
              << "Pool B share gossiped to A: OK\n"
              << "Share-only Q512 height: 0\n"
              << "Peer reconnect/resync: OK\n"
              << "Malformed/oversized/invalid peer data: REJECTED\n"
              << "Network solution accepted height: " << height << '\n';
    return 0;
}
