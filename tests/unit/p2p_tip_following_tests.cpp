/*
 * Tip following / dead-link regression tests (v1.0.1).
 *
 * 1. dead link: B follows A through a TCP relay; the relay then silently
 *    stops forwarding the existing flow (a dropped NAT mapping: no FIN, no
 *    RST, sockets stay open) while new flows still work. v1.0.0 sat on the
 *    dead socket forever. B must notice, re-dial and catch up, and its
 *    mining gate must close while it is cut off.
 * 2. missed relay: A accepts blocks without announcing them. B must still
 *    fetch them through its periodic tip poll.
 */
#include "test_require.hpp"

#include "compat/net.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "chain/block.hpp"
#include "chain/chain.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "crypto/hash.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"
#include "node/p2p.hpp"

using namespace q512;

static Transaction Coinbase(Amount value, std::uint64_t height)
{
    Transaction tx;
    tx.version = TRANSACTION_VERSION;
    tx.fee = height;
    TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    tx.inputs.push_back(input);
    TxOutput output;
    output.value = value;
    output.script = Bytes(32, 0x00);
    output.script[0] = static_cast<Byte>(height);
    tx.outputs.push_back(output);
    return tx;
}

static Block MineOn(const Block& prev, std::uint64_t height)
{
    const auto& params = MainnetParams();
    Block block;
    block.header.version = BLOCK_VERSION;
    block.header.previous_block = BlockHashOf(prev);
    block.header.timestamp = prev.header.timestamp + TARGET_BLOCK_TIME_SECONDS;
    block.header.bits = params.genesis_bits;
    block.transactions.push_back(Coinbase(BlockSubsidy(height, params), height));
    block.header.merkle_root = ComputeMerkleRoot(block.transactions);
    for (std::uint64_t nonce = 0; nonce < 10000000; ++nonce) {
        block.header.nonce = nonce;
        if (CheckProofOfWork(block.header)) {
            return block;
        }
    }
    Q512_REQUIRE(false);
    return block;
}

static P2PTransportLimits FastLimits()
{
    P2PTransportLimits limits;
    limits.receive_progress_timeout_milliseconds = 2000;
    limits.tip_poll_interval_milliseconds = 600;
    limits.peer_silence_timeout_milliseconds = 3000;
    limits.request_stall_timeout_milliseconds = 2000;
    limits.send_timeout_milliseconds = 2000;
    limits.behind_rotate_milliseconds = 6000;
    limits.no_peers_mining_pause_milliseconds = 2000;
    limits.behind_mining_grace_milliseconds = 1000;
    return limits;
}

struct Node {
    std::string path;
    NodeDB db;
    ChainState chain{MainnetParams()};
    std::mutex mutex;
    std::unique_ptr<P2PServer> p2p;
    std::uint16_t port{0};
    Block tip_block{};

    void Init(const std::string& directory, std::uint16_t listen_port)
    {
        path = directory;
        port = listen_port;
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
        Q512_REQUIRE(db.Open(path));
        tip_block = BuildGenesisBlock(MainnetParams());
        Q512_REQUIRE(chain.InitializeGenesis(tip_block));
        Bytes undo;
        Q512_REQUIRE(chain.GetUndoData(chain.Tip(), undo));
        Q512_REQUIRE(db.PutBlockUndoAndTip(
            BlockHashOf(tip_block), SerializeBlock(tip_block), undo));
    }

    void Start()
    {
        p2p = std::make_unique<P2PServer>(
            db, chain, mutex,
            [this](const Block& block) { return AcceptAndPersistBlock(db, chain, block); },
            nullptr, FastLimits());
        Q512_REQUIRE(p2p->Start(port));
    }

    /* Mine and accept locally; announce only when asked. */
    void MineBlocks(std::size_t count, bool announce)
    {
        for (std::size_t i = 0; i < count; ++i) {
            Block next;
            {
                std::lock_guard<std::mutex> lock(mutex);
                next = MineOn(tip_block, chain.Height() + 1);
                Q512_REQUIRE(AcceptAndPersistBlock(db, chain, next) ==
                             BlockProcessingResult::Accepted);
                tip_block = next;
            }
            if (announce) {
                p2p->BroadcastBlock(next);
            }
        }
    }

