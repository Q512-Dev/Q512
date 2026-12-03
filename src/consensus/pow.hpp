#pragma once

#include <cstdint>
#include <memory>
#include <string_view>

#include <boost/multiprecision/cpp_int.hpp>

#include "core/types.hpp"
#include "consensus/chain_params.hpp"

namespace q512 {

using PowInteger = boost::multiprecision::cpp_int;

bool CompactToTarget(
    std::uint32_t bits,
    Hash256& target
);

bool TargetToCompact(
    const Hash256& target,
    std::uint32_t& bits
);

PowInteger TargetToInteger(
    const Hash256& target
);

Hash256 IntegerToTarget(
    const PowInteger& value
);

/* Most work wins; equal work breaks ties toward the lexicographically
   lower block hash so every node picks the same tip without first-seen races. */
inline bool HasMoreChainWork(
    const PowInteger& candidate_work,
    const Hash256& candidate_hash,
    const PowInteger& incumbent_work,
    const Hash256& incumbent_hash) noexcept
{
    if (candidate_work > incumbent_work) {
        return true;
    }
    if (candidate_work < incumbent_work) {
        return false;
    }
    return candidate_hash < incumbent_hash;
}

bool CalculateASERTWorkRequired(
    std::uint32_t anchor_bits,
    std::uint64_t anchor_timestamp,
    std::uint64_t observed_timestamp,
    std::uint64_t observed_height,
    const ChainParams& params,
    std::uint32_t& bits);

/*
 * Each network uses its own fixed RandomX cache key, so one cache cannot be
 * shared between Q512 mainnet, testnet, and regtest. The active network is
 * process-wide; ChainState selects it from its parameters.
 */
std::string_view RandomXKeyForNetwork(
    Network network) noexcept;

void SetActivePowNetwork(
    Network network) noexcept;

Network ActivePowNetwork() noexcept;

bool PowHash(
    const BlockHeader& header,
    Hash256& hash);

bool CheckProofOfWork(
    const BlockHeader& header
);

bool HashMeetsProofTarget(
    std::uint32_t bits,
    const Hash256& hash);

class RandomXMiningWorker;

/* Non-consensus mining options. Fast and light mode compute identical hashes. */
struct RandomXMiningOptions
{
    bool force_light{false};      // never build the 2 GiB dataset
    bool large_pages{true};       // try large/huge pages, fall back silently
    std::size_t init_threads{0};  // dataset init threads; 0 = all CPUs
};

struct RandomXMiningInfo
{
    bool fast_mode{false};
    bool large_pages{false};
    bool large_pages_requested{false};
    bool fell_back_to_light{false};  // fast wanted but not possible
    std::uint64_t available_memory_bytes{0};  // 0 = unknown
};

/* Non-consensus helper for independent, worker-local RandomX VMs. */
class RandomXMiningContext
{
public:
    RandomXMiningContext();
    ~RandomXMiningContext();
    RandomXMiningContext(const RandomXMiningContext&) = delete;
    RandomXMiningContext& operator=(const RandomXMiningContext&) = delete;

    bool Initialize();
    bool Initialize(const RandomXMiningOptions& options);
    bool CreateWorker(std::unique_ptr<RandomXMiningWorker>& worker);
    RandomXMiningInfo Info() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

class RandomXMiningWorker
{
public:
    ~RandomXMiningWorker();
    RandomXMiningWorker(const RandomXMiningWorker&) = delete;
    RandomXMiningWorker& operator=(const RandomXMiningWorker&) = delete;

    bool Hash(const BlockHeader& header, Hash256& hash) const;

private:
    friend class RandomXMiningContext;
    struct State;
    explicit RandomXMiningWorker(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

PowInteger WorkForBits(
    std::uint32_t bits);

namespace testing {

enum class RandomXFailurePoint
{
    None,
    CacheAllocation,
    VmAllocation,
    Calculation
};

void SetRandomXFailurePoint(
    RandomXFailurePoint point) noexcept;

} // namespace testing

} // namespace q512
