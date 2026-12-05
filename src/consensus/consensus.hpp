#pragma once

#include <cstddef>
#include <cstdint>

#include "core/types.hpp"
#include "crypto/crypto_constants.hpp"

namespace q512 {

constexpr std::uint32_t CONSENSUS_VERSION = 1;

constexpr std::uint32_t BLOCK_VERSION = 1;
constexpr std::uint32_t TRANSACTION_VERSION = 1;

constexpr std::uint64_t TARGET_BLOCK_TIME_SECONDS = 120;
/* One-hour half-life: sized so a 50 kH/s-class CPU joining a 100-150 kH/s
   genesis (see docs/LAUNCH_CONSENSUS.md) does not produce a burst of
   instant blocks, while a too-hard start still eases within hours. */
constexpr std::uint64_t ASERT_HALF_LIFE_SECONDS = 60 * 60;
constexpr std::size_t ASERT_TIMESTAMP_MEDIAN_WINDOW = 3;
constexpr std::uint64_t ASERT_BOOTSTRAP_BLOCKS = 3;

constexpr std::uint64_t MAX_BLOCK_SIZE = 2 * 1024 * 1024;

constexpr std::size_t MAX_ENCRYPTED_PAYLOAD_SIZE = 512;

constexpr std::size_t MAX_OUTPUT_SCRIPT_SIZE = 10 * 1024;
constexpr std::size_t LEGACY_OWNER_COMMITMENT_SIZE = 32;

/* Height-zero only: a zero-value genesis data output is the marker byte
   followed by the committed text. */
constexpr std::uint8_t GENESIS_MESSAGE_MARKER = 0x6a;
constexpr std::size_t MAX_GENESIS_MESSAGE_SCRIPT_SIZE = 256;
constexpr std::size_t MAX_TRANSACTION_INPUTS = 4096;
constexpr std::size_t MAX_TRANSACTION_OUTPUTS = 4096;
constexpr std::size_t MAX_BLOCK_TRANSACTIONS = 10000;

constexpr std::uint8_t AUXILIARY_PROOF_VERSION = 1;
constexpr std::size_t MAX_AUXILIARY_PARENT_IDENTITY_SIZE = 64;
constexpr std::size_t MAX_AUXILIARY_PARENT_HEADER_SIZE = 8 * 1024;
constexpr std::size_t MAX_AUXILIARY_COMMITMENT_PROOF_SIZE = 64 * 1024;
constexpr std::size_t MAX_AUXILIARY_MERKLE_BRANCH = 64;
constexpr std::size_t MAX_AUXILIARY_PARENT_POW_PROOF_SIZE = 128 * 1024;
constexpr std::size_t MAX_AUXILIARY_PROOF_SIZE = 256 * 1024;

constexpr std::uint64_t COINBASE_MATURITY = 100;
constexpr std::size_t MEDIAN_TIME_PAST_WINDOW = 11;
constexpr std::uint64_t MAX_FUTURE_BLOCK_TIME_SECONDS = 2 * 60 * 60;

constexpr Amount MAX_MONEY = 21'000'000 * COIN;

constexpr Amount INITIAL_SUBSIDY = 25 * COIN;
constexpr Amount TAIL_SUBSIDY = COIN;
constexpr std::uint64_t BLOCKS_PER_SUBSIDY_EPOCH = 262800;
constexpr std::uint64_t SUBSIDY_REDUCTION_NUMERATOR = 4;
constexpr std::uint64_t SUBSIDY_REDUCTION_DENOMINATOR = 5;

constexpr bool MoneyRange(Amount value)
{
    return value >= 0 && value <= MAX_MONEY;
}

} // namespace q512
