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

/* Non-consensus helper for independent, worker-local RandomX VMs. */
class RandomXMiningContext
{
public:
    RandomXMiningContext();
    ~RandomXMiningContext();
    RandomXMiningContext(const RandomXMiningContext&) = delete;
    RandomXMiningContext& operator=(const RandomXMiningContext&) = delete;

    bool Initialize();
    bool CreateWorker(std::unique_ptr<RandomXMiningWorker>& worker);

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
