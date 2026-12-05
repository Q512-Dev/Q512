#pragma once

#include "consensus/activation.hpp"
#include "core/types.hpp"

#include <cstddef>
#include <string_view>

namespace q512 {

inline constexpr std::uint32_t TRIVIAL_REGTEST_POW_BITS =
    0x207fffff;

/*
 * The existing pre-launch model explicitly covers a 100x hashrate loss.
 * The next exact power of two provides a deterministic safety boundary:
 * final launch difficulty must begin with at least seven ASERT half-lives
 * of easing headroom and at least the same work factor over development.
 * This is only a guardrail. Launch operators still derive genesis_bits from
 * measured, publicly committed launch hashrate at the 120-second target and
 * coordinate the final timestamp/hash shortly before launch.
 */
inline constexpr std::uint64_t MIN_FINAL_LAUNCH_TARGET_RATIO = 128;

/*
 * Frozen launch values. Genesis bits give about 15,000,000 expected
 * RandomX hashes per block: 125 kH/s of network hashrate at the
 * 120-second target. The PoW limit (about 65,537 hashes per block) is the
 * floor ASERT can ease to, 228x easier than genesis.
 */
inline constexpr std::uint32_t LAUNCH_GENESIS_BITS = 0x1e011e54;
inline constexpr std::uint32_t LAUNCH_POW_LIMIT_BITS = 0x1f00ffff;
inline constexpr std::string_view LAUNCH_GENESIS_MESSAGE =
    "nsa.gov 02/Dec/2026 NSA Advises Immediate Transition to "
    "Post-Quantum Cryptography to Protect National Security Systems";

enum class GenesisStatus : std::uint8_t
{
    ProvisionalDevelopment = 1,
    FinalLaunch = 2,
    RegressionTest = 3
};

struct ChainParams {
    Network network;
    std::uint32_t network_magic;
    std::uint32_t chain_id;
    std::uint16_t default_p2p_port;
    std::uint16_t default_rpc_port;
    std::string_view address_hrp;
    std::uint32_t genesis_bits;
    std::uint64_t genesis_timestamp;
    std::uint64_t genesis_nonce;
    GenesisStatus genesis_status;

    /* All subsidy fields are denominated in base units. */
    Amount initial_subsidy;
    Amount tail_subsidy;
    std::uint64_t subsidy_epoch_length;
    std::uint64_t subsidy_reduction_numerator;
    std::uint64_t subsidy_reduction_denominator;

    Hash256 genesis_hash;

    std::uint64_t target_spacing;
    std::uint32_t pow_limit_bits;
    std::uint64_t asert_half_life;

    const ConsensusDeployment* deployments;
    std::size_t deployment_count;

    /*
     * Optional text committed in a zero-value, unspendable second output
     * of the genesis coinbase. Empty for development and test chains.
     */
    std::string_view genesis_message{};
};

/*
 * MainnetParams() is the chain a build runs as "mainnet":
 *  - production builds (Q512_ENABLE_PROVISIONAL_MAINNET=0): the frozen
 *    launch chain, LaunchMainnetParams();
 *  - devtest builds (Q512_ENABLE_PROVISIONAL_MAINNET=1): the separate
 *    development chain, DevtestMainnetParams(), which has its own genesis,
 *    network magic and chain id and still requires
 *    --development-allow-provisional-mainnet.
 * Both are always defined so tests can check that they cannot mix.
 */
const ChainParams& MainnetParams();
const ChainParams& LaunchMainnetParams();
const ChainParams& DevtestMainnetParams();
const ChainParams& TestnetParams();
const ChainParams& RegtestParams();

const ChainParams& ParamsForNetwork(Network network);

bool ValidateChainParameters(
    const ChainParams& params);

bool ValidateNodeLaunchPolicy(
    const ChainParams& params,
    bool allow_provisional_mainnet);

bool BuildAllowsProvisionalMainnet() noexcept;

bool IsFinalMainnetLaunchConfiguration(
    const ChainParams& params);

std::string_view AddressHrpForNetwork(Network network);

Amount BlockSubsidy(
    std::uint64_t height,
    const ChainParams& params = MainnetParams()
);

/*
 * Returns the theoretical scheduled issuance for block heights
 * [0, block_count). The canonical height-zero output is deliberately
 * zero, so actual maximum spendable issuance is one initial subsidy
 * lower whenever block_count is nonzero.
 */
bool CumulativeBlockSubsidy(
    std::uint64_t block_count,
    std::uint64_t& issuance,
    const ChainParams& params = MainnetParams());

} // namespace q512
