#include "node/db.hpp"

#include "chain/chain.hpp"
#include "consensus/consensus.hpp"

#include <algorithm>
#include <cstring>
#include <cerrno>
#include <map>

#include "compat/fs.hpp"

namespace q512 {

DatabaseStartupAction ClassifyDatabaseStartup(
    DbReadResult tip,
    DbReadResult blocks) noexcept
{
    if (tip == DbReadResult::NotFound &&
        blocks == DbReadResult::NotFound) {
        return DatabaseStartupAction::InitializeGenesis;
    }
    if (tip == DbReadResult::Found &&
        blocks == DbReadResult::Found) {
        return DatabaseStartupAction::Recover;
    }
    return DatabaseStartupAction::FailClosed;
}

namespace {

constexpr const char* BLOCKS_DB = "blocks";
constexpr const char* METADATA_DB = "metadata";
constexpr const char* UNDO_DB = "undo";
constexpr const char* TIP_KEY = "tip";
constexpr const char* SCHEMA_KEY = "chain_schema";
constexpr std::uint8_t SCHEMA_V1[] = {
    'Q', '5', 'C', 'S', 0x01, 0x00, 0x00, 0x00};

bool EnsureDirectories(const std::string& path)
{
    if (path.empty()) return false;

    std::string current;
    std::size_t offset = 0;

    if (path.front() == '/') {
        current = "/";
        offset = 1;
    }

    while (offset <= path.size()) {
        const auto slash = path.find('/', offset);
        const auto length =
            slash == std::string::npos
                ? path.size() - offset
                : slash - offset;

        if (length != 0) {
            if (!current.empty() && current.back() != '/')
                current += '/';

            current.append(path, offset, length);

            if (fs::MakeDirectory(current.c_str()) != 0 &&
                errno != EEXIST) {
                return false;
            }

            struct stat info{};
            if (::stat(current.c_str(), &info) != 0 ||
                !S_ISDIR(info.st_mode)) {
                return false;
            }
        }

        if (slash == std::string::npos) break;
        offset = slash + 1;
    }

    return true;
}

bool HashKey(
    const BlockHash& hash,
    MDB_val& key)
{
    key.mv_size = hash.size();
    key.mv_data =
        const_cast<std::uint8_t*>(hash.data());

    return true;
}

bool PutValue(
    MDB_txn* txn,
    MDB_dbi database,
    MDB_val& key,
    const Bytes& bytes)
{
    MDB_val value;
    value.mv_size = bytes.size();
    value.mv_data = const_cast<Byte*>(bytes.data());
    return mdb_put(txn, database, &key, &value, 0) == 0;
}

DatabaseSchema ReadSchema(
    MDB_txn* txn,
    MDB_dbi metadata)
{
    MDB_val key{std::strlen(SCHEMA_KEY), const_cast<char*>(SCHEMA_KEY)};
    MDB_val value{};
    const int rc = mdb_get(txn, metadata, &key, &value);
    if (rc == MDB_NOTFOUND) return DatabaseSchema::Legacy;
    if (rc != 0) return DatabaseSchema::Error;
    if (value.mv_size != sizeof(SCHEMA_V1)) return DatabaseSchema::Malformed;
    const auto* bytes = static_cast<const std::uint8_t*>(value.mv_data);
    if (std::memcmp(bytes, SCHEMA_V1, 4) != 0) return DatabaseSchema::Malformed;
    const std::uint32_t version = static_cast<std::uint32_t>(bytes[4]) |
        (static_cast<std::uint32_t>(bytes[5]) << 8) |
        (static_cast<std::uint32_t>(bytes[6]) << 16) |
        (static_cast<std::uint32_t>(bytes[7]) << 24);
    return version == 1 ? DatabaseSchema::StrictV1
                        : DatabaseSchema::Unsupported;
}

int PutSchemaV1(MDB_txn* txn, MDB_dbi metadata)
{
    MDB_val key{std::strlen(SCHEMA_KEY), const_cast<char*>(SCHEMA_KEY)};
    MDB_val value{sizeof(SCHEMA_V1), const_cast<std::uint8_t*>(SCHEMA_V1)};
    return mdb_put(txn, metadata, &key, &value, MDB_NOOVERWRITE);
}

} // namespace

NodeDB::~NodeDB()
{
    Close();
}

bool NodeDB::Open(
    const std::string& path)
{
    if (env_ != nullptr) {
        return false;
    }

    if (!EnsureDirectories(path)) {
        return false;
    }

    const std::string ownership_path =
        path +
        (path.back() == '/' ? "" : "/") +
        ".q512-owner.lock";

    const int ownership_fd = fs::OpenLockFile(ownership_path.c_str());
    if (ownership_fd < 0 ||
        fs::Flock(ownership_fd, LOCK_EX | LOCK_NB) != 0) {
        if (ownership_fd >= 0) fs::CloseFile(ownership_fd);
        return false;
    }

    MDB_env* env = nullptr;

    if (mdb_env_create(&env) != 0) {
        fs::Flock(ownership_fd, LOCK_UN);
        fs::CloseFile(ownership_fd);
        return false;
    }

    if (mdb_env_set_maxdbs(
            env,
            4) != 0) {
        mdb_env_close(env);
        fs::Flock(ownership_fd, LOCK_UN);
        fs::CloseFile(ownership_fd);
        return false;
    }

    if (mdb_env_set_mapsize(
            env,
            static_cast<size_t>(
                1024ULL * 1024ULL * 1024ULL)) != 0) {
        mdb_env_close(env);
        fs::Flock(ownership_fd, LOCK_UN);
        fs::CloseFile(ownership_fd);
        return false;
    }

    const int rc =
        mdb_env_open(
            env,
            path.c_str(),
            0,
            0644);

    if (rc != 0) {
        mdb_env_close(env);
        fs::Flock(ownership_fd, LOCK_UN);
        fs::CloseFile(ownership_fd);
        return false;
    }

    MDB_txn* txn = nullptr;

    if (mdb_txn_begin(
            env,
            nullptr,
            0,
            &txn) != 0) {
        mdb_env_close(env);
        fs::Flock(ownership_fd, LOCK_UN);
        fs::CloseFile(ownership_fd);
        return false;
    }

    MDB_dbi blocks = 0;
    MDB_dbi metadata = 0;
    MDB_dbi undo = 0;

    if (mdb_dbi_open(
            txn,
            BLOCKS_DB,
            MDB_CREATE,
            &blocks) != 0 ||
        mdb_dbi_open(
            txn,
            METADATA_DB,
            MDB_CREATE,
            &metadata) != 0 ||
        mdb_dbi_open(
            txn,
            UNDO_DB,
            MDB_CREATE,
            &undo) != 0) {

        mdb_txn_abort(txn);
        mdb_env_close(env);
        fs::Flock(ownership_fd, LOCK_UN);
        fs::CloseFile(ownership_fd);
        return false;
    }

    if (mdb_txn_commit(txn) != 0) {
        mdb_env_close(env);
        fs::Flock(ownership_fd, LOCK_UN);
        fs::CloseFile(ownership_fd);
        return false;
    }

    env_ = env;
    blocks_dbi_ = blocks;
    metadata_dbi_ = metadata;
    undo_dbi_ = undo;
    ownership_fd_ = ownership_fd;

    MDB_txn* read_txn = nullptr;
    if (mdb_txn_begin(env_, nullptr, MDB_RDONLY, &read_txn) != 0) {
        Close();
        return false;
    }
    schema_ = ReadSchema(read_txn, metadata_dbi_);
    mdb_txn_abort(read_txn);

    return true;
}

void NodeDB::Close()
{
    if (env_ == nullptr) {
        return;
    }

    mdb_dbi_close(
        env_,
        blocks_dbi_);

    mdb_dbi_close(
        env_,
        metadata_dbi_);

    mdb_dbi_close(
        env_,
        undo_dbi_);

    mdb_env_close(env_);

    env_ = nullptr;
    blocks_dbi_ = 0;
    metadata_dbi_ = 0;
    undo_dbi_ = 0;
    schema_ = DatabaseSchema::Error;
    if (ownership_fd_ >= 0) {
        fs::Flock(ownership_fd_, LOCK_UN);
        fs::CloseFile(ownership_fd_);
        ownership_fd_ = -1;
    }
}

bool NodeDB::IsOpen() const
{
    return env_ != nullptr;
}

bool NodeDB::PutBlock(
    const BlockHash& hash,
    const Bytes& serialized_block)
{
    if (env_ == nullptr || schema_ != DatabaseSchema::Legacy ||
        serialized_block.empty() ||
        serialized_block.size() > MAX_BLOCK_SIZE) {
        return false;
    }

    MDB_txn* txn = nullptr;

    if (mdb_txn_begin(
            env_,
            nullptr,
            0,
            &txn) != 0) {
        return false;
    }

    MDB_val key;
    HashKey(hash, key);

    MDB_val value;

    value.mv_size =
        serialized_block.size();

    value.mv_data =
        const_cast<Byte*>(
            serialized_block.data());

    const int rc =
        mdb_put(
            txn,
            blocks_dbi_,
            &key,
            &value,
            0);

    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }

