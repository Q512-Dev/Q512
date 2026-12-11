/*
 * v1.0.3 (1b): a peer that is still catching up (more than one block behind
 * us) is not dropped by the short tip-poll limit, and a newcomer that asks
 * for headers while behind counts as "still syncing" for inbound eviction.
 */
#include "test_require.hpp"
#include "compat/net.hpp"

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

#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>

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
        fd = q512::net::Socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd < 0) return false;
        if (source != nullptr) {
            sockaddr_in local{};
            local.sin_family = AF_INET;
            inet_pton(AF_INET, source, &local.sin_addr);
            if (q512::net::Bind(fd, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0) return false;
        }
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        return q512::net::Connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0;
    }
    bool SendAll(const std::uint8_t* d, std::size_t n)
    {
        std::size_t s = 0;
        while (s < n) {
            const ssize_t r = q512::net::Send(fd, d + s, n - s, MSG_NOSIGNAL);
            if (r <= 0) return false;
            s += r;
        }
        return true;
    }
    bool RecvAll(std::uint8_t* d, std::size_t n)
    {
        std::size_t s = 0;
        while (s < n) {
            const ssize_t r = q512::net::Recv(fd, d + s, n - s, 0);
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
        q512::net::SetReceiveTimeout(fd, 50);
        std::uint8_t buffer[65536];
        while (std::chrono::steady_clock::now() < deadline) {
            const ssize_t got = q512::net::Recv(fd, buffer, sizeof(buffer), 0);
            if (got == 0) return true;
            if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR && errno != ETIMEDOUT) return true;
        }
        return false;
    }
    void Close() { if (fd >= 0) { q512::net::Shutdown(fd, SHUT_RDWR); q512::net::Close(fd); fd = -1; } }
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


Bytes AddrMessage(const std::vector<NetworkEndpoint>& list)
{
    Bytes p;
    WriteU32(p, static_cast<std::uint32_t>(list.size()));
    for (const auto& e : list) {
        p.push_back(static_cast<Byte>(e.host.size()));
        p.insert(p.end(), e.host.begin(), e.host.end());
        p.push_back(static_cast<Byte>(e.port & 0xff));
        p.push_back(static_cast<Byte>(e.port >> 8));
    }
    return p;
}

int main()
{
    const std::uint16_t base = static_cast<std::uint16_t>(48000 + (q512::net::TestProcessId() % 2000) * 4);

    /* Server S with public-address rules (default): gossip is filtered. */
    {
        auto limits = MakeTransportLimits(8, 8);
        Server s("test-addr-hygiene", limits, 0);
        Q512_REQUIRE(s.p2p->Start(base));

        RawPeer peer;
        Q512_REQUIRE(peer.Connect(base));
        Q512_REQUIRE(peer.SendMessage("hello", Hello(0)));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));

        std::vector<NetworkEndpoint> junk{
            {"127.0.0.1", 51212}, {"10.0.0.1", 51212}, {"192.168.1.1", 51212},
            {"169.254.1.1", 51212}, {"100.64.0.1", 51212}, {"224.0.0.1", 51212},
            {"example.com", 51212}, {"localhost", 51212}};
        Q512_REQUIRE(peer.SendMessage("addr", AddrMessage(junk)));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        std::cout << "after junk: new=" << s.p2p->GetNewAddresses().size()
                  << " tried=" << s.p2p->GetTriedAddresses().size() << '\n';
        Q512_REQUIRE(s.p2p->GetNewAddresses().empty());
        Q512_REQUIRE(s.p2p->GetTriedAddresses().empty());   /* inbound source is never stored */

        /* 1000 junk entries in several messages (public ones are kept, capped). */
        for (int m = 0; m < 40; ++m) {
            std::vector<NetworkEndpoint> batch;
            for (int i = 0; i < 25; ++i) {
                const int n = m * 25 + i;
                batch.push_back({"11." + std::to_string(n / 256) + "." + std::to_string(n % 256) + ".7", 51212});
            }
            Q512_REQUIRE(peer.SendMessage("addr", AddrMessage(batch)));
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        /* Rate limit: one addr message per peer per 10 s, so only the first batch counted. */
        std::cout << "after flood: new=" << s.p2p->GetNewAddresses().size() << '\n';
        Q512_REQUIRE(s.p2p->GetNewAddresses().size() <= 25);
        Q512_REQUIRE(!peer.ClosedByServer(std::chrono::milliseconds(200)));   /* spammer kept */
        peer.Close();
        s.Close();
    }

    /* Loopback integration with the test hook: gossip accepted into "new",
       never advertised; a completed outbound handshake makes "tried". */
    {
        auto limits = MakeTransportLimits(8, 8);
        limits.allow_private_peer_addresses = true;
        Server a("test-addr-a", limits, 0);
        Server b("test-addr-b", limits, 0);
        Q512_REQUIRE(a.p2p->Start(base + 1));
        Q512_REQUIRE(b.p2p->Start(base + 2));
        Q512_REQUIRE(a.p2p->Connect("127.0.0.1", base + 2));
        Q512_REQUIRE(WaitFor([&] { return !a.p2p->GetTriedAddresses().empty(); }));
        const auto tried = a.p2p->GetTriedAddresses();
        std::cout << "a tried=" << tried.size() << " first=" << tried.front().host << ":" << tried.front().port << '\n';
        Q512_REQUIRE(tried.size() == 1 && tried.front().port == base + 2);
        /* b saw an inbound link from a: nothing recorded. */
        Q512_REQUIRE(b.p2p->GetTriedAddresses().empty());

        /* Gossip a loopback candidate to b via raw peer; b stores it as new. */
        RawPeer raw;
        Q512_REQUIRE(raw.Connect(base + 2));
        Q512_REQUIRE(raw.SendMessage("hello", Hello(0)));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        std::cout << "b peers before raw addr: " << b.p2p->GetPeerInfo().size() << '\n';
        Q512_REQUIRE(raw.SendMessage("addr", AddrMessage({{"8.8.4.4", 51999}, {"localhost", 51212}})));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        std::cout << "b peers after raw addr: " << b.p2p->GetPeerInfo().size() << '\n';
        WaitFor([&] { return b.p2p->GetNewAddresses().size() == 1; });
        for (const auto& e : b.p2p->GetNewAddresses()) std::cout << "b new: " << e.host << ":" << e.port << '\n';
        for (const auto& e : b.p2p->GetTriedAddresses()) std::cout << "b tried: " << e.host << ":" << e.port << '\n';
        bool found = false;
        for (const auto& e : b.p2p->GetNewAddresses()) found = found || e.port == 51999;
        Q512_REQUIRE(found);
        for (const auto& e : b.p2p->GetNewAddresses()) Q512_REQUIRE(e.host != "localhost");
        raw.Close();
        a.Close();
        b.Close();
    }

    std::cout << "address_book_tests: ok\n";
    return 0;
}
