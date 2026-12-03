#include <iostream>

#include "test_require.hpp"

#include "consensus/consensus.hpp"
#include "crypto/encryption.hpp"

int main()
{
    const auto recipient =
        q512::GenerateEncryptionKeyPair();

    Q512_REQUIRE(
        recipient.public_key.size() ==
            q512::ML_KEM_1024_PUBLIC_KEY_SIZE);

    Q512_REQUIRE(
        recipient.secret_key.size() ==
            q512::ML_KEM_1024_SECRET_KEY_SIZE);

    Q512_REQUIRE(
        q512::ValidateEncryptionKeyPair(recipient));

    auto mismatched_pair = recipient;
    mismatched_pair.secret_key =
        q512::GenerateEncryptionKeyPair().secret_key;
    Q512_REQUIRE(
        !q512::ValidateEncryptionKeyPair(mismatched_pair));

    const q512::Bytes message{
        'Q', '5', '1', '2', ' ',
        'C', 'a', 'r', 'g', 'o', '!'
    };

    q512::EncryptedData encrypted;

    Q512_REQUIRE(
        q512::EncryptPayload(
            message,
            recipient.public_key,
            encrypted));

    Q512_REQUIRE(
        encrypted.version ==
            q512::ENCRYPTED_PAYLOAD_VERSION);

    Q512_REQUIRE(
        encrypted.kem_algorithm ==
            q512::KemAlgorithm::ML_KEM_1024);

    Q512_REQUIRE(
        encrypted.kem_ciphertext.size() ==
            q512::ML_KEM_1024_CIPHERTEXT_SIZE);

    Q512_REQUIRE(
        encrypted.nonce.size() ==
            q512::AES_GCM_NONCE_SIZE);

    Q512_REQUIRE(
        encrypted.tag.size() ==
            q512::AES_GCM_TAG_SIZE);

    Q512_REQUIRE(
        !encrypted.ciphertext.empty());

    q512::Bytes decrypted;

    Q512_REQUIRE(
        q512::DecryptPayload(
            encrypted,
            recipient.secret_key,
            decrypted));

    Q512_REQUIRE(
        decrypted == message);

    /*
     * Modified AES ciphertext must fail authentication.
     */
    auto tampered =
        encrypted;

    Q512_REQUIRE(
        !tampered.ciphertext.empty());

    tampered.ciphertext[0] ^= 0xff;

    decrypted.clear();

    Q512_REQUIRE(
        !q512::DecryptPayload(
            tampered,
            recipient.secret_key,
            decrypted));

    tampered = encrypted;
    tampered.tag[0] ^= 0xff;
    Q512_REQUIRE(!q512::DecryptPayload(
        tampered, recipient.secret_key, decrypted));

    tampered = encrypted;
    tampered.nonce[0] ^= 0xff;
    Q512_REQUIRE(!q512::DecryptPayload(
        tampered, recipient.secret_key, decrypted));

    tampered = encrypted;
    tampered.kem_algorithm =
        static_cast<q512::KemAlgorithm>(99);
    Q512_REQUIRE(!q512::DecryptPayload(
        tampered, recipient.secret_key, decrypted));

    tampered = encrypted;
    tampered.kem_ciphertext.pop_back();
    Q512_REQUIRE(!q512::DecryptPayload(
        tampered, recipient.secret_key, decrypted));

    q512::Bytes malformed_public(
        q512::ML_KEM_1024_PUBLIC_KEY_SIZE - 1, 0);
    q512::EncryptedData rejected;
    Q512_REQUIRE(!q512::EncryptPayload(
        message, malformed_public, rejected));

    q512::Bytes malformed_secret(
        q512::ML_KEM_1024_SECRET_KEY_SIZE - 1, 0);
    Q512_REQUIRE(!q512::DecryptPayload(
        encrypted, malformed_secret, decrypted));

    /*
     * Modified ML-KEM ciphertext must derive the wrong secret
     * and therefore fail AES-GCM authentication.
     */
    tampered =
        encrypted;

    Q512_REQUIRE(
        !tampered.kem_ciphertext.empty());

    tampered.kem_ciphertext[0] ^= 0xff;

    decrypted.clear();

    Q512_REQUIRE(
        !q512::DecryptPayload(
            tampered,
            recipient.secret_key,
            decrypted));

    /*
     * Wrong ML-KEM recipient must fail.
     */
    const auto wrong_recipient =
        q512::GenerateEncryptionKeyPair();

    Q512_REQUIRE(
        wrong_recipient.public_key.size() ==
            q512::ML_KEM_1024_PUBLIC_KEY_SIZE);

    Q512_REQUIRE(
        wrong_recipient.secret_key.size() ==
            q512::ML_KEM_1024_SECRET_KEY_SIZE);

    decrypted.clear();

    Q512_REQUIRE(
        !q512::DecryptPayload(
            encrypted,
            wrong_recipient.secret_key,
            decrypted));

    /*
     * Empty encrypted payloads remain valid.
     */
    const q512::Bytes empty_message;

    q512::EncryptedData empty_encrypted;

    Q512_REQUIRE(
        q512::EncryptPayload(
            empty_message,
            recipient.public_key,
            empty_encrypted));

    Q512_REQUIRE(
        empty_encrypted.kem_ciphertext.size() ==
            q512::ML_KEM_1024_CIPHERTEXT_SIZE);

    decrypted.clear();

    Q512_REQUIRE(
        q512::DecryptPayload(
            empty_encrypted,
            recipient.secret_key,
            decrypted));

    Q512_REQUIRE(
        decrypted.empty());

    q512::Bytes maximum(
        q512::MAX_ENCRYPTED_PAYLOAD_SIZE,
        0x5a);
    q512::EncryptedData maximum_encrypted;
    Q512_REQUIRE(q512::EncryptPayload(
        maximum, recipient.public_key, maximum_encrypted));
    Q512_REQUIRE(q512::DecryptPayload(
        maximum_encrypted, recipient.secret_key, decrypted));
    Q512_REQUIRE(decrypted == maximum);

    q512::Bytes oversized(
        q512::MAX_ENCRYPTED_PAYLOAD_SIZE + 1,
        0x5a);
    Q512_REQUIRE(!q512::EncryptPayload(
        oversized, recipient.public_key, rejected));

    return 0;
}