    if (value.mv_size == 0 ||
        value.mv_size > MAX_BLOCK_SIZE) {
        mdb_txn_abort(txn);
        return false;
    }

    return mdb_txn_commit(txn) == 0;
}

bool NodeDB::PutBlockAndUndo(
    const BlockHash& hash,
    const Bytes& serialized_block,
    const Bytes& serialized_undo)
{
    if (env_ == nullptr ||
        (schema_ != DatabaseSchema::Legacy &&
         schema_ != DatabaseSchema::StrictV1) ||
        serialized_block.empty() ||
        serialized_block.size() > MAX_BLOCK_SIZE ||
        serialized_undo.empty() ||
        serialized_undo.size() > MAX_SERIALIZED_UTXO_DELTA_SIZE) {
        return false;
    }
    MDB_txn* txn = nullptr;
    if (mdb_txn_begin(env_, nullptr, 0, &txn) != 0) {
        return false;
    }
    MDB_val key;
    HashKey(hash, key);
    if (!PutValue(txn, blocks_dbi_, key, serialized_block) ||
        !PutValue(txn, undo_dbi_, key, serialized_undo)) {
        mdb_txn_abort(txn);
        return false;
    }
    return mdb_txn_commit(txn) == 0;
}

DbReadResult NodeDB::GetUndo(
    const BlockHash& hash,
    Bytes& serialized_undo) const
{
    serialized_undo.clear();
    if (env_ == nullptr || read_failure_point_ ==
            testing::DbReadFailurePoint::UndoTransaction) {
        return DbReadResult::Error;
    }
    MDB_txn* txn = nullptr;
    if (mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn) != 0)
        return DbReadResult::Error;
    MDB_val key;
    HashKey(hash, key);
    MDB_val value{};
    const int rc = read_failure_point_ == testing::DbReadFailurePoint::UndoRead
        ? MDB_CORRUPTED : mdb_get(txn, undo_dbi_, &key, &value);
    if (rc == MDB_NOTFOUND) {
        mdb_txn_abort(txn);
        return DbReadResult::NotFound;
    }
    if (rc != 0 || value.mv_size == 0 ||
        value.mv_size > MAX_SERIALIZED_UTXO_DELTA_SIZE) {
        mdb_txn_abort(txn);
        return DbReadResult::Error;
    }
    serialized_undo.assign(
        static_cast<const Byte*>(value.mv_data),
        static_cast<const Byte*>(value.mv_data) + value.mv_size);
    mdb_txn_abort(txn);
    return DbReadResult::Found;
}

