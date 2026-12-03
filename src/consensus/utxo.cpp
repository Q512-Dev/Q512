#include "consensus/utxo.hpp"

#include "consensus/consensus.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"

#include <set>

namespace q512 {

namespace {

bool ValidateOwnerCommitment(
    const TxOutput& output,
    const Transaction& tx)
{
    if (output.script.size() !=
        LEGACY_OWNER_COMMITMENT_SIZE) {
        return false;
    }

    const Hash256 owner =
    OwnerCommitment(tx.public_key);

    return std::equal(
        output.script.begin(),
        output.script.end(),
        owner.begin(),
        owner.end());
}

} // namespace

ValidationResult GetTransactionFeeDetailed(
    const Transaction& tx,
    const UtxoSet& utxos,
    std::uint64_t spending_height,
    std::uint64_t& fee)
{
    if (tx.inputs.empty()) {
        return {RejectReason::MissingInput};
    }

    std::set<OutPoint> seen;

    std::uint64_t input_value = 0;

    for (const auto& input : tx.inputs) {
        const auto it =
            utxos.find(input.previous);

        if (it == utxos.end()) {
            return {RejectReason::MissingInput};
        }

        if (!seen.insert(input.previous).second) {
            return {RejectReason::DuplicateInput};
        }

        /*
         * Consensus ownership rule:
         *
         * Every spent UTXO commits to the SHA-256 hash of the
         * transaction public key. The transaction signature is
         * validated separately by ValidateTransaction().
         *
         * This prevents a valid ML-DSA signature from being used
         * to spend somebody else's UTXO.
         */
        if (!ValidateOwnerCommitment(
                it->second.output,
                tx)) {
            return {RejectReason::BadOwner};
        }

        if (it->second.coinbase &&
            (spending_height <
                 it->second.originating_height ||
             spending_height -
                 it->second.originating_height <
                 COINBASE_MATURITY)) {
            return {RejectReason::ImmatureCoinbase};
        }

        const Amount value =
            it->second.output.value;

        if (!MoneyRange(value)) {
            return {RejectReason::BadFee};
        }

        const auto amount =
            static_cast<std::uint64_t>(value);

        if (amount >
                static_cast<std::uint64_t>(MAX_MONEY) ||
            input_value >
                static_cast<std::uint64_t>(MAX_MONEY) -
                amount) {
            return {RejectReason::BadFee};
        }

        input_value += amount;
    }

    std::uint64_t output_value = 0;

    for (const auto& output : tx.outputs) {
        if (!MoneyRange(output.value)) {
            return {RejectReason::BadFee};
        }

        const auto amount =
            static_cast<std::uint64_t>(output.value);

        if (amount >
                static_cast<std::uint64_t>(MAX_MONEY) ||
            output_value >
                static_cast<std::uint64_t>(MAX_MONEY) -
                amount) {
            return {RejectReason::BadFee};
        }

        output_value += amount;
    }

    if (output_value > input_value) {
        return {RejectReason::BadFee};
    }

    fee = input_value - output_value;
    return {};
}

bool GetTransactionFee(
    const Transaction& tx,
    const UtxoSet& utxos,
    std::uint64_t spending_height,
    std::uint64_t& fee)
{
    return GetTransactionFeeDetailed(
        tx,
        utxos,
        spending_height,
        fee).IsValid();
}

bool ValidateTransactionInputs(
    const Transaction& tx,
    const UtxoSet& utxos,
    std::uint64_t spending_height)
{
    return ValidateTransactionInputsDetailed(
        tx, utxos, spending_height).IsValid();
}

ValidationResult ValidateTransactionInputsDetailed(
    const Transaction& tx,
    const UtxoSet& utxos,
    std::uint64_t spending_height)
{
    std::uint64_t fee = 0;

    const ValidationResult result =
        GetTransactionFeeDetailed(
            tx,
            utxos,
            spending_height,
            fee);

    if (!result) {
        return result;
    }

    if (fee != tx.fee ||
        fee > static_cast<std::uint64_t>(MAX_MONEY)) {
        return {RejectReason::BadFee};
    }

    return {};
}

bool ApplyTransaction(
    const Transaction& tx,
    UtxoSet& utxos,
    std::uint64_t spending_height)
{
    if (!ValidateTransactionInputs(
            tx,
            utxos,
            spending_height)) {
        return false;
    }

    UtxoSet updated = utxos;

    for (const auto& input : tx.inputs) {
        updated.erase(input.previous);
    }

    const TxId txid =
        TransactionId(tx);

    for (std::size_t i = 0;
         i < tx.outputs.size();
         ++i) {

        OutPoint outpoint;

        outpoint.txid = txid;
        outpoint.index =
            static_cast<std::uint32_t>(i);

        const auto [it, inserted] =
            updated.emplace(
                outpoint,
                UtxoEntry{
                    tx.outputs[i],
                    spending_height,
                    false});

        if (!inserted) {
            return false;
        }
    }

    utxos.swap(updated);
    return true;
}

} // namespace q512
