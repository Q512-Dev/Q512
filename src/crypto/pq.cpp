#include "crypto/pq.hpp"

#include <oqs/oqs.h>

namespace q512 {

namespace {

constexpr const char* ALGORITHM =
    OQS_SIG_alg_ml_dsa_87;

static_assert(
    ML_DSA_87_PUBLIC_KEY_SIZE ==
    OQS_SIG_ml_dsa_87_length_public_key);
static_assert(
    ML_DSA_87_SECRET_KEY_SIZE ==
    OQS_SIG_ml_dsa_87_length_secret_key);
static_assert(
    ML_DSA_87_SIGNATURE_SIZE ==
    OQS_SIG_ml_dsa_87_length_signature);

} // namespace

KeyPair GenerateKeyPair()
{
    KeyPair result;

    OQS_SIG* sig =
        OQS_SIG_new(ALGORITHM);

    if (sig == nullptr) {
        return result;
    }

    if (sig->length_public_key !=
            ML_DSA_87_PUBLIC_KEY_SIZE ||
        sig->length_secret_key !=
            ML_DSA_87_SECRET_KEY_SIZE ||
        sig->length_signature !=
            ML_DSA_87_SIGNATURE_SIZE) {
        OQS_SIG_free(sig);
        return result;
    }

    result.public_key.resize(
        sig->length_public_key);

    result.secret_key.resize(
        sig->length_secret_key);

    const auto status =
        OQS_SIG_keypair(
            sig,
            result.public_key.data(),
            result.secret_key.data());

    OQS_SIG_free(sig);

    if (status != OQS_SUCCESS) {
        result.public_key.clear();
        result.secret_key.clear();
    }

    return result;
}

Signature Sign(
    const Bytes& message,
    const KeyPair& keypair)
{
    Signature result;

    OQS_SIG* sig =
        OQS_SIG_new(ALGORITHM);

    if (sig == nullptr) {
        return result;
    }

    if (keypair.secret_key.size() !=
            ML_DSA_87_SECRET_KEY_SIZE ||
        keypair.public_key.size() !=
            ML_DSA_87_PUBLIC_KEY_SIZE ||
        sig->length_signature !=
            ML_DSA_87_SIGNATURE_SIZE) {
        OQS_SIG_free(sig);
        return result;
    }

    result.bytes.resize(
        sig->length_signature);

    std::size_t signature_length = 0;

    const auto status =
        OQS_SIG_sign(
            sig,
            result.bytes.data(),
            &signature_length,
            message.data(),
            message.size(),
            keypair.secret_key.data());

    OQS_SIG_free(sig);

    if (status != OQS_SUCCESS) {
        result.bytes.clear();
        return result;
    }

    result.bytes.resize(signature_length);

    return result;
}

bool Verify(
    const Bytes& message,
    const Signature& signature,
    const Bytes& public_key)
{
    if (signature.algorithm !=
        SignatureAlgorithm::ML_DSA_87) {
        return false;
    }

    OQS_SIG* sig =
        OQS_SIG_new(ALGORITHM);

    if (sig == nullptr) {
        return false;
    }

    if (public_key.size() !=
        ML_DSA_87_PUBLIC_KEY_SIZE) {
        OQS_SIG_free(sig);
        return false;
    }

    if (signature.bytes.size() !=
        ML_DSA_87_SIGNATURE_SIZE) {
        OQS_SIG_free(sig);
        return false;
    }

    const auto status =
        OQS_SIG_verify(
            sig,
            message.data(),
            message.size(),
            signature.bytes.data(),
            signature.bytes.size(),
            public_key.data());

    OQS_SIG_free(sig);

    return status == OQS_SUCCESS;
}

} // namespace q512