DbReadResult NodeDB::GetAllUndo(
    std::vector<std::pair<BlockHash, Bytes>>& undo) const
{
    undo.clear();
    if (env_ == nullptr || read_failure_point_ ==
            testing::DbReadFailurePoint::UndoTransaction)
        return DbReadResult::Error;
    MDB_txn* txn = nullptr;
    if (mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn) != 0)
        return DbReadResult::Error;
    MDB_cursor* cursor = nullptr;
    if (read_failure_point_ == testing::DbReadFailurePoint::UndoCursorOpen ||
        mdb_cursor_open(txn, undo_dbi_, &cursor) != 0) {
        mdb_txn_abort(txn);
        return DbReadResult::Error;
    }
    MDB_val key{};
    MDB_val value{};
    int rc = read_failure_point_ == testing::DbReadFailurePoint::UndoCursorRead
        ? MDB_CORRUPTED : mdb_cursor_get(cursor, &key, &value, MDB_FIRST);
    while (rc == 0) {
        if (key.mv_size != BlockHash{}.size() || value.mv_size == 0 ||
            value.mv_size > MAX_SERIALIZED_UTXO_DELTA_SIZE) {
            mdb_cursor_close(cursor);
            mdb_txn_abort(txn);
            undo.clear();
            return DbReadResult::Error;
        }
        BlockHash hash{};
        std::memcpy(hash.data(), key.mv_data, hash.size());
        Bytes bytes(static_cast<const Byte*>(value.mv_data),
                    static_cast<const Byte*>(value.mv_data) + value.mv_size);
        undo.emplace_back(hash, std::move(bytes));
        rc = mdb_cursor_get(cursor, &key, &value, MDB_NEXT);
    }
    mdb_cursor_close(cursor);
    mdb_txn_abort(txn);
    if (rc != MDB_NOTFOUND) {
        undo.clear();
        return DbReadResult::Error;
    }
    return undo.empty() ? DbReadResult::NotFound : DbReadResult::Found;
}

