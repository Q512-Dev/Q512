#include "consensus/merge_mining.hpp"

#include "consensus/activation.hpp"
#include "consensus/algorithms.hpp"
#include "consensus/consensus.hpp"
#include "core/serialize.hpp"
#include "crypto/hash.hpp"

namespace q512 {

bool HasAuxiliaryProofData(
    const AuxiliaryProof& proof)
{
    return proof.version != AUXILIARY_PROOF_VERSION ||
        proof.parent_chain_id != 0 ||
        proof.parent_consensus_version != 0 ||
        !proof.parent_identity.empty() ||
        !proof.parent_header.empty() ||
        !proof.parent_commitment_proof.empty() ||
        proof.child_commitment != Hash256{} ||
        !proof.child_commitment_branch.empty() ||
        proof.child_commitment_index != 0 ||
        !proof.parent_pow_proof.empty();
}

Hash256 ComputeAuxiliaryChildCommitment(
    const BlockHeader& header)
{
    BlockHeader precommitted = header;
    precommitted.merge_mining_commitment = {};

    const Bytes serialized =
        SerializeBlockHeader(precommitted);

    Bytes committed;
    committed.reserve(
        sizeof(MERGE_MINING_CHILD_V1_DOMAIN) - 1 +
        serialized.size());

    committed.insert(
        committed.end(),
        MERGE_MINING_CHILD_V1_DOMAIN,
        MERGE_MINING_CHILD_V1_DOMAIN +
            sizeof(MERGE_MINING_CHILD_V1_DOMAIN) - 1);

    committed.insert(
        committed.end(),
        serialized.begin(),
        serialized.end());

    return Hash256Bytes(committed);
}

Hash256 ComputeAuxiliaryProofCommitment(
    const AuxiliaryProof& proof)
{
    const Bytes serialized =
        SerializeAuxiliaryProof(proof);

    if (serialized.empty()) {
        throw HashFailure();
    }

    Bytes committed;
    committed.reserve(
        sizeof(MERGE_MINING_V1_DOMAIN) - 1 +
        serialized.size());
    committed.insert(
        committed.end(),
        MERGE_MINING_V1_DOMAIN,
        MERGE_MINING_V1_DOMAIN +
            sizeof(MERGE_MINING_V1_DOMAIN) - 1);
    committed.insert(
        committed.end(),
        serialized.begin(),
        serialized.end());
    return Hash256Bytes(committed);
}

ValidationResult ValidateMergeMiningProof(
    const Block& block,
    std::uint64_t branch_height,
    const ChainParams& params)
{
    const BlockHeader& header = block.header;

    if (!IsKnownMergeMiningFormat(
            header.merge_mining_format)) {
        return {RejectReason::BadMergeMining};
    }

    if (header.merge_mining_format ==
        MergeMiningFormat::None) {
        return header.merge_mining_commitment == Hash256{} &&
                !HasAuxiliaryProofData(block.auxiliary_proof)
            ? ValidationResult{}
            : ValidationResult{RejectReason::BadMergeMining};
    }

    const Bytes serialized_proof =
        SerializeAuxiliaryProof(block.auxiliary_proof);

    if (serialized_proof.empty() ||
        !HasAuxiliaryProofData(block.auxiliary_proof) ||
        block.auxiliary_proof.child_commitment !=
            ComputeAuxiliaryChildCommitment(header) ||
        header.merge_mining_commitment !=
            ComputeAuxiliaryProofCommitment(
                block.auxiliary_proof)) {
        return {RejectReason::BadMergeMining};
    }

    if (GetFeatureState(
            params,
            ConsensusFeature::MergeMiningV1,
            branch_height) != FeatureState::Active) {
        return {RejectReason::InactiveFeature};
    }

    /* Parent-chain-specific proof verification is not implemented yet. */
    return {RejectReason::BadMergeMining};
}

} // namespace q512
