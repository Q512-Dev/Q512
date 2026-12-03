#include "test_require.hpp"

#include "chain/chain.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"

#include <array>
#include <filesystem>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

#include <lmdb.h>

using namespace q512;

namespace {

constexpr const char* BLOCKS_DB = "blocks";
constexpr const char* METADATA_DB = "metadata";
constexpr const char* UNDO_DB = "undo";

using RawRecord = std::tuple<std::string, Bytes, Bytes>;
using RawSnapshot = std::vector<RawRecord>;

Transaction MakeCoinbase(Amount value, std::uint64_t height)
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

Block MineChild(
    const BlockHash& previous,
    std::uint64_t previous_timestamp,
    std::uint64_t height,
    std::uint64_t spacing = 120)
{
    const auto& params = MainnetParams();
    Block block;
    block.header.version = BLOCK_VERSION;
    block.header.previous_block = previous;
    block.header.timestamp = previous_timestamp + spacing;
    block.header.bits = params.genesis_bits;
    block.transactions.push_back(
        MakeCoinbase(BlockSubsidy(height, params), height));
    block.header.merkle_root = ComputeMerkleRoot(block.transactions);
    for (std::uint64_t nonce = 0; nonce < 10000000; ++nonce) {
        block.header.nonce = nonce;
        if (CheckProofOfWork(block.header)) return block;
    }
    Q512_REQUIRE(false);
    return block;
}

Block MineChild(
    const Block& previous,
    std::uint64_t height,
    std::uint64_t spacing = 120)
{
    return MineChild(
        BlockHashOf(previous),
        previous.header.timestamp,
        height,
        spacing);
}

struct TestBlocks
{
    Block genesis;
    Block a;
    Block b;
    Block c;
    Block d;
    Block e;
    Block orphan;
};

TestBlocks BuildTestBlocks()
{
    TestBlocks blocks;
    blocks.genesis = BuildGenesisBlock(MainnetParams());
    Q512_REQUIRE(CheckProofOfWork(blocks.genesis.header));
    blocks.a = MineChild(blocks.genesis, 1);
    blocks.b = MineChild(blocks.a, 2);
    blocks.c = MineChild(blocks.genesis, 1, 121);
    blocks.d = MineChild(blocks.c, 2);
    blocks.e = MineChild(blocks.d, 3);
    BlockHash unknown_parent{};
    unknown_parent.fill(0x5a);
    blocks.orphan = MineChild(
        unknown_parent,
        blocks.genesis.header.timestamp,
        1,
        122);
    return blocks;
}

std::string FreshPath(const std::string& name)
{
    const std::string path = "test-db-corruption-" + name;
    std::filesystem::remove_all(path);
    return path;
}

bool OpenRawEnvironment(const std::string& path, MDB_env*& env)
{
    env = nullptr;
    if (mdb_env_create(&env) != 0) return false;
    if (mdb_env_set_maxdbs(env, 4) != 0 ||
        mdb_env_set_mapsize(env, 1024ULL * 1024ULL * 1024ULL) != 0 ||
        mdb_env_open(env, path.c_str(), 0, 0644) != 0) {
        mdb_env_close(env);
        env = nullptr;
        return false;
    }
    return true;
}

bool RawPut(
    const std::string& path,
    const char* database,
    const Bytes& key_bytes,
    const Bytes& value_bytes)
{
    MDB_env* env = nullptr;
    if (!OpenRawEnvironment(path, env)) return false;
    MDB_txn* txn = nullptr;
    MDB_dbi dbi = 0;
    if (mdb_txn_begin(env, nullptr, 0, &txn) != 0 ||
        mdb_dbi_open(txn, database, 0, &dbi) != 0) {
        if (txn != nullptr) mdb_txn_abort(txn);
        mdb_env_close(env);
        return false;
    }
    MDB_val key{key_bytes.size(), const_cast<Byte*>(key_bytes.data())};
    MDB_val value{value_bytes.size(), const_cast<Byte*>(value_bytes.data())};
    if (mdb_put(txn, dbi, &key, &value, 0) != 0) {
        mdb_txn_abort(txn);
        mdb_dbi_close(env, dbi);
        mdb_env_close(env);
        return false;
    }
    const bool ok = mdb_txn_commit(txn) == 0;
    mdb_dbi_close(env, dbi);
    mdb_env_close(env);
    return ok;
}

bool RawDelete(
    const std::string& path,
    const char* database,
    const Bytes& key_bytes)
{
    MDB_env* env = nullptr;
    if (!OpenRawEnvironment(path, env)) return false;
    MDB_txn* txn = nullptr;
    MDB_dbi dbi = 0;
    if (mdb_txn_begin(env, nullptr, 0, &txn) != 0 ||
        mdb_dbi_open(txn, database, 0, &dbi) != 0) {
        if (txn != nullptr) mdb_txn_abort(txn);
        mdb_env_close(env);
        return false;
    }
    MDB_val key{key_bytes.size(), const_cast<Byte*>(key_bytes.data())};
    if (mdb_del(txn, dbi, &key, nullptr) != 0) {
        mdb_txn_abort(txn);
        mdb_dbi_close(env, dbi);
        mdb_env_close(env);
        return false;
    }
    const bool ok = mdb_txn_commit(txn) == 0;
    mdb_dbi_close(env, dbi);
    mdb_env_close(env);
    return ok;
}

bool RawGet(
    const std::string& path,
    const char* database,
    const Bytes& key_bytes,
    Bytes& value_bytes)
{
    MDB_env* env = nullptr;
    if (!OpenRawEnvironment(path, env)) return false;
    MDB_txn* txn = nullptr;
    MDB_dbi dbi = 0;
    if (mdb_txn_begin(env, nullptr, MDB_RDONLY, &txn) != 0 ||
        mdb_dbi_open(txn, database, 0, &dbi) != 0) {
        if (txn != nullptr) mdb_txn_abort(txn);
        mdb_env_close(env);
        return false;
    }
    MDB_val key{key_bytes.size(), const_cast<Byte*>(key_bytes.data())};
    MDB_val value{};
    const int rc = mdb_get(txn, dbi, &key, &value);
    if (rc == 0) {
        value_bytes.assign(
            static_cast<const Byte*>(value.mv_data),
            static_cast<const Byte*>(value.mv_data) + value.mv_size);
    }
    mdb_txn_abort(txn);
    mdb_dbi_close(env, dbi);
    mdb_env_close(env);
    return rc == 0;
}

RawSnapshot Snapshot(const std::string& path)
{
    MDB_env* env = nullptr;
    Q512_REQUIRE(OpenRawEnvironment(path, env));
    MDB_txn* txn = nullptr;
    Q512_REQUIRE(mdb_txn_begin(env, nullptr, MDB_RDONLY, &txn) == 0);
    RawSnapshot snapshot;
    for (const char* name : {BLOCKS_DB, METADATA_DB, UNDO_DB}) {
        MDB_dbi dbi = 0;
        Q512_REQUIRE(mdb_dbi_open(txn, name, 0, &dbi) == 0);
        MDB_cursor* cursor = nullptr;
        Q512_REQUIRE(mdb_cursor_open(txn, dbi, &cursor) == 0);
        MDB_val key{};
        MDB_val value{};
        int rc = mdb_cursor_get(cursor, &key, &value, MDB_FIRST);
        while (rc == 0) {
            Bytes key_copy(
                static_cast<const Byte*>(key.mv_data),
                static_cast<const Byte*>(key.mv_data) + key.mv_size);
            Bytes value_copy(
                static_cast<const Byte*>(value.mv_data),
                static_cast<const Byte*>(value.mv_data) + value.mv_size);
            snapshot.emplace_back(name, std::move(key_copy), std::move(value_copy));
            rc = mdb_cursor_get(cursor, &key, &value, MDB_NEXT);
        }
        Q512_REQUIRE(rc == MDB_NOTFOUND);
        mdb_cursor_close(cursor);
    }
    mdb_txn_abort(txn);
    mdb_env_close(env);
    return snapshot;
}

Bytes HashKeyBytes(const BlockHash& hash)
{
    return Bytes(hash.begin(), hash.end());
}

Bytes TipKeyBytes()
{
    return Bytes{'t', 'i', 'p'};
}

Bytes SchemaKeyBytes()
{
    return Bytes{'c','h','a','i','n','_','s','c','h','e','m','a'};
}

void PersistMainChain(const std::string& path, const TestBlocks& blocks)
{
    NodeDB db;
    Q512_REQUIRE(db.Open(path));
    ChainState chain(MainnetParams());
    Q512_REQUIRE(chain.InitializeGenesis(blocks.genesis));
    Bytes genesis_undo;
    Q512_REQUIRE(chain.GetUndoData(chain.Tip(), genesis_undo));
    Q512_REQUIRE(db.PutBlockUndoAndTip(
        chain.Tip(), SerializeBlock(blocks.genesis), genesis_undo));
    Q512_REQUIRE(AcceptAndPersistBlock(db, chain, blocks.a) ==
                   BlockProcessingResult::Accepted);
    Q512_REQUIRE(AcceptAndPersistBlock(db, chain, blocks.b) ==
                   BlockProcessingResult::Accepted);
    db.Close();
}

void PersistBranchedChain(
    const std::string& path,
    const TestBlocks& blocks,
    bool include_greater_work)
{
    PersistMainChain(path, blocks);
    NodeDB db;
    Q512_REQUIRE(db.Open(path));
    BlockHash tip{};
    Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
    ChainState chain(MainnetParams());
    Q512_REQUIRE(RecoverPersistedChain(db, MainnetParams(), tip, chain));
    Q512_REQUIRE(AcceptAndPersistBlock(db, chain, blocks.c) ==
                   BlockProcessingResult::Accepted);
    Q512_REQUIRE(AcceptAndPersistBlock(db, chain, blocks.d) ==
                   BlockProcessingResult::Accepted);
    if (include_greater_work) {
        Q512_REQUIRE(AcceptAndPersistBlock(db, chain, blocks.e) ==
                       BlockProcessingResult::Accepted);
    }
    db.Close();
}

void MigrateStrict(const std::string& path)
{
    NodeDB db;
    Q512_REQUIRE(db.Open(path));
    BlockHash tip{};
    Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
    ChainState chain(MainnetParams());
    Q512_REQUIRE(MigrateLegacyDatabase(
        db, MainnetParams(), tip, chain) == DbMigrationResult::Success);
    Q512_REQUIRE(db.GetSchema() == DatabaseSchema::StrictV1);
    ChainState verified(MainnetParams());
    Q512_REQUIRE(RecoverPersistedChain(
        db, MainnetParams(), tip, verified));
    db.Close();
}

void PersistStrict(const std::string& path, const TestBlocks& blocks)
{
    PersistMainChain(path, blocks);
    MigrateStrict(path);
}

void RequireFailedRecoveryIsImmutable(const std::string& path)
{
    const RawSnapshot before = Snapshot(path);
    NodeDB db;
    Q512_REQUIRE(db.Open(path));
    BlockHash tip{};
    const DbReadResult tip_result = db.GetTip(tip);
    const DbReadResult blocks_result = db.HasAnyBlocks();
    const DatabaseStartupAction action =
        ClassifyDatabaseStartup(tip_result, blocks_result);
    Q512_REQUIRE(action == DatabaseStartupAction::FailClosed ||
                   action == DatabaseStartupAction::Recover);
    bool recovered = false;
    if (action == DatabaseStartupAction::Recover) {
        ChainState chain(MainnetParams());
        recovered = RecoverPersistedChain(db, MainnetParams(), tip, chain);
        Q512_REQUIRE(!chain.HasTip());
    }
    Q512_REQUIRE(!recovered);
    db.Close();
    Q512_REQUIRE(Snapshot(path) == before);
}

void RunBlockMutation(
    const TestBlocks& blocks,
    const std::string& name,
    const std::function<void(Bytes&)>& mutate)
{
    const std::string path = FreshPath(name);
    PersistMainChain(path, blocks);
    const BlockHash hash = BlockHashOf(blocks.b);
    Bytes bytes;
    Q512_REQUIRE(RawGet(path, BLOCKS_DB, HashKeyBytes(hash), bytes));
    mutate(bytes);
    Q512_REQUIRE(RawPut(path, BLOCKS_DB, HashKeyBytes(hash), bytes));
    RequireFailedRecoveryIsImmutable(path);
    std::filesystem::remove_all(path);
}

void RunUndoMutation(
    const TestBlocks& blocks,
    const std::string& name,
    const std::function<void(Bytes&)>& mutate)
{
    const std::string path = FreshPath("undo-" + name);
    PersistMainChain(path, blocks);
    const BlockHash hash = BlockHashOf(blocks.b);
    Bytes bytes;
    Q512_REQUIRE(RawGet(path, UNDO_DB, HashKeyBytes(hash), bytes));
    Q512_REQUIRE(bytes.size() >= 98);
    mutate(bytes);
    Q512_REQUIRE(RawPut(path, UNDO_DB, HashKeyBytes(hash), bytes));
    RequireFailedRecoveryIsImmutable(path);
    std::filesystem::remove_all(path);
}

} // namespace

