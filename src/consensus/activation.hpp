#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace q512 {

struct ChainParams;

enum class ConsensusFeature : std::uint16_t
{
    MergeMiningV1 = 1,
    SlhDsaSha2_192s = 2,
    HashSuiteV2 = 3
};

enum class FeatureState
{
    Unknown,
    Inactive,
    Active
};

inline constexpr std::uint64_t NO_ACTIVATION_HEIGHT =
    std::numeric_limits<std::uint64_t>::max();

struct ConsensusDeployment
{
    ConsensusFeature feature;
    std::uint32_t minimum_consensus_version;
    std::uint64_t activation_height;
    std::uint64_t sunset_height;
};

constexpr bool HasUniqueConsensusDeployments(
    const ConsensusDeployment* deployments,
    std::size_t deployment_count)
{
    if (deployments == nullptr) {
        return deployment_count == 0;
    }

    for (std::size_t i = 0; i < deployment_count; ++i) {
        for (std::size_t j = i + 1; j < deployment_count; ++j) {
            if (deployments[i].feature == deployments[j].feature) {
                return false;
            }
        }
    }

    return true;
}

constexpr bool IsKnownConsensusFeature(
    ConsensusFeature feature)
{
    switch (feature) {
    case ConsensusFeature::MergeMiningV1:
    case ConsensusFeature::SlhDsaSha2_192s:
    case ConsensusFeature::HashSuiteV2:
        return true;
    }
    return false;
}

constexpr bool HasValidConsensusDeployments(
    const ConsensusDeployment* deployments,
    std::size_t deployment_count)
{
    if (!HasUniqueConsensusDeployments(deployments, deployment_count)) {
        return false;
    }
    for (std::size_t i = 0; i < deployment_count; ++i) {
        if (!IsKnownConsensusFeature(deployments[i].feature)) {
            return false;
        }
    }
    return true;
}

FeatureState EvaluateFeatureState(
    const ConsensusDeployment* deployments,
    std::size_t deployment_count,
    ConsensusFeature feature,
    std::uint64_t branch_height,
    std::uint32_t consensus_version);

FeatureState GetFeatureState(
    const ChainParams& params,
    ConsensusFeature feature,
    std::uint64_t branch_height);

} // namespace q512
