#pragma once

#include <cstdint>

#include "consensus/chain_params.hpp"
#include "consensus/validation.hpp"
#include "core/types.hpp"

namespace q512 {

/*
 * Consensus domain for the reserved Q512-native merge-mining format.
 * The terminating NUL is part of the domain bytes.
 */
inline constexpr char MERGE_MINING_V1_DOMAIN[] =
    "Q512/merge-mining/v1\0";

inline constexpr char MERGE_MINING_CHILD_V1_DOMAIN[] =
    "Q512/merge-mining/child-precommitment/v1\0";

Hash256 ComputeAuxiliaryChildCommitment(
    const BlockHeader& header);

Hash256 ComputeAuxiliaryProofCommitment(
    const AuxiliaryProof& proof);

bool HasAuxiliaryProofData(
    const AuxiliaryProof& proof);

ValidationResult ValidateMergeMiningProof(
    const Block& block,
    std::uint64_t branch_height,
    const ChainParams& params);

} // namespace q512
