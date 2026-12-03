#include "test_require.hpp"

#include "chain/block.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"

#include <atomic>
#include <cerrno>
#include <filesystem>
#include <limits>
#include <string>
#include <unistd.h>

namespace {

std::atomic<int> successful_puts_before_failure{-1};
std::atomic<int> commit_failure{0};

void FailPutAfter(int successful_puts)
{
    successful_puts_before_failure.store(
        successful_puts, std::memory_order_relaxed);
}

void FailNextCommit(int error)
{
    commit_failure.store(error, std::memory_order_relaxed);
}

q512::Transaction Coinbase(std::uint64_t height, q512::Byte branch)
{
    q512::Transaction transaction;
    transaction.fee = height;
    q512::TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    transaction.inputs.push_back(input);
    q512::TxOutput output;
    output.value = q512::BlockSubsidy(height);
    output.script.assign(32, 0);
    output.script[0] = static_cast<q512::Byte>(height);
    output.script[1] = branch;
    transaction.outputs.push_back(std::move(output));
    return transaction;
}

q512::Block Mine(
    const q512::Block& parent,
    std::uint64_t height,
    q512::Byte branch,
    std::uint64_t spacing = 120)
{
    q512::Block block;
    block.header.previous_block = q512::BlockHashOf(parent);
    block.header.timestamp = parent.header.timestamp + spacing;
    block.header.bits = q512::MainnetParams().genesis_bits;
    block.transactions.push_back(Coinbase(height, branch));
    block.header.merkle_root = q512::ComputeMerkleRoot(block.transactions);
    for (std::uint64_t nonce = 0;
         nonce != std::numeric_limits<std::uint64_t>::max(); ++nonce) {
        block.header.nonce = nonce;
        if (q512::CheckProofOfWork(block.header)) return block;
    }
    Q512_REQUIRE(false);
    return {};
}

void RequireTip(q512::NodeDB& database, const q512::BlockHash& expected)
{
    q512::BlockHash tip{};
    Q512_REQUIRE(database.GetTip(tip) == q512::DbReadResult::Found);
    Q512_REQUIRE(tip == expected);
}

void RequireAbsent(q512::NodeDB& database, const q512::BlockHash& hash)
{
    q512::Bytes bytes;
    Q512_REQUIRE(!database.GetBlock(hash, bytes));
    Q512_REQUIRE(database.GetUndo(hash, bytes) == q512::DbReadResult::NotFound);
}

}

extern "C" int __real_mdb_put(
    MDB_txn*, MDB_dbi, MDB_val*, MDB_val*, unsigned int);

extern "C" int __wrap_mdb_put(
    MDB_txn* transaction,
    MDB_dbi database,
    MDB_val* key,
    MDB_val* value,
    unsigned int flags)
{
    int remaining = successful_puts_before_failure.load(
        std::memory_order_relaxed);
    if (remaining >= 0) {
        if (remaining == 0) {
            successful_puts_before_failure.store(-1, std::memory_order_relaxed);
            return MDB_MAP_FULL;
        }
        successful_puts_before_failure.store(
            remaining - 1, std::memory_order_relaxed);
    }
    return __real_mdb_put(transaction, database, key, value, flags);
}

extern "C" int __real_mdb_txn_commit(MDB_txn*);

extern "C" int __wrap_mdb_txn_commit(MDB_txn* transaction)
{
    const int error = commit_failure.exchange(0, std::memory_order_relaxed);
    if (error != 0) {
        mdb_txn_abort(transaction);
        return error;
    }
    return __real_mdb_txn_commit(transaction);
}

