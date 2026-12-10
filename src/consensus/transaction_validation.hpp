#pragma once

#include "consensus/chain_params.hpp"
#include "consensus/validation.hpp"
#include "core/types.hpp"

namespace q512 {

bool ValidateTransaction(
    const Transaction& tx,
    const ChainParams& params = MainnetParams()
);

/*
 * verify_signature=false skips ONLY the ML-DSA signature check (every other
 * structural check still runs). It exists for the optional checkpoint
 * fast-sync mode and must never be false for live relay/mempool admission.
 */
ValidationResult ValidateTransactionDetailed(
    const Transaction& tx,
    const ChainParams& params = MainnetParams(),
    bool verify_signature = true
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