    std::uint64_t Height()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return chain.Height();
    }

    void Stop()
    {
        if (p2p) p2p->Stop();
        db.Close();
        std::filesystem::remove_all(path);
    }
};

/* Loopback TCP relay whose existing flows can be killed silently. */
class BlackholeRelay {
public:
    BlackholeRelay(std::uint16_t listen_port, std::uint16_t target_port)
        : target_port_(target_port)
    {
        listen_fd_ = q512::net::Socket(AF_INET, SOCK_STREAM, 0);
        const int on = 1;
        q512::net::SetSockOpt(listen_fd_, SOL_SOCKET, q512::net::REUSE_ADDRESS_OPTION, &on, sizeof on);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(listen_port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Q512_REQUIRE(q512::net::Bind(listen_fd_, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
        Q512_REQUIRE(q512::net::Listen(listen_fd_, 8) == 0);
        accept_thread_ = std::thread([this] { AcceptLoop(); });
    }

    ~BlackholeRelay()
    {
        stop_ = true;
        q512::net::Shutdown(listen_fd_, SHUT_RDWR);
        q512::net::Close(listen_fd_);
        if (accept_thread_.joinable()) accept_thread_.join();
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& flow : flows_) {
            q512::net::Shutdown(flow->a, SHUT_RDWR);
            q512::net::Shutdown(flow->b, SHUT_RDWR);
        }
        for (auto& thread : threads_) if (thread.joinable()) thread.join();
        for (auto& flow : flows_) { q512::net::Close(flow->a); q512::net::Close(flow->b); }
    }

    /* Existing flows stop forwarding (and stop reading); sockets stay open. */
    void KillExistingFlows()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& flow : flows_) flow->dead = true;
    }

    std::size_t FlowCount()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return flows_.size();
    }

private:
    struct Flow { int a{-1}; int b{-1}; std::atomic<bool> dead{false}; };

    void AcceptLoop()
    {
        while (!stop_) {
            const int client = q512::net::Accept(listen_fd_, nullptr, nullptr);
            if (client < 0) {
                if (stop_) return;
                continue;
            }
            const int upstream = q512::net::Socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_port = htons(target_port_);
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (q512::net::Connect(upstream, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0) {
                q512::net::Close(client);
                q512::net::Close(upstream);
                continue;
            }
            auto flow = std::make_shared<Flow>();
            flow->a = client;
            flow->b = upstream;
            std::lock_guard<std::mutex> lock(mutex_);
            flows_.push_back(flow);
            threads_.emplace_back([this, flow] { Pump(flow, flow->a, flow->b); });
            threads_.emplace_back([this, flow] { Pump(flow, flow->b, flow->a); });
        }
    }

    void Pump(std::shared_ptr<Flow> flow, int from, int to)
    {
        char buffer[16384];
        while (!stop_) {
            if (flow->dead) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            const int ready = q512::net::WaitReadable(from, 100);
            if (ready <= 0) continue;
            const ssize_t got = q512::net::Recv(from, buffer, sizeof buffer, 0);
            if (got <= 0) {
                if (!flow->dead) { q512::net::Shutdown(to, SHUT_RDWR); }
                return;
            }
            if (flow->dead) continue;
            ssize_t sent = 0;
            while (sent < got) {
                const ssize_t n = q512::net::Send(to, buffer + sent, static_cast<std::size_t>(got - sent), MSG_NOSIGNAL);
                if (n <= 0) return;
                sent += n;
            }
        }
    }

    std::uint16_t target_port_{0};
    int listen_fd_{-1};
    std::atomic<bool> stop_{false};
    std::thread accept_thread_;
    std::mutex mutex_;
    std::vector<std::shared_ptr<Flow>> flows_;
    std::vector<std::thread> threads_;
};

