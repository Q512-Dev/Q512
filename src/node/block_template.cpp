#include "node/block_template.hpp"

#include "chain/block.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"

#include <algorithm>
#include <boost/multiprecision/cpp_int.hpp>
#include <limits>
#include <utility>

namespace q512 {

namespace {

std::size_t CompactSizeLength(std::size_t value)
{
    if (value < 253) return 1;
    if (value <= 0xffff) return 3;
    if (value <= std::numeric_limits<std::uint32_t>::max()) return 5;
    return 9;
}

bool HigherFeeRate(
    const MempoolEntry& left,
    const MempoolEntry& right)
{
    using boost::multiprecision::uint128_t;
    const uint128_t left_rate =
        uint128_t(left.fee) * right.serialized_size;
    const uint128_t right_rate =
        uint128_t(right.fee) * left.serialized_size;
    if (left_rate != right_rate) {
        return left_rate > right_rate;
    }
    return left.txid < right.txid;
}

} // namespace

bool AssembleCoinbaseOnlyBlockTemplate(
    const NextBlockSnapshot& snapshot,
    const Bytes& payout_ownership_commitment,
    std::uint64_t current_time,
    CoinbaseOnlyBlockTemplate& block_template)
{
    return BuildMempoolAwareBlockTemplate(
        snapshot,
        payout_ownership_commitment,
        current_time,
        {},
        block_template);
}

bool BuildMempoolAwareBlockTemplate(
    const NextBlockSnapshot& snapshot,
    const Bytes& payout_ownership_commitment,
    std::uint64_t current_time,
    std::vector<MempoolEntry> candidates,
    CoinbaseOnlyBlockTemplate& block_template)
{
    if (snapshot.next_height == 0 ||
        snapshot.current_height ==
            std::numeric_limits<std::uint64_t>::max() ||
        snapshot.median_time_past ==
            std::numeric_limits<std::uint64_t>::max() ||
        snapshot.next_height != snapshot.current_height + 1 ||
        snapshot.minimum_timestamp != snapshot.median_time_past + 1 ||
        snapshot.next_bits == 0 ||
        payout_ownership_commitment.size() !=
            LEGACY_OWNER_COMMITMENT_SIZE) {
        return false;
    }

    if (current_time < snapshot.minimum_timestamp &&
        snapshot.minimum_timestamp - current_time >
            MAX_FUTURE_BLOCK_TIME_SECONDS) {
        return false;
    }

    const Amount subsidy =
        BlockSubsidy(snapshot.next_height, snapshot.params);
    if (!MoneyRange(subsidy)) {
        return false;
    }

    Transaction coinbase;
    coinbase.version = TRANSACTION_VERSION;

    TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    coinbase.inputs.push_back(input);

    TxOutput output;
    output.value = subsidy;
    output.script = payout_ownership_commitment;
    coinbase.outputs.push_back(std::move(output));

    /* Transaction v1 uses this field as the canonical height commitment. */
    coinbase.fee = snapshot.next_height;
    coinbase.signature_algorithm = SignatureAlgorithm::ML_DSA_87;

    if (!ValidateCoinbaseTransaction(
            coinbase,
            snapshot.next_height)) {
        return false;
    }

    Block candidate;
    candidate.header.version = BLOCK_VERSION;
    candidate.header.previous_block = snapshot.tip_hash;
    candidate.header.timestamp =
        std::max(current_time, snapshot.minimum_timestamp);
    candidate.header.bits = snapshot.next_bits;
    candidate.header.nonce = 0;
    candidate.header.merge_mining_format = MergeMiningFormat::None;
    candidate.header.merge_mining_commitment = {};
    candidate.transactions.push_back(std::move(coinbase));

    const std::size_t header_size =
        SerializeBlockHeader(candidate.header).size();
    const std::size_t coinbase_size =
        SerializeTransaction(candidate.transactions.front()).size();
    std::size_t transaction_bytes = coinbase_size;

    std::sort(candidates.begin(), candidates.end(), HigherFeeRate);

    std::vector<MempoolEntry> selected;
    selected.reserve(candidates.size());
    std::uint64_t total_fees = 0;
    const std::uint64_t maximum_fees =
        static_cast<std::uint64_t>(MAX_MONEY - subsidy);

    for (MempoolEntry& entry : candidates) {
        if (candidate.transactions.size() >= MAX_BLOCK_TRANSACTIONS ||
            entry.serialized_size == 0 ||
            entry.fee > maximum_fees - total_fees) {
            continue;
        }

        const Bytes serialized =
            SerializeTransaction(entry.transaction);
        if (serialized.size() != entry.serialized_size ||
            TransactionId(entry.transaction) != entry.txid) {
            continue;
        }

        const std::size_t next_count =
            candidate.transactions.size() + 1;
        if (serialized.size() > MAX_BLOCK_SIZE ||
            transaction_bytes > MAX_BLOCK_SIZE - serialized.size()) {
            continue;
        }
        const std::size_t next_transaction_bytes =
            transaction_bytes + serialized.size();
        const std::size_t framing =
            header_size + CompactSizeLength(next_count);
        if (framing > MAX_BLOCK_SIZE ||
            next_transaction_bytes > MAX_BLOCK_SIZE - framing) {
            continue;
        }

        total_fees += entry.fee;
        transaction_bytes = next_transaction_bytes;
        candidate.transactions.push_back(entry.transaction);
        selected.push_back(std::move(entry));
    }

    const Amount coinbase_value = subsidy +
        static_cast<Amount>(total_fees);
    if (!MoneyRange(coinbase_value)) {
        return false;
    }
    candidate.transactions.front().outputs.front().value =
        coinbase_value;
    candidate.header.merkle_root =
        ComputeMerkleRoot(candidate.transactions);

    const Bytes serialized_candidate = SerializeBlock(candidate);
    const std::size_t exact_size =
        header_size +
        CompactSizeLength(candidate.transactions.size()) +
        transaction_bytes;
    if (serialized_candidate.size() != exact_size ||
        serialized_candidate.size() > MAX_BLOCK_SIZE) {
        return false;
    }

    CoinbaseOnlyBlockTemplate built;
    built.block = std::move(candidate);
    built.height = snapshot.next_height;
    built.minimum_timestamp = snapshot.minimum_timestamp;
    built.coinbase_value = coinbase_value;
    built.total_fees = total_fees;
    built.selected_transactions = std::move(selected);
    block_template = std::move(built);
    return true;
}

} // namespace q512
