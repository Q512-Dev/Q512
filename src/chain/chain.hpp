#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include <boost/multiprecision/cpp_int.hpp>

#include "chain/block.hpp"
#include "chain/checkpoints.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/utxo.hpp"

namespace q512 {

using ChainWork = boost::multiprecision::cpp_int;

/*
 * Spendable scripts are fixed at 32 bytes, so a delta entry is less than
 * three times the corresponding minimum input/output wire contribution.
 * Eight block sizes leaves conservative room for both spent and created
 * entries plus height/coinbase metadata without making this a consensus cap.
 */
inline constexpr std::size_t MAX_SERIALIZED_UTXO_DELTA_SIZE =
    8 * MAX_BLOCK_SIZE;

/* Reversible UTXO changes made by one block. */
struct UtxoDelta
{
    UtxoSet spent{};
    UtxoSet created{};
};

struct BlockIndex
{
    BlockHeader header{};
    BlockHash previous{};
    std::uint64_t height{0};
    ChainWork chain_work{0};
    UtxoDelta undo{};
};

/* Coherent immutable inputs for constructing the next block candidate. */
struct NextBlockSnapshot
{
    BlockHash tip_hash{};
    std::uint64_t current_height{0};
    std::uint64_t next_height{0};
    std::uint64_t tip_timestamp{0};
    std::uint64_t median_time_past{0};
    std::uint64_t minimum_timestamp{0};
    std::uint32_t next_bits{0};
    ChainParams params{};
};

struct OwnedUtxo
{
    OutPoint outpoint{};
    UtxoEntry entry{};
    bool spendable{false};
};

/*
 * Allocation-complete, reversible application of one UTXO delta.
 * All map nodes in additions/expected_removed are copied before the active
 * view is touched. Apply/revert then transfer existing node handles only.
 */
struct PreparedUtxoTransition
{
    UtxoSet expected_removed{};
    UtxoSet additions{};
    UtxoSet removed_nodes{};
    std::vector<OutPoint> added_points{};
    bool applied{false};
};

struct PreparedBlock
{
    BlockHash hash{};
    BlockIndex index{};
    std::vector<BlockHash> disconnect{};
    std::vector<BlockHash> connect{};
    std::vector<PreparedUtxoTransition> utxo_transitions{};
    std::uint64_t fork_height{0};
    bool becomes_active{false};
    bool staged{false};
};

class ChainState
{
public:
    explicit ChainState(
        const ChainParams& params = MainnetParams());

    bool InitializeGenesis(const Block& genesis);
    bool AddBlock(const Block& block);
    bool AddBlock(const Block& block, std::uint64_t current_time);

    ValidationResult AddBlockDetailed(
        const Block& block,
        std::optional<std::uint64_t> current_time = std::nullopt);

    ValidationResult PrepareBlock(
        const Block& block,
        std::optional<std::uint64_t> current_time,
        PreparedBlock& prepared);

    /* The owner must keep external ChainState synchronization held. */
    bool StagePreparedBlock(PreparedBlock& prepared);
    void RollbackPreparedBlock(PreparedBlock& prepared) noexcept;
    void FinalizePreparedBlock(PreparedBlock& prepared) noexcept;

    bool RecoverFromBlocks(
        const std::vector<std::pair<BlockHash, Block>>& blocks,
        const BlockHash& stored_tip);

    bool HasTip() const;
    bool HasBlock(const BlockHash& hash) const;
    bool GetBlockHeader(const BlockHash& hash, BlockHeader& header) const;
    std::uint64_t Height() const;
    const BlockHash& Tip() const;
    const BlockHeader& TipHeader() const;
    ChainWork TipWork() const;
    const ChainParams& Params() const;

    /*
     * Checkpoints (see chain/checkpoints.hpp). The constructor installs the
     * built-in table for the chain; tests may replace it. Configure before
     * the chain is used; these are not synchronised with block processing.
     */
    const CheckpointTable& Checkpoints() const noexcept { return checkpoints_; }
    void SetCheckpoints(CheckpointTable table) { checkpoints_ = std::move(table); }

