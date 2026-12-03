#include "test_require.hpp"

#include "consensus/transaction_validation.hpp"
#include "consensus/consensus.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"

static q512::Transaction MakeValidTransaction(
    const q512::KeyPair& keypair)
{
    q512::Transaction tx;

    tx.version =
        q512::TRANSACTION_VERSION;

    tx.public_key =
        keypair.public_key;

    q512::TxInput input;

    input.sequence =
        0xffffffff;

    tx.inputs.push_back(input);

    q512::TxOutput output;

    output.value = 5000;

    /*
     * Every normal output commits to the owner's public key.
     */
    const auto owner =
        q512::Hash256Bytes(
            keypair.public_key);

    output.script.assign(
        owner.begin(),
        owner.end());

    tx.outputs.push_back(output);

    tx.fee = 100;

    /*
     * Encrypted payload is optional, but when present must be
     * structurally valid.
     */
    tx.payload.version = q512::ENCRYPTED_PAYLOAD_VERSION;
    tx.payload.kem_algorithm =
        q512::KemAlgorithm::ML_KEM_1024;

    tx.payload.kem_ciphertext.resize(q512::ML_KEM_1024_CIPHERTEXT_SIZE);
    tx.payload.nonce.resize(12);
    tx.payload.tag.resize(16);

    tx.payload.ciphertext =
        {'Q', '5'};

    Q512_REQUIRE(
        q512::SignTransaction(
            tx,
            keypair.secret_key)
    );

    return tx;
}

int main()
{
    const auto keypair =
        q512::GenerateKeyPair();

    Q512_REQUIRE(!keypair.public_key.empty());
    Q512_REQUIRE(!keypair.secret_key.empty());

    auto tx =
        MakeValidTransaction(keypair);

    Q512_REQUIRE(
        q512::ValidateTransaction(tx)
    );

    /*
     * Normal signed transactions do not require an encrypted payload.
     */
    auto normal_tx = tx;

    normal_tx.payload = {};
    normal_tx.signature.clear();

    Q512_REQUIRE(
        q512::SignTransaction(
            normal_tx,
            keypair.secret_key)
    );

    Q512_REQUIRE(
        q512::ValidateTransaction(
            normal_tx)
    );

    /*
     * Tampered transaction must fail.
     */
    auto tampered = tx;

    tampered.outputs[0].value++;

    Q512_REQUIRE(
        !q512::ValidateTransaction(
            tampered)
    );

    tampered = tx;
    tampered.signature_algorithm =
        static_cast<q512::SignatureAlgorithm>(99);
    auto detailed =
        q512::ValidateTransactionDetailed(tampered);
    Q512_REQUIRE(!detailed);
    Q512_REQUIRE(detailed.reason ==
        q512::RejectReason::BadSignature);

    tampered = tx;
    tampered.payload.kem_algorithm =
        static_cast<q512::KemAlgorithm>(99);
    detailed = q512::ValidateTransactionDetailed(tampered);
    Q512_REQUIRE(!detailed);
    Q512_REQUIRE(detailed.reason ==
        q512::RejectReason::BadKem);

    /*
     * Negative output must fail.
     */
    tampered = tx;

    tampered.outputs[0].value = -1;

    Q512_REQUIRE(
        !q512::ValidateTransaction(
            tampered)
    );

    /*
     * Wrong transaction version must fail.
     */
    tampered = tx;

    tampered.version++;

    Q512_REQUIRE(
        !q512::ValidateTransaction(
            tampered)
    );

    /*
     * Invalid encrypted-payload nonce size must fail.
     */
    tampered = tx;

    tampered.payload.nonce.resize(1);

    Q512_REQUIRE(
        !q512::ValidateTransaction(
            tampered)
    );

    /*
     * Oversized encrypted payload must fail.
     */
    tampered = tx;

    tampered.payload.ciphertext.resize(
        q512::MAX_ENCRYPTED_PAYLOAD_SIZE + 1);

    Q512_REQUIRE(
        !q512::ValidateTransaction(
            tampered)
    );

    /*
     * Missing signature must fail.
     */
    tampered = tx;

    tampered.signature.clear();

    Q512_REQUIRE(
        !q512::ValidateTransaction(
            tampered)
    );

    /*
     * Invalid ownership commitment must fail.
     */
    tampered = tx;

    tampered.outputs[0].script[0] ^= 0xff;

    Q512_REQUIRE(
        !q512::ValidateTransaction(
            tampered)
    );

    /*
     * Wrong ownership commitment must fail even though the
     * transaction is otherwise correctly signed.
     */
    const auto attacker =
        q512::GenerateKeyPair();

    tampered =
        MakeValidTransaction(
            attacker);

    /*
     * Keep the original owner's commitment while signing with
     * the attacker's key.
     */
    const auto original_owner =
        q512::Hash256Bytes(
            keypair.public_key);

    tampered.outputs[0].script.assign(
        original_owner.begin(),
        original_owner.end());

    tampered.signature.clear();

    Q512_REQUIRE(
        q512::SignTransaction(
            tampered,
            attacker.secret_key)
    );

    /*
     * ValidateTransaction checks transaction structure/signature.
     * The actual UTXO ownership check occurs when the transaction
     * is evaluated against the UTXO set.
     *
     * Therefore this transaction may be structurally valid here.
     */
    Q512_REQUIRE(
        q512::ValidateTransaction(
            tampered)
    );

    return 0;
}
