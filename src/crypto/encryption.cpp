#include "crypto/encryption.hpp"

#include "consensus/consensus.hpp"

#include <oqs/oqs.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>

#include <limits>
#include <utility>

namespace q512 {

namespace {

static_assert(
    ML_KEM_1024_PUBLIC_KEY_SIZE ==
    OQS_KEM_ml_kem_1024_length_public_key);
static_assert(
    ML_KEM_1024_SECRET_KEY_SIZE ==
    OQS_KEM_ml_kem_1024_length_secret_key);
static_assert(
    ML_KEM_1024_CIPHERTEXT_SIZE ==
    OQS_KEM_ml_kem_1024_length_ciphertext);
static_assert(
    ML_KEM_1024_SHARED_SECRET_SIZE ==
    OQS_KEM_ml_kem_1024_length_shared_secret);

void Cleanse(
    Bytes& bytes)
{
    if (!bytes.empty()) {
        OPENSSL_cleanse(
            bytes.data(),
            bytes.size());

        bytes.clear();
    }
}

bool ValidKem(
    const OQS_KEM* kem)
{
    return
        kem != nullptr &&
        kem->length_public_key ==
            ML_KEM_1024_PUBLIC_KEY_SIZE &&
        kem->length_secret_key ==
            ML_KEM_1024_SECRET_KEY_SIZE &&
        kem->length_ciphertext ==
            ML_KEM_1024_CIPHERTEXT_SIZE &&
        kem->length_shared_secret ==
            ML_KEM_1024_SHARED_SECRET_SIZE;
}

/*
 * ML-KEM-1024 already produces a 256-bit shared secret.
 *
 * HKDF is retained here for explicit Q512 domain separation.
 * The KEM ciphertext is included in the HKDF context so the AES
 * key is bound to this particular encapsulation.
 */
bool DeriveKey(
    const Bytes& shared_secret,
    const Bytes& kem_ciphertext,
    Bytes& key)
{
    if (shared_secret.size() !=
            ML_KEM_1024_SHARED_SECRET_SIZE ||
        kem_ciphertext.size() !=
            ML_KEM_1024_CIPHERTEXT_SIZE) {
        return false;
    }

    key.assign(
        AES_256_KEY_SIZE,
        0);

    EVP_PKEY_CTX* ctx =
        EVP_PKEY_CTX_new_id(
            EVP_PKEY_HKDF,
            nullptr);

    if (ctx == nullptr) {
        key.clear();
        return false;
    }

    // Consensus-adjacent domain label: changing it changes every derived note key.
    static const unsigned char domain[] =
        "Q512 ML-KEM-1024 encrypted note v1";

    bool ok =
        EVP_PKEY_derive_init(ctx) > 0;

    ok = ok &&
        EVP_PKEY_CTX_set_hkdf_md(
            ctx,
            EVP_sha256()) > 0;

    ok = ok &&
        EVP_PKEY_CTX_set1_hkdf_salt(
            ctx,
            domain,
            sizeof(domain) - 1) > 0;

    ok = ok &&
        EVP_PKEY_CTX_set1_hkdf_key(
            ctx,
            shared_secret.data(),
            shared_secret.size()) > 0;

    ok = ok &&
        EVP_PKEY_CTX_add1_hkdf_info(
            ctx,
            kem_ciphertext.data(),
            kem_ciphertext.size()) > 0;

    std::size_t length =
        key.size();

    if (ok) {
        ok =
            EVP_PKEY_derive(
                ctx,
                key.data(),
                &length) > 0;
    }

    EVP_PKEY_CTX_free(ctx);

    if (!ok ||
        length != AES_256_KEY_SIZE) {

        Cleanse(key);
        return false;
    }

    return true;
}

} // namespace

EncryptionKeyPair GenerateEncryptionKeyPair()
{
    EncryptionKeyPair result;

    OQS_KEM* kem =
        OQS_KEM_new(
            OQS_KEM_alg_ml_kem_1024);

    if (!ValidKem(kem)) {
        OQS_KEM_free(kem);
        return result;
    }

    result.public_key.resize(
        kem->length_public_key);

    result.secret_key.resize(
        kem->length_secret_key);

    const OQS_STATUS status =
        OQS_KEM_keypair(
            kem,
            result.public_key.data(),
            result.secret_key.data());

    OQS_KEM_free(kem);

    if (status != OQS_SUCCESS) {
        result.public_key.clear();
        Cleanse(result.secret_key);
    }

    return result;
}

bool ValidateEncryptionKeyPair(
    const EncryptionKeyPair& keypair)
{
    if (keypair.public_key.size() !=
            ML_KEM_1024_PUBLIC_KEY_SIZE ||
        keypair.secret_key.size() !=
            ML_KEM_1024_SECRET_KEY_SIZE) {
        return false;
    }

    OQS_KEM* kem =
        OQS_KEM_new(
            OQS_KEM_alg_ml_kem_1024);

    if (!ValidKem(kem)) {
        OQS_KEM_free(kem);
        return false;
    }

    Bytes ciphertext(
        ML_KEM_1024_CIPHERTEXT_SIZE);
    Bytes encapsulated(
        ML_KEM_1024_SHARED_SECRET_SIZE);
    Bytes decapsulated(
        ML_KEM_1024_SHARED_SECRET_SIZE);

    const bool ok =
        OQS_KEM_encaps(
            kem,
            ciphertext.data(),
            encapsulated.data(),
            keypair.public_key.data()) ==
            OQS_SUCCESS &&
        OQS_KEM_decaps(
            kem,
            decapsulated.data(),
            ciphertext.data(),
            keypair.secret_key.data()) ==
            OQS_SUCCESS &&
        CRYPTO_memcmp(
            encapsulated.data(),
            decapsulated.data(),
            encapsulated.size()) == 0;

    OQS_KEM_free(kem);
    Cleanse(encapsulated);
    Cleanse(decapsulated);
    return ok;
}

bool EncryptPayload(
    const Bytes& plaintext,
    const Bytes& recipient_public_key,
    EncryptedData& encrypted)
{
    encrypted = {};

    if (recipient_public_key.size() !=
            ML_KEM_1024_PUBLIC_KEY_SIZE ||
        plaintext.size() > MAX_ENCRYPTED_PAYLOAD_SIZE ||
        plaintext.size() >
            static_cast<std::size_t>(
                std::numeric_limits<int>::max())) {
        return false;
    }

    OQS_KEM* kem =
        OQS_KEM_new(
            OQS_KEM_alg_ml_kem_1024);

    if (!ValidKem(kem)) {
        OQS_KEM_free(kem);
        return false;
    }

    Bytes shared_secret(
        kem->length_shared_secret);

    Bytes kem_ciphertext(
        kem->length_ciphertext);

    const OQS_STATUS encaps_status =
        OQS_KEM_encaps(
            kem,
            kem_ciphertext.data(),
            shared_secret.data(),
            recipient_public_key.data());

    OQS_KEM_free(kem);

    if (encaps_status != OQS_SUCCESS) {
        Cleanse(shared_secret);
        return false;
    }

    Bytes key;

    if (!DeriveKey(
            shared_secret,
            kem_ciphertext,
            key)) {

        Cleanse(shared_secret);
        return false;
    }

    Cleanse(shared_secret);

    encrypted.version = ENCRYPTED_PAYLOAD_VERSION;
    encrypted.kem_algorithm =
        KemAlgorithm::ML_KEM_1024;
    encrypted.kem_ciphertext =
        std::move(kem_ciphertext);

    encrypted.nonce.resize(
        AES_GCM_NONCE_SIZE);

    encrypted.tag.resize(
        AES_GCM_TAG_SIZE);

    if (RAND_bytes(
            encrypted.nonce.data(),
            static_cast<int>(
                encrypted.nonce.size())) != 1) {

        Cleanse(key);
        encrypted = {};
        return false;
    }

    EVP_CIPHER_CTX* ctx =
        EVP_CIPHER_CTX_new();

    if (ctx == nullptr) {
        Cleanse(key);
        encrypted = {};
        return false;
    }

    bool ok =
        EVP_EncryptInit_ex(
            ctx,
            EVP_aes_256_gcm(),
            nullptr,
            nullptr,
            nullptr) > 0;

    ok = ok &&
        EVP_CIPHER_CTX_ctrl(
            ctx,
            EVP_CTRL_GCM_SET_IVLEN,
            static_cast<int>(
                AES_GCM_NONCE_SIZE),
            nullptr) > 0;

    ok = ok &&
        EVP_EncryptInit_ex(
            ctx,
            nullptr,
            nullptr,
            key.data(),
            encrypted.nonce.data()) > 0;

    Bytes ciphertext(
        plaintext.size() +
        EVP_MAX_BLOCK_LENGTH);

    int written = 0;

    if (ok &&
        !plaintext.empty()) {

        ok =
            EVP_EncryptUpdate(
                ctx,
                ciphertext.data(),
                &written,
                plaintext.data(),
                static_cast<int>(
                    plaintext.size())) > 0;
    }

    int final_written = 0;

    if (ok) {
        ok =
            EVP_EncryptFinal_ex(
                ctx,
                ciphertext.data() + written,
                &final_written) > 0;
    }

    if (ok) {
        ok =
            EVP_CIPHER_CTX_ctrl(
                ctx,
                EVP_CTRL_GCM_GET_TAG,
                static_cast<int>(
                    AES_GCM_TAG_SIZE),
                encrypted.tag.data()) > 0;
    }

    EVP_CIPHER_CTX_free(ctx);
    Cleanse(key);

    if (!ok) {
        encrypted = {};
        return false;
    }

    ciphertext.resize(
        static_cast<std::size_t>(
            written + final_written));

    encrypted.ciphertext =
        std::move(ciphertext);

    return true;
}

bool DecryptPayload(
    const EncryptedData& encrypted,
    const Bytes& recipient_secret_key,
    Bytes& plaintext)
{
    plaintext.clear();

    if (encrypted.version != ENCRYPTED_PAYLOAD_VERSION ||
        encrypted.kem_algorithm !=
            KemAlgorithm::ML_KEM_1024 ||
        encrypted.kem_ciphertext.size() !=
            ML_KEM_1024_CIPHERTEXT_SIZE ||
        encrypted.nonce.size() !=
            AES_GCM_NONCE_SIZE ||
        encrypted.tag.size() !=
            AES_GCM_TAG_SIZE ||
        recipient_secret_key.size() !=
            ML_KEM_1024_SECRET_KEY_SIZE ||
        encrypted.ciphertext.size() >
            MAX_ENCRYPTED_PAYLOAD_SIZE ||
        encrypted.ciphertext.size() >
            static_cast<std::size_t>(
                std::numeric_limits<int>::max())) {
        return false;
    }

    OQS_KEM* kem =
        OQS_KEM_new(
            OQS_KEM_alg_ml_kem_1024);

    if (!ValidKem(kem)) {
        OQS_KEM_free(kem);
        return false;
    }

    Bytes shared_secret(
        kem->length_shared_secret);

    const OQS_STATUS decaps_status =
        OQS_KEM_decaps(
            kem,
            shared_secret.data(),
            encrypted.kem_ciphertext.data(),
            recipient_secret_key.data());

    OQS_KEM_free(kem);

    if (decaps_status != OQS_SUCCESS) {
        Cleanse(shared_secret);
        return false;
    }

    Bytes key;

    if (!DeriveKey(
            shared_secret,
            encrypted.kem_ciphertext,
            key)) {

        Cleanse(shared_secret);
        return false;
    }

    Cleanse(shared_secret);

    EVP_CIPHER_CTX* ctx =
        EVP_CIPHER_CTX_new();

    if (ctx == nullptr) {
        Cleanse(key);
        return false;
    }

    plaintext.resize(
        encrypted.ciphertext.size() +
        EVP_MAX_BLOCK_LENGTH);

    bool ok =
        EVP_DecryptInit_ex(
            ctx,
            EVP_aes_256_gcm(),
            nullptr,
            nullptr,
            nullptr) > 0;

    ok = ok &&
        EVP_CIPHER_CTX_ctrl(
            ctx,
            EVP_CTRL_GCM_SET_IVLEN,
            static_cast<int>(
                AES_GCM_NONCE_SIZE),
            nullptr) > 0;

    ok = ok &&
        EVP_DecryptInit_ex(
            ctx,
            nullptr,
            nullptr,
            key.data(),
            encrypted.nonce.data()) > 0;

    int written = 0;

    if (ok &&
        !encrypted.ciphertext.empty()) {

        ok =
            EVP_DecryptUpdate(
                ctx,
                plaintext.data(),
                &written,
                encrypted.ciphertext.data(),
                static_cast<int>(
                    encrypted.ciphertext.size())) > 0;
    }

    if (ok) {
        ok =
            EVP_CIPHER_CTX_ctrl(
                ctx,
                EVP_CTRL_GCM_SET_TAG,
                static_cast<int>(
                    AES_GCM_TAG_SIZE),
                const_cast<Byte*>(
                    encrypted.tag.data())) > 0;
    }

    int final_written = 0;

    if (ok) {
        ok =
            EVP_DecryptFinal_ex(
                ctx,
                plaintext.data() + written,
                &final_written) > 0;
    }

    EVP_CIPHER_CTX_free(ctx);
    Cleanse(key);

    if (!ok) {
        Cleanse(plaintext);
        return false;
    }

    plaintext.resize(
        static_cast<std::size_t>(
            written + final_written));

    return true;
}

} // namespace q512
