#include "chain/block.hpp"

#include "consensus/consensus.hpp"
#include "consensus/merge_mining.hpp"
#include "consensus/pow.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"

#include <cstdint>

namespace q512 {

BlockHash BlockHashOf(const Block& block)
{
    return Hash256Bytes(
        SerializeBlockHeader(block.header));
}

Hash256 ComputeMerkleRoot(
    const std::vector<Transaction>& transactions)
{
    if (transactions.empty()) {
        return Hash256{};
    }

    std::vector<Hash256> level;
    level.reserve(transactions.size());

    for (const auto& tx : transactions) {
        level.push_back(
            TransactionAuthenticationHash(tx));
    }

    while (level.size() > 1) {
        std::vector<Hash256> next;
        next.reserve((level.size() + 1) / 2);

        for (std::size_t i = 0;
             i < level.size();
             i += 2) {

            const Hash256& left = level[i];

            const Hash256& right =
                (i + 1 < level.size())
                    ? level[i + 1]
                    : level[i];

            next.push_back(
                Hash256Concat(left, right));
        }

        level = std::move(next);
    }

    return level.front();
}

bool ValidateBlockStructure(
    const Block& block,
    std::uint64_t height,
    const ChainParams& params)
{
    return ValidateBlockStructureDetailed(
        block, height, params).IsValid();
}

ValidationResult ValidateBlockStructureDetailed(
    const Block& block,
    std::uint64_t height,
    const ChainParams& params,
    bool verify_signatures)
{
    if (block.header.version != BLOCK_VERSION) {
        return {RejectReason::BadVersion};
    }

    const ValidationResult merge_mining_result =
        ValidateMergeMiningProof(
            block,
            height,
            params);

    if (!merge_mining_result) {
        return merge_mining_result;
    }

    if (!CheckProofOfWork(block.header)) {
        return {RejectReason::BadPow};
    }

    if (block.transactions.empty()) {
        return {RejectReason::BadCoinbase};
    }

    if (block.transactions.size() >
        MAX_BLOCK_TRANSACTIONS) {
        return {RejectReason::Oversize};
    }

    const auto merkle_root =
        ComputeMerkleRoot(block.transactions);

    if (merkle_root != block.header.merkle_root) {
        return {RejectReason::BadMerkle};
    }

    const auto serialized =
        SerializeBlock(block);

    if (serialized.size() > MAX_BLOCK_SIZE) {
        return {RejectReason::Oversize};
    }

    const auto& coinbase =
        block.transactions.front();

    const ValidationResult coinbase_result =
        ValidateCoinbaseTransactionDetailed(
            coinbase,
            height);

    if (!coinbase_result) {
        return coinbase_result;
    }

    /*
     * Validate the transaction structure/signatures here.
     *
     * Actual input availability and fee calculation are performed
     * by ChainState::AddBlock(), because that function has access
     * to the parent's UTXO set.
     */
    for (std::size_t i = 1;
         i < block.transactions.size();
         ++i) {

        const ValidationResult result =
            ValidateTransactionDetailed(
                block.transactions[i],
                params,
                verify_signatures);

        if (!result) {
            return result;
        }
    }

    /*
     * Reward validation is performed in ChainState::AddBlock(),
     * after the actual transaction fees have been calculated.
     */
    return {};
}

} // namespace q512
