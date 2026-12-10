#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>

#include "core/types.hpp"

namespace q512 {

inline constexpr std::size_t VERIFIED_HEADER_CACHE_CAPACITY = 65'536;

/*
 * Node-wide memory of headers that already passed the RandomX proof-of-work
 * check (about 30 ms each). Every peer thread that receives a headers page
 * asks here first, so a header is hashed once per node instead of once per
 * peer, and a dropped/re-dialled peer's re-sync reuses what earlier peers
 * verified. The result is memoised for the exact header (its block hash is a
 * collision-resistant hash of its full serialisation), so it changes nothing
 * about which headers are accepted. Bounded FIFO: the oldest entry is
 * forgotten when the capacity is reached (forgetting only costs a re-hash).
 *
 * Thread-safe. The lock is held while the proof-of-work function runs, so two
 * peers presenting the same new header at the same moment still hash it once.
 */
class VerifiedHeaderCache
{
public:
    using ProofOfWorkCheck = bool (*)(const BlockHeader&);

    explicit VerifiedHeaderCache(
        std::size_t capacity = VERIFIED_HEADER_CACHE_CAPACITY);

    /*
     * True when `header` (whose block hash is `hash`) has valid proof of
     * work. Runs `check` only on a cache miss. On success the header is
     * remembered; failures are never remembered.
     */
    bool Check(
        const BlockHash& hash,
        const BlockHeader& header,
        ProofOfWorkCheck check);

    /* Remember a header that is known to have valid proof of work. */
    void Remember(const BlockHash& hash);

    bool Contains(const BlockHash& hash) const;
    std::size_t Size() const;
    /* Number of proof-of-work checks actually run (test counter). */
    std::uint64_t PowChecks() const;

private:
    void RememberLocked(const BlockHash& hash);

    const std::size_t capacity_;
    mutable std::mutex mutex_;
    std::map<BlockHash, std::size_t> index_{};
    std::deque<BlockHash> order_{};
    std::uint64_t pow_checks_{0};
};

} // namespace q512
