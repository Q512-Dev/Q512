#include "test_require.hpp"

#include "consensus/consensus.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/encryption.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"

#include <iostream>
#include <string>

namespace {

constexpr char MESSAGE[] =
    R"({"type":"q512.agent.message.v1","from":"agent-a","to":"agent-b","purpose":"receipt","text":"Order 8472 paid. Receipt: https://example.com/r/8472"})";

q512::EncryptedPayload TransactionPayload(const q512::EncryptedData& encrypted)
{
    q512::EncryptedPayload payload;
    payload.version = encrypted.version;
    payload.kem_algorithm = encrypted.kem_algorithm;
    payload.kem_ciphertext = encrypted.kem_ciphertext;
    payload.nonce = encrypted.nonce;
    payload.tag = encrypted.tag;
    payload.ciphertext = encrypted.ciphertext;
    return payload;
}

q512::EncryptedData DecryptionPayload(const q512::EncryptedPayload& payload)
{
    q512::EncryptedData encrypted;
    encrypted.version = payload.version;
    encrypted.kem_algorithm = payload.kem_algorithm;
    encrypted.kem_ciphertext = payload.kem_ciphertext;
    encrypted.nonce = payload.nonce;
    encrypted.tag = payload.tag;
    encrypted.ciphertext = payload.ciphertext;
    return encrypted;
}

}

int main()
{
    using namespace q512;

    const Bytes plaintext(MESSAGE, MESSAGE + sizeof(MESSAGE) - 1);
    const KeyPair sender = GenerateKeyPair();
    const EncryptionKeyPair recipient = GenerateEncryptionKeyPair();
    const EncryptionKeyPair unrelated_recipient = GenerateEncryptionKeyPair();
    Q512_REQUIRE(sender.public_key.size() == ML_DSA_87_PUBLIC_KEY_SIZE);
    Q512_REQUIRE(sender.secret_key.size() == ML_DSA_87_SECRET_KEY_SIZE);
    Q512_REQUIRE(ValidateEncryptionKeyPair(recipient));
    Q512_REQUIRE(ValidateEncryptionKeyPair(unrelated_recipient));

    EncryptedData encrypted;
    Q512_REQUIRE(EncryptPayload(plaintext, recipient.public_key, encrypted));

    Transaction transaction;
    transaction.version = TRANSACTION_VERSION;
    transaction.inputs.push_back({});
    const Hash256 sender_owner = Hash256Bytes(sender.public_key);
    transaction.outputs.push_back(
        {5000, Bytes(sender_owner.begin(), sender_owner.end())});
    transaction.fee = 100;
    transaction.payload = TransactionPayload(encrypted);
    transaction.public_key = sender.public_key;

    const Bytes signing_preimage =
        SerializeTransactionForSigning(transaction);
    Q512_REQUIRE(!signing_preimage.empty());
    Q512_REQUIRE(SignTransaction(transaction, sender.secret_key));
    Q512_REQUIRE(VerifyTransactionSignature(transaction));
    Q512_REQUIRE(ValidateTransaction(transaction));

    const TxId transaction_id = TransactionId(transaction);
    const Hash256 authentication_hash =
        TransactionAuthenticationHash(transaction);
    const Bytes serialized = SerializeTransaction(transaction);

    std::size_t offset = 0;
    Transaction recovered_transaction;
    Q512_REQUIRE(DeserializeTransaction(
        serialized, offset, recovered_transaction));
    Q512_REQUIRE(offset == serialized.size());
    Q512_REQUIRE(SerializeTransaction(recovered_transaction) == serialized);
    Q512_REQUIRE(TransactionId(recovered_transaction) == transaction_id);
    Q512_REQUIRE(
        TransactionAuthenticationHash(recovered_transaction) ==
        authentication_hash);
    Q512_REQUIRE(VerifyTransactionSignature(recovered_transaction));
    Q512_REQUIRE(ValidateTransaction(recovered_transaction));
    Q512_REQUIRE(
        SerializeEncryptedPayload(recovered_transaction.payload) ==
        SerializeEncryptedPayload(transaction.payload));

    const EncryptedData recovered_payload =
        DecryptionPayload(recovered_transaction.payload);
    Bytes recovered_plaintext;
    Q512_REQUIRE(DecryptPayload(
        recovered_payload, recipient.secret_key, recovered_plaintext));
    Q512_REQUIRE(recovered_plaintext == plaintext);

    Bytes wrong_plaintext;
    Q512_REQUIRE(!DecryptPayload(
        recovered_payload,
        unrelated_recipient.secret_key,
        wrong_plaintext));
    Q512_REQUIRE(wrong_plaintext.empty());

    const Bytes maximum_plaintext(MAX_ENCRYPTED_PAYLOAD_SIZE, 0x51);
    EncryptedData maximum_encrypted;
    Q512_REQUIRE(EncryptPayload(
        maximum_plaintext, recipient.public_key, maximum_encrypted));
    Bytes maximum_recovered;
    Q512_REQUIRE(DecryptPayload(
        maximum_encrypted, recipient.secret_key, maximum_recovered));
    Q512_REQUIRE(maximum_recovered == maximum_plaintext);

    const Bytes oversized_plaintext(MAX_ENCRYPTED_PAYLOAD_SIZE + 1, 0x51);
    EncryptedData rejected;
    Q512_REQUIRE(!EncryptPayload(
        oversized_plaintext, recipient.public_key, rejected));

    std::cout
        << "Q512 encrypted AI payload test\n"
        << "Sender: agent-a\n"
        << "Recipient: agent-b\n"
        << "Plaintext bytes: " << plaintext.size() << '\n'
        << "Encrypted payload: OK\n"
        << "Transaction serialized: OK\n"
        << "Transaction validated: OK\n"
        << "Recipient decrypt: OK\n"
        << "Wrong recipient decrypt: REJECTED\n"
        << "Payload boundary: " << MAX_ENCRYPTED_PAYLOAD_SIZE
        << " bytes accepted; " << (MAX_ENCRYPTED_PAYLOAD_SIZE + 1)
        << " bytes rejected\n"
        << "Recovered message:\n"
        << std::string(recovered_plaintext.begin(), recovered_plaintext.end())
        << '\n';
}
