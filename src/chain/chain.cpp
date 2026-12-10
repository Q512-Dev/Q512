#include "chain/chain.hpp"

#include "consensus/consensus.hpp"
#include "consensus/pow.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/transaction_crypto.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <new>
#include <set>

namespace q512 {

namespace {

constexpr Byte UTXO_DELTA_VERSION = 1;
constexpr std::size_t MIN_SERIALIZED_UTXO_ENTRY = 57;

std::atomic<testing::UtxoFailurePoint> forced_utxo_failure{
    testing::UtxoFailurePoint::None};

std::uint64_t CurrentUnixTime()
{
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    return seconds < 0 ? 0 : static_cast<std::uint64_t>(seconds);
}

void MaybeFailUtxo(testing::UtxoFailurePoint point)
{
    auto expected = point;
    if (forced_utxo_failure.compare_exchange_strong(
            expected,
            testing::UtxoFailurePoint::None,
            std::memory_order_relaxed)) {
        throw std::bad_alloc();
    }
}

void WriteU32(Bytes& out, std::uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) {
        out.push_back(static_cast<Byte>((value >> (8 * i)) & 0xff));
    }
}

void WriteU64(Bytes& out, std::uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i) {
        out.push_back(static_cast<Byte>((value >> (8 * i)) & 0xff));
    }
}

bool ReadU32(const Bytes& in, std::size_t& offset, std::uint32_t& value)
{
    if (offset > in.size() || in.size() - offset < 4) {
        return false;
    }
    value = 0;
    for (unsigned i = 0; i < 4; ++i) {
        value |= static_cast<std::uint32_t>(in[offset++]) << (8 * i);
    }
    return true;
}

bool ReadU64(const Bytes& in, std::size_t& offset, std::uint64_t& value)
{
    if (offset > in.size() || in.size() - offset < 8) {
        return false;
    }
    value = 0;
    for (unsigned i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(in[offset++]) << (8 * i);
    }
    return true;
}

bool SameEntry(const UtxoEntry& lhs, const UtxoEntry& rhs)
{
    return lhs.output.value == rhs.output.value &&
        lhs.output.script == rhs.output.script &&
        lhs.originating_height == rhs.originating_height &&
        lhs.coinbase == rhs.coinbase;
}

PreparedUtxoTransition PrepareUtxoTransition(
    const UtxoDelta& delta,
    bool connect)
{
    PreparedUtxoTransition prepared;
    prepared.expected_removed = connect ? delta.spent : delta.created;
    prepared.additions = connect ? delta.created : delta.spent;
    prepared.added_points.reserve(prepared.additions.size());
    for (const auto& [point, unused] : prepared.additions) {
        (void)unused;
        prepared.added_points.push_back(point);
    }
    MaybeFailUtxo(
        connect
            ? testing::UtxoFailurePoint::ConnectPreparation
            : testing::UtxoFailurePoint::DisconnectPreparation);
    return prepared;
}

bool ApplyUtxoTransition(
    PreparedUtxoTransition& prepared,
    UtxoSet& view)
{
    if (prepared.applied) return false;

    for (const auto& [point, expected] : prepared.expected_removed) {
        const auto it = view.find(point);
        if (it == view.end() || !SameEntry(it->second, expected)) {
            return false;
        }
    }
    for (const auto& point : prepared.added_points) {
        if (prepared.expected_removed.find(point) ==
                prepared.expected_removed.end() &&
            view.find(point) != view.end()) {
            return false;
        }
    }

    /* Validation above makes this a node-transfer-only commit phase. */
    for (const auto& [point, unused] : prepared.expected_removed) {
        (void)unused;
        auto node = view.extract(point);
        prepared.removed_nodes.insert(std::move(node));
    }
    while (!prepared.additions.empty()) {
        auto node = prepared.additions.extract(prepared.additions.begin());
        view.insert(std::move(node));
    }
    prepared.applied = true;
    return true;
}

void RevertUtxoTransition(
    PreparedUtxoTransition& prepared,
    UtxoSet& view) noexcept
{
    if (!prepared.applied) return;

    for (const auto& point : prepared.added_points) {
        static_cast<void>(view.extract(point));
    }
    while (!prepared.removed_nodes.empty()) {
        auto node = prepared.removed_nodes.extract(
            prepared.removed_nodes.begin());
        view.insert(std::move(node));
    }
    prepared.applied = false;
}

void RevertUtxoTransitions(
    std::vector<PreparedUtxoTransition>& transitions,
    UtxoSet& view) noexcept
{
    for (auto it = transitions.rbegin(); it != transitions.rend(); ++it) {
        RevertUtxoTransition(*it, view);
    }
}

void RollbackValidationDelta(
    const UtxoDelta& delta,
    UtxoSet& removed_inputs,
    UtxoSet& view) noexcept
{
    for (const auto& [point, unused] : delta.created) {
        (void)unused;
        static_cast<void>(view.extract(point));
    }
    while (!removed_inputs.empty()) {
        auto node = removed_inputs.extract(removed_inputs.begin());
        view.insert(std::move(node));
    }
}

bool RecordCreatedEntry(
    const OutPoint& point,
    UtxoEntry entry,
    UtxoDelta& delta,
    UtxoSet& view)
{
    const auto [undo_it, undo_inserted] =
        delta.created.emplace(point, entry);
    if (!undo_inserted) return false;

    try {
        MaybeFailUtxo(testing::UtxoFailurePoint::DeltaRecord);
        if (!view.emplace(point, std::move(entry)).second) {
            delta.created.erase(undo_it);
            return false;
        }
    }
    catch (...) {
        delta.created.erase(undo_it);
        throw;
    }
    return true;
}

