#include "node/db.hpp"

#include "test_require.hpp"

#include <array>
#include <cstring>
#include <filesystem>
#include <string>

namespace q512 {

class NodeDBTestAccess
{
public:
    static bool PutRawBlock(
        NodeDB& db,
        const Bytes& key_bytes,
        const Bytes& value_bytes)
    {
        MDB_txn* txn = nullptr;
        if (mdb_txn_begin(db.env_, nullptr, 0, &txn) != 0) {
            return false;
        }

        MDB_val key{
            key_bytes.size(),
            const_cast<Byte*>(key_bytes.data())};
        MDB_val value{
            value_bytes.size(),
            const_cast<Byte*>(value_bytes.data())};
        if (mdb_put(txn, db.blocks_dbi_, &key, &value, 0) != 0) {
            mdb_txn_abort(txn);
            return false;
        }
        return mdb_txn_commit(txn) == 0;
    }

    static bool PutRawTip(
        NodeDB& db,
        const Bytes& bytes)
    {
        MDB_txn* txn = nullptr;
        if (mdb_txn_begin(db.env_, nullptr, 0, &txn) != 0) {
            return false;
        }

        constexpr char key_bytes[] = "tip";
        MDB_val key{
            sizeof(key_bytes) - 1,
            const_cast<char*>(key_bytes)};
        MDB_val value{
            bytes.size(),
            const_cast<Byte*>(bytes.data())};

        if (mdb_put(txn, db.metadata_dbi_, &key, &value, 0) != 0) {
            mdb_txn_abort(txn);
            return false;
        }
        return mdb_txn_commit(txn) == 0;
    }
};

} // namespace q512

namespace {

using q512::BlockHash;
using q512::Bytes;
using q512::DatabaseStartupAction;
using q512::DbReadResult;
using q512::NodeDB;

const BlockHash TEST_HASH{
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
    0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
    0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
    0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20};

const Bytes TEST_BLOCK{0x01, 0x02, 0x03, 0x04};

std::string FreshPath(const std::string& suffix)
{
    const std::string path = "test-db-read-classification-" + suffix;
    std::filesystem::remove_all(path);
    return path;
}

void RequireStartupMatrix()
{
    const std::array<DbReadResult, 3> results{
        DbReadResult::Found,
        DbReadResult::NotFound,
        DbReadResult::Error};

    for (const DbReadResult tip : results) {
        for (const DbReadResult blocks : results) {
            DatabaseStartupAction expected = DatabaseStartupAction::FailClosed;
            if (tip == DbReadResult::NotFound &&
                blocks == DbReadResult::NotFound) {
                expected = DatabaseStartupAction::InitializeGenesis;
            } else if (tip == DbReadResult::Found &&
                       blocks == DbReadResult::Found) {
                expected = DatabaseStartupAction::Recover;
            }
            Q512_REQUIRE(
                q512::ClassifyDatabaseStartup(tip, blocks) == expected);
        }
    }
}

void RequirePersistedStateIntact(NodeDB& db)
{
    BlockHash tip{};
    Bytes block;
    Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
    Q512_REQUIRE(tip == TEST_HASH);
    Q512_REQUIRE(db.GetBlock(TEST_HASH, block));
    Q512_REQUIRE(block == TEST_BLOCK);
    Q512_REQUIRE(db.HasAnyBlocks() == DbReadResult::Found);
}

} // namespace

