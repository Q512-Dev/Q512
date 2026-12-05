#pragma once

#include "node/endpoint.hpp"

#include <cstddef>
#include <vector>

namespace q512 {

/*
 * Hardcoded mainnet seeds. Deliberately empty: the source tree ships no
 * peer addresses or DNS names. Operators add peers with addnode= in
 * q512.conf from the launch announcement.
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