template <typename Predicate>
static bool WaitFor(Predicate predicate, int milliseconds, P2PServer* maintain = nullptr)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (std::chrono::steady_clock::now() < deadline) {
        if (maintain) maintain->MaintainConnections();
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return predicate();
}

static void DeadLinkRecovers(const std::string& root, std::uint16_t base)
{
    Node a, b;
    a.Init(root + "/a", base);
    b.Init(root + "/b", static_cast<std::uint16_t>(base + 1));
    a.Start();
    b.Start();
    BlackholeRelay relay(static_cast<std::uint16_t>(base + 2), base);

    const NetworkEndpoint via_relay{"127.0.0.1", static_cast<std::uint16_t>(base + 2)};
    b.p2p->AddPersistentPeer(via_relay);
    b.p2p->SetExpectPeers(true);
    Q512_REQUIRE(b.p2p->MaintainConnections() == 1);

    a.MineBlocks(3, true);
    Q512_REQUIRE(WaitFor([&] { return b.Height() == 3; }, 10000));
    Q512_REQUIRE(WaitFor([&] { return b.p2p->GetSyncStatus().synced; }, 5000));
    Q512_REQUIRE(b.p2p->GetSyncStatus().mining_ready);
    std::cout << "dead-link: B followed A to height 3 and reports synced\n";

    relay.KillExistingFlows();
    a.MineBlocks(4, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    Q512_REQUIRE(b.Height() == 3);
    Q512_REQUIRE(b.p2p->GetPeerAddresses().size() == 1);   /* looks connected */

    /* Mining gate closes while B is cut off (before the link is dropped). */
    Q512_REQUIRE(WaitFor([&] { return !b.p2p->GetSyncStatus().mining_ready; }, 5000));
    Q512_REQUIRE(!b.p2p->GetSyncStatus().synced);
    std::cout << "dead-link: gate closed while cut off: "
              << b.p2p->GetSyncStatus().reason << "\n";

    /* Detect, re-dial through a fresh flow, catch up. */
    Q512_REQUIRE(WaitFor([&] { return b.Height() == 7; }, 15000, b.p2p.get()));
    Q512_REQUIRE(relay.FlowCount() >= 2);
    Q512_REQUIRE(WaitFor([&] {
        const auto status = b.p2p->GetSyncStatus();
        return status.synced && status.mining_ready;
    }, 5000, b.p2p.get()));
    std::cout << "dead-link: B re-dialled, caught up to 7, synced and gate open again\n";

    b.Stop();
    a.Stop();
}

static void MissedRelayIsPolled(const std::string& root, std::uint16_t base)
{
    Node a, b;
    a.Init(root + "/a2", base);
    b.Init(root + "/b2", static_cast<std::uint16_t>(base + 1));
    a.Start();
    b.Start();
    Q512_REQUIRE(b.p2p->Connect("127.0.0.1", base));
    a.MineBlocks(2, true);
    Q512_REQUIRE(WaitFor([&] { return b.Height() == 2; }, 10000));

    /* Blocks that are never announced (a relay lost on the way). */
    a.MineBlocks(3, false);
    Q512_REQUIRE(WaitFor([&] { return b.Height() == 5; }, 8000));
    std::cout << "missed-relay: B fetched 3 unannounced blocks via tip poll\n";

    /* Behind → gate closes; caught up → open. */
    const auto status = b.p2p->GetSyncStatus();
    Q512_REQUIRE(status.local_height == 5 && status.behind == 0);

    b.Stop();
    a.Stop();
}

int main()
{
    const auto pid = static_cast<unsigned>(q512::net::TestProcessId());
    const auto base = static_cast<std::uint16_t>(30000 + (pid % 5000) * 6);
    const std::string root =
        (std::filesystem::temp_directory_path() / ("q512-tipfollow-" + std::to_string(pid))).string();
    DeadLinkRecovers(root, base);
    MissedRelayIsPolled(root, static_cast<std::uint16_t>(base + 3));
    std::filesystem::remove_all(root);
    std::cout << "p2p tip following tests passed\n";
    return 0;
}
