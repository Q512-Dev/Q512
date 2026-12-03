#include "consensus/genesis.hpp"

#include "chain/block.hpp"
#include "consensus/consensus.hpp"

namespace q512 {

Transaction BuildGenesisCoinbase(
    const ChainParams& params)
{
    Transaction tx;
    tx.version = TRANSACTION_VERSION;

    TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    tx.inputs.push_back(input);

    /* Height zero is the canonical height commitment. */
    tx.fee = 0;
    tx.signature_algorithm =
        SignatureAlgorithm::ML_DSA_87;

    TxOutput output;
    /*
     * The canonical genesis creates no spendable allocation.
     * Height zero still has a scheduled subsidy for emission accounting,
     * but it is deliberately left unclaimed here.
     */
    output.value = 0;
    output.script = {0x51};
    tx.outputs.push_back(output);

    /* Genesis carries the canonical empty version-1 note encoding. */
    tx.payload.version = ENCRYPTED_PAYLOAD_VERSION_LEGACY;
    tx.payload.kem_algorithm = KemAlgorithm::ML_KEM_1024;

    return tx;
}

Block BuildGenesisBlock(
    const ChainParams& params)
{
    Block genesis;
    genesis.header.version = BLOCK_VERSION;
    genesis.header.timestamp = params.genesis_timestamp;
    genesis.header.bits = params.genesis_bits;
    genesis.header.nonce = params.genesis_nonce;
    genesis.transactions.push_back(
        BuildGenesisCoinbase(params));
    genesis.header.merkle_root =
        ComputeMerkleRoot(genesis.transactions);
    return genesis;
}

} // namespace q512
