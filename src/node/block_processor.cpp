#include "node/block_processor.hpp"

#include "chain/block.hpp"
#include "core/serialize.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <optional>

namespace q512 {

namespace {

BlockProcessingResult AcceptAndPersistBlockInternal(
    NodeDB& db,
    ChainState& chain,
    Mempool* mempool,
    const Block& block,
    std::optional<std::uint64_t> current_time)
{
    const BlockHash hash =
        BlockHashOf(block);

    if (chain.HasBlock(hash)) {
        return BlockProcessingResult::AlreadyKnown;
    }

    PreparedBlock prepared;
    const auto prepared_result = chain.PrepareBlock(
        block,
        current_time,
        prepared);
    if (!prepared_result) {
        if (prepared_result.reason == RejectReason::MissingParent) {
            return BlockProcessingResult::UnknownParent;
        }
        if (prepared_result.reason == RejectReason::DuplicateBlock) {
            return BlockProcessingResult::AlreadyKnown;
        }
        return BlockProcessingResult::Rejected;
    }

    std::vector<Block> disconnected_blocks;
    std::vector<Block> newly_active_blocks;
    bool mempool_transition_available = true;
    if (mempool != nullptr && prepared.becomes_active) {
        try {
            disconnected_blocks.reserve(prepared.disconnect.size());
            for (auto current = prepared.disconnect.rbegin();
                 current != prepared.disconnect.rend(); ++current) {
                Bytes serialized_disconnected;
                Block disconnected_block;
                if (!db.GetBlock(*current, serialized_disconnected) ||
                    !DeserializeBlock(
                        serialized_disconnected, disconnected_block) ||
                    BlockHashOf(disconnected_block) != *current) {
                    mempool_transition_available = false;
                    break;
                }
                disconnected_blocks.push_back(
                    std::move(disconnected_block));
            }

            if (mempool_transition_available) {
                newly_active_blocks.reserve(prepared.connect.size() + 1);
                for (const BlockHash& connected_hash : prepared.connect) {
                    Bytes connected_serialized;
                    Block connected_block;
                    if (!db.GetBlock(connected_hash, connected_serialized) ||
                        !DeserializeBlock(
                            connected_serialized, connected_block) ||
                        BlockHashOf(connected_block) != connected_hash) {
                        mempool_transition_available = false;
                        break;
                    }
                    newly_active_blocks.push_back(
                        std::move(connected_block));
                }
            }
            if (mempool_transition_available) {
                newly_active_blocks.push_back(block);
            }
        }
        catch (...) {
            /* Chain acceptance remains authoritative if policy bookkeeping
             * cannot allocate its optional transition snapshot. */
            disconnected_blocks.clear();
            newly_active_blocks.clear();
            mempool_transition_available = false;
        }
    }

    const Bytes serialized =
        SerializeBlock(block);

    Bytes serialized_undo;
    if (!SerializeUtxoDelta(
            prepared.index.undo,
            serialized_undo)) {
        return BlockProcessingResult::Rejected;
    }

    /*
     * Stage the already-validated delta while the caller's chain lock is
     * held. A failed LMDB transaction is followed by an exact inverse delta;
     * no full ChainState copy or duplicate consensus path is involved.
     */
    if (!chain.StagePreparedBlock(prepared)) {
        return BlockProcessingResult::Rejected;
    }

    /*
     * Always persist the newly accepted block first.
     *
     * Side-chain blocks are retained so that they can later become
     * active if they accumulate more work.
     */
    if (prepared.becomes_active) {
        /*
         * The accepted block became the active tip.
         *
         * Persist block + new tip atomically.
         */
        if (!db.PutBlockUndoAndTip(
                hash,
                serialized,
                serialized_undo)) {
            chain.RollbackPreparedBlock(prepared);
            return BlockProcessingResult::PersistenceFailed;
        }
    }
    else if (!db.PutBlockAndUndo(
                 hash, serialized, serialized_undo)) {
        chain.RollbackPreparedBlock(prepared);
        return BlockProcessingResult::PersistenceFailed;
    }

    chain.FinalizePreparedBlock(prepared);

    if (mempool != nullptr && prepared.becomes_active) {
        if (!mempool_transition_available) {
            mempool->Clear();
        }
        else if (disconnected_blocks.empty()) {
            if (!mempool->RemoveForActiveBlocks(newly_active_blocks)) {
                mempool->Clear();
            }
        }
        else {
            static_cast<void>(mempool->ReconcileAfterReorg(
                chain, disconnected_blocks, newly_active_blocks));
        }
    }

    return BlockProcessingResult::Accepted;
}

} // namespace

BlockProcessingResult AcceptAndPersistBlock(
    NodeDB& db,
    ChainState& chain,
    const Block& block)
{
    return AcceptAndPersistBlockInternal(
        db, chain, nullptr, block, std::nullopt);
}

BlockProcessingResult AcceptAndPersistBlock(
    NodeDB& db,
    ChainState& chain,
    const Block& block,
    std::uint64_t current_time)
{
    return AcceptAndPersistBlockInternal(
        db, chain, nullptr, block, current_time);
}

BlockProcessingResult AcceptAndPersistBlock(
    NodeDB& db,
    ChainState& chain,
    Mempool& mempool,
    const Block& block)
{
    return AcceptAndPersistBlockInternal(
        db, chain, &mempool, block, std::nullopt);
}

BlockProcessingResult AcceptAndPersistBlock(
    NodeDB& db,
    ChainState& chain,
    Mempool& mempool,
    const Block& block,
    std::uint64_t current_time)
{
    return AcceptAndPersistBlockInternal(
        db, chain, &mempool, block, current_time);
}


bool RecoverPersistedChain(
    NodeDB& db,
    const ChainParams& params,
    const BlockHash& stored_tip,
    ChainState& chain)
{
    std::vector<
        std::pair<BlockHash, Block>> persisted;

    std::vector<
        std::pair<BlockHash, Bytes>> raw_blocks;

    if (!db.GetAllBlocks(raw_blocks)) {
        return false;
    }

    if (raw_blocks.empty()) {
        return false;
    }

    /*
     * Decode and cryptographically identify every persisted block.
     * The database key is never trusted over the serialized block.
     */
    for (const auto& entry : raw_blocks) {
        const BlockHash& stored_hash = entry.first;
        const Bytes& serialized = entry.second;

        Block block;

        if (!DeserializeBlock(
                serialized,
                block)) {
            return false;
        }

        const BlockHash actual_hash =
            BlockHashOf(block);

        if (actual_hash != stored_hash) {
            return false;
        }

        persisted.emplace_back(
            stored_hash,
            std::move(block));
    }

    ChainState recovered(params);
    if (!recovered.RecoverFromBlocks(persisted, stored_tip)) {
        return false;
    }

    const DatabaseSchema schema = db.GetSchema();
    if (schema != DatabaseSchema::Legacy && schema != DatabaseSchema::StrictV1)
        return false;

    std::map<BlockHash, Bytes> expected_undo;
    for (const auto& entry : persisted) {
        Bytes expected;
        Bytes stored;
        if (!recovered.GetUndoData(entry.first, expected)) {
            return false;
        }
        expected_undo.emplace(entry.first, expected);
        const DbReadResult undo_result = db.GetUndo(entry.first, stored);
        if (undo_result == DbReadResult::Found && stored != expected) {
            return false;
        }
        if (undo_result == DbReadResult::Error ||
            (schema == DatabaseSchema::StrictV1 &&
             undo_result == DbReadResult::NotFound)) return false;
    }

    std::vector<std::pair<BlockHash, Bytes>> all_undo;
    const DbReadResult all_undo_result = db.GetAllUndo(all_undo);
    if (all_undo_result == DbReadResult::Error) return false;
    for (const auto& [hash, stored] : all_undo) {
        const auto expected = expected_undo.find(hash);
        if (expected == expected_undo.end() || expected->second != stored)
            return false;
    }
    if (schema == DatabaseSchema::StrictV1 &&
        (all_undo_result != DbReadResult::Found ||
         all_undo.size() != expected_undo.size())) return false;

    chain = std::move(recovered);
    return true;
}

DbMigrationResult MigrateLegacyDatabase(
    NodeDB& db,
    const ChainParams& params,
    const BlockHash& stored_tip,
    ChainState& chain)
{
    if (db.GetSchema() != DatabaseSchema::Legacy)
        return DbMigrationResult::Error;
    ChainState recovered(params);
    if (!RecoverPersistedChain(db, params, stored_tip, recovered))
        return DbMigrationResult::Error;
    std::vector<std::pair<BlockHash, Bytes>> raw_blocks;
    if (!db.GetAllBlocks(raw_blocks)) return DbMigrationResult::Error;
    std::vector<StrictBlockRecord> records;
    records.reserve(raw_blocks.size());
    for (auto& [hash, block] : raw_blocks) {
        StrictBlockRecord record;
        record.hash = hash;
        record.block = std::move(block);
        if (!recovered.GetUndoData(hash, record.undo))
            return DbMigrationResult::Error;
        records.push_back(std::move(record));
    }
    const DbMigrationResult result =
        db.MigrateLegacyToStrict(records, stored_tip);
    if (result == DbMigrationResult::Success)
        chain = std::move(recovered);
    return result;
}

} // namespace q512
