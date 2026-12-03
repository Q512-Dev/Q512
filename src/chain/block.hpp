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

ValidationResult ValidateBlockStructureDetailed(
    const Block& block,
    std::uint64_t height,
    const ChainParams& params = MainnetParams()
);

} // namespace q512