DatabaseSchema NodeDB::GetSchema() const
{
    if (env_ == nullptr || read_failure_point_ ==
            testing::DbReadFailurePoint::SchemaTransaction)
        return DatabaseSchema::Error;
    MDB_txn* txn = nullptr;
    if (mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn) != 0)
        return DatabaseSchema::Error;
    const DatabaseSchema result = read_failure_point_ ==
            testing::DbReadFailurePoint::SchemaRead
        ? DatabaseSchema::Error : ReadSchema(txn, metadata_dbi_);
    mdb_txn_abort(txn);
    return result;
}

bool NodeDB::InitializeStrictGenesis(
    const BlockHash& hash,
    const Bytes& serialized_block,
    const Bytes& serialized_undo)
{
    if (env_ == nullptr || schema_ != DatabaseSchema::Legacy ||
        serialized_block.empty() || serialized_block.size() > MAX_BLOCK_SIZE ||
        serialized_undo.empty() ||
        serialized_undo.size() > MAX_SERIALIZED_UTXO_DELTA_SIZE)
        return false;
    MDB_txn* txn = nullptr;
    if (mdb_txn_begin(env_, nullptr, 0, &txn) != 0) return false;
    if (ReadSchema(txn, metadata_dbi_) != DatabaseSchema::Legacy) {
        mdb_txn_abort(txn);
        return false;
    }
    for (MDB_dbi dbi : {blocks_dbi_, undo_dbi_}) {
        MDB_cursor* cursor = nullptr;
        MDB_val key{};
        MDB_val value{};
        if (mdb_cursor_open(txn, dbi, &cursor) != 0) {
            mdb_txn_abort(txn);
            return false;
        }
        const int rc = mdb_cursor_get(cursor, &key, &value, MDB_FIRST);
        mdb_cursor_close(cursor);
        if (rc != MDB_NOTFOUND) {
            mdb_txn_abort(txn);
            return false;
        }
    }
    MDB_val tip_key{std::strlen(TIP_KEY), const_cast<char*>(TIP_KEY)};
    MDB_val existing{};
    if (mdb_get(txn, metadata_dbi_, &tip_key, &existing) != MDB_NOTFOUND) {
        mdb_txn_abort(txn);
        return false;
    }
    MDB_val block_key;
    HashKey(hash, block_key);
    MDB_val tip_value{hash.size(), const_cast<std::uint8_t*>(hash.data())};
    if (!PutValue(txn, blocks_dbi_, block_key, serialized_block) ||
        !PutValue(txn, undo_dbi_, block_key, serialized_undo) ||
        mdb_put(txn, metadata_dbi_, &tip_key, &tip_value, 0) != 0 ||
        PutSchemaV1(txn, metadata_dbi_) != 0) {
        mdb_txn_abort(txn);
        return false;
    }
    if (mdb_txn_commit(txn) != 0) return false;
    schema_ = DatabaseSchema::StrictV1;
    return true;
}

