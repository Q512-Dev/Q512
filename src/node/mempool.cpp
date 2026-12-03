#include "node/mempool.hpp"

#include "consensus/transaction_validation.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"

#include <limits>
#include <utility>

namespace q512 {

namespace {

bool IsNullHash(const Hash256& hash)
{
    for (const Byte byte : hash) {
        if (byte != 0) return false;
    }
    return true;
}

bool IsCoinbaseLike(const Transaction& transaction)
{
    return transaction.inputs.size() == 1 &&
        IsNullHash(transaction.inputs.front().previous.txid) &&
        transaction.inputs.front().previous.index == 0xffffffff;
}

} // namespace

Mempool::Mempool(MempoolLimits limits)
    : limits_(limits)
{
}

MempoolAdmissionResult Mempool::Admit(
    const Transaction& transaction,
    ChainState& chain,
    std::mutex& chain_mutex,
    RejectReason* reject_reason)
{
    if (reject_reason != nullptr) {
        *reject_reason = RejectReason::None;
    }
    MempoolEntry candidate;
    const MempoolAdmissionResult prepared =
        PrepareAdmission(transaction, chain, candidate, reject_reason);
    if (prepared != MempoolAdmissionResult::Accepted) {
        return prepared;
    }

    std::lock_guard<std::mutex> chain_lock(chain_mutex);
    return AdmitPreparedWithChainLockHeld(
        std::move(candidate), chain, reject_reason);
}

MempoolAdmissionResult Mempool::PrepareAdmission(
    const Transaction& transaction,
    const ChainState& chain,
    MempoolEntry& candidate,
    RejectReason* reject_reason) const
{
    if (IsCoinbaseLike(transaction)) {
        return MempoolAdmissionResult::Coinbase;
    }

    try {
        const ValidationResult structure =
            ValidateTransactionDetailed(transaction, chain.Params());
        if (!structure) {
            if (reject_reason != nullptr) {
                *reject_reason = structure.reason;
            }
            return MempoolAdmissionResult::Invalid;
        }

        const Bytes serialized = SerializeTransaction(transaction);
        if (serialized.size() > limits_.max_transaction_bytes) {
            return MempoolAdmissionResult::TransactionTooLarge;
        }

        candidate.transaction = transaction;
        candidate.txid = TransactionId(transaction);
        candidate.serialized_size = serialized.size();
    }
    catch (...) {
        return MempoolAdmissionResult::InternalFailure;
    }

    return MempoolAdmissionResult::Accepted;
}

MempoolAdmissionResult Mempool::AdmitPreparedWithChainLockHeld(
    MempoolEntry candidate,
    const ChainState& chain,
    RejectReason* reject_reason)
{
    std::uint64_t fee = 0;
    const ValidationResult inputs =
        chain.ValidateTransactionAgainstActiveUtxos(
            candidate.transaction, fee);
    if (!inputs) {
        if (reject_reason != nullptr) {
            *reject_reason = inputs.reason;
        }
        return MempoolAdmissionResult::Invalid;
    }
    candidate.fee = fee;

    std::lock_guard<std::mutex> mempool_lock(mutex_);

    if (transactions_.find(candidate.txid) != transactions_.end()) {
        return MempoolAdmissionResult::Duplicate;
    }

    for (const TxInput& input : candidate.transaction.inputs) {
        if (spent_outpoints_.find(input.previous) !=
            spent_outpoints_.end()) {
            return MempoolAdmissionResult::Conflict;
        }
    }

    if (transactions_.size() >= limits_.max_transaction_count) {
        return MempoolAdmissionResult::MempoolCountFull;
    }
    if (candidate.serialized_size > limits_.max_total_bytes ||
        total_bytes_ > limits_.max_total_bytes - candidate.serialized_size) {
        return MempoolAdmissionResult::MempoolBytesFull;
    }

    auto inserted_transaction = transactions_.end();
    std::size_t inserted_inputs = 0;
    try {
        const auto [entry, inserted] = transactions_.emplace(
            candidate.txid, std::move(candidate));
        if (!inserted) {
            return MempoolAdmissionResult::Duplicate;
        }
        inserted_transaction = entry;

        for (const TxInput& input : entry->second.transaction.inputs) {
            const auto [unused, conflict_inserted] =
                spent_outpoints_.emplace(input.previous, entry->first);
            (void)unused;
            if (!conflict_inserted) {
                for (std::size_t i = 0; i < inserted_inputs; ++i) {
                    spent_outpoints_.erase(
                        entry->second.transaction.inputs[i].previous);
                }
                transactions_.erase(entry);
                return MempoolAdmissionResult::Conflict;
            }
            ++inserted_inputs;
        }
    }
    catch (...) {
        if (inserted_transaction != transactions_.end()) {
            for (std::size_t i = 0; i < inserted_inputs; ++i) {
                spent_outpoints_.erase(
                    inserted_transaction->second.transaction.inputs[i].previous);
            }
            transactions_.erase(inserted_transaction);
        }
        return MempoolAdmissionResult::InternalFailure;
    }

    total_bytes_ += inserted_transaction->second.serialized_size;
    return MempoolAdmissionResult::Accepted;
}

MempoolAdmissionResult Mempool::AdmitWithChainLockHeld(
    const Transaction& transaction,
    const ChainState& chain)
{
    MempoolEntry candidate;
    const MempoolAdmissionResult prepared =
        PrepareAdmission(transaction, chain, candidate, nullptr);
    if (prepared != MempoolAdmissionResult::Accepted) {
        return prepared;
    }
    return AdmitPreparedWithChainLockHeld(
        std::move(candidate), chain, nullptr);
}

bool Mempool::Contains(const TxId& txid) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return transactions_.find(txid) != transactions_.end();
}

