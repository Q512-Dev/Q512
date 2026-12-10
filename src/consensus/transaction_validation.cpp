#include "consensus/transaction_validation.hpp"

#include "consensus/consensus.hpp"
#include "consensus/algorithms.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/crypto_constants.hpp"

namespace q512 {

namespace {

ValidationResult ValidateOutput(
    const TxOutput& output)
{
    if (!MoneyRange(output.value)) {
        return {RejectReason::BadFee};
    }

    /*
     * Every spendable output must contain exactly one
     * 32-byte ownership commitment.
     *
     * The commitment is SHA-256(public_key).
     */
    if (output.script.size() !=
        LEGACY_OWNER_COMMITMENT_SIZE) {
        return {RejectReason::BadOwner};
    }

    return {};
}

ValidationResult ValidateEncryptedPayload(
    const Transaction& tx)
{
    if (tx.payload.version != ENCRYPTED_PAYLOAD_VERSION ||
        !IsActiveKemAlgorithm(
            tx.payload.kem_algorithm)) {
        return {RejectReason::BadKem};
    }

    if (tx.payload.kem_ciphertext.size() != ML_KEM_1024_CIPHERTEXT_SIZE) {
        return {RejectReason::BadKem};
    }

    if (tx.payload.nonce.size() != AES_GCM_NONCE_SIZE) {
        return {RejectReason::BadKem};
    }

    if (tx.payload.tag.size() != AES_GCM_TAG_SIZE) {
        return {RejectReason::BadKem};
    }

    if (tx.payload.ciphertext.size() >
        MAX_ENCRYPTED_PAYLOAD_SIZE) {
        return {RejectReason::Oversize};
    }

    return {};
}

} // namespace

bool ValidateTransaction(
    const Transaction& tx,
    const ChainParams& params)
{
    return ValidateTransactionDetailed(tx, params).IsValid();
}

ValidationResult ValidateTransactionDetailed(
    const Transaction& tx,
    const ChainParams& params,
    bool verify_signature)
{
    if (tx.version != TRANSACTION_VERSION) {
        return {RejectReason::BadVersion};
    }

    if (!IsKnownSignatureAlgorithm(
            tx.signature_algorithm)) {
        return {RejectReason::BadSignature};
    }

    if (!IsActiveSignatureAlgorithm(
            tx.signature_algorithm)) {
        return {RejectReason::InactiveFeature};
    }

    if (tx.inputs.size() > MAX_TRANSACTION_INPUTS ||
        tx.outputs.size() > MAX_TRANSACTION_OUTPUTS) {
        return {RejectReason::Oversize};
    }

    if (tx.inputs.empty() &&
        tx.outputs.empty()) {
        return {RejectReason::BadFee};
    }

    if (tx.outputs.empty()) {
        return {RejectReason::BadFee};
    }

    /*
     * Every normal transaction output must commit to an owner.
     */
    for (const auto& output : tx.outputs) {
        const ValidationResult result =
            ValidateOutput(output);

        if (!result) {
            return result;
        }
    }

    /*
     * Encrypted payloads are optional.
     * If present, they must be structurally valid.
     */
    const bool payload_present =
        !tx.payload.kem_ciphertext.empty() ||
        !tx.payload.nonce.empty() ||
        !tx.payload.tag.empty() ||
        !tx.payload.ciphertext.empty();

    if (payload_present) {
        const ValidationResult result =
            ValidateEncryptedPayload(tx);

        if (!result) {
            return result;
        }
    }
    else if (tx.payload.version !=
             ENCRYPTED_PAYLOAD_VERSION_LEGACY) {
        return {RejectReason::BadVersion};
    }

    /*
     * Normal transactions must identify their signing key.
     */
    if (tx.public_key.empty()) {
        return {RejectReason::BadSignature};
    }

    if (tx.signature.empty()) {
        return {RejectReason::BadSignature};
    }

    /*
     * The ML-DSA signature authenticates the transaction.
     * UTXO validation separately verifies that the public key
     * owns every input being spent.
     */
    if (verify_signature && !VerifyTransactionSignature(tx, params)) {
        return {RejectReason::BadSignature};
    }

    const auto serialized =
        SerializeTransaction(tx);

    if (serialized.size() > MAX_BLOCK_SIZE) {
        return {RejectReason::Oversize};
    }

    return {};
}

bool ValidateCoinbaseTransaction(
    const Transaction& tx,
    std::uint64_t height)
{
    return ValidateCoinbaseTransactionDetailed(
        tx, height).IsValid();
}

ValidationResult ValidateCoinbaseTransactionDetailed(
    const Transaction& tx,
    std::uint64_t height)
{
    if (tx.version != TRANSACTION_VERSION) {
        return {RejectReason::BadVersion};
    }

    if (tx.inputs.size() != 1) {
        return {RejectReason::BadCoinbase};
    }

    if (tx.outputs.size() > MAX_TRANSACTION_OUTPUTS) {
        return {RejectReason::Oversize};
    }

    /*
     * Transaction version 1 permanently assigns the fee field of an
     * unsigned coinbase to its block-height commitment. Height zero
     * therefore preserves the pinned genesis bytes.
     */
    if (height >
            static_cast<std::uint64_t>(MAX_MONEY) ||
        tx.fee != height) {
        return {RejectReason::BadCoinbase};
    }

    if (tx.signature_algorithm !=
        SignatureAlgorithm::ML_DSA_87) {
        return {RejectReason::BadCoinbase};
    }

    const auto& input = tx.inputs[0];

    /*
     * Coinbase must use the null transaction ID.
     */
    for (const auto byte : input.previous.txid) {
        if (byte != 0) {
            return {RejectReason::BadCoinbase};
        }
    }

    /*
     * Coinbase must use the canonical null outpoint index.
     */
    if (input.previous.index != 0xffffffff) {
        return {RejectReason::BadCoinbase};
    }

    if (input.sequence != 0xffffffff) {
        return {RejectReason::BadCoinbase};
    }

    if (tx.outputs.empty()) {
        return {RejectReason::BadCoinbase};
    }

    /*
     * Coinbase transactions are unsigned.
     */
    if (!tx.public_key.empty() ||
        !tx.signature.empty()) {
        return {RejectReason::BadCoinbase};
    }

    for (const auto& output : tx.outputs) {
        if (!MoneyRange(output.value)) {
            return {RejectReason::BadReward};
        }

        /*
         * Mainnet genesis is a fixed, protocol-defined bootstrap
         * transaction. Its fixed output script is intentionally
         * not an ownership commitment.
         *
         * Every subsequent coinbase must use the normal 32-byte
         * ownership commitment format.
         */
        if (height == 0) {
            const bool burn = output.script == Bytes{0x51};
            const bool message =
                output.value == 0 &&
                output.script.size() >= 2 &&
                output.script.size() <= MAX_GENESIS_MESSAGE_SCRIPT_SIZE &&
                output.script.size() != LEGACY_OWNER_COMMITMENT_SIZE &&
                output.script.front() == GENESIS_MESSAGE_MARKER;
            if (!burn && !message) {
                return {RejectReason::BadCoinbase};
            }
        }
        else {
            if (output.script.size() !=
                LEGACY_OWNER_COMMITMENT_SIZE) {
                return {RejectReason::BadOwner};
            }
        }
    }

    if (tx.payload.version !=
            ENCRYPTED_PAYLOAD_VERSION_LEGACY ||
        tx.payload.kem_algorithm !=
            KemAlgorithm::ML_KEM_1024 ||
        !tx.payload.kem_ciphertext.empty() ||
        !tx.payload.nonce.empty() ||
        !tx.payload.tag.empty() ||
        !tx.payload.ciphertext.empty()) {
        return {RejectReason::BadKem};
    }

    return {};
}

} // namespace q512
