#include "test_require.hpp"

#include "chain/block.hpp"
#include "chain/chain.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/transaction_crypto.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"

#include <cstdint>
#include <new>

namespace {

q512::Transaction Coinbase(
    std::uint64_t height,
    q512::Byte branch)
{
    q512::Transaction tx;
    tx.fee = height;

    q512::TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    tx.inputs.push_back(input);

    q512::TxOutput output;
    output.value = q512::BlockSubsidy(height);
    output.script.assign(q512::LEGACY_OWNER_COMMITMENT_SIZE, 0);
    output.script[0] = static_cast<q512::Byte>(height);
    output.script[1] = branch;
    tx.outputs.push_back(output);
    return tx;
}

q512::Block Next(
    const q512::Block& parent,
    std::uint64_t height,
    q512::Byte branch)
{
    q512::Block block;
    block.header.previous_block = q512::BlockHashOf(parent);
    block.header.timestamp = parent.header.timestamp +
        q512::MainnetParams().target_spacing;
    block.header.bits = q512::MainnetParams().genesis_bits;
    block.transactions.push_back(Coinbase(height, branch));
    block.header.merkle_root =
        q512::ComputeMerkleRoot(block.transactions);

    for (std::uint64_t nonce = 0; nonce < 1'000'000; ++nonce) {
        block.header.nonce = nonce;
        if (q512::CheckProofOfWork(block.header)) return block;
    }
    Q512_REQUIRE(false);
    return block;
}

q512::OutPoint CoinbaseOutPoint(const q512::Block& block)
{
    return {q512::TransactionId(block.transactions.front()), 0};
}

struct StateSnapshot
{
    q512::BlockHash tip{};
    std::uint64_t height{0};
    std::size_t utxos{0};
    std::size_t undo_entries{0};
    std::size_t block_indexes{0};
};

StateSnapshot Snapshot(const q512::ChainState& chain)
{
    return {
        chain.Tip(),
        chain.Height(),
        chain.ActiveUtxoCount(),
        chain.UndoEntryCount(),
        chain.BlockIndexCount()};
}

void RequireSame(
    const q512::ChainState& chain,
    const StateSnapshot& expected)
{
    Q512_REQUIRE(chain.Tip() == expected.tip);
    Q512_REQUIRE(chain.Height() == expected.height);
    Q512_REQUIRE(chain.ActiveUtxoCount() == expected.utxos);
    Q512_REQUIRE(chain.UndoEntryCount() == expected.undo_entries);
    Q512_REQUIRE(chain.BlockIndexCount() == expected.block_indexes);
}

template <typename Callback>
void RequireBadAlloc(Callback&& callback)
{
    bool threw = false;
    try {
        callback();
    }
    catch (const std::bad_alloc&) {
        threw = true;
    }
    Q512_REQUIRE(threw);
}

void TestDeltaRecordAndActiveConnectExceptions()
{
    const q512::Block genesis = q512::BuildGenesisBlock();
    const q512::Block block1 = Next(genesis, 1, 0x11);
    const q512::Block block2 = Next(block1, 2, 0x11);

    q512::ChainState chain;
    Q512_REQUIRE(chain.InitializeGenesis(genesis));

    const StateSnapshot genesis_state = Snapshot(chain);
    q512::testing::SetUtxoFailurePoint(
        q512::testing::UtxoFailurePoint::DeltaRecord);
    RequireBadAlloc([&]() {
        static_cast<void>(chain.AddBlockDetailed(block1));
    });
    RequireSame(chain, genesis_state);
    Q512_REQUIRE(!chain.HasBlock(q512::BlockHashOf(block1)));
    Q512_REQUIRE(chain.AddBlock(block1));

    q512::UtxoEntry block1_entry;
    Q512_REQUIRE(chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(block1), block1_entry));
    Q512_REQUIRE(block1_entry.coinbase);
    Q512_REQUIRE(block1_entry.originating_height == 1);

    const StateSnapshot block1_state = Snapshot(chain);
    q512::testing::SetUtxoFailurePoint(
        q512::testing::UtxoFailurePoint::ConnectPreparation);
    RequireBadAlloc([&]() {
        static_cast<void>(chain.AddBlockDetailed(block2));
    });
    RequireSame(chain, block1_state);
    Q512_REQUIRE(!chain.HasBlock(q512::BlockHashOf(block2)));
    Q512_REQUIRE(chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(block1), block1_entry));

    q512::NodeDB closed_db;
    Q512_REQUIRE(q512::AcceptAndPersistBlock(
        closed_db, chain, block2) ==
        q512::BlockProcessingResult::PersistenceFailed);
    RequireSame(chain, block1_state);
    Q512_REQUIRE(!chain.HasBlock(q512::BlockHashOf(block2)));
    Q512_REQUIRE(chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(block1), block1_entry));

    Q512_REQUIRE(chain.AddBlock(block2));
    Q512_REQUIRE(chain.Tip() == q512::BlockHashOf(block2));
}

void TestReorgPreparationExceptions()
{
    const q512::Block genesis = q512::BuildGenesisBlock();
    const q512::Block active1 = Next(genesis, 1, 0x21);
    const q512::Block active2 = Next(active1, 2, 0x21);
    const q512::Block side1 = Next(genesis, 1, 0x31);
    const q512::Block side2 = Next(side1, 2, 0x31);
    const q512::Block side3 = Next(side2, 3, 0x31);

    q512::ChainState chain;
    Q512_REQUIRE(chain.InitializeGenesis(genesis));
    Q512_REQUIRE(chain.AddBlock(active1));
    Q512_REQUIRE(chain.AddBlock(active2));
    Q512_REQUIRE(chain.AddBlock(side1));
    Q512_REQUIRE(chain.AddBlock(side2));
    Q512_REQUIRE(chain.Tip() == q512::BlockHashOf(active2));

    q512::PreparedBlock prepared;
    Q512_REQUIRE(chain.PrepareBlock(side3, std::nullopt, prepared));
    Q512_REQUIRE(prepared.becomes_active);

    const StateSnapshot before_reorg = Snapshot(chain);
    q512::UtxoEntry active_entry;
    Q512_REQUIRE(chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(active1), active_entry));

    q512::testing::SetUtxoFailurePoint(
        q512::testing::UtxoFailurePoint::DisconnectPreparation);
    RequireBadAlloc([&]() {
        static_cast<void>(chain.StagePreparedBlock(prepared));
    });
    RequireSame(chain, before_reorg);
    Q512_REQUIRE(!chain.HasBlock(q512::BlockHashOf(side3)));
    Q512_REQUIRE(chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(active1), active_entry));
    Q512_REQUIRE(!chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(side1), active_entry));

    Q512_REQUIRE(chain.StagePreparedBlock(prepared));
    chain.FinalizePreparedBlock(prepared);
    Q512_REQUIRE(chain.Tip() == q512::BlockHashOf(side3));
    Q512_REQUIRE(!chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(active1), active_entry));
    Q512_REQUIRE(chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(side1), active_entry));
    Q512_REQUIRE(active_entry.coinbase);
    Q512_REQUIRE(active_entry.originating_height == 1);
}

} // namespace

int main()
{
    TestDeltaRecordAndActiveConnectExceptions();
    TestReorgPreparationExceptions();
    q512::testing::SetUtxoFailurePoint(
        q512::testing::UtxoFailurePoint::None);
    return 0;
}