DbMigrationResult NodeDB::MigrateLegacyToStrict(
    const std::vector<StrictBlockRecord>& records,
    const BlockHash& expected_tip)
{
    if (env_ == nullptr || schema_ != DatabaseSchema::Legacy || records.empty())
        return DbMigrationResult::Error;
    std::map<BlockHash, const StrictBlockRecord*> expected;
    for (const StrictBlockRecord& record : records) {
        if (record.block.empty() || record.block.size() > MAX_BLOCK_SIZE ||
            record.undo.empty() ||
            record.undo.size() > MAX_SERIALIZED_UTXO_DELTA_SIZE ||
            !expected.emplace(record.hash, &record).second)
            return DbMigrationResult::Error;
    }

    for (std::size_t begin = 0; begin < records.size();
         begin += migration_batch_records_) {
        MDB_txn* txn = nullptr;
        if (mdb_txn_begin(env_, nullptr, 0, &txn) != 0)
            return DbMigrationResult::Error;
        if (ReadSchema(txn, metadata_dbi_) != DatabaseSchema::Legacy) {
            mdb_txn_abort(txn);
            return DbMigrationResult::Error;
        }
        const std::size_t end = std::min(
            records.size(), begin + migration_batch_records_);
        std::size_t inserted = 0;
        for (std::size_t i = begin; i < end; ++i) {
            const StrictBlockRecord& record = records[i];
            MDB_val key;
            HashKey(record.hash, key);
            MDB_val value{};
            int rc = mdb_get(txn, blocks_dbi_, &key, &value);
            if (rc != 0 || value.mv_size != record.block.size() ||
                std::memcmp(value.mv_data, record.block.data(), value.mv_size) != 0) {
                mdb_txn_abort(txn);
                return DbMigrationResult::Error;
            }
            rc = mdb_get(txn, undo_dbi_, &key, &value);
            if (rc == 0) {
                if (value.mv_size != record.undo.size() ||
                    std::memcmp(value.mv_data, record.undo.data(), value.mv_size) != 0) {
                    mdb_txn_abort(txn);
                    return DbMigrationResult::Error;
                }
            } else if (rc == MDB_NOTFOUND) {
                MDB_val undo_value{record.undo.size(),
                    const_cast<Byte*>(record.undo.data())};
                rc = mdb_put(txn, undo_dbi_, &key, &undo_value, MDB_NOOVERWRITE);
                if (rc != 0) {
                    mdb_txn_abort(txn);
                    return rc == MDB_MAP_FULL ? DbMigrationResult::MapFull
                                              : DbMigrationResult::Error;
                }
                ++inserted;
                if (begin != 0 && inserted == 1 &&
                    migration_failure_point_ == testing::MigrationFailurePoint::
                        MapFullAfterFirstWriteInSecondBatch) {
                    mdb_txn_abort(txn);
                    return DbMigrationResult::MapFull;
                }
            } else {
                mdb_txn_abort(txn);
                return DbMigrationResult::Error;
            }
        }
        const int commit_rc = mdb_txn_commit(txn);
        if (commit_rc != 0)
            return commit_rc == MDB_MAP_FULL ? DbMigrationResult::MapFull
                                             : DbMigrationResult::Error;
        if (begin == 0 && migration_failure_point_ ==
                testing::MigrationFailurePoint::AfterFirstBatch)
            return DbMigrationResult::Error;
    }

    if (migration_failure_point_ == testing::MigrationFailurePoint::BeforeMarker)
        return DbMigrationResult::Error;
    if (migration_failure_point_ ==
            testing::MigrationFailurePoint::MapFullBeforeMarker)
        return DbMigrationResult::MapFull;

    MDB_txn* txn = nullptr;
    if (mdb_txn_begin(env_, nullptr, 0, &txn) != 0)
        return DbMigrationResult::Error;
    if (ReadSchema(txn, metadata_dbi_) != DatabaseSchema::Legacy) {
        mdb_txn_abort(txn);
        return DbMigrationResult::Error;
    }
    MDB_val tip_key{std::strlen(TIP_KEY), const_cast<char*>(TIP_KEY)};
    MDB_val tip_value{};
    if (mdb_get(txn, metadata_dbi_, &tip_key, &tip_value) != 0 ||
        tip_value.mv_size != expected_tip.size() ||
        std::memcmp(tip_value.mv_data, expected_tip.data(), expected_tip.size()) != 0) {
        mdb_txn_abort(txn);
        return DbMigrationResult::Error;
    }
    for (const auto& database :
         {std::pair<MDB_dbi, bool>{blocks_dbi_, true},
          std::pair<MDB_dbi, bool>{undo_dbi_, false}}) {
        MDB_cursor* cursor = nullptr;
        if (mdb_cursor_open(txn, database.first, &cursor) != 0) {
            mdb_txn_abort(txn);
            return DbMigrationResult::Error;
        }
        MDB_val key{};
        MDB_val value{};
        int rc = mdb_cursor_get(cursor, &key, &value, MDB_FIRST);
        std::size_t count = 0;
        while (rc == 0) {
            if (key.mv_size != BlockHash{}.size()) break;
            BlockHash hash{};
            std::memcpy(hash.data(), key.mv_data, hash.size());
            const auto found = expected.find(hash);
            if (found == expected.end()) break;
            const Bytes& bytes = database.second ? found->second->block
                                                 : found->second->undo;
            if (value.mv_size != bytes.size() ||
                std::memcmp(value.mv_data, bytes.data(), value.mv_size) != 0)
                break;
            ++count;
            rc = mdb_cursor_get(cursor, &key, &value, MDB_NEXT);
        }
        const bool valid = rc == MDB_NOTFOUND && count == expected.size();
        mdb_cursor_close(cursor);
        if (!valid) {
            mdb_txn_abort(txn);
            return DbMigrationResult::Error;
        }
    }
    const int marker_rc = PutSchemaV1(txn, metadata_dbi_);
    if (marker_rc != 0) {
        mdb_txn_abort(txn);
        return marker_rc == MDB_MAP_FULL ? DbMigrationResult::MapFull
                                         : DbMigrationResult::Error;
    }
    const int commit_rc = mdb_txn_commit(txn);
    if (commit_rc != 0)
        return commit_rc == MDB_MAP_FULL ? DbMigrationResult::MapFull
                                         : DbMigrationResult::Error;
    schema_ = DatabaseSchema::StrictV1;
    return DbMigrationResult::Success;
}

