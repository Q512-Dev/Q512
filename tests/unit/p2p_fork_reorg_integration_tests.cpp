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

static Block MineOn(const Block& prev, std::uint64_t height)
{
    const auto& params = MainnetParams();
    Block block;
    block.header.version = BLOCK_VERSION;
    block.header.previous_block = BlockHashOf(prev);
    block.header.timestamp = prev.header.timestamp + TARGET_BLOCK_TIME_SECONDS;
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

    void MineBlocks(std::size_t count)
    {
        for (std::size_t i = 0; i < count; ++i) {
            Block next = MineOn(tip_block, chain.Height() + 1);
            Q512_REQUIRE(
                AcceptAndPersistBlock(db, chain, next) ==
                BlockProcessingResult::Accepted);
            tip_block = std::move(next);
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
                }
                return result;
            });
        Q512_REQUIRE(p2p->Start(port));
    }

    void Stop()
    {
        if (p2p) {
            p2p->Stop();
        }
        db.Close();
        std::filesystem::remove_all(path);
    }
};

static bool TipsMatch(
    Node& a,
    Node& b,
    Node& c,
    const BlockHash& expected,
    std::uint64_t height)
{
    std::lock_guard<std::mutex> lock_a(a.mutex);
    std::lock_guard<std::mutex> lock_b(b.mutex);
    std::lock_guard<std::mutex> lock_c(c.mutex);
    return a.chain.Tip() == expected && b.chain.Tip() == expected &&
        c.chain.Tip() == expected && a.chain.Height() == height &&
        b.chain.Height() == height && c.chain.Height() == height;
}

static void RunTriangle(
    const std::string& root,
    std::uint16_t base_port,
    bool mid_sync_tip_broadcast,
    const char* label)
{
    Node a;
    Node b;
    Node c;
    a.Init(root + "/a", base_port);
    b.Init(root + "/b", static_cast<std::uint16_t>(base_port + 1));
    c.Init(root + "/c", static_cast<std::uint16_t>(base_port + 2));

    // Independent forks from the same genesis, long enough to span more
    // than one inventory window (MAX_INVENTORY_HASHES is 128).
    a.MineBlocks(40);
    b.MineBlocks(90);
    c.MineBlocks(160);

    const BlockHash expected_tip = c.chain.Tip();
    const std::uint64_t expected_height = c.chain.Height();
    const Block long_tip = c.tip_block;

    Q512_REQUIRE(a.chain.Tip() != b.chain.Tip());
    Q512_REQUIRE(b.chain.Tip() != c.chain.Tip());
    Q512_REQUIRE(a.chain.Height() < b.chain.Height());
    Q512_REQUIRE(b.chain.Height() < c.chain.Height());

    a.Start();
    b.Start();
    c.Start();

    Q512_REQUIRE(b.p2p->Connect("127.0.0.1", a.port));
    Q512_REQUIRE(c.p2p->Connect("127.0.0.1", b.port));
    Q512_REQUIRE(a.p2p->Connect("127.0.0.1", c.port));

    if (mid_sync_tip_broadcast) {
        // A miner announcing its current tip whose parent the others have
        // not yet downloaded used to drop the connection and stall the sync.
        for (int i = 0; i < 20; ++i) {
            c.p2p->BroadcastBlock(long_tip);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    bool converged = false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        if (TipsMatch(a, b, c, expected_tip, expected_height)) {
            converged = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    {
        std::lock_guard<std::mutex> lock_a(a.mutex);
        std::lock_guard<std::mutex> lock_b(b.mutex);
        std::lock_guard<std::mutex> lock_c(c.mutex);
        std::cout << label
                  << " a_height=" << a.chain.Height()
                  << " b_height=" << b.chain.Height()
                  << " c_height=" << c.chain.Height()
                  << " a_accepted=" << a.accepted
                  << " a_side=" << a.accepted_side
                  << " b_accepted=" << b.accepted
                  << " b_side=" << b.accepted_side
                  << " converged=" << (converged ? "yes" : "no")
                  << '\n';
    }

    a.Stop();
    b.Stop();
    c.Stop();
    Q512_REQUIRE(converged);
}

int main()
{
    const auto pid = static_cast<unsigned>(getpid());
    const auto base = static_cast<std::uint16_t>(43000 + (pid % 7000) * 6);
    const std::string root =
        (std::filesystem::temp_directory_path() /
         ("q512-fork-reorg-" + std::to_string(pid)))
            .string();
    std::filesystem::remove_all(root);

    RunTriangle(root + "/clean", base, false, "independent_forks");
    RunTriangle(
        root + "/broadcast",
        static_cast<std::uint16_t>(base + 3),
        true,
        "independent_forks_mid_sync_tip");

    std::filesystem::remove_all(root);
    return 0;
}