int main()
{
    using namespace q512;

    const std::string path =
        "/tmp/q512-db-write-atomicity-" +
        std::to_string(static_cast<long long>(getpid()));
    std::error_code filesystem_error;
    std::filesystem::remove_all(path, filesystem_error);
    Q512_REQUIRE(!filesystem_error);

    const Block genesis = BuildGenesisBlock();
    const Block a = Mine(genesis, 1, 0xa1);
    const Block b = Mine(a, 2, 0xa1);
    const Block c = Mine(genesis, 1, 0xc1, 121);
    const Block d = Mine(c, 2, 0xc1);
    const Block e = Mine(d, 3, 0xc1);
    const BlockHash genesis_hash = BlockHashOf(genesis);
    const BlockHash a_hash = BlockHashOf(a);
    const BlockHash b_hash = BlockHashOf(b);
    const BlockHash c_hash = BlockHashOf(c);
    const BlockHash d_hash = BlockHashOf(d);
    const BlockHash e_hash = BlockHashOf(e);

    NodeDB database;
    Q512_REQUIRE(database.Open(path));
    ChainState chain;
    Q512_REQUIRE(chain.InitializeGenesis(genesis));
    Bytes genesis_undo;
    Q512_REQUIRE(chain.GetUndoData(genesis_hash, genesis_undo));

    /* Block and undo writes succeed, then simulated MDB_MAP_FULL prevents
     * tip/schema publication. The entire genesis transaction must abort. */
    FailPutAfter(2);
    Q512_REQUIRE(!database.InitializeStrictGenesis(
        genesis_hash, SerializeBlock(genesis), genesis_undo));
    Q512_REQUIRE(database.GetSchema() == DatabaseSchema::Legacy);
    Q512_REQUIRE(database.HasAnyBlocks() == DbReadResult::NotFound);
    BlockHash missing_tip{};
    Q512_REQUIRE(database.GetTip(missing_tip) == DbReadResult::NotFound);
    Bytes absent_undo;
    Q512_REQUIRE(database.GetUndo(genesis_hash, absent_undo) ==
        DbReadResult::NotFound);

    Q512_REQUIRE(database.InitializeStrictGenesis(
        genesis_hash, SerializeBlock(genesis), genesis_undo));
    Q512_REQUIRE(database.GetSchema() == DatabaseSchema::StrictV1);
    RequireTip(database, genesis_hash);

    /* Active-extension persistence writes block and undo before tip. Failing
     * that third put must publish none of them and must roll ChainState back. */
    const std::size_t genesis_utxos = chain.ActiveUtxoCount();
    FailPutAfter(2);
    Q512_REQUIRE(AcceptAndPersistBlock(database, chain, a) ==
        BlockProcessingResult::PersistenceFailed);
    Q512_REQUIRE(chain.Height() == 0 && chain.Tip() == genesis_hash);
    Q512_REQUIRE(!chain.HasBlock(a_hash));
    Q512_REQUIRE(chain.ActiveUtxoCount() == genesis_utxos);
    RequireAbsent(database, a_hash);
    RequireTip(database, genesis_hash);

    Q512_REQUIRE(AcceptAndPersistBlock(database, chain, a) ==
        BlockProcessingResult::Accepted);
    RequireTip(database, a_hash);

    /* A commit error after all puts is equally atomic and retryable. */
    const std::size_t a_utxos = chain.ActiveUtxoCount();
    FailNextCommit(EIO);
    Q512_REQUIRE(AcceptAndPersistBlock(database, chain, b) ==
        BlockProcessingResult::PersistenceFailed);
    Q512_REQUIRE(chain.Height() == 1 && chain.Tip() == a_hash);
    Q512_REQUIRE(!chain.HasBlock(b_hash));
    Q512_REQUIRE(chain.ActiveUtxoCount() == a_utxos);
    RequireAbsent(database, b_hash);
    RequireTip(database, a_hash);
    Q512_REQUIRE(AcceptAndPersistBlock(database, chain, b) ==
        BlockProcessingResult::Accepted);

    /* Side blocks persist without changing the tip. The reorg-triggering
     * block still uses one block+undo+tip transaction. */
    Q512_REQUIRE(AcceptAndPersistBlock(database, chain, c) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(AcceptAndPersistBlock(database, chain, d) ==
        BlockProcessingResult::Accepted);
    RequireTip(database, b_hash);
    const std::size_t b_utxos = chain.ActiveUtxoCount();
    FailNextCommit(EIO);
    Q512_REQUIRE(AcceptAndPersistBlock(database, chain, e) ==
        BlockProcessingResult::PersistenceFailed);
    Q512_REQUIRE(chain.Height() == 2 && chain.Tip() == b_hash);
    Q512_REQUIRE(!chain.HasBlock(e_hash));
    Q512_REQUIRE(chain.ActiveUtxoCount() == b_utxos);
    RequireAbsent(database, e_hash);
    RequireTip(database, b_hash);

    Q512_REQUIRE(AcceptAndPersistBlock(database, chain, e) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(chain.Height() == 3 && chain.Tip() == e_hash);
    RequireTip(database, e_hash);
    database.Close();

    Q512_REQUIRE(database.Open(path));
    RequireTip(database, e_hash);
    ChainState recovered;
    Q512_REQUIRE(RecoverPersistedChain(
        database, MainnetParams(), e_hash, recovered));
    Q512_REQUIRE(recovered.Height() == 3);
    Q512_REQUIRE(recovered.Tip() == e_hash);
    Q512_REQUIRE(recovered.HasBlock(a_hash));
    Q512_REQUIRE(recovered.HasBlock(b_hash));
    Q512_REQUIRE(recovered.HasBlock(c_hash));
    Q512_REQUIRE(recovered.HasBlock(d_hash));
    Q512_REQUIRE(recovered.HasBlock(e_hash));
    database.Close();

    std::filesystem::remove_all(path, filesystem_error);
    Q512_REQUIRE(!filesystem_error);
}
