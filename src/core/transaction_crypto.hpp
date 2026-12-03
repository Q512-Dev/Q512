#pragma once

#include "consensus/chain_params.hpp"
#include "core/types.hpp"

namespace q512 {

Bytes SerializeTransactionForSigning(
    const Transaction& tx,
    const ChainParams& params = MainnetParams()
);

Hash256 TransactionId(
    const Transaction& tx
);

Hash256 TransactionAuthenticationHash(
    const Transaction& tx
);

bool SignTransaction(
    Transaction& tx,
    const Bytes& secret_key,
    const ChainParams& params = MainnetParams()
);

bool VerifyTransactionSignature(
    const Transaction& tx,
    const ChainParams& params = MainnetParams()
);

} // namespace q512
