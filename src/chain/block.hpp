#pragma once

#include <cstdint>

#include "consensus/chain_params.hpp"
#include "consensus/validation.hpp"
#include "core/types.hpp"

namespace q512 {

BlockHash BlockHashOf(const Block& block);

Hash256 ComputeMerkleRoot(
    const std::vector<Transaction>& transactions
);

bool ValidateBlockStructure(
    const Block& block,
    std::uint64_t height,
    const ChainParams& params = MainnetParams()
);

/*
 * verify_signatures=false skips only the per-transaction ML-DSA signature
 * check (PoW, merkle root, sizes, coinbase and all other structure checks
 * still run). Used solely by the optional checkpoint fast-sync mode.
 */
ValidationResult ValidateBlockStructureDetailed(
    const Block& block,
    std::uint64_t height,
    const ChainParams& params = MainnetParams(),
    bool verify_signatures = true
);

} // namespace q512