bool NodeDB::GetBlock(
    const BlockHash& hash,
    Bytes& serialized_block) const
{
    if (env_ == nullptr) {
        return false;
    }

    MDB_txn* txn = nullptr;

    if (mdb_txn_begin(
            env_,
            nullptr,
            MDB_RDONLY,
            &txn) != 0) {
        return false;
    }

    MDB_val key;
    HashKey(hash, key);

    MDB_val value;

    const int rc =
        mdb_get(
            txn,
            blocks_dbi_,
            &key,
            &value);

    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }

    if (value.mv_size == 0 ||
        value.mv_size > MAX_BLOCK_SIZE) {
        mdb_txn_abort(txn);
        return false;
    }

    serialized_block.assign(
        static_cast<const Byte*>(
            value.mv_data),
        static_cast<const Byte*>(
            value.mv_data) +
            value.mv_size);

    mdb_txn_abort(txn);

    return true;
}

bool NodeDB::HasBlock(
    const BlockHash& hash) const
{
    Bytes block;

    return GetBlock(
        hash,
        block);
}

bool NodeDB::GetAllBlocks(
    std::vector<
        std::pair<BlockHash, Bytes>>& blocks) const
{
    blocks.clear();

    if (env_ == nullptr) {
        return false;
    }

    MDB_txn* txn = nullptr;

    if (mdb_txn_begin(
            env_,
            nullptr,
            MDB_RDONLY,
            &txn) != 0) {
        return false;
    }

    MDB_cursor* cursor = nullptr;

    if (mdb_cursor_open(
            txn,
            blocks_dbi_,
            &cursor) != 0) {
        mdb_txn_abort(txn);
        return false;
    }

    MDB_val key{};
    MDB_val value{};

    int rc =
        mdb_cursor_get(
            cursor,
            &key,
            &value,
            MDB_FIRST);

    while (rc == 0) {

        if (key.mv_size !=
                BlockHash{}.size() ||
            value.mv_size == 0 ||
            value.mv_size > MAX_BLOCK_SIZE) {
            mdb_cursor_close(cursor);
            mdb_txn_abort(txn);
            blocks.clear();
            return false;
        }

        BlockHash hash{};

        std::memcpy(
            hash.data(),
            key.mv_data,
            hash.size());

        Bytes serialized;

        serialized.assign(
            static_cast<const Byte*>(
                value.mv_data),
            static_cast<const Byte*>(
                value.mv_data) +
                value.mv_size);

        blocks.emplace_back(
            hash,
            std::move(serialized));

        rc =
            mdb_cursor_get(
                cursor,
                &key,
                &value,
                MDB_NEXT);
    }

    mdb_cursor_close(cursor);
    mdb_txn_abort(txn);

    if (rc != MDB_NOTFOUND) {
        blocks.clear();
        return false;
    }

    return true;
}