bool WriteEntry(Bytes& out, const OutPoint& point, const UtxoEntry& entry)
{
    if (entry.output.script.size() > MAX_BLOCK_SIZE ||
        entry.output.value < 0 ||
        out.size() > MAX_SERIALIZED_UTXO_DELTA_SIZE - MIN_SERIALIZED_UTXO_ENTRY -
            entry.output.script.size()) {
        return false;
    }
    out.insert(out.end(), point.txid.begin(), point.txid.end());
    WriteU32(out, point.index);
    WriteU64(out, static_cast<std::uint64_t>(entry.output.value));
    WriteU32(out, static_cast<std::uint32_t>(entry.output.script.size()));
    out.insert(out.end(), entry.output.script.begin(), entry.output.script.end());
    WriteU64(out, entry.originating_height);
    out.push_back(entry.coinbase ? 1 : 0);
    return true;
}

bool ReadEntries(
    const Bytes& in,
    std::size_t& offset,
    std::uint32_t count,
    UtxoSet& entries)
{
    const std::size_t maximum_count =
        MAX_SERIALIZED_UTXO_DELTA_SIZE / MIN_SERIALIZED_UTXO_ENTRY;
    if (count > maximum_count) {
        return false;
    }

    for (std::uint32_t i = 0; i < count; ++i) {
        if (offset > in.size() || in.size() - offset < 32) {
            return false;
        }
        OutPoint point;
        std::copy_n(in.begin() + static_cast<std::ptrdiff_t>(offset),
                    point.txid.size(), point.txid.begin());
        offset += point.txid.size();

        std::uint32_t script_size = 0;
        std::uint64_t value = 0;
        UtxoEntry entry;
        if (!ReadU32(in, offset, point.index) ||
            !ReadU64(in, offset, value) ||
            value > static_cast<std::uint64_t>(MAX_MONEY) ||
            !ReadU32(in, offset, script_size) ||
            script_size > MAX_BLOCK_SIZE ||
            offset > in.size() || script_size > in.size() - offset) {
            return false;
        }
        entry.output.value = static_cast<Amount>(value);
        entry.output.script.assign(
            in.begin() + static_cast<std::ptrdiff_t>(offset),
            in.begin() + static_cast<std::ptrdiff_t>(offset + script_size));
        offset += script_size;
        if (!ReadU64(in, offset, entry.originating_height) ||
            offset >= in.size() || in[offset] > 1) {
            return false;
        }
        entry.coinbase = in[offset++] == 1;
        if (!entries.emplace(point, std::move(entry)).second) {
            return false;
        }
    }
    return true;
}

ValidationResult ValidateCoinbaseReward(
    const Transaction& coinbase,
    std::uint64_t height,
    std::uint64_t total_fees,
    const ChainParams& params)
{
    const Amount subsidy = BlockSubsidy(height, params);
    if (subsidy < 0) {
        return {RejectReason::BadReward};
    }
    const auto subsidy_value = static_cast<std::uint64_t>(subsidy);
    if (total_fees > static_cast<std::uint64_t>(MAX_MONEY) - subsidy_value) {
        return {RejectReason::BadReward};
    }
    const std::uint64_t maximum = subsidy_value + total_fees;
    std::uint64_t actual = 0;
    for (const auto& output : coinbase.outputs) {
        if (!MoneyRange(output.value) ||
            actual > static_cast<std::uint64_t>(MAX_MONEY) -
                static_cast<std::uint64_t>(output.value)) {
            return {RejectReason::BadReward};
        }
        actual += static_cast<std::uint64_t>(output.value);
    }
    return actual <= maximum ? ValidationResult{} :
        ValidationResult{RejectReason::BadReward};
}

std::uint32_t ExpectedBits(
    const std::map<BlockHash, BlockIndex>& blocks,
    const BlockIndex* parent,
    std::uint64_t height,
    const ChainParams& params)
{
    if (parent == nullptr) {
        return 0;
    }
    if (height == 0 || height <= ASERT_BOOTSTRAP_BLOCKS) {
        return params.genesis_bits;
    }

    std::vector<std::uint64_t> timestamps;
    timestamps.reserve(ASERT_TIMESTAMP_MEDIAN_WINDOW);
    const BlockIndex* current = parent;
    while (current != nullptr &&
           timestamps.size() < ASERT_TIMESTAMP_MEDIAN_WINDOW) {
        timestamps.push_back(current->header.timestamp);
        if (current->height == 0) {
            break;
        }
        const auto it = blocks.find(current->previous);
        if (it == blocks.end()) {
            return 0;
        }
        current = &it->second;
    }
    if (timestamps.size() != ASERT_TIMESTAMP_MEDIAN_WINDOW) {
        return 0;
    }
    std::sort(timestamps.begin(), timestamps.end());

    /* Anchor at the last bootstrap block on this branch, not the compiled
       genesis timestamp. A stale genesis date (or a long pre-launch gap)
       would otherwise treat the chain as years behind schedule and pin
       difficulty at the PoW limit, producing a burst of instant blocks. */
    const BlockIndex* anchor = parent;
    while (anchor != nullptr &&
           anchor->height > ASERT_BOOTSTRAP_BLOCKS) {
        const auto it = blocks.find(anchor->previous);
        if (it == blocks.end()) {
            return 0;
        }
        anchor = &it->second;
    }
    if (anchor == nullptr ||
        anchor->height != ASERT_BOOTSTRAP_BLOCKS) {
        return 0;
    }

    /* The three-sample MTP lags the parent by one block on an ideal
       schedule. Shifting the anchor time back by one interval keeps
       error at zero when blocks arrive on time, matching the historical
       genesis-anchored (height-1) formula. */
    if (anchor->header.timestamp < params.target_spacing) {
        return 0;
    }
    const std::uint64_t anchor_time =
        anchor->header.timestamp - params.target_spacing;
    std::uint32_t bits = 0;
    return CalculateASERTWorkRequired(
               anchor->header.bits,
               anchor_time,
               timestamps[timestamps.size() / 2],
               parent->height - anchor->height,
               params,
               bits)
        ? bits : 0;
}

