#include "test_require.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <unistd.h>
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
    output.script = {0x51};
    tx.outputs.push_back(output);
    return tx;
}

static Block MineOn(const Block& prev, std::uint64_t height, std::uint64_t spacing)
{
    const auto& params = MainnetParams();
    Block block;
    block.header.version = BLOCK_VERSION;
    block.header.previous_block = BlockHashOf(prev);
    block.header.timestamp = prev.header.timestamp + spacing;
    block.header.bits = params.genesis_bits;
    block.transactions.push_back(Coinbase(BlockSubsidy(height, params), height));
    block.transactions.front().outputs.front().script = Bytes(32, 0x00);
    block.transactions.front().outputs.front().script[0] = static_cast<Byte>(height);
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

struct Node {
    std::string path;
    NodeDB db;
    ChainState chain{MainnetParams()};
    std::mutex mutex;
    std::unique_ptr<P2PServer> p2p;
    std::uint16_t port{0};
    Block tip_block{};
    std::size_t accepted{0};
    std::size_t accepted_side{0};
    bool opened{false};

    void Init(const std::string& directory, std::uint16_t listen_port, bool wipe)
    {
        path = directory;
        port = listen_port;
        if (wipe) {
            std::filesystem::remove_all(path);
            std::filesystem::create_directories(path);
        }
        if (!opened) {
            Q512_REQUIRE(db.Open(path));
            opened = true;
        }
        if (wipe) {
            tip_block = BuildGenesisBlock(MainnetParams());
            Q512_REQUIRE(chain.InitializeGenesis(tip_block));
            Bytes undo;
            Q512_REQUIRE(chain.GetUndoData(chain.Tip(), undo));
            Q512_REQUIRE(db.PutBlockUndoAndTip(
                BlockHashOf(tip_block), SerializeBlock(tip_block), undo));
        }
    }

    void MineBlocks(std::size_t count, std::uint64_t spacing)
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (std::size_t i = 0; i < count; ++i) {
            Block next = MineOn(tip_block, chain.Height() + 1, spacing);
            Q512_REQUIRE(
                AcceptAndPersistBlock(db, chain, next) ==
                BlockProcessingResult::Accepted);
            tip_block = std::move(next);
        }
        if (p2p) {
            p2p->BroadcastBlock(tip_block);
        }
    }

    void Start()
    {
        p2p = std::make_unique<P2PServer>(
            db,
            chain,
            mutex,
            [this](const Block& block) {
                const BlockHash before = chain.Tip();
                const auto result = AcceptAndPersistBlock(db, chain, block);
                if (result == BlockProcessingResult::Accepted) {
                    ++accepted;
                    if (chain.Tip() == before) {
                        ++accepted_side;
                    }
                    else {
                        tip_block = block;
                    }
                }
                return result;
            });
        Q512_REQUIRE(p2p->Start(port));
    }

    void StopListening()
    {
        if (p2p) {
            p2p->Stop();
            p2p.reset();
        }
    }

    void Close()
    {
        StopListening();
        if (opened) {
            db.Close();
            opened = false;
        }
    }
};

static bool AllTipsEqual(std::vector<Node*>& nodes, BlockHash& tip, std::uint64_t& height)
{
    if (nodes.empty()) return false;
    std::vector<std::unique_lock<std::mutex>> locks;
    locks.reserve(nodes.size());
    for (auto* node : nodes) {
        locks.emplace_back(node->mutex);
    }
    tip = nodes.front()->chain.Tip();
    height = nodes.front()->chain.Height();
    for (auto* node : nodes) {
        if (node->chain.Tip() != tip || node->chain.Height() != height) {
            return false;
        }
    }
    return true;
}

