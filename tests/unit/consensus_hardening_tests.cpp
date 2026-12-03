#include "test_require.hpp"

#include "chain/chain.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "consensus/utxo.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"

#include <filesystem>
#include <limits>
#include <unistd.h>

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
    output.script.assign(32, 0);
    output.script[0] = static_cast<q512::Byte>(height);
    output.script[1] = branch;
    tx.outputs.push_back(output);
    return tx;
}

q512::Block Mine(
    const q512::Block& parent,
    std::uint64_t height,
    q512::Byte branch,
    std::uint64_t timestamp)
{
    q512::Block block;
    block.header.previous_block = q512::BlockHashOf(parent);
    block.header.timestamp = timestamp;
    block.header.bits = q512::MainnetParams().genesis_bits;
    block.transactions.push_back(Coinbase(height, branch));
    block.header.merkle_root = q512::ComputeMerkleRoot(block.transactions);
    for (std::uint64_t nonce = 0; nonce < 1000000; ++nonce) {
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

q512::Transaction Spend(
    const q512::OutPoint& outpoint,
    q512::Amount value,
    const q512::Bytes& public_key)
{
    q512::Transaction tx;
    q512::TxInput input;
    input.previous = outpoint;
    tx.inputs.push_back(input);
    q512::TxOutput output;
    output.value = value;
    const auto owner = q512::OwnerCommitment(public_key);
    output.script.assign(owner.begin(), owner.end());
    tx.outputs.push_back(output);
    tx.public_key = public_key;
    return tx;
}

} // namespace

int main()
{
    const q512::Block genesis = q512::BuildGenesisBlock();
    const auto keypair = q512::GenerateKeyPair();
    Q512_REQUIRE(!keypair.public_key.empty());

    q512::OutPoint direct{};
    direct.txid[0] = 0x44;
    q512::TxOutput owned;
    owned.value = 1000;
    const auto owner = q512::OwnerCommitment(keypair.public_key);
    owned.script.assign(owner.begin(), owner.end());
    q512::UtxoSet direct_utxos;
    direct_utxos.emplace(direct, q512::UtxoEntry{owned, 100, true});
    q512::Transaction direct_spend =
        Spend(direct, 1000, keypair.public_key);

    auto result = q512::ValidateTransactionInputsDetailed(
        direct_spend, direct_utxos, 199);
    Q512_REQUIRE(!result);
    Q512_REQUIRE(result.reason ==
        q512::RejectReason::ImmatureCoinbase);
    Q512_REQUIRE(q512::ValidateTransactionInputs(
        direct_spend, direct_utxos, 200));

    const auto path = std::filesystem::temp_directory_path() /
        ("q512-consensus-hardening-" + std::to_string(getpid()));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);

    q512::NodeDB db;
    Q512_REQUIRE(db.Open(path.string()));
    q512::ChainState chain;
    Q512_REQUIRE(chain.InitializeGenesis(genesis));
    Q512_REQUIRE(db.PutBlockAndTip(
        q512::MainnetParams().genesis_hash,
        q512::SerializeBlock(genesis)));

    const q512::Block a1 = Mine(
        genesis, 1, 0xa1, genesis.header.timestamp + 120);
    const q512::Block b1 = Mine(
        genesis, 1, 0xb2, genesis.header.timestamp + 121);
    const q512::Block b2 = Mine(
        b1, 2, 0xb2, b1.header.timestamp + 120);
    Q512_REQUIRE(q512::AcceptAndPersistBlock(db, chain, a1) ==
        q512::BlockProcessingResult::Accepted);
    Q512_REQUIRE(q512::AcceptAndPersistBlock(db, chain, b1) ==
        q512::BlockProcessingResult::Accepted);
    Q512_REQUIRE(q512::AcceptAndPersistBlock(db, chain, b2) ==
        q512::BlockProcessingResult::Accepted);
    Q512_REQUIRE(chain.Tip() == q512::BlockHashOf(b2));

    q512::UtxoEntry a_entry;
    q512::UtxoEntry b_entry;
    Q512_REQUIRE(chain.GetUtxoEntry(
        q512::BlockHashOf(a1), CoinbaseOutPoint(a1), a_entry));
    Q512_REQUIRE(chain.GetUtxoEntry(
        q512::BlockHashOf(b1), CoinbaseOutPoint(b1), b_entry));
    Q512_REQUIRE(a_entry.coinbase && b_entry.coinbase);
    Q512_REQUIRE(a_entry.originating_height == 1);
    Q512_REQUIRE(b_entry.originating_height == 1);

    std::uint64_t mtp_a = 0;
    std::uint64_t mtp_b = 0;
    Q512_REQUIRE(chain.GetMedianTimePast(q512::BlockHashOf(a1), mtp_a));
    Q512_REQUIRE(chain.GetMedianTimePast(q512::BlockHashOf(b1), mtp_b));
    Q512_REQUIRE(mtp_a != mtp_b);

    const q512::Block bad_mtp = Mine(a1, 2, 0xa1, mtp_a);
    result = chain.AddBlockDetailed(bad_mtp);
    Q512_REQUIRE(!result);
    Q512_REQUIRE(result.reason == q512::RejectReason::BadTime);

    const q512::Block good_mtp = Mine(a1, 2, 0xa1, mtp_a + 1);
    Q512_REQUIRE(q512::AcceptAndPersistBlock(db, chain, good_mtp) ==
        q512::BlockProcessingResult::Accepted);

    const std::uint64_t now = genesis.header.timestamp;
    const q512::Block future_boundary = Mine(
        good_mtp,
        3,
        0xa1,
        now + q512::MAX_FUTURE_BLOCK_TIME_SECONDS);
    const q512::Block future = Mine(
        good_mtp,
        3,
        0xa2,
        now + q512::MAX_FUTURE_BLOCK_TIME_SECONDS + 1);

    /* Untimed live convenience overloads must sample the wall clock rather
     * than silently skipping contextual future-time admission. */
    const q512::Block untimed_chain_future = Mine(
        good_mtp,
        3,
        0xa4,
        std::numeric_limits<std::uint64_t>::max());
    result = chain.AddBlockDetailed(untimed_chain_future);
    Q512_REQUIRE(!result);
    Q512_REQUIRE(result.reason == q512::RejectReason::BadTime);

    const q512::Block untimed_processor_future = Mine(
        good_mtp,
        3,
        0xa5,
        std::numeric_limits<std::uint64_t>::max());
    Q512_REQUIRE(q512::AcceptAndPersistBlock(
        db, chain, untimed_processor_future) ==
        q512::BlockProcessingResult::Rejected);

    result = chain.AddBlockDetailed(future, now);
    Q512_REQUIRE(!result);
    Q512_REQUIRE(result.reason == q512::RejectReason::BadTime);

    Q512_REQUIRE(q512::AcceptAndPersistBlock(
        db, chain, future_boundary, now) ==
        q512::BlockProcessingResult::Accepted);
    const q512::BlockHash stored_tip = q512::BlockHashOf(future_boundary);
    Q512_REQUIRE(chain.Tip() == stored_tip);

    q512::ChainState saturated_time_chain;
    Q512_REQUIRE(saturated_time_chain.InitializeGenesis(genesis));
    const std::uint64_t near_maximum =
        std::numeric_limits<std::uint64_t>::max() - 1;
    const q512::Block maximum_timestamp = Mine(
        genesis,
        1,
        0xf0,
        std::numeric_limits<std::uint64_t>::max());
    result = saturated_time_chain.AddBlockDetailed(
        maximum_timestamp, near_maximum);
    Q512_REQUIRE(result);

    db.Close();

    Q512_REQUIRE(db.Open(path.string()));
    q512::ChainState recovered;
    Q512_REQUIRE(q512::RecoverPersistedChain(
        db, q512::MainnetParams(), stored_tip, recovered));
    Q512_REQUIRE(recovered.Tip() == stored_tip);
    Q512_REQUIRE(recovered.HasBlock(q512::BlockHashOf(b2)));
    Q512_REQUIRE(recovered.GetUtxoEntry(
        q512::BlockHashOf(a1), CoinbaseOutPoint(a1), a_entry));
    Q512_REQUIRE(a_entry.coinbase && a_entry.originating_height == 1);

    /* The accepted block would be too far in the future after this
     * hypothetical wall-clock rollback, but recovery above has no clock and
     * remains deterministic. New live admission still uses the rolled-back
     * time and rejects an equivalent sibling. */
    const std::uint64_t rolled_back_now = now - 1;
    Q512_REQUIRE(future_boundary.header.timestamp >
        rolled_back_now + q512::MAX_FUTURE_BLOCK_TIME_SECONDS);
    const q512::Block rollback_candidate = Mine(
        good_mtp,
        3,
        0xa3,
        future_boundary.header.timestamp);
    result = recovered.AddBlockDetailed(rollback_candidate, rolled_back_now);
    Q512_REQUIRE(!result);
    Q512_REQUIRE(result.reason == q512::RejectReason::BadTime);

    q512::ChainState recovered_again;
    Q512_REQUIRE(q512::RecoverPersistedChain(
        db, q512::MainnetParams(), stored_tip, recovered_again));
    Q512_REQUIRE(recovered_again.Tip() == recovered.Tip());
    Q512_REQUIRE(recovered_again.Height() == recovered.Height());
    Q512_REQUIRE(recovered_again.BlockIndexCount() ==
        recovered.BlockIndexCount());
    Q512_REQUIRE(recovered_again.ActiveUtxoCount() ==
        recovered.ActiveUtxoCount());
    Q512_REQUIRE(recovered_again.UndoEntryCount() ==
        recovered.UndoEntryCount());
    Q512_REQUIRE(recovered_again.HasBlock(q512::BlockHashOf(b2)));

    q512::UtxoEntry recovered_for_spend = a_entry;
    recovered_for_spend.output.script.assign(
        owner.begin(), owner.end());
    q512::UtxoSet recovered_utxo{
        {CoinbaseOutPoint(a1), recovered_for_spend}
    };
    q512::Transaction recovered_spend = Spend(
        CoinbaseOutPoint(a1), a_entry.output.value, keypair.public_key);
    result = q512::ValidateTransactionInputsDetailed(
        recovered_spend, recovered_utxo, 100);
    Q512_REQUIRE(!result);
    Q512_REQUIRE(result.reason ==
        q512::RejectReason::ImmatureCoinbase);
    Q512_REQUIRE(q512::ValidateTransactionInputs(
        recovered_spend, recovered_utxo, 101));

    db.Close();
    std::filesystem::remove_all(path, ec);
    return 0;
}