int main()
{
    const TestBlocks blocks = BuildTestBlocks();
    const std::size_t header_size = SerializeBlockHeader(blocks.b.header).size();

    RunBlockMutation(blocks, "header-byte", [](Bytes& bytes) {
        Q512_REQUIRE(bytes.size() > 4);
        bytes[4] ^= 0x01;
    });
    RunBlockMutation(blocks, "transaction-byte", [header_size](Bytes& bytes) {
        Q512_REQUIRE(bytes.size() > header_size + 10);
        bytes[header_size + 10] ^= 0x01;
    });
    RunBlockMutation(blocks, "authentication-byte", [](Bytes& bytes) {
        Q512_REQUIRE(bytes.size() > 36);
        bytes[36] ^= 0x01; /* Merkle root authenticates transaction content. */
    });
    RunBlockMutation(blocks, "truncate-header", [](Bytes& bytes) {
        bytes.resize(20);
    });
    RunBlockMutation(blocks, "truncate-transaction-count", [header_size](Bytes& bytes) {
        Q512_REQUIRE(header_size > 0);
        bytes.resize(header_size);
    });
    RunBlockMutation(blocks, "truncate-transaction-payload", [header_size](Bytes& bytes) {
        Q512_REQUIRE(bytes.size() > header_size + 1);
        bytes.resize(header_size + 8);
    });

    {
        const std::string path = FreshPath("wrong-block-key");
        PersistMainChain(path, blocks);
        const BlockHash hash = BlockHashOf(blocks.a);
        BlockHash wrong = hash;
        wrong[0] ^= 0x80;
        Bytes bytes;
        Q512_REQUIRE(RawGet(path, BLOCKS_DB, HashKeyBytes(hash), bytes));
        Q512_REQUIRE(RawDelete(path, BLOCKS_DB, HashKeyBytes(hash)));
        Q512_REQUIRE(RawPut(path, BLOCKS_DB, HashKeyBytes(wrong), bytes));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }
    {
        const std::string path = FreshPath("missing-parent");
        PersistMainChain(path, blocks);
        Q512_REQUIRE(RawDelete(
            path, BLOCKS_DB, HashKeyBytes(BlockHashOf(blocks.a))));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }

    {
        const std::string path = FreshPath("tip-malformed-length");
        PersistMainChain(path, blocks);
        Q512_REQUIRE(RawPut(path, METADATA_DB, TipKeyBytes(), Bytes{0x01}));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }
    {
        const std::string path = FreshPath("tip-unknown");
        PersistMainChain(path, blocks);
        BlockHash unknown{};
        unknown.fill(0xa5);
        Q512_REQUIRE(RawPut(
            path, METADATA_DB, TipKeyBytes(), HashKeyBytes(unknown)));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }
    {
        const std::string path = FreshPath("tip-lower-work");
        PersistMainChain(path, blocks);
        Q512_REQUIRE(RawPut(
            path,
            METADATA_DB,
            TipKeyBytes(),
            HashKeyBytes(BlockHashOf(blocks.a))));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }
    {
        const std::string path = FreshPath("tip-side-branch-lower-work");
        PersistBranchedChain(path, blocks, true);
        Q512_REQUIRE(RawPut(
            path,
            METADATA_DB,
            TipKeyBytes(),
            HashKeyBytes(BlockHashOf(blocks.d))));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }

    RunUndoMutation(blocks, "version", [](Bytes& bytes) { bytes[0] ^= 0xff; });
    RunUndoMutation(blocks, "count", [](Bytes& bytes) { bytes[5] ^= 0x01; });
    RunUndoMutation(blocks, "outpoint", [](Bytes& bytes) { bytes[9] ^= 0x01; });
    RunUndoMutation(blocks, "amount-over-max", [](Bytes& bytes) {
        const std::uint64_t value =
            static_cast<std::uint64_t>(MAX_MONEY) + 1;
        for (unsigned i = 0; i < 8; ++i) {
            bytes[45 + i] =
                static_cast<Byte>((value >> (8 * i)) & 0xff);
        }
    });
    RunUndoMutation(blocks, "script-length", [](Bytes& bytes) { bytes[53] ^= 0x01; });
    RunUndoMutation(blocks, "script-byte", [](Bytes& bytes) { bytes[57] ^= 0x01; });
    RunUndoMutation(blocks, "originating-height", [](Bytes& bytes) { bytes[89] ^= 0x01; });
    RunUndoMutation(blocks, "coinbase-flag", [](Bytes& bytes) { bytes[97] ^= 0x01; });
    RunUndoMutation(blocks, "truncated", [](Bytes& bytes) { bytes.pop_back(); });
    RunUndoMutation(blocks, "oversized", [](Bytes& bytes) {
        bytes.resize(MAX_SERIALIZED_UTXO_DELTA_SIZE + 1, 0x5a);
    });

    /* Legacy pre-undo databases remain intentionally accepted. */
    {
        const std::string path = FreshPath("legacy-missing-undo-accepted");
        PersistMainChain(path, blocks);
        Q512_REQUIRE(RawDelete(
            path, UNDO_DB, HashKeyBytes(BlockHashOf(blocks.b))));
        const RawSnapshot before = Snapshot(path);
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        BlockHash tip{};
        Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
        ChainState recovered(MainnetParams());
        Q512_REQUIRE(RecoverPersistedChain(
            db, MainnetParams(), tip, recovered));
        Q512_REQUIRE(recovered.Tip() == BlockHashOf(blocks.b));
        db.Close();
        Q512_REQUIRE(Snapshot(path) == before);
        std::filesystem::remove_all(path);
    }

    {
        const std::string path = FreshPath("unreachable-orphan");
        PersistMainChain(path, blocks);
        Q512_REQUIRE(RawPut(
            path,
            BLOCKS_DB,
            HashKeyBytes(BlockHashOf(blocks.orphan)),
            SerializeBlock(blocks.orphan)));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }
    {
        const std::string path = FreshPath("corrupt-side-branch");
        PersistBranchedChain(path, blocks, false);
        const BlockHash side_hash = BlockHashOf(blocks.c);
        Bytes bytes;
        Q512_REQUIRE(RawGet(path, BLOCKS_DB, HashKeyBytes(side_hash), bytes));
        Q512_REQUIRE(bytes.size() > header_size + 10);
        bytes[header_size + 10] ^= 0x01;
        Q512_REQUIRE(RawPut(path, BLOCKS_DB, HashKeyBytes(side_hash), bytes));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }

    /* A new database publishes genesis and strict-v1 in one transaction. */
    {
        const std::string path = FreshPath("strict-genesis");
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        ChainState chain(MainnetParams());
        Q512_REQUIRE(chain.InitializeGenesis(blocks.genesis));
        Bytes undo;
        Q512_REQUIRE(chain.GetUndoData(chain.Tip(), undo));
        Q512_REQUIRE(db.InitializeStrictGenesis(
            chain.Tip(), SerializeBlock(blocks.genesis), undo));
        Q512_REQUIRE(db.GetSchema() == DatabaseSchema::StrictV1);
        Bytes stored;
        Q512_REQUIRE(db.GetUndo(chain.Tip(), stored) == DbReadResult::Found);
        Q512_REQUIRE(stored == undo);
        Q512_REQUIRE(!db.PutBlock(chain.Tip(), SerializeBlock(blocks.genesis)));
        Q512_REQUIRE(!db.PutBlockAndTip(
            chain.Tip(), SerializeBlock(blocks.genesis)));
        NodeDB competing;
        Q512_REQUIRE(!competing.Open(path));
        db.Close();
        std::filesystem::remove_all(path);
    }

    /* Multiple batches: only the first commits before interruption. */
    {
        const std::string path = FreshPath("migration-resume");
        PersistMainChain(path, blocks);
        for (const BlockHash& hash : {MainnetParams().genesis_hash,
                                      BlockHashOf(blocks.a),
                                      BlockHashOf(blocks.b)}) {
            Q512_REQUIRE(RawDelete(path, UNDO_DB, HashKeyBytes(hash)));
        }
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        BlockHash tip{};
        Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
        db.SetMigrationBatchRecordsForTesting(1);
        db.SetMigrationFailurePointForTesting(
            testing::MigrationFailurePoint::AfterFirstBatch);
        ChainState interrupted(MainnetParams());
        Q512_REQUIRE(MigrateLegacyDatabase(
            db, MainnetParams(), tip, interrupted) == DbMigrationResult::Error);
        Q512_REQUIRE(db.GetSchema() == DatabaseSchema::Legacy);
        std::vector<std::pair<BlockHash, Bytes>> durable;
        Q512_REQUIRE(db.GetAllUndo(durable) == DbReadResult::Found);
        Q512_REQUIRE(durable.size() == 1);
        db.Close();
        MigrateStrict(path);
        std::filesystem::remove_all(path);
    }


    /* Simulated MDB_MAP_FULL aborts the current batch without publishing v1. */
    {
        const std::string path = FreshPath("migration-map-full-backfill");
        PersistBranchedChain(path, blocks, false);
        for (const BlockHash& hash : {MainnetParams().genesis_hash,
                                      BlockHashOf(blocks.a),
                                      BlockHashOf(blocks.b),
                                      BlockHashOf(blocks.c),
                                      BlockHashOf(blocks.d)}) {
            Q512_REQUIRE(RawDelete(path, UNDO_DB, HashKeyBytes(hash)));
        }
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        BlockHash tip{};
        Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
        db.SetMigrationBatchRecordsForTesting(2);
        db.SetMigrationFailurePointForTesting(
            testing::MigrationFailurePoint::MapFullAfterFirstWriteInSecondBatch);
        ChainState interrupted(MainnetParams());
        Q512_REQUIRE(MigrateLegacyDatabase(
            db, MainnetParams(), tip, interrupted) == DbMigrationResult::MapFull);
        Q512_REQUIRE(db.GetSchema() == DatabaseSchema::Legacy);
        std::vector<std::pair<BlockHash, Bytes>> durable;
        Q512_REQUIRE(db.GetAllUndo(durable) == DbReadResult::Found);
        Q512_REQUIRE(durable.size() == 2);
        db.Close();
        MigrateStrict(path);
        std::filesystem::remove_all(path);
    }

    /* MAP_FULL before marker publication leaves complete undo legacy/unmarked. */
    {
        const std::string path = FreshPath("migration-map-full-marker");
        PersistMainChain(path, blocks);
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        BlockHash tip{};
        Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
        db.SetMigrationFailurePointForTesting(
            testing::MigrationFailurePoint::MapFullBeforeMarker);
        ChainState interrupted(MainnetParams());
        Q512_REQUIRE(MigrateLegacyDatabase(
            db, MainnetParams(), tip, interrupted) == DbMigrationResult::MapFull);
        Q512_REQUIRE(db.GetSchema() == DatabaseSchema::Legacy);
        std::vector<std::pair<BlockHash, Bytes>> durable;
        Q512_REQUIRE(db.GetAllUndo(durable) == DbReadResult::Found);
        Q512_REQUIRE(durable.size() == 3);
        db.Close();
        MigrateStrict(path);
        std::filesystem::remove_all(path);
    }

    /* Strict databases never reinterpret missing or misplaced undo as legacy. */
    {
        const std::string path = FreshPath("strict-missing-undo");
        PersistStrict(path, blocks);
        Q512_REQUIRE(RawDelete(
            path, UNDO_DB, HashKeyBytes(BlockHashOf(blocks.b))));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }
    {
        const std::string path = FreshPath("strict-orphan-undo");
        PersistStrict(path, blocks);
        Bytes undo;
        Q512_REQUIRE(RawGet(
            path, UNDO_DB, HashKeyBytes(BlockHashOf(blocks.b)), undo));
        BlockHash orphan{};
        orphan.fill(0x77);
        Q512_REQUIRE(RawPut(path, UNDO_DB, HashKeyBytes(orphan), undo));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }
    {
        const std::string path = FreshPath("strict-wrong-key-undo");
        PersistStrict(path, blocks);
        const BlockHash hash = BlockHashOf(blocks.b);
        Bytes undo;
        Q512_REQUIRE(RawGet(path, UNDO_DB, HashKeyBytes(hash), undo));
        Q512_REQUIRE(RawDelete(path, UNDO_DB, HashKeyBytes(hash)));
        BlockHash wrong = hash;
        wrong[0] ^= 0x80;
        Q512_REQUIRE(RawPut(path, UNDO_DB, HashKeyBytes(wrong), undo));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }
    {
        const std::string path = FreshPath("strict-mismatched-undo");
        PersistStrict(path, blocks);
        const BlockHash hash = BlockHashOf(blocks.b);
        Bytes undo;
        Q512_REQUIRE(RawGet(path, UNDO_DB, HashKeyBytes(hash), undo));
        undo.back() ^= 0x01;
        Q512_REQUIRE(RawPut(path, UNDO_DB, HashKeyBytes(hash), undo));
        RequireFailedRecoveryIsImmutable(path);
        std::filesystem::remove_all(path);
    }

    /* Strict writes retain exact undo for extensions, side branches and reorgs. */
    {
        const std::string path = FreshPath("strict-reorg-extension");
        PersistStrict(path, blocks);
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        BlockHash tip{};
        Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
        ChainState chain(MainnetParams());
        Q512_REQUIRE(RecoverPersistedChain(
            db, MainnetParams(), tip, chain));
        for (const Block* block : {&blocks.c, &blocks.d, &blocks.e}) {
            Q512_REQUIRE(AcceptAndPersistBlock(db, chain, *block) ==
                           BlockProcessingResult::Accepted);
            Bytes undo;
            Q512_REQUIRE(db.GetUndo(BlockHashOf(*block), undo) ==
                           DbReadResult::Found);
            Bytes expected;
            Q512_REQUIRE(chain.GetUndoData(BlockHashOf(*block), expected));
            Q512_REQUIRE(undo == expected);
        }
        Q512_REQUIRE(chain.Tip() == BlockHashOf(blocks.e));
        Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
        ChainState restarted(MainnetParams());
        Q512_REQUIRE(RecoverPersistedChain(
            db, MainnetParams(), tip, restarted));
        Q512_REQUIRE(restarted.Tip() == BlockHashOf(blocks.e));
        db.Close();
        std::filesystem::remove_all(path);
    }

    for (const auto& marker : {Bytes{'B','A','D'},
                               Bytes{'Q','5','C','S',2,0,0,0}}) {
        const std::string path = FreshPath("bad-schema-" +
            std::to_string(marker.size()) + "-" +
            std::to_string(marker.front()));
        PersistMainChain(path, blocks);
        Q512_REQUIRE(RawPut(path, METADATA_DB, SchemaKeyBytes(), marker));
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        Q512_REQUIRE(db.GetSchema() ==
            (marker.size() == 8 ? DatabaseSchema::Unsupported
                                : DatabaseSchema::Malformed));
        BlockHash tip{};
        Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
        ChainState chain(MainnetParams());
        Q512_REQUIRE(!RecoverPersistedChain(
            db, MainnetParams(), tip, chain));
        db.Close();
        std::filesystem::remove_all(path);
    }

    return 0;
}
