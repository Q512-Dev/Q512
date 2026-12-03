#include "test_require.hpp"

#include "chain/chain.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <unistd.h>

namespace {

template <typename T>
concept HasPerBlockUtxoSnapshot = requires(T value) { value.utxos; };

static_assert(!HasPerBlockUtxoSnapshot<q512::BlockIndex>);

q512::Transaction Coinbase(std::uint64_t height, q512::Byte branch)
{
    q512::Transaction tx;
    tx.fee = height;
    q512::TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    tx.inputs.push_back(input);
    q512::TxOutput output;
    output.value = q512::BlockSubsidy(height);
    output.script.assign(32, 0);
    output.script[0] = static_cast<q512::Byte>(height);
    output.script[1] = static_cast<q512::Byte>(height >> 8);
    output.script[2] = branch;
    tx.outputs.push_back(output);
    return tx;
}

q512::Block Next(
    const q512::Block& parent,
    std::uint64_t height,
    q512::Byte branch = 0)
{
    q512::Block block;
    block.header.previous_block = q512::BlockHashOf(parent);
    block.header.timestamp = parent.header.timestamp +
        q512::MainnetParams().target_spacing;
    block.header.bits = q512::MainnetParams().genesis_bits;
    block.transactions.push_back(Coinbase(height, branch));
    block.header.merkle_root = q512::ComputeMerkleRoot(block.transactions);
    for (std::uint64_t nonce = 0; nonce < 1'000'000; ++nonce) {
        block.header.nonce = nonce;
        if (q512::CheckProofOfWork(block.header)) return block;
    }
    Q512_REQUIRE(false);
    return block;
}

} // namespace

int main()
{
    constexpr std::uint64_t BLOCK_COUNT = 256;
    const auto path = std::filesystem::temp_directory_path() /
        ("q512-chainstate-scaling-" + std::to_string(getpid()));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);

    q512::NodeDB db;
    Q512_REQUIRE(db.Open(path.string()));
    q512::ChainState chain;
    q512::Block previous = q512::BuildGenesisBlock();
    std::vector<q512::Block> active_blocks{previous};
    Q512_REQUIRE(chain.InitializeGenesis(previous));
    q512::Bytes genesis_undo;
    Q512_REQUIRE(chain.GetUndoData(q512::MainnetParams().genesis_hash,
                                    genesis_undo));
    Q512_REQUIRE(db.PutBlockUndoAndTip(
        q512::MainnetParams().genesis_hash,
        q512::SerializeBlock(previous), genesis_undo));

    const auto started = std::chrono::steady_clock::now();
    for (std::uint64_t height = 1; height <= BLOCK_COUNT; ++height) {
        q512::Block block = Next(previous, height);
        Q512_REQUIRE(q512::AcceptAndPersistBlock(db, chain, block) ==
            q512::BlockProcessingResult::Accepted);
        previous = std::move(block);
        active_blocks.push_back(previous);
    }
    const auto accepted = std::chrono::steady_clock::now();

    Q512_REQUIRE(chain.Height() == BLOCK_COUNT);
    Q512_REQUIRE(chain.BlockIndexCount() == BLOCK_COUNT + 1);
    Q512_REQUIRE(chain.ActiveUtxoCount() == BLOCK_COUNT + 1);
    Q512_REQUIRE(chain.UndoEntryCount() == BLOCK_COUNT + 1);

    /* A 32-block-deep equal-work side branch must not mutate the live view. */
    q512::Block side = active_blocks[224];
    for (std::uint64_t height = 225; height <= BLOCK_COUNT; ++height) {
        side = Next(side, height, 1);
        Q512_REQUIRE(q512::AcceptAndPersistBlock(db, chain, side) ==
            q512::BlockProcessingResult::Accepted);
    }
    Q512_REQUIRE(chain.Height() == BLOCK_COUNT);
    Q512_REQUIRE(chain.ActiveUtxoCount() == BLOCK_COUNT + 1);

    /* One additional block makes the side branch win and publishes the reorg. */
    side = Next(side, BLOCK_COUNT + 1, 1);
    Q512_REQUIRE(q512::AcceptAndPersistBlock(db, chain, side) ==
        q512::BlockProcessingResult::Accepted);
    Q512_REQUIRE(chain.Height() == BLOCK_COUNT + 1);
    Q512_REQUIRE(chain.ActiveUtxoCount() == BLOCK_COUNT + 2);
    Q512_REQUIRE(chain.BlockIndexCount() == BLOCK_COUNT + 34);
    Q512_REQUIRE(chain.UndoEntryCount() == BLOCK_COUNT + 34);
    const auto reorged = std::chrono::steady_clock::now();

    const q512::BlockHash tip = chain.Tip();
    q512::ChainState recovered;
    Q512_REQUIRE(q512::RecoverPersistedChain(
        db, q512::MainnetParams(), tip, recovered));
    const auto restarted = std::chrono::steady_clock::now();

    Q512_REQUIRE(recovered.Tip() == tip);
    Q512_REQUIRE(recovered.BlockIndexCount() == BLOCK_COUNT + 34);
    Q512_REQUIRE(recovered.ActiveUtxoCount() == BLOCK_COUNT + 2);
    Q512_REQUIRE(recovered.UndoEntryCount() == BLOCK_COUNT + 34);

    std::cout << "height=" << recovered.Height()
              << " active_utxos=" << recovered.ActiveUtxoCount()
              << " undo_entries=" << recovered.UndoEntryCount()
              << " block_indexes=" << recovered.BlockIndexCount()
              << " base_accept_ms="
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     accepted - started).count()
              << " deep_reorg_ms="
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     reorged - accepted).count()
              << " recovery_ms="
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     restarted - reorged).count()
              << '\n';

    db.Close();
    std::filesystem::remove_all(path, ec);
    return 0;
}
