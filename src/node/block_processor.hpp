#pragma once

#include "chain/chain.hpp"
#include "node/db.hpp"
#include "node/mempool.hpp"

namespace q512 {

enum class BlockProcessingResult
{
    Accepted,
    AlreadyKnown,
    UnknownParent,
    Rejected,
    PersistenceFailed
};

BlockProcessingResult AcceptAndPersistBlock(
    NodeDB& db,
    ChainState& chain,
    const Block& block);

BlockProcessingResult AcceptAndPersistBlock(
    NodeDB& db,
    ChainState& chain,
    const Block& block,
    std::uint64_t current_time);

BlockProcessingResult AcceptAndPersistBlock(
    NodeDB& db,
    ChainState& chain,
    Mempool& mempool,
    const Block& block);

BlockProcessingResult AcceptAndPersistBlock(
    NodeDB& db,
    ChainState& chain,
    Mempool& mempool,
    const Block& block,
    std::uint64_t current_time);

bool RecoverPersistedChain(
    NodeDB& db,
    const ChainParams& params,
    const BlockHash& stored_tip,
    ChainState& chain);

DbMigrationResult MigrateLegacyDatabase(
    NodeDB& db,
    const ChainParams& params,
    const BlockHash& stored_tip,
    ChainState& chain);

} // namespace q512
