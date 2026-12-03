#include "test_require.hpp"

#include "core/transaction_crypto.hpp"
#include "crypto/pq.hpp"

int main()
{
    const auto keypair =
        q512::GenerateKeyPair();

    Q512_REQUIRE(!keypair.public_key.empty());
    Q512_REQUIRE(!keypair.secret_key.empty());

    q512::Transaction tx;

    tx.version = 1;
    tx.public_key = keypair.public_key;

    q512::TxInput input;
    input.previous.txid[0] = 1;
    tx.inputs.push_back(input);

    q512::TxOutput output;
    output.value = 5 * q512::COIN;
    output.script = {'Q', '5'};

    tx.outputs.push_back(output);
    tx.fee = 1000;

    // Unsigned transaction must not verify.
    Q512_REQUIRE(!q512::VerifyTransactionSignature(tx));

    const auto unsigned_id =
        q512::TransactionId(tx);
    const auto unsigned_auth_hash =
        q512::TransactionAuthenticationHash(tx);

    // Sign.
    Q512_REQUIRE(
        q512::SignTransaction(
            tx,
            keypair.secret_key)
    );

    Q512_REQUIRE(!tx.signature.empty());

    // Valid signature must verify.
    Q512_REQUIRE(
        q512::VerifyTransactionSignature(tx)
    );

    Q512_REQUIRE(
        !q512::VerifyTransactionSignature(
            tx,
            q512::TestnetParams())
    );

    auto testnet_tx = tx;
    testnet_tx.signature.clear();

    Q512_REQUIRE(
        q512::SignTransaction(
            testnet_tx,
            keypair.secret_key,
            q512::TestnetParams())
    );

    Q512_REQUIRE(
        q512::VerifyTransactionSignature(
            testnet_tx,
            q512::TestnetParams())
    );

    Q512_REQUIRE(
        !q512::VerifyTransactionSignature(
            testnet_tx,
            q512::MainnetParams())
    );

    // Randomized authorization bytes are excluded from stable identity.
    const auto signed_id =
        q512::TransactionId(tx);

    Q512_REQUIRE(unsigned_id == signed_id);
    Q512_REQUIRE(unsigned_auth_hash !=
        q512::TransactionAuthenticationHash(tx));

    auto rerandomized = tx;
    rerandomized.signature.clear();
    Q512_REQUIRE(q512::SignTransaction(
        rerandomized, keypair.secret_key));
    Q512_REQUIRE(q512::VerifyTransactionSignature(rerandomized));
    Q512_REQUIRE(q512::TransactionId(rerandomized) == signed_id);

    auto altered_authorization = tx;
    altered_authorization.signature[0] ^= 0x01;
    Q512_REQUIRE(q512::TransactionId(altered_authorization) == signed_id);
    Q512_REQUIRE(q512::TransactionAuthenticationHash(
        altered_authorization) !=
        q512::TransactionAuthenticationHash(tx));
    Q512_REQUIRE(!q512::VerifyTransactionSignature(
        altered_authorization));

    // Tampering with transaction data invalidates signature.
    auto tampered = tx;
    tampered.outputs[0].value++;

    Q512_REQUIRE(
        !q512::VerifyTransactionSignature(
            tampered)
    );

    // Tampering with the fee invalidates signature.
    tampered = tx;
    tampered.fee++;

    Q512_REQUIRE(
        !q512::VerifyTransactionSignature(
            tampered)
    );

    // Tampering with the public key invalidates signature.
    tampered = tx;
    tampered.public_key[0] ^= 0xff;

    Q512_REQUIRE(
        !q512::VerifyTransactionSignature(
            tampered)
    );

    // Wrong secret key must not produce a valid signature.
    const auto wrong_keypair =
        q512::GenerateKeyPair();

    auto wrong_signed = tx;

    wrong_signed.signature.clear();

    Q512_REQUIRE(
        q512::SignTransaction(
            wrong_signed,
            wrong_keypair.secret_key)
    );

    Q512_REQUIRE(
        !q512::VerifyTransactionSignature(
            wrong_signed)
    );

    // Transaction ID must change when transaction data changes.
    auto changed = tx;
    changed.outputs[0].value += q512::COIN;

    const auto changed_id =
        q512::TransactionId(changed);

    Q512_REQUIRE(changed_id != signed_id);

    changed = tx;
    changed.inputs.front().sequence--;
    Q512_REQUIRE(q512::TransactionId(changed) != signed_id);

    changed = tx;
    changed.fee++;
    Q512_REQUIRE(q512::TransactionId(changed) != signed_id);

    changed = tx;
    changed.payload.ciphertext = {1};
    Q512_REQUIRE(q512::TransactionId(changed) != signed_id);

    changed = tx;
    changed.public_key[0] ^= 0x01;
    Q512_REQUIRE(q512::TransactionId(changed) != signed_id);

    changed = tx;
    changed.signature_algorithm =
        q512::SignatureAlgorithm::SLH_DSA_SHA2_192S_RESERVED;
    Q512_REQUIRE(q512::TransactionId(changed) != signed_id);

    return 0;
}