int main()
{
    RequireStartupMatrix();

    {
        const std::string path = FreshPath("empty");
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        Q512_REQUIRE(db.GetSchema() == q512::DatabaseSchema::Legacy);
        Bytes undo;
        Q512_REQUIRE(db.GetUndo(TEST_HASH, undo) == DbReadResult::NotFound);
        std::vector<std::pair<BlockHash, Bytes>> all_undo;
        Q512_REQUIRE(db.GetAllUndo(all_undo) == DbReadResult::NotFound);

        db.SetReadFailurePointForTesting(
            q512::testing::DbReadFailurePoint::UndoRead);
        Q512_REQUIRE(db.GetUndo(TEST_HASH, undo) == DbReadResult::Error);
        db.SetReadFailurePointForTesting(
            q512::testing::DbReadFailurePoint::UndoCursorRead);
        Q512_REQUIRE(db.GetAllUndo(all_undo) == DbReadResult::Error);
        db.SetReadFailurePointForTesting(
            q512::testing::DbReadFailurePoint::SchemaRead);
        Q512_REQUIRE(db.GetSchema() == q512::DatabaseSchema::Error);
        db.SetReadFailurePointForTesting(
            q512::testing::DbReadFailurePoint::None);
        BlockHash tip{};
        Q512_REQUIRE(db.GetTip(tip) == DbReadResult::NotFound);
        Q512_REQUIRE(db.HasAnyBlocks() == DbReadResult::NotFound);
        Q512_REQUIRE(
            q512::ClassifyDatabaseStartup(
                db.GetTip(tip),
                db.HasAnyBlocks()) ==
            DatabaseStartupAction::InitializeGenesis);
        db.Close();
        std::filesystem::remove_all(path);
    }

    {
        const std::string path = FreshPath("blocks-without-tip");
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        Q512_REQUIRE(db.PutBlock(TEST_HASH, TEST_BLOCK));
        BlockHash tip{};
        const DbReadResult tip_result = db.GetTip(tip);
        const DbReadResult blocks_result = db.HasAnyBlocks();
        Q512_REQUIRE(tip_result == DbReadResult::NotFound);
        Q512_REQUIRE(blocks_result == DbReadResult::Found);
        Q512_REQUIRE(
            q512::ClassifyDatabaseStartup(tip_result, blocks_result) ==
            DatabaseStartupAction::FailClosed);
        Bytes block;
        Q512_REQUIRE(db.GetBlock(TEST_HASH, block));
        Q512_REQUIRE(block == TEST_BLOCK);
        db.Close();
        std::filesystem::remove_all(path);
    }

    {
        const std::string path = FreshPath("malformed-tip");
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        Q512_REQUIRE(db.PutBlock(TEST_HASH, TEST_BLOCK));
        Q512_REQUIRE(q512::NodeDBTestAccess::PutRawTip(db, Bytes{0xaa}));
        BlockHash tip{};
        const DbReadResult tip_result = db.GetTip(tip);
        const DbReadResult blocks_result = db.HasAnyBlocks();
        Q512_REQUIRE(tip_result == DbReadResult::Error);
        Q512_REQUIRE(blocks_result == DbReadResult::Found);
        Q512_REQUIRE(
            q512::ClassifyDatabaseStartup(tip_result, blocks_result) ==
            DatabaseStartupAction::FailClosed);
        Bytes block;
        Q512_REQUIRE(db.GetBlock(TEST_HASH, block));
        Q512_REQUIRE(block == TEST_BLOCK);
        db.Close();
        std::filesystem::remove_all(path);
    }

    {
        const std::string path = FreshPath("malformed-first-block");
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        Q512_REQUIRE(
            q512::NodeDBTestAccess::PutRawBlock(
                db,
                Bytes{0x01},
                TEST_BLOCK));
        BlockHash tip{};
        Q512_REQUIRE(db.GetTip(tip) == DbReadResult::NotFound);
        Q512_REQUIRE(db.HasAnyBlocks() == DbReadResult::Error);
        Q512_REQUIRE(
            q512::ClassifyDatabaseStartup(
                db.GetTip(tip),
                db.HasAnyBlocks()) == DatabaseStartupAction::FailClosed);
        db.Close();
        std::filesystem::remove_all(path);
    }

    {
        const std::string path = FreshPath("read-failures");
        NodeDB db;
        Q512_REQUIRE(db.Open(path));
        Q512_REQUIRE(db.PutBlockAndTip(TEST_HASH, TEST_BLOCK));
        RequirePersistedStateIntact(db);

        const std::array<q512::testing::DbReadFailurePoint, 2> tip_failures{
            q512::testing::DbReadFailurePoint::TipTransaction,
            q512::testing::DbReadFailurePoint::TipRead};
        for (const auto failure : tip_failures) {
            db.SetReadFailurePointForTesting(failure);
            BlockHash tip{};
            Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Error);
            Q512_REQUIRE(db.HasAnyBlocks() == DbReadResult::Found);
            Q512_REQUIRE(
                q512::ClassifyDatabaseStartup(
                    db.GetTip(tip),
                    db.HasAnyBlocks()) == DatabaseStartupAction::FailClosed);
            db.SetReadFailurePointForTesting(
                q512::testing::DbReadFailurePoint::None);
            RequirePersistedStateIntact(db);
        }

        const std::array<q512::testing::DbReadFailurePoint, 3> block_failures{
            q512::testing::DbReadFailurePoint::BlocksTransaction,
            q512::testing::DbReadFailurePoint::BlocksCursorOpen,
            q512::testing::DbReadFailurePoint::BlocksCursorRead};
        for (const auto failure : block_failures) {
            db.SetReadFailurePointForTesting(failure);
            BlockHash tip{};
            Q512_REQUIRE(db.GetTip(tip) == DbReadResult::Found);
            Q512_REQUIRE(db.HasAnyBlocks() == DbReadResult::Error);
            Q512_REQUIRE(
                q512::ClassifyDatabaseStartup(
                    db.GetTip(tip),
                    db.HasAnyBlocks()) == DatabaseStartupAction::FailClosed);
            db.SetReadFailurePointForTesting(
                q512::testing::DbReadFailurePoint::None);
            RequirePersistedStateIntact(db);
        }

        db.SetReadFailurePointForTesting(
            q512::testing::DbReadFailurePoint::None);
        RequirePersistedStateIntact(db);
        db.Close();

        NodeDB reopened;
        Q512_REQUIRE(reopened.Open(path));
        RequirePersistedStateIntact(reopened);
        reopened.Close();
        std::filesystem::remove_all(path);
    }

    return 0;
}