    /*
     * Optional fast sync, DEFAULT OFF: skip ML-DSA signature verification
     * for blocks at or below the last checkpoint. Everything else (RandomX
     * PoW, merkle root, amounts, UTXO rules, difficulty, time) still runs.
     */
    void SetCheckpointSkipSignatures(bool enabled) noexcept { checkpoint_skip_sigs_ = enabled; }
    bool CheckpointSkipSignatures() const noexcept { return checkpoint_skip_sigs_; }
    /*
     * Header-level checkpoint rule for a run of consecutive headers whose
     * first header sits at base_height + 1 (hashes are the header hashes, in
     * order). Returns true when they must be refused: one conflicts with a
     * checkpoint, or one differs from the active chain at or below the last
     * checkpoint the active chain has reached. The owner must keep external
     * synchronization held.
     */
    bool HeadersViolateCheckpoints(
        std::uint64_t base_height,
        const std::vector<BlockHash>& header_hashes) const;
    /* True when a block at this height would skip signature checks. */
    bool SkipsSignaturesAt(std::uint64_t height) const noexcept
    {
        return checkpoint_skip_sigs_ && checkpoints_.CoversHeight(height);
    }

    /* The owner must keep external ChainState synchronization held. */
    bool GetNextBlockSnapshot(NextBlockSnapshot& snapshot) const;

    /*
     * Validate inputs and the declared fee against the active UTXO view at
     * the next height. The owner must keep external synchronization held.
     */
    ValidationResult ValidateTransactionAgainstActiveUtxos(
        const Transaction& transaction,
        std::uint64_t& fee) const;

    bool GetActiveBlockHash(std::uint64_t height, BlockHash& hash) const;
    bool GetActiveBlockHeight(const BlockHash& hash, std::uint64_t& height) const;
    /* Height of any indexed block, active or side chain (read-only). */
    bool GetIndexedBlockHeight(const BlockHash& hash, std::uint64_t& height) const;
    bool GetMedianTimePast(const BlockHash& parent, std::uint64_t& median_time) const;
    bool GetUtxoEntry(
        const BlockHash& at_block,
        const OutPoint& outpoint,
        UtxoEntry& entry) const;
    bool GetOwnedUtxos(
        const Bytes& ownership_commitment,
        std::size_t maximum,
        std::vector<OwnedUtxo>& outputs) const;
    bool GetUndoData(const BlockHash& hash, Bytes& serialized) const;

    std::size_t ActiveUtxoCount() const noexcept;

    /* v1.0.3 builder RPC: read-only views over the in-memory active UTXO set.
       Caller holds the external chain lock. */
    struct AddressBalance
    {
        Bytes commitment;          /* output script (owner commitment) */
        std::uint64_t balance{0};
        std::size_t utxo_count{0};
    };
    bool GetAddressBalance(
        const Bytes& ownership_commitment,
        std::uint64_t& balance,
        std::size_t& utxo_count,
        std::size_t list_maximum,
        std::vector<OwnedUtxo>& outputs) const;
    void GetAddressBalances(std::vector<AddressBalance>& balances) const;
    std::size_t UndoEntryCount() const noexcept;
    std::size_t BlockIndexCount() const noexcept;

private:
    const BlockIndex* FindIndex(const BlockHash& hash) const;

    ValidationResult ValidateBlockAgainstView(
        const Block& block,
        const BlockIndex& parent,
        std::optional<std::uint64_t> current_time,
        UtxoSet& view,
        BlockIndex& index,
        bool enforce_checkpoints = true) const;

    bool BuildTransition(
        const BlockHash& from,
        const BlockHash& to,
        std::vector<BlockHash>& disconnect,
        std::vector<BlockHash>& connect,
        std::uint64_t& fork_height) const;
    bool ConnectDelta(const UtxoDelta& delta, UtxoSet& view) const;
    bool DisconnectDelta(const UtxoDelta& delta, UtxoSet& view) const;

    ChainParams params_{};
    std::map<BlockHash, BlockIndex> blocks_{};
    std::vector<BlockHash> active_chain_{};
    UtxoSet active_utxos_{};
    CheckpointTable checkpoints_{};
    bool checkpoint_skip_sigs_{false};
    BlockHash tip_hash_{};
    bool initialized_{false};
};

bool SerializeUtxoDelta(const UtxoDelta& delta, Bytes& serialized);
bool DeserializeUtxoDelta(const Bytes& serialized, UtxoDelta& delta);

namespace testing {

enum class UtxoFailurePoint
{
    None,
    DeltaRecord,
    ConnectPreparation,
    DisconnectPreparation
};

void SetUtxoFailurePoint(UtxoFailurePoint point) noexcept;

} // namespace testing

} // namespace q512
