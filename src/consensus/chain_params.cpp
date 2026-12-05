#include "consensus/chain_params.hpp"

#include "consensus/consensus.hpp"
#include "consensus/pow.hpp"

#include <array>
#include <limits>

namespace q512 {

namespace {

constexpr std::array<ConsensusDeployment, 3>
    MAINNET_DEPLOYMENTS{{
        {ConsensusFeature::MergeMiningV1, 1,
         NO_ACTIVATION_HEIGHT, NO_ACTIVATION_HEIGHT},
        {ConsensusFeature::SlhDsaSha2_192s, 1,
         NO_ACTIVATION_HEIGHT, NO_ACTIVATION_HEIGHT},
        {ConsensusFeature::HashSuiteV2, 1,
         NO_ACTIVATION_HEIGHT, NO_ACTIVATION_HEIGHT}
    }};

constexpr std::array<ConsensusDeployment, 3>
    TESTNET_DEPLOYMENTS = MAINNET_DEPLOYMENTS;

constexpr std::array<ConsensusDeployment, 3>
    REGTEST_DEPLOYMENTS = MAINNET_DEPLOYMENTS;

static_assert(HasValidConsensusDeployments(
    MAINNET_DEPLOYMENTS.data(), MAINNET_DEPLOYMENTS.size()));
static_assert(HasValidConsensusDeployments(
    TESTNET_DEPLOYMENTS.data(), TESTNET_DEPLOYMENTS.size()));
static_assert(HasValidConsensusDeployments(
    REGTEST_DEPLOYMENTS.data(), REGTEST_DEPLOYMENTS.size()));

bool ValidSubsidyParameters(
    const ChainParams& params)
{
    return MoneyRange(params.initial_subsidy) &&
        MoneyRange(params.tail_subsidy) &&
        params.initial_subsidy >= params.tail_subsidy &&
        params.tail_subsidy > 0 &&
        params.subsidy_epoch_length != 0 &&
        params.subsidy_reduction_denominator != 0 &&
        params.subsidy_reduction_numerator <
            params.subsidy_reduction_denominator &&
        (params.subsidy_reduction_numerator == 0 ||
         static_cast<std::uint64_t>(params.initial_subsidy) <=
            std::numeric_limits<std::uint64_t>::max() /
                params.subsidy_reduction_numerator);
}

Amount SubsidyForEpoch(
    std::uint64_t epoch,
    const ChainParams& params)
{
    if (!ValidSubsidyParameters(params)) {
        return 0;
    }

    Amount subsidy = params.initial_subsidy;

    while (epoch != 0 && subsidy > params.tail_subsidy) {
        const auto scaled =
            static_cast<std::uint64_t>(subsidy) *
            params.subsidy_reduction_numerator;

        subsidy = static_cast<Amount>(
            scaled /
            params.subsidy_reduction_denominator);

        if (subsidy < params.tail_subsidy) {
            subsidy = params.tail_subsidy;
        }

        --epoch;
    }

    return subsidy;
}

bool AddIssuance(
    std::uint64_t subsidy,
    std::uint64_t count,
    std::uint64_t& total)
{
    if (subsidy != 0 &&
        count >
            (std::numeric_limits<std::uint64_t>::max() - total) /
                subsidy) {
        return false;
    }

    total += subsidy * count;
    return true;
}

} // namespace

/*
 * Frozen launch genesis. See docs/LAUNCH_CONSENSUS.md ("Frozen mainnet
 * genesis") for the derivation of every value here. Changing any of them
 * creates a different chain.
 */
const ChainParams& LaunchMainnetParams()
{
    static const ChainParams params{
        Network::Mainnet,

        0x5135314d, /* "Q51M" */
        0x51354d31, /* "Q5M1" */
        51212,
        51213,
        "q5",

        /* About 15,000,000 expected hashes: 125 kH/s at 120 seconds. */
        LAUNCH_GENESIS_BITS,

        1796400133, /* 2026-12-04 16:02:13 UTC */

        8012189769,

        GenesisStatus::FinalLaunch,

        INITIAL_SUBSIDY,
        TAIL_SUBSIDY,
        BLOCKS_PER_SUBSIDY_EPOCH,
        SUBSIDY_REDUCTION_NUMERATOR,
        SUBSIDY_REDUCTION_DENOMINATOR,

        Hash256{
            0x44, 0x2d, 0x0e, 0x84, 0xe0, 0x79, 0x6b, 0x39,
            0x58, 0x71, 0xa6, 0x03, 0x0b, 0x0f, 0xdc, 0x1a,
            0x1f, 0x15, 0x41, 0x03, 0xfa, 0x38, 0x1b, 0xfa,
            0x97, 0x51, 0x89, 0x4d, 0xa8, 0xb3, 0x83, 0x38
        },

        TARGET_BLOCK_TIME_SECONDS,
        LAUNCH_POW_LIMIT_BITS,
        ASERT_HALF_LIFE_SECONDS,

        MAINNET_DEPLOYMENTS.data(),
        MAINNET_DEPLOYMENTS.size(),

        LAUNCH_GENESIS_MESSAGE
    };

    return params;
}

/*
 * Development chain used by devtest packages. It keeps the original
 * provisional genesis so existing devtest meshes stay compatible, but its
 * magic and chain id differ from the launch chain, so the two never mix.
 */
const ChainParams& DevtestMainnetParams()
{
    static const ChainParams params{
        Network::Mainnet,

        0x51353132, /* "Q512" */
        0x51354d4e, /* "Q5MN" */
        51212,
        51213,
        "q5",

        TRIVIAL_REGTEST_POW_BITS,

        1767225600,

        26,

        GenesisStatus::ProvisionalDevelopment,

        INITIAL_SUBSIDY,
        TAIL_SUBSIDY,
        BLOCKS_PER_SUBSIDY_EPOCH,
        SUBSIDY_REDUCTION_NUMERATOR,
        SUBSIDY_REDUCTION_DENOMINATOR,

        Hash256{
            0x4b, 0xdb, 0xaf, 0x25, 0x26, 0xf3, 0x27, 0xdf,
            0x5a, 0xa6, 0x67, 0x85, 0xe1, 0xee, 0x53, 0x7f,
            0xaf, 0x18, 0x8a, 0x8a, 0xe3, 0xd0, 0x53, 0x05,
            0x00, 0xf7, 0x40, 0xaa, 0xc8, 0x63, 0xc5, 0x01
        },

        TARGET_BLOCK_TIME_SECONDS,
        TRIVIAL_REGTEST_POW_BITS,
        ASERT_HALF_LIFE_SECONDS,

        MAINNET_DEPLOYMENTS.data(),
        MAINNET_DEPLOYMENTS.size()
    };

    return params;
}

const ChainParams& MainnetParams()
{
#if Q512_ENABLE_PROVISIONAL_MAINNET
    return DevtestMainnetParams();
#else
    return LaunchMainnetParams();
#endif
}

const ChainParams& TestnetParams()
{
    static const ChainParams params{
        Network::Testnet,
        0x51355432, /* "Q5T2" */
        0x5135544e, /* "Q5TN" */
        52212,
        52213,
        "tq5",
        TRIVIAL_REGTEST_POW_BITS,
        1767225601,
        26,
        GenesisStatus::ProvisionalDevelopment,
        INITIAL_SUBSIDY,
        TAIL_SUBSIDY,
        BLOCKS_PER_SUBSIDY_EPOCH,
        SUBSIDY_REDUCTION_NUMERATOR,
        SUBSIDY_REDUCTION_DENOMINATOR,
        Hash256{
            0xaf, 0xd8, 0xec, 0x85, 0x8e, 0xf9, 0x22, 0x38,
            0x27, 0x28, 0x76, 0x13, 0x6f, 0x58, 0x62, 0x7d,
            0x86, 0xf5, 0x42, 0x15, 0xcc, 0x6d, 0xa9, 0x12,
            0x2b, 0x60, 0xbf, 0xe4, 0x00, 0x03, 0x8a, 0xea
        },
        TARGET_BLOCK_TIME_SECONDS,
        TRIVIAL_REGTEST_POW_BITS,
        ASERT_HALF_LIFE_SECONDS,

        TESTNET_DEPLOYMENTS.data(),
        TESTNET_DEPLOYMENTS.size()
    };

    return params;
}

const ChainParams& RegtestParams()
{
    static const ChainParams params{
        Network::Regtest,
        0x51355232, /* "Q5R2" */
        0x51355247, /* "Q5RG" */
        53212,
        53213,
        "rq5",
        TRIVIAL_REGTEST_POW_BITS,
        1767225602,
        8,
        GenesisStatus::RegressionTest,
        INITIAL_SUBSIDY,
        TAIL_SUBSIDY,
        BLOCKS_PER_SUBSIDY_EPOCH,
        SUBSIDY_REDUCTION_NUMERATOR,
        SUBSIDY_REDUCTION_DENOMINATOR,
        Hash256{
            0xa2, 0x60, 0xb7, 0x19, 0x2c, 0x40, 0x14, 0x9c,
            0x4b, 0x48, 0x91, 0xd1, 0x42, 0x44, 0x18, 0xce,
            0x0f, 0x9e, 0x02, 0x7a, 0x57, 0x91, 0x81, 0x03,
            0x1f, 0xb5, 0xf6, 0xa5, 0x64, 0x51, 0xf0, 0xf2
        },
        TARGET_BLOCK_TIME_SECONDS,
        TRIVIAL_REGTEST_POW_BITS,
        ASERT_HALF_LIFE_SECONDS,

        REGTEST_DEPLOYMENTS.data(),
        REGTEST_DEPLOYMENTS.size()
    };

    return params;
}

const ChainParams& ParamsForNetwork(Network network)
{
    switch (network) {
    case Network::Mainnet:
        return MainnetParams();
    case Network::Testnet:
        return TestnetParams();
    case Network::Regtest:
        return RegtestParams();
    }

    return MainnetParams();
}

bool ValidateChainParameters(
    const ChainParams& params)
{
    Hash256 genesis_target{};
    Hash256 pow_limit_target{};

    const bool genesis_status_valid =
        (params.network == Network::Mainnet &&
         (params.genesis_status == GenesisStatus::ProvisionalDevelopment ||
          params.genesis_status == GenesisStatus::FinalLaunch)) ||
        (params.network == Network::Testnet &&
         params.genesis_status == GenesisStatus::ProvisionalDevelopment) ||
        (params.network == Network::Regtest &&
         params.genesis_status == GenesisStatus::RegressionTest);

    return genesis_status_valid &&
        params.target_spacing != 0 &&
        params.asert_half_life != 0 &&
        CompactToTarget(params.genesis_bits, genesis_target) &&
        CompactToTarget(params.pow_limit_bits, pow_limit_target) &&
        TargetToInteger(genesis_target) <=
            TargetToInteger(pow_limit_target) &&
        HasValidConsensusDeployments(
            params.deployments,
            params.deployment_count) &&
        ValidSubsidyParameters(params);
}

bool IsFinalMainnetLaunchConfiguration(
    const ChainParams& params)
{
    Hash256 genesis_target_bytes{};
    Hash256 pow_limit_target_bytes{};
    Hash256 development_target_bytes{};

    if (params.network != Network::Mainnet ||
        params.genesis_status != GenesisStatus::FinalLaunch ||
        params.genesis_bits == TRIVIAL_REGTEST_POW_BITS ||
        params.pow_limit_bits == TRIVIAL_REGTEST_POW_BITS ||
        !CompactToTarget(params.genesis_bits, genesis_target_bytes) ||
        !CompactToTarget(params.pow_limit_bits, pow_limit_target_bytes) ||
        !CompactToTarget(
            TRIVIAL_REGTEST_POW_BITS,
            development_target_bytes)) {
        return false;
    }

    const PowInteger genesis_target =
        TargetToInteger(genesis_target_bytes);
    const PowInteger pow_limit_target =
        TargetToInteger(pow_limit_target_bytes);
    const PowInteger development_target =
        TargetToInteger(development_target_bytes);
    const PowInteger minimum_ratio =
        MIN_FINAL_LAUNCH_TARGET_RATIO;

    return genesis_target > 0 &&
        pow_limit_target > 0 &&
        genesis_target <= pow_limit_target &&
        genesis_target <= pow_limit_target / minimum_ratio &&
        genesis_target <= development_target / minimum_ratio;
}

bool BuildAllowsProvisionalMainnet() noexcept
{
#if Q512_ENABLE_PROVISIONAL_MAINNET
    return true;
#else
    return false;
#endif
}

bool ValidateNodeLaunchPolicy(
    const ChainParams& params,
    bool allow_provisional_mainnet)
{
    if (!ValidateChainParameters(params)) {
        return false;
    }

    if (params.network != Network::Mainnet) {
        return true;
    }

    if (params.genesis_status == GenesisStatus::FinalLaunch) {
        return IsFinalMainnetLaunchConfiguration(params);
    }

    return BuildAllowsProvisionalMainnet() &&
        params.genesis_status ==
            GenesisStatus::ProvisionalDevelopment &&
        allow_provisional_mainnet;
}

std::string_view AddressHrpForNetwork(Network network)
{
    switch (network) {
    case Network::Mainnet:
        return MainnetParams().address_hrp;
    case Network::Testnet:
        return TestnetParams().address_hrp;
    case Network::Regtest:
        return RegtestParams().address_hrp;
    }

    return {};
}

Amount BlockSubsidy(
    std::uint64_t height,
    const ChainParams& params)
{
    if (!ValidSubsidyParameters(params)) {
        return 0;
    }

    return SubsidyForEpoch(
        height / params.subsidy_epoch_length,
        params);
}

bool CumulativeBlockSubsidy(
    std::uint64_t block_count,
    std::uint64_t& issuance,
    const ChainParams& params)
{
    issuance = 0;

    if (!ValidSubsidyParameters(params)) {
        return false;
    }

    std::uint64_t remaining = block_count;
    std::uint64_t epoch = 0;

    while (remaining != 0) {
        const Amount amount = SubsidyForEpoch(epoch, params);
        const std::uint64_t count =
            remaining < params.subsidy_epoch_length
                ? remaining
                : params.subsidy_epoch_length;

        if (!AddIssuance(
                static_cast<std::uint64_t>(amount),
                count,
                issuance)) {
            issuance = 0;
            return false;
        }

        remaining -= count;

        if (amount == params.tail_subsidy) {
            if (!AddIssuance(
                    static_cast<std::uint64_t>(amount),
                    remaining,
                    issuance)) {
                issuance = 0;
                return false;
            }

            remaining = 0;
        }

        ++epoch;
    }

    return true;
}

} // namespace q512
