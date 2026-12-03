#include "test_require.hpp"
#include <cstdint>

#include "consensus/utxo.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"

static q512::Transaction MakeSpend(
    const q512::OutPoint& previous,
    const q512::KeyPair& keypair)
{
    q512::Transaction tx;

    q512::TxInput input;
    input.previous = previous;
    tx.inputs.push_back(input);

    q512::TxOutput output;
    output.value = 900;

    const auto owner =
        q512::Hash256Bytes(keypair.public_key);

    output.script.assign(
        owner.begin(),
        owner.end());

    tx.outputs.push_back(output);

    tx.public_key =
        keypair.public_key;

    return tx;
}

static q512::TxOutput MakeOwnedOutput(
    q512::Amount value,
    const q512::KeyPair& keypair)
{
    q512::TxOutput output;

    output.value = value;

    const auto owner =
        q512::Hash256Bytes(keypair.public_key);

    output.script.assign(
        owner.begin(),
        owner.end());

    return output;
}

int main()
{
    const auto keypair =
        q512::GenerateKeyPair();

    Q512_REQUIRE(!keypair.public_key.empty());
    Q512_REQUIRE(!keypair.secret_key.empty());

    /*
     * The funding UTXO belongs to keypair.public_key.
     */
    q512::UtxoSet utxos;

    q512::OutPoint funding;
    funding.txid[0] = 1;
    funding.index = 0;

    const auto funding_output =
        MakeOwnedOutput(
            1000,
            keypair);

    utxos.emplace(
        funding,
        q512::UtxoEntry{funding_output});

    auto tx =
        MakeSpend(
            funding,
            keypair);

    tx.fee = 100;

    Q512_REQUIRE(q512::SignTransaction(
        tx, keypair.secret_key));
    Q512_REQUIRE(q512::ValidateTransaction(tx));

    /*
     * Valid ownership commitment and fee.
     */
    Q512_REQUIRE(
        q512::ValidateTransactionInputs(
            tx,
            utxos,
            100)
    );

    std::uint64_t fee = 0;

    Q512_REQUIRE(
        q512::GetTransactionFee(
            tx,
            utxos,
            100,
            fee)
    );

    Q512_REQUIRE(fee == 100);
    Q512_REQUIRE(fee == tx.fee);

    /*
     * Apply the transaction.
     */
    Q512_REQUIRE(
        q512::ApplyTransaction(
            tx,
            utxos,
            100)
    );

    Q512_REQUIRE(
        utxos.find(funding) == utxos.end()
    );

    const auto txid =
        q512::TransactionId(tx);

    q512::OutPoint created;
    created.txid = txid;
    created.index = 0;

    Q512_REQUIRE(
        utxos.find(created) != utxos.end()
    );

    /*
     * A second spend of the consumed output must fail.
     */
    Q512_REQUIRE(
        !q512::ValidateTransactionInputs(
            tx,
            utxos,
            100)
    );

    /*
     * Spending more than the available input value
     * must fail.
     */
    auto overspend =
        MakeSpend(
            created,
            keypair);

    overspend.outputs[0].value = 10000;
    overspend.fee = 0;

    Q512_REQUIRE(
        !q512::ValidateTransactionInputs(
            overspend,
            utxos,
            100)
    );

    /*
     * A fee that does not match input minus outputs
     * must fail.
     */
    auto bad_fee =
        MakeSpend(
            created,
            keypair);

    bad_fee.outputs[0].value = 800;
    bad_fee.fee = 50;

    Q512_REQUIRE(
        !q512::ValidateTransactionInputs(
            bad_fee,
            utxos,
            100)
    );

    /*
     * GetTransactionFee computes the actual fee independently;
     * ValidateTransactionInputs compares it to the declared fee.
     */
    std::uint64_t bad_fee_result = 0;

    Q512_REQUIRE(
        q512::GetTransactionFee(
            bad_fee,
            utxos,
            100,
            bad_fee_result)
    );

    Q512_REQUIRE(bad_fee_result == 100);

    /*
     * Duplicate inputs in one transaction must fail.
     */
    auto duplicate =
        MakeSpend(
            created,
            keypair);

    duplicate.inputs.push_back(
        duplicate.inputs[0]);

    Q512_REQUIRE(
        !q512::ValidateTransactionInputs(
            duplicate,
            utxos,
            100)
    );

    /*
     * A completely unknown output must fail.
     */
    q512::OutPoint unknown;
    unknown.txid[0] = 0xff;
    unknown.index = 7;

    auto bad =
        MakeSpend(
            unknown,
            keypair);

    Q512_REQUIRE(
        !q512::ValidateTransactionInputs(
            bad,
            utxos,
            100)
    );

    /*
     * GetTransactionFee must reject an unknown input.
     */
    std::uint64_t unknown_fee = 0;

    Q512_REQUIRE(
        !q512::GetTransactionFee(
            bad,
            utxos,
            100,
            unknown_fee)
    );

    /*
     * Critical ownership rule:
     *
     * A validly structured transaction using a different public key
     * must NOT be able to spend this UTXO.
     */
    const auto attacker =
        q512::GenerateKeyPair();

    Q512_REQUIRE(!attacker.public_key.empty());
    Q512_REQUIRE(!attacker.secret_key.empty());

    auto unauthorized =
        MakeSpend(
            created,
            attacker);

    unauthorized.fee = 100;

    Q512_REQUIRE(q512::SignTransaction(
        unauthorized, attacker.secret_key));
    Q512_REQUIRE(q512::ValidateTransaction(unauthorized));

    const auto unauthorized_result =
        q512::ValidateTransactionInputsDetailed(
            unauthorized, utxos, 100);
    Q512_REQUIRE(!unauthorized_result);
    Q512_REQUIRE(unauthorized_result.reason ==
        q512::RejectReason::BadOwner);

    return 0;
}
