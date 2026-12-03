#pragma once

#include <cstdint>
#include <vector>

#include "chain/chain.hpp"
#include "core/types.hpp"
#include "node/mempool.hpp"

namespace q512 {

struct CoinbaseOnlyBlockTemplate
{
    Block block{};
    std::uint64_t height{0};
    std::uint64_t minimum_timestamp{0};
    Amount coinbase_value{0};
    std::uint64_t total_fees{0};
    std::vector<MempoolEntry> selected_transactions{};
};

bool AssembleCoinbaseOnlyBlockTemplate(
    const NextBlockSnapshot& snapshot,
    const Bytes& payout_ownership_commitment,
    std::uint64_t current_time,
    CoinbaseOnlyBlockTemplate& block_template);

bool BuildMempoolAwareBlockTemplate(
    const NextBlockSnapshot& snapshot,
    const Bytes& payout_ownership_commitment,
    std::uint64_t current_time,
    std::vector<MempoolEntry> candidates,
    CoinbaseOnlyBlockTemplate& block_template);

} // namespace q512
