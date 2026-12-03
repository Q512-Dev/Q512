#include "test_require.hpp"

#include "chain/chain.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "consensus/transaction_validation.hpp"
#include "consensus/utxo.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"

namespace {

q512::TxOutput Owned(
    q512::Amount value,
    const q512::Bytes& public_key)
{
    q512::TxOutput output;
    output.value = value;
    const auto owner = q512::OwnerCommitment(public_key);
    output.script.assign(owner.begin(), owner.end());
    return output;
}

q512::Transaction Spend(
    const std::vector<q512::OutPoint>& inputs,
    const std::vector<q512::Amount>& outputs,
    const q512::Bytes& public_key)
{
    q512::Transaction tx;
    tx.public_key = public_key;
    for (const auto& outpoint : inputs) {
        q512::TxInput input;
        input.previous = outpoint;
        tx.inputs.push_back(input);
    }
    for (const auto value : outputs) {
        tx.outputs.push_back(Owned(value, public_key));
    }
    return tx;
}

q512::Transaction Coinbase(
    const std::vector<q512::Amount>& outputs,
    std::uint64_t height,
    const q512::Bytes& public_key)
{
    q512::Transaction tx;
    tx.fee = height;
    q512::TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    tx.inputs.push_back(input);
    for (const auto value : outputs) {
        tx.outputs.push_back(Owned(value, public_key));
    }
    return tx;
}

q512::Block MineChild(
    const q512::Block& previous,
    std::uint64_t height,
    const std::vector<q512::Amount>& coinbase_outputs,
    const q512::Bytes& public_key,
    const q512::ChainParams& params,
    const std::vector<q512::Transaction>& transactions = {})
{
    q512::Block block;
    block.header.previous_block = q512::BlockHashOf(previous);
    block.header.timestamp = previous.header.timestamp + params.target_spacing;
    block.header.bits = params.genesis_bits;
    block.transactions.push_back(
        Coinbase(coinbase_outputs, height, public_key));
    block.transactions.insert(
        block.transactions.end(), transactions.begin(), transactions.end());
    block.header.merkle_root = q512::ComputeMerkleRoot(block.transactions);
    for (std::uint64_t nonce = 0; nonce < 1000000; ++nonce) {
        block.header.nonce = nonce;
        if (q512::CheckProofOfWork(block.header)) return block;
    }
    Q512_REQUIRE(false);
    return block;
}

q512::Block OverpaidBlock(const q512::Block& genesis)
{
    q512::Block block;
    block.header.previous_block = q512::BlockHashOf(genesis);
    block.header.timestamp = genesis.header.timestamp + 1;
    block.header.bits = q512::MainnetParams().genesis_bits;

    q512::Transaction coinbase;
    coinbase.fee = 1;
    q512::TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    coinbase.inputs.push_back(input);
    coinbase.outputs.push_back(Owned(q512::MAX_MONEY, q512::Bytes{1}));
    block.transactions.push_back(coinbase);
    block.header.merkle_root = q512::ComputeMerkleRoot(block.transactions);

    for (std::uint64_t nonce = 0; nonce < 1000000; ++nonce) {
        block.header.nonce = nonce;
        if (q512::CheckProofOfWork(block.header)) return block;
    }
    Q512_REQUIRE(false);
    return block;
}

} // namespace

