#pragma once

#include "node/endpoint.hpp"

#include <cstddef>
#include <vector>

namespace q512 {

/*
 * Hardcoded mainnet seeds, filled when genesis is frozen (Oracle Cloud
 * Always Free ARM is the intended primary seed). Left empty while genesis
 * is provisional so isolated devtest meshes are not accidentally mixed
 * with a public chain of the same genesis hash.
 */
inline const NetworkEndpoint kMainnetSeeds[] = {
    /* e.g. NetworkEndpoint{"seed.example", 51212}, */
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
