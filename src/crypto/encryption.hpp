#pragma once

#include "core/types.hpp"
#include "crypto/crypto_constants.hpp"

namespace q512 {

struct EncryptionKeyPair {
    Bytes public_key;
    Bytes secret_key;
};

struct EncryptedData {
    std::uint8_t version{ENCRYPTED_PAYLOAD_VERSION};

    KemAlgorithm kem_algorithm{
        KemAlgorithm::ML_KEM_1024
    };

    /*
     * ML-KEM-1024 encapsulation ciphertext.
     *
     * This replaces the former X25519 ephemeral public key.
     */
    Bytes kem_ciphertext;

    Bytes nonce;
    Bytes tag;
    Bytes ciphertext;
};

EncryptionKeyPair GenerateEncryptionKeyPair();

bool ValidateEncryptionKeyPair(
    const EncryptionKeyPair& keypair
);

bool EncryptPayload(
    const Bytes& plaintext,
    const Bytes& recipient_public_key,
    EncryptedData& encrypted
);

bool DecryptPayload(
    const EncryptedData& encrypted,
    const Bytes& recipient_secret_key,
    Bytes& plaintext
);

} // namespace q512
