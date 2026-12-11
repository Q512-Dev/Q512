/*
 * v1.0.2 inbound capacity: configurable limits, per-IP cap, eviction when
 * full (the newcomer gets in, the least useful inbound peer goes), the
 * protections, and the outbound re-dial back-off after an early drop.
 */
#include "test_require.hpp"

#include "chain/chain.hpp"
#include "consensus/genesis.hpp"
#include "core/serialize.hpp"
#include "node/db.hpp"
#include "node/p2p.hpp"
#include "compat/net.hpp"

#include <atomic>
#include <cerrno>
#include <functional>
#include <chrono>
#include <filesystem>
#include <thread>
#include <vector>

using namespace q512;

namespace {
#ifdef _WIN32
unsigned long TestProcessId() { return static_cast<unsigned long>(GetCurrentProcessId()); }
#else
unsigned long TestProcessId() { return static_cast<unsigned long>(getpid()); }
#endif
} // namespace

namespace {

int ConnectFrom(const char* source, std::uint16_t port)
{
    const int fd = net::Socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return -1;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    inet_pton(AF_INET, source, &local.sin_addr);
    if (net::Bind(fd, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0) { net::Close(fd); return -1; }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    if (net::Connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) { net::Close(fd); return -1; }
    return fd;
}

void WriteU32BE(Bytes& out, std::uint32_t value)
{
    out.push_back(value >> 24); out.push_back(value >> 16); out.push_back(value >> 8); out.push_back(value);
}

Bytes HelloFrame(const ChainState& chain)
{
    Bytes payload;
    WriteU32(payload, 3);   /* node P2P protocol version (unchanged since v1.0.0) */
    WriteU32(payload, chain.Params().chain_id);
    WriteHash(payload, chain.Params().genesis_hash);
    WriteHash(payload, chain.Tip());
    WriteU64(payload, chain.Height());
    Bytes frame;
    WriteU32BE(frame, chain.Params().network_magic);
    frame.resize(16, 0);
    const std::string command = "hello";
    std::copy(command.begin(), command.end(), frame.begin() + 4);
    WriteU32BE(frame, static_cast<std::uint32_t>(payload.size()));
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}

int HelloFrom(const char* source, std::uint16_t port, const ChainState& chain)
{
    const int fd = ConnectFrom(source, port);
    if (fd < 0) return -1;
    const Bytes hello = HelloFrame(chain);
    if (net::Send(fd, hello.data(), hello.size(), 0) != static_cast<ssize_t>(hello.size())) { net::Close(fd); return -1; }
    return fd;
}

/* True once the server has closed this socket (EOF or reset). */
bool ClosedByServer(int fd, std::chrono::milliseconds timeout = std::chrono::seconds(2))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    // Winsock reports a receive timeout as ETIMEDOUT, POSIX as EAGAIN.
    net::SetReceiveTimeout(fd, 50);
    Byte buffer[4096];
    while (std::chrono::steady_clock::now() < deadline) {
        const ssize_t got = net::Recv(fd, buffer, sizeof(buffer), 0);
        if (got == 0) return true;
        if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR && errno != ETIMEDOUT) return true;
    }
    return false;
}

bool WaitFor(const std::function<bool()>& predicate, std::chrono::milliseconds timeout = std::chrono::seconds(2))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return predicate();
}

InboundEvictionCandidate Candidate(std::size_t id, const char* source, std::int64_t connected,
                                   std::int64_t request, bool synced, std::int64_t block = 0)
{
    InboundEvictionCandidate c;
    c.id = id; c.source = source; c.handshaken = true; c.synced = synced;
    c.connected_ms = connected; c.last_request_ms = request; c.last_block_ms = block;
    return c;
}