bool Mempool::Get(const TxId& txid, MempoolEntry& entry) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = transactions_.find(txid);
    if (found == transactions_.end()) return false;
    entry = found->second;
    return true;
}

std::size_t Mempool::Count() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return transactions_.size();
}

std::size_t Mempool::TotalBytes() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return total_bytes_;
}

bool Mempool::GetTemplateSnapshot(
    const ChainState& chain,
    std::vector<MempoolEntry>& entries) const
{
    std::vector<MempoolEntry> snapshot;
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot.reserve(transactions_.size());
        for (const auto& [txid, entry] : transactions_) {
            std::uint64_t fee = 0;
            if (!chain.ValidateTransactionAgainstActiveUtxos(
                    entry.transaction, fee)) {
                continue;
            }
            MempoolEntry current = entry;
            current.txid = txid;
            current.fee = fee;
            snapshot.push_back(std::move(current));
        }
    }
    catch (...) {
        return false;
    }
    entries = std::move(snapshot);
    return true;
}

bool Mempool::RemoveLocked(const TxId& txid) noexcept
{
    const auto found = transactions_.find(txid);
    if (found == transactions_.end()) return false;

    for (const TxInput& input : found->second.transaction.inputs) {
        const auto conflict = spent_outpoints_.find(input.previous);
        if (conflict != spent_outpoints_.end() && conflict->second == txid) {
            spent_outpoints_.erase(conflict);
        }
    }

    total_bytes_ -= found->second.serialized_size;
    transactions_.erase(found);
    return true;
}

bool Mempool::Remove(const TxId& txid)
{
    std::lock_guard<std::mutex> lock(mutex_);
    return RemoveLocked(txid);
}

void Mempool::ClearLocked() noexcept
{
    spent_outpoints_.clear();
    transactions_.clear();
    total_bytes_ = 0;
}

void Mempool::Clear() noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    ClearLocked();
}

bool Mempool::RemoveForActiveBlocks(
    const std::vector<Block>& blocks)
{
    std::vector<TxId> confirmed;
    std::vector<OutPoint> consumed;
    try {
        std::size_t transaction_count = 0;
        std::size_t input_count = 0;
        for (const Block& block : blocks) {
            if (!block.transactions.empty()) {
                transaction_count += block.transactions.size() - 1;
            }
            for (std::size_t i = 1; i < block.transactions.size(); ++i) {
                input_count += block.transactions[i].inputs.size();
            }
        }

        confirmed.reserve(transaction_count);
        consumed.reserve(input_count);
        for (const Block& block : blocks) {
            for (std::size_t i = 1; i < block.transactions.size(); ++i) {
                confirmed.push_back(TransactionId(block.transactions[i]));
                for (const TxInput& input : block.transactions[i].inputs) {
                    consumed.push_back(input.previous);
                }
            }
        }
    }
    catch (...) {
        return false;
    }

    std::vector<TxId> removals;
    try {
        removals.reserve(confirmed.size() + consumed.size());
        removals.insert(removals.end(), confirmed.begin(), confirmed.end());
    }
    catch (...) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    for (const OutPoint& input : consumed) {
        const auto conflict = spent_outpoints_.find(input);
        if (conflict != spent_outpoints_.end()) {
            removals.push_back(conflict->second);
        }
    }
    for (const TxId& txid : removals) {
        RemoveLocked(txid);
    }
    return true;
}

bool Mempool::ReconcileAfterReorg(
    const ChainState& chain,
    const std::vector<Block>& disconnected,
    const std::vector<Block>& connected)
{
    bool complete = RemoveForActiveBlocks(connected);
    if (!complete) {
        /* A stale policy pool is never preferable to an empty one. */
        Clear();
    }

    /*
     * Remove entries whose inputs were consumed by the newly active branch,
     * or whose active-chain validity changed for any other reason. The pool
     * is policy-bounded, so this is a bounded pass after an actual reorg.
     */
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto current = transactions_.begin();
        while (current != transactions_.end()) {
            const TxId txid = current->first;
            ++current;
            std::uint64_t fee = 0;
            bool valid = false;
            try {
                valid = static_cast<bool>(
                    chain.ValidateTransactionAgainstActiveUtxos(
                        transactions_.find(txid)->second.transaction,
                        fee));
            }
            catch (...) {
                complete = false;
            }
            if (!valid) {
                RemoveLocked(txid);
            }
        }
    }

    /*
     * Re-admit in deterministic chain order and transaction order. Normal
     * admission enforces signatures, active UTXOs, conflicts, and limits.
     * Phase 2A intentionally has no unconfirmed-parent/package support.
     */
    for (const Block& block : disconnected) {
        for (std::size_t i = 1; i < block.transactions.size(); ++i) {
            const MempoolAdmissionResult result =
                AdmitWithChainLockHeld(block.transactions[i], chain);
            if (result == MempoolAdmissionResult::InternalFailure) {
                complete = false;
            }
        }
    }
    return complete;
}

} // namespace q512