bool MedianTimePast(
    const std::map<BlockHash, BlockIndex>& blocks,
    const BlockIndex* parent,
    std::uint64_t& median_time)
{
    if (parent == nullptr) {
        return false;
    }
    std::vector<std::uint64_t> timestamps;
    timestamps.reserve(MEDIAN_TIME_PAST_WINDOW);
    const BlockIndex* current = parent;
    while (current != nullptr && timestamps.size() < MEDIAN_TIME_PAST_WINDOW) {
        timestamps.push_back(current->header.timestamp);
        if (current->height == 0) {
            break;
        }
        const auto it = blocks.find(current->previous);
        if (it == blocks.end()) {
            return false;
        }
        current = &it->second;
    }
    std::sort(timestamps.begin(), timestamps.end());
    median_time = timestamps[timestamps.size() / 2];
    return true;
}

} // namespace

namespace testing {

void SetUtxoFailurePoint(UtxoFailurePoint point) noexcept
{
    forced_utxo_failure.store(point, std::memory_order_relaxed);
}

} // namespace testing

bool SerializeUtxoDelta(const UtxoDelta& delta, Bytes& serialized)
{
    if (delta.spent.size() > std::numeric_limits<std::uint32_t>::max() ||
        delta.created.size() > std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    Bytes encoded;
    encoded.reserve(1 + 8 +
        (delta.spent.size() + delta.created.size()) * MIN_SERIALIZED_UTXO_ENTRY);
    encoded.push_back(UTXO_DELTA_VERSION);
    WriteU32(encoded, static_cast<std::uint32_t>(delta.spent.size()));
    for (const auto& [point, entry] : delta.spent) {
        if (!WriteEntry(encoded, point, entry)) {
            return false;
        }
    }
    WriteU32(encoded, static_cast<std::uint32_t>(delta.created.size()));
    for (const auto& [point, entry] : delta.created) {
        if (!WriteEntry(encoded, point, entry)) {
            return false;
        }
    }
    if (encoded.size() > MAX_SERIALIZED_UTXO_DELTA_SIZE) {
        return false;
    }
    serialized.swap(encoded);
    return true;
}

bool DeserializeUtxoDelta(const Bytes& serialized, UtxoDelta& delta)
{
    if (serialized.empty() || serialized.size() > MAX_SERIALIZED_UTXO_DELTA_SIZE ||
        serialized.front() != UTXO_DELTA_VERSION) {
        return false;
    }
    std::size_t offset = 1;
    std::uint32_t spent_count = 0;
    std::uint32_t created_count = 0;
    UtxoDelta decoded;
    if (!ReadU32(serialized, offset, spent_count) ||
        !ReadEntries(serialized, offset, spent_count, decoded.spent) ||
        !ReadU32(serialized, offset, created_count) ||
        !ReadEntries(serialized, offset, created_count, decoded.created) ||
        offset != serialized.size()) {
        return false;
    }
    delta = std::move(decoded);
    return true;
}

ChainState::ChainState(const ChainParams& params)
    : params_(params), checkpoints_(BuiltinCheckpoints(params))
{
    SetActivePowNetwork(params.network);
}

bool ChainState::ConnectDelta(const UtxoDelta& delta, UtxoSet& view) const
{
    auto prepared = PrepareUtxoTransition(delta, true);
    return ApplyUtxoTransition(prepared, view);
}

bool ChainState::DisconnectDelta(const UtxoDelta& delta, UtxoSet& view) const
{
    auto prepared = PrepareUtxoTransition(delta, false);
    return ApplyUtxoTransition(prepared, view);
}

bool ChainState::InitializeGenesis(const Block& genesis)
{
    if (initialized_ || !ValidateChainParameters(params_) ||
        !ValidateBlockStructure(genesis, 0, params_)) {
        return false;
    }
    const BlockHash hash = BlockHashOf(genesis);
    if (hash != params_.genesis_hash || genesis.header.previous_block != Hash256{} ||
        genesis.header.timestamp != params_.genesis_timestamp ||
        genesis.header.bits != params_.genesis_bits ||
        genesis.header.nonce != params_.genesis_nonce ||
        !CheckProofOfWork(genesis.header)) {
        return false;
    }
    Hash256 target{};
    Hash256 limit{};
    if (!CompactToTarget(genesis.header.bits, target) ||
        !CompactToTarget(params_.pow_limit_bits, limit) ||
        TargetToInteger(target) > TargetToInteger(limit)) {
        return false;
    }

    BlockIndex index;
    index.header = genesis.header;
    index.height = 0;
    index.chain_work = (PowInteger(1) << 256) / (TargetToInteger(target) + 1);

    if (!ValidateCoinbaseTransaction(genesis.transactions.front(), 0) ||
        !ValidateCoinbaseReward(genesis.transactions.front(), 0, 0, params_)) {
        return false;
    }
    UtxoSet genesis_utxos;
    const TxId txid = TransactionId(genesis.transactions.front());
    for (std::size_t i = 0; i < genesis.transactions.front().outputs.size(); ++i) {
        OutPoint point{txid, static_cast<std::uint32_t>(i)};
        UtxoEntry entry{genesis.transactions.front().outputs[i], 0, true};
        if (!index.undo.created.emplace(point, entry).second ||
            !genesis_utxos.emplace(point, std::move(entry)).second) {
            return false;
        }
    }

    std::map<BlockHash, BlockIndex> genesis_blocks;
    if (!genesis_blocks.emplace(hash, std::move(index)).second) return false;
    std::vector<BlockHash> genesis_chain{hash};

    blocks_.swap(genesis_blocks);
    active_chain_.swap(genesis_chain);
    active_utxos_.swap(genesis_utxos);
    tip_hash_ = hash;
    initialized_ = true;
    return true;
}

ValidationResult ChainState::ValidateBlockAgainstView(
    const Block& block,
    const BlockIndex& parent,
    std::optional<std::uint64_t> current_time,
    UtxoSet& view,
    BlockIndex& index,
    bool enforce_checkpoints) const
{
    if (parent.height == std::numeric_limits<std::uint64_t>::max()) {
        return {RejectReason::MissingParent};
    }
    const std::uint64_t height = parent.height + 1;
    /* Cheapest check first: a block at a checkpoint height must be the
     * checkpoint block. (Persisted-chain recovery checks the active path
     * instead, so a stale side block in the database cannot block startup.) */
    if (enforce_checkpoints && !checkpoints_.Accepts(height, BlockHashOf(block))) {
        return {RejectReason::BadCheckpoint};
    }
    const auto structure = ValidateBlockStructureDetailed(
        block, height, params_, !SkipsSignaturesAt(height));
    if (!structure) {
        return structure;
    }
    std::uint64_t median = 0;
    if (!MedianTimePast(blocks_, &parent, median) || block.header.timestamp <= median) {
        return {RejectReason::BadTime};
    }
    if (current_time.has_value()) {
        const std::uint64_t maximum = *current_time >
                std::numeric_limits<std::uint64_t>::max() - MAX_FUTURE_BLOCK_TIME_SECONDS
            ? std::numeric_limits<std::uint64_t>::max()
            : *current_time + MAX_FUTURE_BLOCK_TIME_SECONDS;
        if (block.header.timestamp > maximum) {
            return {RejectReason::BadTime};
        }
    }
    const std::uint32_t expected = ExpectedBits(blocks_, &parent, height, params_);
    if (expected == 0 || block.header.bits != expected) {
        return {RejectReason::BadDifficulty};
    }
    if (!CheckProofOfWork(block.header)) {
        return {RejectReason::BadPow};
    }
    Hash256 target{};
    if (!CompactToTarget(block.header.bits, target)) {
        return {RejectReason::BadDifficulty};
    }
    const ChainWork work = (PowInteger(1) << 256) / (TargetToInteger(target) + 1);
    if (work == 0) {
        return {RejectReason::BadDifficulty};
    }

    BlockIndex candidate_index;
    candidate_index.header = block.header;
    candidate_index.previous = block.header.previous_block;
    candidate_index.height = height;
    candidate_index.chain_work = parent.chain_work + work;

    UtxoDelta delta;
    UtxoSet removed_inputs;
    auto rollback = [&]() noexcept {
        RollbackValidationDelta(delta, removed_inputs, view);
    };
    try {
        std::uint64_t total_fees = 0;
        for (std::size_t tx_number = 1;
             tx_number < block.transactions.size();
             ++tx_number) {
            const Transaction& tx = block.transactions[tx_number];
            std::uint64_t fee = 0;
            const auto fee_result =
                GetTransactionFeeDetailed(tx, view, height, fee);
            if (!fee_result) {
                rollback();
                return fee_result;
            }
            if (fee != tx.fee ||
                fee > static_cast<std::uint64_t>(MAX_MONEY) - total_fees) {
                rollback();
                return {RejectReason::BadFee};
            }
            total_fees += fee;

            for (const auto& input : tx.inputs) {
                const auto found = view.find(input.previous);
                if (found == view.end()) {
                    rollback();
                    return {RejectReason::MissingInput};
                }
                const auto created = delta.created.find(input.previous);
                if (created != delta.created.end()) {
                    delta.created.erase(created);
                    static_cast<void>(view.extract(found));
                }
                else {
                    const auto [undo_it, inserted] =
                        delta.spent.emplace(input.previous, found->second);
                    if (!inserted) {
                        rollback();
                        return {RejectReason::DuplicateInput};
                    }
                    try {
                        MaybeFailUtxo(
                            testing::UtxoFailurePoint::DeltaRecord);
                        auto node = view.extract(found);
                        removed_inputs.insert(std::move(node));
                    }
                    catch (...) {
                        delta.spent.erase(undo_it);
                        throw;
                    }
                }
            }

            const TxId txid = TransactionId(tx);
            for (std::size_t i = 0; i < tx.outputs.size(); ++i) {
                OutPoint point{txid, static_cast<std::uint32_t>(i)};
                UtxoEntry entry{tx.outputs[i], height, false};
                if (!RecordCreatedEntry(
                        point, std::move(entry), delta, view)) {
                    rollback();
                    return {RejectReason::BadFee};
                }
            }
        }

        const auto reward = ValidateCoinbaseReward(
            block.transactions.front(), height, total_fees, params_);
        if (!reward ||
            !ValidateCoinbaseTransaction(block.transactions.front(), height)) {
            rollback();
            return reward ? ValidationResult{RejectReason::BadCoinbase} : reward;
        }
        const TxId coinbase_id = TransactionId(block.transactions.front());
        for (std::size_t i = 0;
             i < block.transactions.front().outputs.size();
             ++i) {
            OutPoint point{coinbase_id, static_cast<std::uint32_t>(i)};
            UtxoEntry entry{
                block.transactions.front().outputs[i], height, true};
            if (!RecordCreatedEntry(
                    point, std::move(entry), delta, view)) {
                rollback();
                return {RejectReason::BadCoinbase};
            }
        }

        rollback();
        candidate_index.undo = std::move(delta);
        index = std::move(candidate_index);
        return {};
    }
    catch (...) {
        rollback();
        throw;
    }
}

bool ChainState::BuildTransition(
    const BlockHash& from,
    const BlockHash& to,
    std::vector<BlockHash>& disconnect,
    std::vector<BlockHash>& connect,
    std::uint64_t& fork_height) const
{
    disconnect.clear();
    connect.clear();
    const BlockIndex* left = FindIndex(from);
    const BlockIndex* right = FindIndex(to);
    BlockHash left_hash = from;
    BlockHash right_hash = to;
    if (left == nullptr || right == nullptr) {
        return false;
    }
    while (left->height > right->height) {
        disconnect.push_back(left_hash);
        left_hash = left->previous;
        left = FindIndex(left_hash);
        if (left == nullptr) return false;
    }
    while (right->height > left->height) {
        connect.push_back(right_hash);
        right_hash = right->previous;
        right = FindIndex(right_hash);
        if (right == nullptr) return false;
    }
    while (left_hash != right_hash) {
        disconnect.push_back(left_hash);
        connect.push_back(right_hash);
        left_hash = left->previous;
        right_hash = right->previous;
        left = FindIndex(left_hash);
        right = FindIndex(right_hash);
        if (left == nullptr || right == nullptr) return false;
    }
    std::reverse(connect.begin(), connect.end());
    fork_height = left->height;
    return true;
}

ValidationResult ChainState::PrepareBlock(
    const Block& block,
    std::optional<std::uint64_t> current_time,
    PreparedBlock& prepared)
{
    /* PrepareBlock is a live-admission boundary. Untimed convenience
     * overloads sample the local clock here; only RecoverFromBlocks uses the
     * separate, intentionally clock-free persisted validation path. */
    if (!current_time.has_value()) current_time = CurrentUnixTime();
    if (!initialized_) return {RejectReason::MissingParent};
    PreparedBlock candidate;
    candidate.hash = BlockHashOf(block);
    if (HasBlock(candidate.hash)) return {RejectReason::DuplicateBlock};
    const BlockIndex* parent = FindIndex(block.header.previous_block);
    if (parent == nullptr) return {RejectReason::MissingParent};
    if (!BuildTransition(tip_hash_, block.header.previous_block,
                         candidate.disconnect, candidate.connect,
                         candidate.fork_height)) {
        return {RejectReason::MissingParent};
    }
    /* Reorg protection: never build on, or switch to, a branch that leaves
     * the active chain below the last checkpoint it has already reached. */
    if (!checkpoints_.Empty()) {
        const BlockIndex* active_tip = FindIndex(tip_hash_);
        if (active_tip != nullptr &&
            !checkpoints_.AllowsFork(candidate.fork_height, active_tip->height)) {
            return {RejectReason::BadCheckpoint};
        }
    }

    std::vector<PreparedUtxoTransition> parent_transitions;
    parent_transitions.reserve(
        candidate.disconnect.size() + candidate.connect.size());
    for (const auto& hash : candidate.disconnect) {
        const BlockIndex* index = FindIndex(hash);
        if (index == nullptr) return {RejectReason::MissingParent};
        parent_transitions.push_back(
            PrepareUtxoTransition(index->undo, false));
    }
    for (const auto& hash : candidate.connect) {
        const BlockIndex* index = FindIndex(hash);
        if (index == nullptr) return {RejectReason::MissingParent};
        parent_transitions.push_back(
            PrepareUtxoTransition(index->undo, true));
    }

    for (auto& transition : parent_transitions) {
        if (!ApplyUtxoTransition(transition, active_utxos_)) {
            RevertUtxoTransitions(parent_transitions, active_utxos_);
            return {RejectReason::MissingParent};
        }
    }

    ValidationResult result;
    try {
        result = ValidateBlockAgainstView(
            block, *parent, current_time, active_utxos_, candidate.index);
    }
    catch (...) {
        RevertUtxoTransitions(parent_transitions, active_utxos_);
        throw;
    }
    RevertUtxoTransitions(parent_transitions, active_utxos_);
    if (!result) return result;

    const BlockIndex* tip = FindIndex(tip_hash_);
    candidate.becomes_active = tip == nullptr ||
        HasMoreChainWork(
            candidate.index.chain_work,
            candidate.hash,
            tip->chain_work,
            tip_hash_);
    if (candidate.becomes_active) {
        active_chain_.reserve(static_cast<std::size_t>(candidate.fork_height + 2) +
                              candidate.connect.size());
    } else {
        candidate.disconnect.clear();
        candidate.connect.clear();
    }
    prepared = std::move(candidate);
    return {};
}

bool ChainState::StagePreparedBlock(PreparedBlock& prepared)
{
    if (prepared.staged || !prepared.utxo_transitions.empty() ||
        HasBlock(prepared.hash)) return false;

    std::vector<PreparedUtxoTransition> transitions;
    if (prepared.becomes_active) {
        transitions.reserve(
            prepared.disconnect.size() + prepared.connect.size() + 1);
        for (const auto& hash : prepared.disconnect) {
            const BlockIndex* index = FindIndex(hash);
            if (index == nullptr) return false;
            transitions.push_back(
                PrepareUtxoTransition(index->undo, false));
        }
        for (const auto& hash : prepared.connect) {
            const BlockIndex* index = FindIndex(hash);
            if (index == nullptr) return false;
            transitions.push_back(
                PrepareUtxoTransition(index->undo, true));
        }
        transitions.push_back(
            PrepareUtxoTransition(prepared.index.undo, true));
    }

    const auto [it, inserted] = blocks_.emplace(prepared.hash, std::move(prepared.index));
    if (!inserted) return false;
    if (prepared.becomes_active) {
        for (auto& transition : transitions) {
            if (!ApplyUtxoTransition(transition, active_utxos_)) {
                RevertUtxoTransitions(transitions, active_utxos_);
                blocks_.erase(it);
                return false;
            }
        }
        prepared.utxo_transitions.swap(transitions);
        active_chain_.resize(static_cast<std::size_t>(prepared.fork_height + 1));
        active_chain_.insert(active_chain_.end(), prepared.connect.begin(), prepared.connect.end());
        active_chain_.push_back(prepared.hash);
        tip_hash_ = prepared.hash;
    }
    prepared.staged = true;
    return true;
}

void ChainState::RollbackPreparedBlock(PreparedBlock& prepared) noexcept
{
    const auto inserted = blocks_.find(prepared.hash);
    if (inserted == blocks_.end()) return;
    if (prepared.becomes_active && tip_hash_ == prepared.hash) {
        RevertUtxoTransitions(prepared.utxo_transitions, active_utxos_);
        active_chain_.resize(static_cast<std::size_t>(prepared.fork_height + 1));
        for (auto it = prepared.disconnect.rbegin(); it != prepared.disconnect.rend(); ++it)
            active_chain_.push_back(*it);
        tip_hash_ = active_chain_.back();
    }
    blocks_.erase(inserted);
    prepared.utxo_transitions.clear();
    prepared.staged = false;
}

void ChainState::FinalizePreparedBlock(PreparedBlock& prepared) noexcept
{
    prepared.utxo_transitions.clear();
    prepared.staged = false;
}

ValidationResult ChainState::AddBlockDetailed(
    const Block& block,
    std::optional<std::uint64_t> current_time)
{
    PreparedBlock prepared;
    const auto result = PrepareBlock(block, current_time, prepared);
    if (!result) return result;
    if (!StagePreparedBlock(prepared)) return {RejectReason::MissingParent};
    FinalizePreparedBlock(prepared);
    return {};
}

bool ChainState::AddBlock(const Block& block)
{
    return AddBlockDetailed(block).IsValid();
}

bool ChainState::AddBlock(const Block& block, std::uint64_t current_time)
{
    return AddBlockDetailed(block, current_time).IsValid();
}

bool ChainState::RecoverFromBlocks(
    const std::vector<std::pair<BlockHash, Block>>& persisted,
    const BlockHash& stored_tip)
{
    if (initialized_ || persisted.empty()) return false;
    std::map<BlockHash, const Block*> by_hash;
    std::map<BlockHash, std::vector<BlockHash>> children;
    const Block* genesis = nullptr;
    for (const auto& [hash, block] : persisted) {
        if (!by_hash.emplace(hash, &block).second) return false;
        if (block.header.previous_block == Hash256{}) {
            if (hash != params_.genesis_hash || genesis != nullptr) return false;
            genesis = &block;
        } else {
            children[block.header.previous_block].push_back(hash);
        }
    }
    if (genesis == nullptr || !InitializeGenesis(*genesis)) return false;

    struct Frame { BlockHash hash; std::size_t next; };
    std::vector<Frame> stack{{params_.genesis_hash, 0}};
    std::size_t visited = 1;
    while (!stack.empty()) {
        Frame& frame = stack.back();
        auto children_it = children.find(frame.hash);
        if (children_it != children.end() && frame.next < children_it->second.size()) {
            const BlockHash child_hash = children_it->second[frame.next++];
            const auto block_it = by_hash.find(child_hash);
            const BlockIndex* parent = FindIndex(frame.hash);
            if (block_it == by_hash.end() || parent == nullptr || HasBlock(child_hash)) return false;
            BlockIndex index;
            /* Persisted recovery is intentionally clock-free. The future-time
             * limit is contextual live admission policy; deterministic MTP,
             * difficulty, PoW, transaction, reward, and UTXO checks below are
             * still fully reapplied while rebuilding chain state. */
            const auto result = ValidateBlockAgainstView(
                *block_it->second, *parent, std::nullopt, active_utxos_, index,
                false);
            if (!result) return false;
            auto transition = PrepareUtxoTransition(index.undo, true);
            const auto [inserted_it, inserted] =
                blocks_.emplace(child_hash, std::move(index));
            if (!inserted) return false;
            if (!ApplyUtxoTransition(transition, active_utxos_)) {
                blocks_.erase(inserted_it);
                return false;
            }
            ++visited;
            stack.push_back({child_hash, 0});
            continue;
        }
        if (stack.size() > 1) {
            const BlockIndex* index = FindIndex(frame.hash);
            if (index == nullptr || !DisconnectDelta(index->undo, active_utxos_)) return false;
        }
        stack.pop_back();
    }
    if (visited != persisted.size()) return false;

    const BlockIndex* requested = FindIndex(stored_tip);
    if (requested == nullptr) return false;
    for (const auto& [hash, index] : blocks_) {
        if (HasMoreChainWork(
                index.chain_work,
                hash,
                requested->chain_work,
                stored_tip)) {
            return false;
        }
    }

    std::vector<BlockHash> path;
    BlockHash current = stored_tip;
    while (true) {
        path.push_back(current);
        if (current == params_.genesis_hash) break;
        const BlockIndex* index = FindIndex(current);
        if (index == nullptr) return false;
        current = index->previous;
    }
    std::reverse(path.begin(), path.end());
    for (std::size_t i = 1; i < path.size(); ++i) {
        const BlockIndex* index = FindIndex(path[i]);
        if (index == nullptr || !ConnectDelta(index->undo, active_utxos_)) return false;
    }
    /* The recovered active chain must pass through every checkpoint it has
     * reached. */
    for (const auto& point : checkpoints_.Points()) {
        if (point.height < path.size() && path[point.height] != point.hash) {
            return false;
        }
    }
    active_chain_ = std::move(path);
    tip_hash_ = stored_tip;
    return true;
}

bool ChainState::HeadersViolateCheckpoints(
    std::uint64_t base_height,
    const std::vector<BlockHash>& header_hashes) const
{
    if (checkpoints_.Empty()) return false;
    const Checkpoint* active_checkpoint = checkpoints_.LastAtOrBelow(Height());
    for (std::size_t i = 0; i < header_hashes.size(); ++i) {
        const std::uint64_t height = base_height + i + 1;
        if (!checkpoints_.Accepts(height, header_hashes[i])) return true;
        if (active_checkpoint != nullptr && height <= active_checkpoint->height) {
            BlockHash active_hash{};
            if (!GetActiveBlockHash(height, active_hash) ||
                active_hash != header_hashes[i]) {
                return true;
            }
        }
    }
    return false;
}

bool ChainState::HasTip() const { return initialized_; }
bool ChainState::GetBlockHeader(const BlockHash& hash, BlockHeader& header) const
{
    const BlockIndex* index = FindIndex(hash);
    if (index == nullptr) {
        return false;
    }
    header = index->header;
    return true;
}

bool ChainState::HasBlock(const BlockHash& hash) const { return FindIndex(hash) != nullptr; }

std::uint64_t ChainState::Height() const
{
    const BlockIndex* tip = FindIndex(tip_hash_);
    return tip == nullptr ? 0 : tip->height;
}

const BlockHash& ChainState::Tip() const { return tip_hash_; }
const BlockHeader& ChainState::TipHeader() const { return FindIndex(tip_hash_)->header; }

ChainWork ChainState::TipWork() const
{
    const BlockIndex* tip = FindIndex(tip_hash_);
    return tip == nullptr ? ChainWork{0} : tip->chain_work;
}

const ChainParams& ChainState::Params() const { return params_; }

bool ChainState::GetNextBlockSnapshot(NextBlockSnapshot& snapshot) const
{
    const BlockIndex* tip = FindIndex(tip_hash_);
    if (!initialized_ || tip == nullptr ||
        tip->height == std::numeric_limits<std::uint64_t>::max()) {
        return false;
    }

    std::uint64_t median_time_past = 0;
    if (!MedianTimePast(blocks_, tip, median_time_past) ||
        median_time_past == std::numeric_limits<std::uint64_t>::max()) {
        return false;
    }

    const std::uint64_t next_height = tip->height + 1;
    const std::uint32_t next_bits =
        ExpectedBits(blocks_, tip, next_height, params_);
    if (next_bits == 0) {
        return false;
    }

    NextBlockSnapshot coherent;
    coherent.tip_hash = tip_hash_;
    coherent.current_height = tip->height;
    coherent.next_height = next_height;
    coherent.tip_timestamp = tip->header.timestamp;
    coherent.median_time_past = median_time_past;
    coherent.minimum_timestamp = median_time_past + 1;
    coherent.next_bits = next_bits;
    coherent.params = params_;
    snapshot = std::move(coherent);
    return true;
}

ValidationResult ChainState::ValidateTransactionAgainstActiveUtxos(
    const Transaction& transaction,
    std::uint64_t& fee) const
{
    if (!initialized_) {
        return {RejectReason::MissingParent};
    }

    const BlockIndex* tip = FindIndex(tip_hash_);
    if (tip == nullptr ||
        tip->height == std::numeric_limits<std::uint64_t>::max()) {
        return {RejectReason::MissingParent};
    }

    std::uint64_t calculated_fee = 0;
    const ValidationResult result =
        GetTransactionFeeDetailed(
            transaction,
            active_utxos_,
            tip->height + 1,
            calculated_fee);
    if (!result) {
        return result;
    }
    if (calculated_fee != transaction.fee ||
        calculated_fee > static_cast<std::uint64_t>(MAX_MONEY)) {
        return {RejectReason::BadFee};
    }

    fee = calculated_fee;
    return {};
}

bool ChainState::GetActiveBlockHash(std::uint64_t height, BlockHash& hash) const
{
    if (height >= active_chain_.size()) return false;
    hash = active_chain_[static_cast<std::size_t>(height)];
    return true;
}

bool ChainState::GetActiveBlockHeight(const BlockHash& hash, std::uint64_t& height) const
{
    const BlockIndex* index = FindIndex(hash);
    if (index == nullptr || index->height >= active_chain_.size() ||
        active_chain_[static_cast<std::size_t>(index->height)] != hash) return false;
    height = index->height;
    return true;
}

bool ChainState::GetMedianTimePast(const BlockHash& parent, std::uint64_t& median_time) const
{
    return MedianTimePast(blocks_, FindIndex(parent), median_time);
}

bool ChainState::GetUtxoEntry(
    const BlockHash& at_block,
    const OutPoint& outpoint,
    UtxoEntry& entry) const
{
    if (at_block == tip_hash_) {
        const auto it = active_utxos_.find(outpoint);
        if (it == active_utxos_.end()) return false;
        entry = it->second;
        return true;
    }
    const BlockIndex* index = FindIndex(at_block);
    while (index != nullptr) {
        const auto created = index->undo.created.find(outpoint);
        if (created != index->undo.created.end()) {
            entry = created->second;
            return true;
        }
        if (index->undo.spent.find(outpoint) != index->undo.spent.end()) return false;
        if (index->height == 0) break;
        index = FindIndex(index->previous);
    }
    return false;
}

bool ChainState::GetOwnedUtxos(
    const Bytes& ownership_commitment,
    std::size_t maximum,
    std::vector<OwnedUtxo>& outputs) const
{
    if (ownership_commitment.size() != LEGACY_OWNER_COMMITMENT_SIZE ||
        maximum == 0 || maximum > 1000 || !initialized_ ||
        Height() == std::numeric_limits<std::uint64_t>::max()) {
        return false;
    }
    std::vector<OwnedUtxo> found;
    const std::uint64_t spending_height = Height() + 1;
    for (const auto& [outpoint, entry] : active_utxos_) {
        if (entry.output.script != ownership_commitment) continue;
        OwnedUtxo owned;
        owned.outpoint = outpoint;
        owned.entry = entry;
        owned.spendable = !entry.coinbase ||
            (spending_height >= entry.originating_height &&
             spending_height - entry.originating_height >= COINBASE_MATURITY);
        found.push_back(std::move(owned));
        if (found.size() == maximum) break;
    }
    outputs = std::move(found);
    return true;
}

bool ChainState::GetAddressBalance(
    const Bytes& ownership_commitment,
    std::uint64_t& balance,
    std::size_t& utxo_count,
    std::size_t list_maximum,
    std::vector<OwnedUtxo>& outputs) const
{
    balance = 0;
    utxo_count = 0;
    outputs.clear();
    if (ownership_commitment.size() != LEGACY_OWNER_COMMITMENT_SIZE || !initialized_) {
        return false;
    }
    const std::uint64_t spending_height = Height() + 1;
    for (const auto& [outpoint, entry] : active_utxos_) {
        if (entry.output.script != ownership_commitment) continue;
        balance += entry.output.value;
        ++utxo_count;
        if (outputs.size() < list_maximum) {
            OwnedUtxo owned;
            owned.outpoint = outpoint;
            owned.entry = entry;
            owned.spendable = !entry.coinbase ||
                (spending_height >= entry.originating_height &&
                 spending_height - entry.originating_height >= COINBASE_MATURITY);
            outputs.push_back(std::move(owned));
        }
    }
    return true;
}

void ChainState::GetAddressBalances(std::vector<AddressBalance>& balances) const
{
    std::map<Bytes, AddressBalance> grouped;
    for (const auto& [outpoint, entry] : active_utxos_) {
        (void)outpoint;
        /* Only standard 32-byte owner commitments are addresses. */
        if (entry.output.script.size() != LEGACY_OWNER_COMMITMENT_SIZE) continue;
        auto& slot = grouped[entry.output.script];
        if (slot.commitment.empty()) slot.commitment = entry.output.script;
        slot.balance += entry.output.value;
        ++slot.utxo_count;
    }
    balances.clear();
    balances.reserve(grouped.size());
    for (auto& [unused, value] : grouped) {
        (void)unused;
        balances.push_back(std::move(value));
    }
}

bool ChainState::GetUndoData(const BlockHash& hash, Bytes& serialized) const
{
    const BlockIndex* index = FindIndex(hash);
    return index != nullptr && SerializeUtxoDelta(index->undo, serialized);
}

std::size_t ChainState::ActiveUtxoCount() const noexcept { return active_utxos_.size(); }

std::size_t ChainState::UndoEntryCount() const noexcept
{
    std::size_t count = 0;
    for (const auto& [unused, index] : blocks_) {
        (void)unused;
        count += index.undo.spent.size() + index.undo.created.size();
    }
    return count;
}

std::size_t ChainState::BlockIndexCount() const noexcept { return blocks_.size(); }

bool ChainState::GetIndexedBlockHeight(
    const BlockHash& hash,
    std::uint64_t& height) const
{
    const BlockIndex* index = FindIndex(hash);
    if (index == nullptr) {
        return false;
    }
    height = index->height;
    return true;
}

const BlockIndex* ChainState::FindIndex(const BlockHash& hash) const
{
    const auto it = blocks_.find(hash);
    return it == blocks_.end() ? nullptr : &it->second;
}

} // namespace q512
