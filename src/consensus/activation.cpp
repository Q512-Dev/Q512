#include "consensus/activation.hpp"

#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"

namespace q512 {

FeatureState EvaluateFeatureState(
    const ConsensusDeployment* deployments,
    std::size_t deployment_count,
    ConsensusFeature feature,
    std::uint64_t branch_height,
    std::uint32_t consensus_version)
{
    if (!HasValidConsensusDeployments(
            deployments,
            deployment_count)) {
        return FeatureState::Unknown;
    }

    for (std::size_t i = 0; i < deployment_count; ++i) {
        const ConsensusDeployment& deployment = deployments[i];

        if (deployment.feature != feature) {
            continue;
        }

        if (deployment.activation_height == NO_ACTIVATION_HEIGHT ||
            consensus_version < deployment.minimum_consensus_version ||
            branch_height < deployment.activation_height) {
            return FeatureState::Inactive;
        }

        if (deployment.sunset_height != NO_ACTIVATION_HEIGHT &&
            branch_height >= deployment.sunset_height) {
            return FeatureState::Inactive;
        }

        return FeatureState::Active;
    }

    return FeatureState::Unknown;
}

FeatureState GetFeatureState(
    const ChainParams& params,
    ConsensusFeature feature,
    std::uint64_t branch_height)
{
    return EvaluateFeatureState(
        params.deployments,
        params.deployment_count,
        feature,
        branch_height,
        CONSENSUS_VERSION);
}

} // namespace q512