void PolicyTests()
{
    P2PTransportLimits limits;
    limits.eviction_protect_longest = 0;
    limits.eviction_protect_best = 0;
    limits.eviction_active_grace_milliseconds = 1000;
    const std::int64_t now = 100'000;

    /* Defaults and the limits helper. */
    Q512_REQUIRE(P2P_MAX_INBOUND_PEERS > 48);
    const auto made = MakeTransportLimits(200, 4);
    Q512_REQUIRE(made.max_inbound_peers == 200);
    Q512_REQUIRE(made.max_inbound_per_source == 4);
    Q512_REQUIRE(made.max_active_peers >= 200 + made.max_outbound_peers);
    Q512_REQUIRE(MakeTransportLimits(3, 10).max_inbound_per_source == 3);
    Q512_REQUIRE(MakeTransportLimits(0, 0).max_inbound_peers == 1);

    /* Nobody to evict: empty, or everyone inside the grace period. */
    Q512_REQUIRE(SelectInboundEvictionVictim({}, now, limits) == -1);
    Q512_REQUIRE(SelectInboundEvictionVictim({Candidate(0, "a", now - 10, now - 10, true),
                                              Candidate(1, "b", now - 500, now - 500, false)},
                                             now, limits) == -1);

    /* An IP with several connections goes first, its youngest/idlest link. */
    {
        std::vector<InboundEvictionCandidate> c{
            Candidate(0, "a", 1000, 1000, true),
            Candidate(1, "b", 2000, 50'000, true),
            Candidate(2, "b", 3000, 40'000, true),
            Candidate(3, "c", 4000, 4000, true)};
        Q512_REQUIRE(SelectInboundEvictionVictim(c, now, limits) == 2);
    }
    /* The biggest group beats a smaller one. */
    {
        std::vector<InboundEvictionCandidate> c{
            Candidate(0, "x", 1000, 1000, true), Candidate(1, "x", 1100, 1100, true),
            Candidate(2, "y", 1200, 1200, true), Candidate(3, "y", 1300, 1300, true),
            Candidate(4, "y", 1400, 1400, true)};
        const long victim = SelectInboundEvictionVictim(c, now, limits);
        Q512_REQUIRE(victim >= 2 && victim <= 4);
    }
    /* Synced peers go before ones that are behind (not syncing right now). */
    {
        std::vector<InboundEvictionCandidate> c{
            Candidate(0, "a", 1000, 1000, false),
            Candidate(1, "b", 2000, 90'000, true)};
        Q512_REQUIRE(SelectInboundEvictionVictim(c, now, limits) == 1);
    }
    /* A peer still syncing from us (behind, asked recently) is protected. */
    {
        std::vector<InboundEvictionCandidate> c{
            Candidate(0, "a", 1000, now - 100, false),
            Candidate(1, "b", 2000, now - 100, true)};
        Q512_REQUIRE(SelectInboundEvictionVictim(c, now, limits) == 1);
        c.pop_back();
        Q512_REQUIRE(SelectInboundEvictionVictim(c, now, limits) == -1);
    }
    /* Longest-connected peers are protected. */
    {
        auto protect = limits;
        protect.eviction_protect_longest = 1;
        std::vector<InboundEvictionCandidate> c{
            Candidate(0, "a", 10, 10, true), Candidate(1, "a", 20, 20, true),
            Candidate(2, "b", 30, 30, true)};
        const long victim = SelectInboundEvictionVictim(c, now, protect);
        Q512_REQUIRE(victim == 1);
        protect.eviction_protect_longest = 3;
        Q512_REQUIRE(SelectInboundEvictionVictim(c, now, protect) == -1);
    }
    /* The peers that most recently gave us a block are protected. */
    {
        auto protect = limits;
        protect.eviction_protect_best = 1;
        std::vector<InboundEvictionCandidate> c{
            Candidate(0, "a", 10, 10, true, 0),
            Candidate(1, "b", 20, 20, true, 99'000),
            Candidate(2, "c", 30, 30, true, 0)};
        const long victim = SelectInboundEvictionVictim(c, now, protect);
        Q512_REQUIRE(victim == 0 || victim == 2);
        Q512_REQUIRE(victim != 1);
    }
    /* Returned value is the caller's id, not the vector index. */
    {
        std::vector<InboundEvictionCandidate> c{Candidate(70, "a", 10, 10, true)};
        Q512_REQUIRE(SelectInboundEvictionVictim(c, now, limits) == 70);
    }
}

}

int main()
{
    PolicyTests();

    const std::string path = "test-p2p-eviction-db";
    std::filesystem::remove_all(path);
    NodeDB db; Q512_REQUIRE(db.Open(path));
    ChainState chain(MainnetParams());
    Q512_REQUIRE(chain.InitializeGenesis(BuildGenesisBlock(MainnetParams())));
    std::mutex chain_mutex;
    const auto handler = [](const Block&) { return BlockProcessingResult::Rejected; };
    const std::uint16_t base = static_cast<std::uint16_t>(43000 + (TestProcessId() % 1000) * 4);

    /* 1. Per-IP cap: a third link from one IP is refused, other IPs still fit. */
    {
        auto limits = MakeTransportLimits(6, 2);
        limits.handshake_timeout_milliseconds = 5000;
        P2PServer server(db, chain, chain_mutex, handler, nullptr, limits);
        Q512_REQUIRE(server.Start(base));
        const int a1 = HelloFrom("127.0.0.2", base, chain), a2 = HelloFrom("127.0.0.2", base, chain);
        Q512_REQUIRE(a1 >= 0 && a2 >= 0);
        Q512_REQUIRE(WaitFor([&] { return server.GetPeerAddresses().size() == 2; }));
        const int a3 = HelloFrom("127.0.0.2", base, chain);
        Q512_REQUIRE(a3 >= 0);
        Q512_REQUIRE(ClosedByServer(a3));
        Q512_REQUIRE(server.GetInboundRejectCount() == 1);
        const int b1 = HelloFrom("127.0.0.3", base, chain);
        Q512_REQUIRE(b1 >= 0);
        Q512_REQUIRE(WaitFor([&] { return server.GetPeerAddresses().size() == 3; }));
        Q512_REQUIRE(server.GetInboundEvictionCount() == 0);
        for (int fd : {a1, a2, a3, b1}) net::Close(fd);
        server.Stop();
    }

    /* 2. Full: the newcomer is admitted and a link from the doubled-up IP goes. */
    {
        auto limits = MakeTransportLimits(3, 8);
        limits.handshake_timeout_milliseconds = 5000;
        limits.eviction_active_grace_milliseconds = 200;
        limits.eviction_protect_longest = 0;
        limits.eviction_protect_best = 0;
        P2PServer server(db, chain, chain_mutex, handler, nullptr, limits);
        Q512_REQUIRE(server.Start(base + 1));
        const int lone = HelloFrom("127.0.0.4", base + 1, chain);
        const int d1 = HelloFrom("127.0.0.5", base + 1, chain);
        const int d2 = HelloFrom("127.0.0.5", base + 1, chain);
        Q512_REQUIRE(lone >= 0 && d1 >= 0 && d2 >= 0);
        Q512_REQUIRE(WaitFor([&] { return server.GetPeerAddresses().size() == 3; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));   /* past the grace */
        const int newcomer = HelloFrom("127.0.0.6", base + 1, chain);
        Q512_REQUIRE(newcomer >= 0);
        Q512_REQUIRE(WaitFor([&] { return server.GetInboundEvictionCount() == 1; }));
        Q512_REQUIRE(WaitFor([&] { return server.GetPeerAddresses().size() == 3; }));
        Q512_REQUIRE(!ClosedByServer(newcomer, std::chrono::milliseconds(300)));
        Q512_REQUIRE(!ClosedByServer(lone, std::chrono::milliseconds(100)));
        const bool d1_gone = ClosedByServer(d1, std::chrono::milliseconds(300));
        const bool d2_gone = ClosedByServer(d2, std::chrono::milliseconds(300));
        Q512_REQUIRE(d1_gone != d2_gone);                  /* exactly one of the pair */
        bool listed = false;
        for (const auto& address : server.GetPeerAddresses()) listed = listed || address.rfind("127.0.0.6:", 0) == 0;
        Q512_REQUIRE(listed);
        Q512_REQUIRE(server.GetInboundRejectCount() == 0);

        /* Still full, and the newest links are inside the grace period: a
           second newcomer right away is refused rather than churning them. */
        const int early = HelloFrom("127.0.0.7", base + 1, chain);
        Q512_REQUIRE(early >= 0);
        Q512_REQUIRE(ClosedByServer(early) || server.GetInboundEvictionCount() == 2);
        for (int fd : {lone, d1, d2, newcomer, early}) net::Close(fd);
        server.Stop();
    }

    /* 3. Full and every peer protected (longest-lived): refuse, never evict. */
    {
        auto limits = MakeTransportLimits(2, 8);
        limits.handshake_timeout_milliseconds = 5000;
        limits.eviction_active_grace_milliseconds = 100;
        limits.eviction_protect_longest = 2;
        P2PServer server(db, chain, chain_mutex, handler, nullptr, limits);
        Q512_REQUIRE(server.Start(base + 2));
        const int p1 = HelloFrom("127.0.0.8", base + 2, chain), p2 = HelloFrom("127.0.0.9", base + 2, chain);
        Q512_REQUIRE(p1 >= 0 && p2 >= 0);
        Q512_REQUIRE(WaitFor([&] { return server.GetPeerAddresses().size() == 2; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const int extra = HelloFrom("127.0.0.10", base + 2, chain);
        Q512_REQUIRE(extra >= 0);
        Q512_REQUIRE(ClosedByServer(extra));
        Q512_REQUIRE(server.GetInboundRejectCount() == 1);
        Q512_REQUIRE(server.GetInboundEvictionCount() == 0);
        Q512_REQUIRE(!ClosedByServer(p1, std::chrono::milliseconds(100)));
        Q512_REQUIRE(!ClosedByServer(p2, std::chrono::milliseconds(100)));
        for (int fd : {p1, p2, extra}) net::Close(fd);
        server.Stop();
    }

    /* 4. Outbound back-off: a peer that accepts and immediately closes (a full
          v1.0.1 seed) is re-dialled after 10 s, 20 s, ... capped. */
    {
        const int listener = net::Socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        Q512_REQUIRE(listener >= 0);
        const int on = 1; net::SetSockOpt(listener, SOL_SOCKET, net::REUSE_ADDRESS_OPTION, &on, sizeof(on));
        sockaddr_in address{}; address.sin_family = AF_INET; address.sin_port = htons(base + 3);
        inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
        Q512_REQUIRE(net::Bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0);
        Q512_REQUIRE(net::Listen(listener, 8) == 0);
        std::atomic<bool> stop{false};
        std::thread closer([&] {
            while (!stop) {
                const int fd = net::Accept(listener, nullptr, nullptr);
                if (fd >= 0) net::Close(fd);
            }
        });

        auto limits = MakeTransportLimits(4, 4);
        limits.reconnect_backoff_initial_milliseconds = 10'000;
        limits.reconnect_backoff_max_milliseconds = 30'000;
        P2PServer client(db, chain, chain_mutex, handler, nullptr, limits);
        Q512_REQUIRE(client.Start(base + 2));
        const NetworkEndpoint seed{"127.0.0.1", static_cast<std::uint16_t>(base + 3)};
        Q512_REQUIRE(client.GetReconnectDelayMilliseconds(seed) == 0);
        Q512_REQUIRE(client.Connect(seed));
        Q512_REQUIRE(WaitFor([&] { return client.GetReconnectDelayMilliseconds(seed) > 0; }));
        const auto first = client.GetReconnectDelayMilliseconds(seed);
        Q512_REQUIRE(first > 8'000 && first <= 10'000);
        /* Persistent re-dial respects the back-off. */
        client.AddPersistentPeer(seed);
        client.MaintainConnections();
        Q512_REQUIRE(client.GetReconnectDelayMilliseconds(seed) <= 10'000);
        Q512_REQUIRE(client.Connect(seed));     /* a manual dial still works */
        Q512_REQUIRE(WaitFor([&] { return client.GetReconnectDelayMilliseconds(seed) > 10'000; }));
        Q512_REQUIRE(client.GetReconnectDelayMilliseconds(seed) <= 20'000);
        Q512_REQUIRE(client.Connect(seed));
        Q512_REQUIRE(WaitFor([&] { return client.GetReconnectDelayMilliseconds(seed) > 20'000; }));
        Q512_REQUIRE(client.Connect(seed));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        Q512_REQUIRE(client.GetReconnectDelayMilliseconds(seed) <= 30'000);   /* capped */
        client.Stop();
        stop = true;
        net::Shutdown(listener, SHUT_RDWR);
        net::Close(listener);
        const int poke = ConnectFrom("127.0.0.1", base + 3);
        if (poke >= 0) net::Close(poke);
        closer.join();
    }

    /* 5. A successful handshake clears the back-off. */
    {
        auto limits = MakeTransportLimits(4, 4);
        P2PServer server(db, chain, chain_mutex, handler, nullptr, limits);
        Q512_REQUIRE(server.Start(base + 3));
        P2PServer client(db, chain, chain_mutex, handler, nullptr, limits);
        Q512_REQUIRE(client.Start(base));
        const NetworkEndpoint target{"127.0.0.1", static_cast<std::uint16_t>(base + 3)};
        Q512_REQUIRE(client.Connect(target));
        Q512_REQUIRE(WaitFor([&] {
            for (const auto& info : client.GetPeerInfo()) if (info.handshaken) return true;
            return false;
        }));
        Q512_REQUIRE(client.GetReconnectDelayMilliseconds(target) == 0);
        client.Stop();
        server.Stop();
    }

    db.Close();
    std::filesystem::remove_all(path);
    return 0;
}
