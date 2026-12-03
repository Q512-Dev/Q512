#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <lmdb.h>

#include "core/types.hpp"

namespace q512 {

enum class DbReadResult : std::uint8_t
{
    Found,
    NotFound,
    Error
};

enum class DatabaseSchema : std::uint8_t
{
    Legacy,
    StrictV1,
    Malformed,
    Unsupported,
    Error
};

enum class DbMigrationResult : std::uint8_t
{
    Success,
    MapFull,
    Error
};

struct StrictBlockRecord
{
    BlockHash hash{};
    Bytes block;
    Bytes undo;
};

enum class DatabaseStartupAction : std::uint8_t
{
    InitializeGenesis,
    Recover,
    FailClosed
};

DatabaseStartupAction ClassifyDatabaseStartup(
    DbReadResult tip,
    DbReadResult blocks) noexcept;

namespace testing {
enum class DbReadFailurePoint : std::uint8_t
{
    None,
    TipTransaction,
    TipRead,
    BlocksTransaction,
    BlocksCursorOpen,
    BlocksCursorRead,
    UndoTransaction,
    UndoRead,
    UndoCursorOpen,
    UndoCursorRead,
    SchemaTransaction,
    SchemaRead
};

enum class MigrationFailurePoint : std::uint8_t
{
    None,
    AfterFirstBatch,
    BeforeMarker,
    MapFullAfterFirstWriteInSecondBatch,
    MapFullBeforeMarker
};
}

class NodeDBTestAccess;

class NodeDB
{
public:
    NodeDB() = default;

    ~NodeDB();

    NodeDB(const NodeDB&) = delete;
    NodeDB& operator=(const NodeDB&) = delete;

    bool Open(
        const std::string& path);

    void Close();

    bool IsOpen() const;

    bool PutBlock(
        const BlockHash& hash,
        const Bytes& serialized_block);

    bool PutBlockAndUndo(
        const BlockHash& hash,
        const Bytes& serialized_block,
        const Bytes& serialized_undo);

    bool GetBlock(
        const BlockHash& hash,
        Bytes& serialized_block) const;

    bool HasBlock(
        const BlockHash& hash) const;

    /*
     * Load every persisted block.
     *
     * Persistence is intentionally raw block storage. ChainState
     * reconstructs all derived consensus state during startup.
     */
    bool GetAllBlocks(
        std::vector<
            std::pair<BlockHash, Bytes>>& blocks) const;

    bool PutTip(
        const BlockHash& hash);

    /*
     * Atomically persist a block and make it the active tip.
     */
    bool PutBlockAndTip(
        const BlockHash& hash,
        const Bytes& serialized_block);

    bool PutBlockUndoAndTip(
        const BlockHash& hash,
        const Bytes& serialized_block,
        const Bytes& serialized_undo);

    DbReadResult GetUndo(
        const BlockHash& hash,
        Bytes& serialized_undo) const;

    DbReadResult GetAllUndo(
        std::vector<std::pair<BlockHash, Bytes>>& undo) const;

    DatabaseSchema GetSchema() const;

    bool InitializeStrictGenesis(
        const BlockHash& hash,
        const Bytes& serialized_block,
        const Bytes& serialized_undo);

    DbMigrationResult MigrateLegacyToStrict(
        const std::vector<StrictBlockRecord>& records,
        const BlockHash& expected_tip);

    /* Loads the persisted active-chain tip hash only on Found. */
    DbReadResult GetTip(
        BlockHash& hash) const;

    /* Classifies whether a valid first block record exists. */
    DbReadResult HasAnyBlocks() const;

    void SetReadFailurePointForTesting(
        testing::DbReadFailurePoint point) noexcept;

    void SetMigrationFailurePointForTesting(
        testing::MigrationFailurePoint point) noexcept;

    void SetMigrationBatchRecordsForTesting(
        std::size_t records) noexcept;

private:
    friend class NodeDBTestAccess;
    MDB_env* env_{nullptr};
    MDB_dbi blocks_dbi_{0};
    MDB_dbi metadata_dbi_{0};
    MDB_dbi undo_dbi_{0};
    int ownership_fd_{-1};
    DatabaseSchema schema_{DatabaseSchema::Error};
    testing::DbReadFailurePoint read_failure_point_{
        testing::DbReadFailurePoint::None};
    testing::MigrationFailurePoint migration_failure_point_{
        testing::MigrationFailurePoint::None};
    std::size_t migration_batch_records_{128};
};

} // namespace q512
