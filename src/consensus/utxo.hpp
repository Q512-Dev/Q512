#pragma once

#include "consensus/validation.hpp"
#include "core/types.hpp"

#include <map>

namespace q512 {

struct UtxoEntry {
    TxOutput output;
    std::uint64_t originating_height{0};
    bool coinbase{false};
};

using UtxoSet = std::map<OutPoint, UtxoEntry>;

bool ValidateTransactionInputs(
    const Transaction& tx,
    const UtxoSet& utxos,
    std::uint64_t spending_height
);

ValidationResult ValidateTransactionInputsDetailed(
    const Transaction& tx,
    const UtxoSet& utxos,
    std::uint64_t spending_height
);

bool GetTransactionFee(
    const Transaction& tx,
    const UtxoSet& utxos,
    std::uint64_t spending_height,
    std::uint64_t& fee
);

ValidationResult GetTransactionFeeDetailed(
    const Transaction& tx,
    const UtxoSet& utxos,
    std::uint64_t spending_height,
    std::uint64_t& fee
);

bool ApplyTransaction(
    const Transaction& tx,
    UtxoSet& utxos,
    std::uint64_t spending_height
);

} // namespace q512
