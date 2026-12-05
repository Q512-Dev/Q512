#pragma once

#include "node/endpoint.hpp"

#include <cstddef>
#include <vector>

namespace q512 {

/*
 * Hardcoded mainnet seed: the launch seed node only. Production nodes dial
 * it as a persistent peer in addition to any addnode= lines, unless started
 * with --connect, --no-seeds or seeds=0. More peers come from addnode= and
 * address gossip.
 */
inline const NetworkEndpoint kMainnetSeeds[] = {
    NetworkEndpoint{"167.99.161.89", 51212},
};

inline std::vector<NetworkEndpoint> DefaultMainnetSeeds()
{
    std::vector<NetworkEndpoint> seeds;
    for (const auto& seed : kMainnetSeeds) {
        if (!seed.host.empty() && seed.port != 0) {
            seeds.push_back(seed);
        }
    }
    return seeds;
}

} // namespace q512
