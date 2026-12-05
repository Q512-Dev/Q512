#include "consensus/genesis.hpp"

#include "chain/block.hpp"
#include "consensus/consensus.hpp"

#include <utility>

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

    /*
     * The launch genesis also commits a dated headline in a zero-value
     * data output (0x6a marker followed by the text). It can never be
     * spent: it is not a 32-byte ownership commitment.
     */
    if (!params.genesis_message.empty()) {
        TxOutput message;
        message.value = 0;
        message.script.push_back(GENESIS_MESSAGE_MARKER);
        message.script.insert(
            message.script.end(),
            params.genesis_message.begin(),
            params.genesis_message.end());
        tx.outputs.push_back(std::move(message));
    }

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
