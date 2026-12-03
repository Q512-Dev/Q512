#include "test_require.hpp"
#include <cstdint>

#include "chain/block.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/pow.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"

static q512::Transaction MakeCoinbase(
    q512::Amount value,
    std::uint64_t height)
{
    q512::Transaction tx;

    tx.version =
        q512::TRANSACTION_VERSION;
    tx.fee = height;

    q512::TxInput input;

    input.previous.index =
        0xffffffff;

    input.sequence =
        0xffffffff;

    tx.inputs.push_back(input);

    q512::TxOutput output;

    output.value = value;
    output.script = q512::Bytes(32, 0x01);

    tx.outputs.push_back(output);

    return tx;
}

static q512::Transaction MakeTransaction(
    const q512::KeyPair& keypair,
    std::int64_t value)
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

    output.value = value;
    const auto owner = q512::OwnerCommitment(
        keypair.public_key);

    output.script.assign(
        owner.begin(),
        owner.end());

    tx.outputs.push_back(output);

    tx.fee = 100;

    Q512_REQUIRE(
        q512::SignTransaction(
            tx,
            keypair.secret_key)
    );

    return tx;
}

static void MineBlock(
    q512::Block& block)
{
    for (std::uint64_t nonce = 0;
         nonce < 1000000;
         ++nonce) {

        block.header.nonce = nonce;

        if (q512::CheckProofOfWork(
                block.header)) {
            return;
        }
    }

    Q512_REQUIRE(false);
}

int main()
{
    const auto keypair =
        q512::GenerateKeyPair();

    Q512_REQUIRE(!keypair.public_key.empty());
    Q512_REQUIRE(!keypair.secret_key.empty());

    const q512::Amount subsidy =
        q512::BlockSubsidy(
            1,
            q512::MainnetParams());

    Q512_REQUIRE(subsidy > 0);

    q512::Block block;

    block.header.version =
        q512::BLOCK_VERSION;

    block.header.timestamp = 1;

    block.header.bits =
        q512::MainnetParams().genesis_bits;

    block.header.nonce = 0;

    // Coinbase gets exactly the subsidy.
    block.transactions.push_back(
        MakeCoinbase(subsidy, 1));

    // Additional transaction has a 100-unit fee.
    block.transactions.push_back(
        MakeTransaction(
            keypair,
            5000));

    block.header.merkle_root =
        q512::ComputeMerkleRoot(
            block.transactions);

    MineBlock(block);

    Q512_REQUIRE(
        q512::ValidateBlockStructure(
            block,
            1)
    );

    // Coinbase may claim subsidy + fees.
    auto fee_reward = block;

    fee_reward.transactions[0].outputs[0].value =
        subsidy + 100;

    fee_reward.header.merkle_root =
        q512::ComputeMerkleRoot(
            fee_reward.transactions);

    MineBlock(fee_reward);

    Q512_REQUIRE(
        q512::ValidateBlockStructure(
            fee_reward,
            1)
    );

    // Reward limits are checked by ChainState, not structural validation.
    auto overpaid = block;

    overpaid.transactions[0].outputs[0].value =
        subsidy + 101;

    overpaid.header.merkle_root =
        q512::ComputeMerkleRoot(
            overpaid.transactions);

    MineBlock(overpaid);

    Q512_REQUIRE(
        q512::ValidateBlockStructure(
            overpaid,
            1)
    );

    // Invalid PoW must invalidate the block.
    auto tampered = block;

    tampered.header.bits =
        0x03000001;

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );

    // Merkle-root tampering must invalidate the block.
    tampered = block;

    tampered.header.merkle_root[0] ^= 0xff;

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );

    // Transaction tampering must invalidate the block.
    tampered = block;

    tampered.transactions[1].outputs[0].value++;

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );

    // Wrong block version must invalidate the block.
    tampered = block;

    tampered.header.version++;

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );

    // Empty blocks are invalid.
    tampered = block;

    tampered.transactions.clear();

    tampered.header.merkle_root =
        q512::ComputeMerkleRoot(
            tampered.transactions);

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );


    // Coinbase must have exactly one input.
    tampered = block;
    tampered.transactions[0].inputs.push_back(
        tampered.transactions[0].inputs[0]);
    tampered.header.merkle_root =
        q512::ComputeMerkleRoot(
            tampered.transactions);

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );

    // Coinbase must use the null outpoint.
    tampered = block;
    tampered.transactions[0].inputs[0].previous.index = 0;
    tampered.header.merkle_root =
        q512::ComputeMerkleRoot(
            tampered.transactions);

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );

    // Coinbase must not contain a public key.
    tampered = block;
    tampered.transactions[0].public_key = {0x01};
    tampered.header.merkle_root =
        q512::ComputeMerkleRoot(
            tampered.transactions);

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );

    // Coinbase must not contain a signature.
    tampered = block;
    tampered.transactions[0].signature = {0x01};
    tampered.header.merkle_root =
        q512::ComputeMerkleRoot(
            tampered.transactions);

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );

    // A normal transaction with an invalid signature must fail.
    tampered = block;
    tampered.transactions[1].signature = {0x01};
    tampered.header.merkle_root =
        q512::ComputeMerkleRoot(
            tampered.transactions);

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );

    // A normal transaction must have at least one input.
    tampered = block;
    tampered.transactions[1].inputs.clear();
    tampered.transactions[1].signature.clear();

    /*
     * Removing the signature is intentional here: the transaction
     * must be rejected regardless, and this exercises the malformed
     * transaction path without requiring a new signing key.
     */
    tampered.header.merkle_root =
        q512::ComputeMerkleRoot(
            tampered.transactions);

    Q512_REQUIRE(
        !q512::ValidateBlockStructure(
            tampered,
            1)
    );

    // Changing the nonce changes the block hash.
    tampered = block;

    tampered.header.nonce++;

    const auto hash =
        q512::BlockHashOf(block);

    const auto changed_hash =
        q512::BlockHashOf(tampered);

    Q512_REQUIRE(changed_hash != hash);

    return 0;
}