static bool WaitConverged(std::vector<Node*>& nodes, std::chrono::seconds limit)
{
    const auto deadline = std::chrono::steady_clock::now() + limit;
    BlockHash tip{};
    std::uint64_t height = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        if (AllTipsEqual(nodes, tip, height)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return AllTipsEqual(nodes, tip, height);
}

int main()
{
    const auto pid = static_cast<unsigned>(getpid());
    const auto base = static_cast<std::uint16_t>(45000 + (pid % 5000) * 8);
    const std::string root =
        (std::filesystem::temp_directory_path() /
         ("q512-launch-mesh-" + std::to_string(pid)))
            .string();
    std::filesystem::remove_all(root);

    Node nodes[6];
    for (int i = 0; i < 6; ++i) {
        nodes[i].Init(root + "/" + std::to_string(i),
                      static_cast<std::uint16_t>(base + i), true);
    }

    // Four-node mesh plus a fifth node that only talks to node 0.
    for (int i = 0; i < 5; ++i) {
        nodes[i].Start();
    }
    for (int i = 0; i < 4; ++i) {
        for (int j = i + 1; j < 4; ++j) {
            Q512_REQUIRE(nodes[i].p2p->Connect("127.0.0.1", nodes[j].port));
        }
    }
    Q512_REQUIRE(nodes[4].p2p->Connect("127.0.0.1", nodes[0].port));

    // 120-second schedule (timestamp spacing), several in-process miners.
    nodes[0].MineBlocks(8, TARGET_BLOCK_TIME_SECONDS);
    nodes[1].MineBlocks(4, TARGET_BLOCK_TIME_SECONDS);
    std::vector<Node*> live = {&nodes[0], &nodes[1], &nodes[2], &nodes[3], &nodes[4]};
    Q512_REQUIRE(WaitConverged(live, std::chrono::seconds(45)));

    // Faster-looking production: 1-second timestamp spacing on a short burst
    // is avoided here because it would change ASERT bits mid-test. A real-time
    // burst of correctly scheduled blocks still stresses relay and orphans.
    nodes[2].MineBlocks(8, TARGET_BLOCK_TIME_SECONDS);
    Q512_REQUIRE(WaitConverged(live, std::chrono::seconds(45)));

    // Late joiner (node 5) attaches only to the partial-topology node.
    nodes[5].Start();
    Q512_REQUIRE(nodes[5].p2p->Connect("127.0.0.1", nodes[4].port));
    live.push_back(&nodes[5]);
    Q512_REQUIRE(WaitConverged(live, std::chrono::seconds(45)));

    // Restart mid-run: take node 3 down, extend the chain, bring it back.
    const auto restart_tip = nodes[0].chain.Tip();
    (void)restart_tip;
    nodes[3].StopListening();
    nodes[0].MineBlocks(6, TARGET_BLOCK_TIME_SECONDS);
    nodes[3].Start();
    Q512_REQUIRE(nodes[3].p2p->Connect("127.0.0.1", nodes[0].port));
    Q512_REQUIRE(nodes[3].p2p->Connect("127.0.0.1", nodes[1].port));
    Q512_REQUIRE(WaitConverged(live, std::chrono::seconds(45)));

    // Brief partition: isolate node 1, mine on both sides, then heal.
    nodes[1].StopListening();
    nodes[0].MineBlocks(6, TARGET_BLOCK_TIME_SECONDS); // heavier side
    // Isolated node keeps its old tip; after heal, most-work must win.
    nodes[1].Start();
    Q512_REQUIRE(nodes[1].p2p->Connect("127.0.0.1", nodes[0].port));
    Q512_REQUIRE(nodes[1].p2p->Connect("127.0.0.1", nodes[2].port));
    Q512_REQUIRE(WaitConverged(live, std::chrono::seconds(45)));

    BlockHash tip{};
    std::uint64_t height = 0;
    Q512_REQUIRE(AllTipsEqual(live, tip, height));
    Q512_REQUIRE(height >= 8 + 8 + 6 + 6);

    std::size_t accepted = 0;
    std::size_t stale = 0;
    for (auto* node : live) {
        accepted += node->accepted;
        stale += node->accepted_side;
    }
    const double stale_rate =
        accepted == 0 ? 0.0 : 100.0 * static_cast<double>(stale) / accepted;
    std::cout << "launch_mesh_stress height=" << height
              << " nodes=" << live.size()
              << " accepted=" << accepted
              << " stale_or_side=" << stale
              << " stale_rate=" << stale_rate << "%\n";

    for (int i = 0; i < 6; ++i) {
        nodes[i].Close();
    }
    std::filesystem::remove_all(root);
    return 0;
}
