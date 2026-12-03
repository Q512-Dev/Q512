#pragma once

#include "consensus/chain_params.hpp"
#include "consensus/validation.hpp"
#include "core/types.hpp"

namespace q512 {

bool ValidateTransaction(
    const Transaction& tx,
    const ChainParams& params = MainnetParams()
);

ValidationResult ValidateTransactionDetailed(
    const Transaction& tx,
    const ChainParams& params = MainnetParams()
);

bool ValidateCoinbaseTransaction(
    const Transaction& tx,
    std::uint64_t height
);

ValidationResult ValidateCoinbaseTransactionDetailed(
    const Transaction& tx,
    std::uint64_t height
);

} // namespace q512