int main()
{
    Q512_REQUIRE(q512::MoneyRange(q512::MAX_MONEY));
    Q512_REQUIRE(!q512::MoneyRange(q512::MAX_MONEY + 1));
    Q512_REQUIRE(!q512::MoneyRange(-1));

    const auto keypair = q512::GenerateKeyPair();
    Q512_REQUIRE(keypair.public_key.size() ==
        q512::ML_DSA_87_PUBLIC_KEY_SIZE);

    q512::OutPoint first{};
    first.txid[0] = 1;
    q512::OutPoint second{};
    second.txid[0] = 2;

    q512::UtxoSet utxos;
    utxos.emplace(first, q512::UtxoEntry{
        Owned(q512::MAX_MONEY, keypair.public_key), 0, false});

    auto maximum = Spend({first}, {q512::MAX_MONEY}, keypair.public_key);
    std::uint64_t fee = 0;
    Q512_REQUIRE(q512::GetTransactionFee(
        maximum, utxos, 1, fee));
    Q512_REQUIRE(fee == 0);

    auto too_large = maximum;
    too_large.outputs.front().value = q512::MAX_MONEY + 1;
    Q512_REQUIRE(!q512::GetTransactionFee(
        too_large, utxos, 1, fee));

    auto output_overflow = Spend(
        {first}, {q512::MAX_MONEY, 1}, keypair.public_key);
    Q512_REQUIRE(!q512::GetTransactionFee(
        output_overflow, utxos, 1, fee));

    utxos.emplace(second, q512::UtxoEntry{
        Owned(1, keypair.public_key), 0, false});
    auto input_overflow = Spend(
        {first, second}, {q512::MAX_MONEY}, keypair.public_key);
    Q512_REQUIRE(!q512::GetTransactionFee(
        input_overflow, utxos, 1, fee));

    maximum.fee = static_cast<std::uint64_t>(q512::MAX_MONEY) + 1;
    const auto fee_result = q512::ValidateTransactionInputsDetailed(
        maximum, utxos, 1);
    Q512_REQUIRE(!fee_result);
    Q512_REQUIRE(fee_result.reason == q512::RejectReason::BadFee);

    q512::Transaction bad_coinbase =
        q512::BuildGenesisCoinbase(q512::MainnetParams());
    bad_coinbase.outputs.front().value = q512::MAX_MONEY + 1;
    const auto coinbase_result =
        q512::ValidateCoinbaseTransactionDetailed(bad_coinbase, 0);
    Q512_REQUIRE(!coinbase_result);
    Q512_REQUIRE(coinbase_result.reason ==
        q512::RejectReason::BadReward);

    /* Transaction v1 commits the coinbase height in its unsigned fee field.
     * Keep the resulting theoretical MAX_MONEY height ceiling explicit. */
    auto maximum_height_coinbase = Coinbase(
        {0}, static_cast<std::uint64_t>(q512::MAX_MONEY),
        keypair.public_key);
    Q512_REQUIRE(q512::ValidateCoinbaseTransaction(
        maximum_height_coinbase,
        static_cast<std::uint64_t>(q512::MAX_MONEY)));
    maximum_height_coinbase.fee =
        static_cast<std::uint64_t>(q512::MAX_MONEY) + 1;
    const auto excessive_height =
        q512::ValidateCoinbaseTransactionDetailed(
            maximum_height_coinbase,
            static_cast<std::uint64_t>(q512::MAX_MONEY) + 1);
    Q512_REQUIRE(!excessive_height);
    Q512_REQUIRE(excessive_height.reason ==
        q512::RejectReason::BadCoinbase);

    q512::ChainParams impossible = q512::MainnetParams();
    impossible.initial_subsidy = q512::MAX_MONEY + 1;
    Q512_REQUIRE(q512::BlockSubsidy(0, impossible) == 0);

    impossible = q512::MainnetParams();
    impossible.tail_subsidy = impossible.initial_subsidy + 1;
    Q512_REQUIRE(q512::BlockSubsidy(0, impossible) == 0);

    impossible = q512::MainnetParams();
    impossible.subsidy_epoch_length = 0;
    Q512_REQUIRE(q512::BlockSubsidy(0, impossible) == 0);

    impossible = q512::MainnetParams();
    impossible.subsidy_reduction_numerator = UINT64_MAX - 1;
    impossible.subsidy_reduction_denominator = UINT64_MAX;
    Q512_REQUIRE(q512::BlockSubsidy(0, impossible) == 0);

    const q512::Block genesis = q512::BuildGenesisBlock();
    q512::ChainState chain;
    Q512_REQUIRE(chain.InitializeGenesis(genesis));
    const auto reward_result =
        chain.AddBlockDetailed(OverpaidBlock(genesis));
    Q512_REQUIRE(!reward_result);
    Q512_REQUIRE(reward_result.reason ==
        q512::RejectReason::BadReward);

    /* Fund one MAX_MONEY UTXO at height 1, then switch to a one-base-unit
     * tail so height 101 can exercise subsidy-plus-fee boundaries exactly. */
    q512::ChainParams boundary = q512::MainnetParams();
    boundary.initial_subsidy = q512::MAX_MONEY;
    boundary.tail_subsidy = 1;
    boundary.subsidy_epoch_length = 2;
    boundary.subsidy_reduction_numerator = 0;
    boundary.subsidy_reduction_denominator = 1;
    Q512_REQUIRE(q512::ValidateChainParameters(boundary));

    q512::ChainState boundary_chain(boundary);
    Q512_REQUIRE(boundary_chain.InitializeGenesis(genesis));
    q512::Block funding = MineChild(
        genesis, 1, {q512::MAX_MONEY}, keypair.public_key, boundary);
    Q512_REQUIRE(boundary_chain.AddBlock(funding));
    q512::Block previous = funding;
    for (std::uint64_t height = 2;
         height <= q512::COINBASE_MATURITY;
         ++height) {
        previous = MineChild(
            previous, height, {1}, keypair.public_key, boundary);
        Q512_REQUIRE(boundary_chain.AddBlock(previous));
    }

    q512::OutPoint funding_point{
        q512::TransactionId(funding.transactions.front()), 0};
    auto maximum_allowed_fee = Spend(
        {funding_point}, {1}, keypair.public_key);
    maximum_allowed_fee.fee =
        static_cast<std::uint64_t>(q512::MAX_MONEY) - 1;
    Q512_REQUIRE(q512::SignTransaction(
        maximum_allowed_fee, keypair.secret_key, boundary));

    const q512::Block aggregate_overpayment = MineChild(
        previous,
        q512::COINBASE_MATURITY + 1,
        {q512::MAX_MONEY, 1},
        keypair.public_key,
        boundary,
        {maximum_allowed_fee});
    auto boundary_result =
        boundary_chain.AddBlockDetailed(aggregate_overpayment);
    Q512_REQUIRE(!boundary_result);
    Q512_REQUIRE(boundary_result.reason ==
        q512::RejectReason::BadReward);

    std::vector<q512::Amount> many_outputs(
        q512::MAX_TRANSACTION_OUTPUTS, q512::MAX_MONEY);
    const q512::Block nonwrapping_aggregate = MineChild(
        previous,
        q512::COINBASE_MATURITY + 1,
        many_outputs,
        keypair.public_key,
        boundary,
        {maximum_allowed_fee});
    boundary_result =
        boundary_chain.AddBlockDetailed(nonwrapping_aggregate);
    Q512_REQUIRE(!boundary_result);
    Q512_REQUIRE(boundary_result.reason ==
        q512::RejectReason::BadReward);

    auto excessive_fee = Spend(
        {funding_point}, {0}, keypair.public_key);
    excessive_fee.fee = static_cast<std::uint64_t>(q512::MAX_MONEY);
    Q512_REQUIRE(q512::SignTransaction(
        excessive_fee, keypair.secret_key, boundary));
    const q512::Block subsidy_plus_fee_overflow = MineChild(
        previous,
        q512::COINBASE_MATURITY + 1,
        {1},
        keypair.public_key,
        boundary,
        {excessive_fee});
    boundary_result =
        boundary_chain.AddBlockDetailed(subsidy_plus_fee_overflow);
    Q512_REQUIRE(!boundary_result);
    Q512_REQUIRE(boundary_result.reason ==
        q512::RejectReason::BadReward);

    const q512::Block exact_boundary = MineChild(
        previous,
        q512::COINBASE_MATURITY + 1,
        {q512::MAX_MONEY - 1, 1},
        keypair.public_key,
        boundary,
        {maximum_allowed_fee});
    Q512_REQUIRE(boundary_chain.AddBlock(exact_boundary));
    Q512_REQUIRE(
        boundary_chain.Height() == q512::COINBASE_MATURITY + 1);
    return 0;
}
