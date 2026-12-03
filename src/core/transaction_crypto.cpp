#include "core/transaction_crypto.hpp"

#include "core/serialize.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"

#include <array>

namespace q512 {

Bytes SerializeTransactionForSigning(
    const Transaction& tx,
    const ChainParams& params)
{
    /* "Q512/tx-sign/v1\0" */
    static constexpr std::array<Byte, 16> domain{
        'Q', '5', '1', '2', '/',
        't', 'x', '-', 's', 'i', 'g', 'n', '/',
        'v', '1', 0
    };

    Bytes result(
        domain.begin(),
        domain.end());

    /* Prevent a signature from authorizing the same spend on another chain. */
    WriteU32(result, params.chain_id);

    const Bytes serialized =
        SerializeTransactionIdentity(tx);

    result.insert(
        result.end(),
        serialized.begin(),
        serialized.end());

    return result;
}

Hash256 TransactionId(
    const Transaction& tx)
{
    return Hash256Bytes(
        SerializeTransactionIdentity(tx));
}

Hash256 TransactionAuthenticationHash(
    const Transaction& tx)
{
    return Hash256Bytes(
        SerializeTransaction(tx));
}

bool SignTransaction(
    Transaction& tx,
    const Bytes& secret_key,
    const ChainParams& params)
{
    if (secret_key.empty()) {
        return false;
    }

    KeyPair keypair;

    keypair.secret_key = secret_key;
    keypair.public_key = tx.public_key;

    if (keypair.public_key.empty()) {
        return false;
    }

    /* Signing and KEM selection are independent wire decisions. */
    tx.signature_algorithm =
        SignatureAlgorithm::ML_DSA_87;

    const Bytes message =
        SerializeTransactionForSigning(tx, params);

    const Signature signature =
        Sign(message, keypair);

    if (signature.bytes.empty()) {
        return false;
    }

    tx.signature_algorithm =
        signature.algorithm;

    tx.signature =
        signature.bytes;

    return true;
}

bool VerifyTransactionSignature(
    const Transaction& tx,
    const ChainParams& params)
{
    if (tx.public_key.empty() ||
        tx.signature.empty()) {
        return false;
    }

    if (tx.signature_algorithm !=
        SignatureAlgorithm::ML_DSA_87) {
        return false;
    }

    Signature signature;

    signature.algorithm =
        tx.signature_algorithm;

    signature.bytes =
        tx.signature;

    const Bytes message =
        SerializeTransactionForSigning(tx, params);

    return Verify(
        message,
        signature,
        tx.public_key);
}

} // namespace q512
