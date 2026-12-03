#pragma once

#include "consensus/chain_params.hpp"
#include "core/types.hpp"

namespace q512 {

Transaction BuildGenesisCoinbase(
    const ChainParams& params);

Block BuildGenesisBlock(
    const ChainParams& params = MainnetParams());

} // namespace q512
