#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

#include "chain/chain.hpp"
#include "core/types.hpp"

namespace q512 {

/*
 * Node policy only; these values are not consensus limits. Ten thousand
 * entries and 64 MiB bound index/memory growth, while 256 KiB prevents one
 * transaction from consuming a large share of the pool. Phase 1 rejects at
 * the limit rather than evicting.
 */
struct MempoolLimits
{
    std::size_t max_transaction_count{10'000};
    std::size_t max_total_bytes{64 * 1024 * 1024};
    std::size_t max_transaction_bytes{256 * 1024};
};

struct MempoolEntry
{
    Transaction transaction{};
    TxId txid{};
    std::uint64_t fee{0};
    std::size_t serialized_size{0};
};

enum class MempoolAdmissionResult
{
    Accepted,
    Duplicate,
    Conflict,
    Coinbase,
    Invalid,
    TransactionTooLarge,
    MempoolCountFull,
    MempoolBytesFull,
    InternalFailure
};

class Mempool
{
public:
    explicit Mempool(MempoolLimits limits = {});

    Mempool(const Mempool&) = delete;
    Mempool& operator=(const Mempool&) = delete;

    MempoolAdmissionResult Admit(
        const Transaction& transaction,
        ChainState& chain,
        std::mutex& chain_mutex,
        RejectReason* reject_reason = nullptr);

    bool Contains(const TxId& txid) const;
    bool Get(const TxId& txid, MempoolEntry& entry) const;
    std::size_t Count() const;
    std::size_t TotalBytes() const;

    /* Caller must hold the external ChainState mutex. */
    bool GetTemplateSnapshot(
        const ChainState& chain,
        std::vector<MempoolEntry>& entries) const;

    bool Remove(const TxId& txid);

    void Clear() noexcept;

    /*
     * Called only after durable active-chain acceptance. This removes both
     * confirmed transactions and mempool spends conflicting with inputs in
     * newly active blocks.
     */
    bool RemoveForActiveBlocks(
        const std::vector<Block>& blocks);

    /*
     * Reconcile policy state after a durable active-chain reorganization.
     * The caller must hold the external ChainState mutex. Disconnected
     * blocks must be ordered from the fork point toward the former tip and
     * connected blocks from the fork point toward the new tip.
     */
    bool ReconcileAfterReorg(
        const ChainState& chain,
        const std::vector<Block>& disconnected,
        const std::vector<Block>& connected);

private:
    MempoolAdmissionResult PrepareAdmission(
        const Transaction& transaction,
        const ChainState& chain,
        MempoolEntry& candidate,
        RejectReason* reject_reason) const;
    MempoolAdmissionResult AdmitPreparedWithChainLockHeld(
        MempoolEntry candidate,
        const ChainState& chain,
        RejectReason* reject_reason);
    MempoolAdmissionResult AdmitWithChainLockHeld(
        const Transaction& transaction,
        const ChainState& chain);
    bool RemoveLocked(const TxId& txid) noexcept;
    void ClearLocked() noexcept;

    const MempoolLimits limits_;

    mutable std::mutex mutex_;
    std::map<TxId, MempoolEntry> transactions_;
    std::map<OutPoint, TxId> spent_outpoints_;
    std::size_t total_bytes_{0};
};

} // namespace q512