DbReadResult NodeDB::HasAnyBlocks() const
{
    if (env_ == nullptr ||
        read_failure_point_ ==
            testing::DbReadFailurePoint::BlocksTransaction) {
        return DbReadResult::Error;
    }

    MDB_txn* txn = nullptr;

    if (mdb_txn_begin(
            env_,
            nullptr,
            MDB_RDONLY,
            &txn) != 0) {
        return DbReadResult::Error;
    }

    MDB_cursor* cursor = nullptr;

    if (read_failure_point_ ==
            testing::DbReadFailurePoint::BlocksCursorOpen ||
        mdb_cursor_open(
            txn,
            blocks_dbi_,
            &cursor) != 0) {
        mdb_txn_abort(txn);
        return DbReadResult::Error;
    }

    MDB_val key{};
    MDB_val value{};

    const int rc = read_failure_point_ ==
            testing::DbReadFailurePoint::BlocksCursorRead
        ? MDB_CORRUPTED
        : mdb_cursor_get(
              cursor,
              &key,
              &value,
              MDB_FIRST);

    DbReadResult result = DbReadResult::Error;
    if (rc == 0) {
        if (key.mv_size != BlockHash{}.size() ||
            value.mv_size == 0 ||
            value.mv_size > MAX_BLOCK_SIZE) {
            result = DbReadResult::Error;
        } else {
            result = DbReadResult::Found;
        }
    } else if (rc == MDB_NOTFOUND) {
        result = DbReadResult::NotFound;
    }

    mdb_cursor_close(cursor);
    mdb_txn_abort(txn);

    return result;
}

bool NodeDB::PutBlockAndTip(
    const BlockHash& hash,
    const Bytes& serialized_block)
{
    if (env_ == nullptr || schema_ != DatabaseSchema::Legacy ||
        serialized_block.empty() ||
        serialized_block.size() > MAX_BLOCK_SIZE) {
        return false;
    }

    MDB_txn* txn = nullptr;

    if (mdb_txn_begin(
            env_,
            nullptr,
            0,
            &txn) != 0) {
        return false;
    }

    /*
     * Persist the block.
     */
    MDB_val block_key;
    HashKey(hash, block_key);

    MDB_val block_value;

    block_value.mv_size =
        serialized_block.size();

    block_value.mv_data =
        const_cast<Byte*>(
            serialized_block.data());

    int rc =
        mdb_put(
            txn,
            blocks_dbi_,
            &block_key,
            &block_value,
            0);

    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }

    /*
     * Persist the active tip in the same transaction.
     */
    MDB_val tip_key;

    tip_key.mv_size =
        std::strlen(TIP_KEY);

    tip_key.mv_data =
        const_cast<char*>(
            TIP_KEY);

    MDB_val tip_value;

    tip_value.mv_size =
        hash.size();

    tip_value.mv_data =
        const_cast<std::uint8_t*>(
            hash.data());

    rc =
        mdb_put(
            txn,
            metadata_dbi_,
            &tip_key,
            &tip_value,
            0);

    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }

    return mdb_txn_commit(txn) == 0;
}

