/*
 * v1.0.3 (2b): probe-back. an inbound peer that completes the handshake is probed back on our listen port.
 * us) is not dropped by the short tip-poll limit, and a newcomer that asks
 * for headers while behind counts as "still syncing" for inbound eviction.
 */
#include "test_require.hpp"

#include "chain/block.hpp"
#include "chain/chain.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"
#include "node/p2p.hpp"
#include "node/sync.hpp"
#include "node/address_policy.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <atomic>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

using namespace q512;

namespace {

constexpr std::size_t kHeaderSize = 20;

Block Mine(const Block& prev, std::uint64_t height)
{
    const auto& p = MainnetParams();
    Block b;
    b.header.version = BLOCK_VERSION;
    b.header.previous_block = BlockHashOf(prev);
    b.header.timestamp = prev.header.timestamp + 120;
    b.header.bits = p.genesis_bits;
    Transaction cb;
    cb.version = TRANSACTION_VERSION;
    cb.fee = height;
    TxInput in;
    in.previous.index = 0xffffffff;
    in.sequence = 0xffffffff;
    cb.inputs.push_back(in);
    TxOutput out;
    out.value = BlockSubsidy(height, p);
    out.script = Bytes(32, 0x00);
    out.script[0] = static_cast<Byte>(height);
    cb.outputs.push_back(out);
    b.transactions.push_back(cb);
    b.header.merkle_root = ComputeMerkleRoot(b.transactions);
    for (std::uint64_t nonce = 0; nonce < 10000000; ++nonce) {
        b.header.nonce = nonce;
        if (CheckProofOfWork(b.header)) return b;
    }
    Q512_REQUIRE(false);
    return b;
}

void PutBE32(std::uint8_t* out, std::uint32_t v)
{
    out[0] = v >> 24; out[1] = v >> 16; out[2] = v >> 8; out[3] = v;
}
std::uint32_t GetBE32(const std::uint8_t* in)
{
    return (std::uint32_t(in[0]) << 24) | (std::uint32_t(in[1]) << 16) |
           (std::uint32_t(in[2]) << 8) | std::uint32_t(in[3]);
}

/* Raw client that completes the handshake and then stays silent. */
struct RawPeer
{
    int fd{-1};
    bool Connect(std::uint16_t port, const char* source = nullptr)
    {
        fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd < 0) return false;
        if (source != nullptr) {
            sockaddr_in local{};
            local.sin_family = AF_INET;
            inet_pton(AF_INET, source, &local.sin_addr);
            if (bind(fd, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0) return false;
        }
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        return connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0;
    }
    bool SendAll(const std::uint8_t* d, std::size_t n)
    {
        std::size_t s = 0;
        while (s < n) {
            const ssize_t r = send(fd, d + s, n - s, MSG_NOSIGNAL);
            if (r <= 0) return false;
            s += r;
        }
        return true;
    }
    bool RecvAll(std::uint8_t* d, std::size_t n)
    {
        std::size_t s = 0;
        while (s < n) {
            const ssize_t r = recv(fd, d + s, n - s, 0);
            if (r <= 0) return false;
            s += r;
        }
        return true;
    }
    bool SendMessage(const std::string& command, const Bytes& payload)
    {
        std::uint8_t h[kHeaderSize]{};
        PutBE32(h, MainnetParams().network_magic);
        std::memcpy(h + 4, command.data(), std::min<std::size_t>(command.size(), 12));
        PutBE32(h + 16, static_cast<std::uint32_t>(payload.size()));
        return SendAll(h, sizeof(h)) && (payload.empty() || SendAll(payload.data(), payload.size()));
    }
    bool ReceiveMessage(std::string& command, Bytes& payload)
    {
        std::uint8_t h[kHeaderSize]{};
        if (!RecvAll(h, sizeof(h))) return false;
        command.assign(reinterpret_cast<const char*>(h + 4),
                       strnlen(reinterpret_cast<const char*>(h + 4), 12));
        const std::uint32_t size = GetBE32(h + 16);
        if (size > 4 * 1024 * 1024) return false;
        payload.assign(size, 0);
        return size == 0 || RecvAll(payload.data(), size);
    }
    /* True if the server closed the socket within the timeout. */
    bool ClosedByServer(std::chrono::milliseconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        timeval tv{0, 50'000};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        std::uint8_t buffer[65536];
        while (std::chrono::steady_clock::now() < deadline) {
            const ssize_t got = recv(fd, buffer, sizeof(buffer), 0);
            if (got == 0) return true;
            if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return true;
        }
        return false;
    }
    void Close() { if (fd >= 0) { shutdown(fd, SHUT_RDWR); close(fd); fd = -1; } }
};

Bytes Hello(std::uint64_t height)
{
    Bytes p;
    WriteU32(p, 3);
    WriteU32(p, MainnetParams().chain_id);
    WriteHash(p, MainnetParams().genesis_hash);
    WriteHash(p, MainnetParams().genesis_hash);
    WriteU64(p, height);
    return p;
}

Bytes GetHeadersFromGenesis()
{
    BlockLocatorRequest r;
    r.locator.push_back(MainnetParams().genesis_hash);
    Bytes p;
    Q512_REQUIRE(SerializeBlockLocatorRequest(r, p));
    return p;
}

struct Server
{
    std::string path;
    NodeDB db;
    ChainState chain{MainnetParams()};
    std::mutex chain_mutex;
    std::unique_ptr<P2PServer> p2p;
    Server(const std::string& p, const P2PTransportLimits& limits, int blocks) : path(p)
    {
        std::filesystem::remove_all(path);
        Q512_REQUIRE(db.Open(path));
        const Block g = BuildGenesisBlock(MainnetParams());
        Q512_REQUIRE(chain.InitializeGenesis(g));
        Block prev = g;
        for (int h = 1; h <= blocks; ++h) {
            prev = Mine(prev, h);
            Q512_REQUIRE(AcceptAndPersistBlock(db, chain, prev) == BlockProcessingResult::Accepted);
        }
        p2p = std::make_unique<P2PServer>(
            db, chain, chain_mutex,
            [](const Block&) { return BlockProcessingResult::Rejected; }, nullptr, limits);
    }
    void Close() { p2p->Stop(); db.Close(); std::filesystem::remove_all(path); }
};

bool WaitFor(const std::function<bool()>& f, std::chrono::milliseconds t = std::chrono::seconds(5))
{
    const auto end = std::chrono::steady_clock::now() + t;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return f();
}

} // namespace

bool HasTried(const P2PServer& s, const std::string& host, std::uint16_t port)
{
    for (const auto& e : s.GetTriedAddresses()) {
        if (e.host == host && e.port == port) return true;
    }
    return false;
}

int main()
{
    const std::uint16_t base = static_cast<std::uint16_t>(52000 + (getpid() % 2000) * 3);

    /* 1. Rate limit + success: R listens on 127.0.0.2:base and connects to
          S on 127.0.0.1:base (same port, different loopback IP). S probes
          127.0.0.2:base and records it as tried. A second inbound link from
          the same IP within 6 h is not probed again. */
    {
        auto limits = MakeTransportLimits(8, 8);
        limits.allow_private_peer_addresses = true;
        limits.probe_global_interval_milliseconds = 200;
        limits.probe_port_override = base + 10;   /* R is a real node on another port */
        Server s("test-probe-s", limits, 0);
        Server r("test-probe-r", limits, 0);
        Q512_REQUIRE(s.p2p->Start(base));
        Q512_REQUIRE(r.p2p->Start(base + 10));

        /* R as inbound peer of S: connect from 127.0.0.2 to S. */
        RawPeer inbound;
        Q512_REQUIRE(inbound.Connect(base, "127.0.0.2"));
        Q512_REQUIRE(inbound.SendMessage("hello", Hello(0)));
        const bool got = WaitFor([&] { return HasTried(*s.p2p, "127.0.0.2", base + 10); },
                                 std::chrono::seconds(8));
        std::cout << "probe success: tried=" << got << " attempts=" << s.p2p->GetProbeAttemptCount()
                  << " successes=" << s.p2p->GetProbeSuccessCount() << '\n';
        Q512_REQUIRE(got);
        Q512_REQUIRE(s.p2p->GetProbeAttemptCount() == 1);

        /* Same IP again: no second probe (once per IP per 6 h). */
        RawPeer inbound2;
        Q512_REQUIRE(inbound2.Connect(base, "127.0.0.2"));
        Q512_REQUIRE(inbound2.SendMessage("hello", Hello(0)));
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
        std::cout << "after repeat: attempts=" << s.p2p->GetProbeAttemptCount() << '\n';
        Q512_REQUIRE(s.p2p->GetProbeAttemptCount() == 1);

        /* Global limit 1 probe / 5 s by default: with the interval raised, a
           new IP is queued but not probed until the interval passes. */
        inbound.Close();
        inbound2.Close();
        s.Close();
        r.Close();
    }

    /* 1b. Global rate limit: 1 probe / 5 s. Two different inbound IPs ->
           second probe waits for the global interval. */
    {
        auto limits = MakeTransportLimits(8, 8);
        limits.allow_private_peer_addresses = true;
        limits.probe_port_override = static_cast<std::uint16_t>(base + 21);   /* nothing listens */
        Server s("test-probe-rate", limits, 0);
        Q512_REQUIRE(s.p2p->Start(base + 4));
        RawPeer p1, p2;
        Q512_REQUIRE(p1.Connect(base + 4, "127.0.0.5"));
        Q512_REQUIRE(p1.SendMessage("hello", Hello(0)));
        Q512_REQUIRE(p2.Connect(base + 4, "127.0.0.6"));
        Q512_REQUIRE(p2.SendMessage("hello", Hello(0)));
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));
        std::cout << "global rate at 2.5 s: attempts=" << s.p2p->GetProbeAttemptCount() << '\n';
        Q512_REQUIRE(s.p2p->GetProbeAttemptCount() == 1);
        Q512_REQUIRE(WaitFor([&] { return s.p2p->GetProbeAttemptCount() == 2; },
                             std::chrono::seconds(6)));
        std::cout << "global rate later: attempts=" << s.p2p->GetProbeAttemptCount() << '\n';
        p1.Close();
        p2.Close();
        s.Close();
    }

    /* 2. Default rules: loopback source is not public, so never probed. */
    {
        auto limits = MakeTransportLimits(8, 8);
        Server s("test-probe-private", limits, 0);
        Q512_REQUIRE(s.p2p->Start(base + 1));
        RawPeer inbound;
        Q512_REQUIRE(inbound.Connect(base + 1));
        Q512_REQUIRE(inbound.SendMessage("hello", Hello(0)));
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        std::cout << "private source: attempts=" << s.p2p->GetProbeAttemptCount() << '\n';
        Q512_REQUIRE(s.p2p->GetProbeAttemptCount() == 0);
        inbound.Close();
        s.Close();
    }

    /* 3. Unreachable: nothing listens on 127.0.0.3:base+2 -> probe fails
          cleanly, and Stop() returns promptly. */
    {
        auto limits = MakeTransportLimits(8, 8);
        limits.allow_private_peer_addresses = true;
        limits.probe_port_override = static_cast<std::uint16_t>(base + 20);   /* nothing listens here */
        Server s("test-probe-unreach", limits, 0);
        Q512_REQUIRE(s.p2p->Start(base + 2));
        RawPeer inbound;
        Q512_REQUIRE(inbound.Connect(base + 2, "127.0.0.3"));
        Q512_REQUIRE(inbound.SendMessage("hello", Hello(0)));
        Q512_REQUIRE(WaitFor([&] { return s.p2p->GetProbeAttemptCount() == 1; },
                             std::chrono::seconds(8)));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        std::cout << "unreachable: attempts=" << s.p2p->GetProbeAttemptCount()
                  << " successes=" << s.p2p->GetProbeSuccessCount() << '\n';
        Q512_REQUIRE(s.p2p->GetProbeSuccessCount() == 0);
        Q512_REQUIRE(s.p2p->GetTriedAddresses().empty());
        inbound.Close();
        const auto t0 = std::chrono::steady_clock::now();
        s.Close();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        std::cout << "stop took " << ms << " ms\n";
        Q512_REQUIRE(ms < 5000);
    }

    /* 4. Probe-back disabled: no probes. */
    {
        auto limits = MakeTransportLimits(8, 8);
        limits.allow_private_peer_addresses = true;
        limits.probe_back_enabled = false;
        Server s("test-probe-off", limits, 0);
        Q512_REQUIRE(s.p2p->Start(base + 3));
        RawPeer inbound;
        Q512_REQUIRE(inbound.Connect(base + 3, "127.0.0.2"));
        Q512_REQUIRE(inbound.SendMessage("hello", Hello(0)));
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        std::cout << "disabled: attempts=" << s.p2p->GetProbeAttemptCount() << '\n';
        Q512_REQUIRE(s.p2p->GetProbeAttemptCount() == 0);
        inbound.Close();
        s.Close();
    }

    std::cout << "probe_back_tests: ok\n";
    return 0;
}