bool NodeDB::PutBlockUndoAndTip(
    const BlockHash& hash,
    const Bytes& serialized_block,
    const Bytes& serialized_undo)
{
    if (env_ == nullptr ||
        (schema_ != DatabaseSchema::Legacy &&
         schema_ != DatabaseSchema::StrictV1) ||
        serialized_block.empty() ||
        serialized_block.size() > MAX_BLOCK_SIZE ||
        serialized_undo.empty() ||
        serialized_undo.size() > MAX_SERIALIZED_UTXO_DELTA_SIZE) {
        return false;
    }
    MDB_txn* txn = nullptr;
    if (mdb_txn_begin(env_, nullptr, 0, &txn) != 0) return false;

    MDB_val block_key;
    HashKey(hash, block_key);
    if (!PutValue(txn, blocks_dbi_, block_key, serialized_block) ||
        !PutValue(txn, undo_dbi_, block_key, serialized_undo)) {
        mdb_txn_abort(txn);
        return false;
    }

    MDB_val tip_key;
    tip_key.mv_size = std::strlen(TIP_KEY);
    tip_key.mv_data = const_cast<char*>(TIP_KEY);
    MDB_val tip_value;
    tip_value.mv_size = hash.size();
    tip_value.mv_data = const_cast<std::uint8_t*>(hash.data());
    if (mdb_put(txn, metadata_dbi_, &tip_key, &tip_value, 0) != 0) {
        mdb_txn_abort(txn);
        return false;
    }
    return mdb_txn_commit(txn) == 0;
}

bool NodeDB::PutTip(
    const BlockHash& hash)
{
    if (env_ == nullptr ||
        (schema_ != DatabaseSchema::Legacy &&
         schema_ != DatabaseSchema::StrictV1)) {
        return false;
    }

    MDB_txn* txn = nullptr;

    if (mdb_txn_begin(
            env_,
            nullptr,
            0,
            &txn) != 0) {
        return false;
    }

    MDB_val key;

    key.mv_size =
        std::strlen(TIP_KEY);

    key.mv_data =
        const_cast<char*>(
            TIP_KEY);

    MDB_val value;

    value.mv_size =
        hash.size();

    value.mv_data =
        const_cast<std::uint8_t*>(
            hash.data());

    const int rc =
        mdb_put(
            txn,
            metadata_dbi_,
            &key,
            &value,
            0);

    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }

    return mdb_txn_commit(txn) == 0;
}

DbReadResult NodeDB::GetTip(
    BlockHash& hash) const
{
    if (env_ == nullptr ||
        read_failure_point_ ==
            testing::DbReadFailurePoint::TipTransaction) {
        return DbReadResult::Error;
    }

    MDB_txn* txn = nullptr;

    if (mdb_txn_begin(
            env_,
            nullptr,
            MDB_RDONLY,
            &txn) != 0) {
        return DbReadResult::Error;
    }

    MDB_val key;

    key.mv_size =
        std::strlen(TIP_KEY);

    key.mv_data =
        const_cast<char*>(
            TIP_KEY);

    MDB_val value;

    const int rc = read_failure_point_ ==
            testing::DbReadFailurePoint::TipRead
        ? MDB_CORRUPTED
        : mdb_get(
              txn,
              metadata_dbi_,
              &key,
              &value);

    if (rc == MDB_NOTFOUND) {
        mdb_txn_abort(txn);
        return DbReadResult::NotFound;
    }
    if (rc != 0 || value.mv_size != hash.size()) {
        mdb_txn_abort(txn);
        return DbReadResult::Error;
    }

    std::memcpy(
        hash.data(),
        value.mv_data,
        hash.size());

    mdb_txn_abort(txn);

    return DbReadResult::Found;
}

void NodeDB::SetReadFailurePointForTesting(
    testing::DbReadFailurePoint point) noexcept
{
    read_failure_point_ = point;
}

void NodeDB::SetMigrationFailurePointForTesting(
    testing::MigrationFailurePoint point) noexcept
{
    migration_failure_point_ = point;
}

void NodeDB::SetMigrationBatchRecordsForTesting(
    std::size_t records) noexcept
{
    if (records != 0) migration_batch_records_ = records;
}

} // namespace q512
