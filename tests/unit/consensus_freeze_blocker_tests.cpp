#include "test_require.hpp"

#include <array>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "chain/block.hpp"
#include "chain/chain.hpp"
#include "consensus/activation.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"

namespace {

q512::Transaction Coinbase(std::uint64_t height)
{
    q512::Transaction tx;
    tx.fee = height;

    q512::TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    tx.inputs.push_back(input);

    q512::TxOutput output;
    output.value = q512::BlockSubsidy(height);
    output.script.assign(q512::LEGACY_OWNER_COMMITMENT_SIZE, 0);
    output.script[0] = 0x42;
    tx.outputs.push_back(output);
    return tx;
}

void TestHashFailuresFailClosed()
{
    const q512::Bytes input{1, 2, 3};
    q512::Hash256 expected{};
    Q512_REQUIRE(q512::TryHash256Bytes(input, expected));
    Q512_REQUIRE(expected != q512::Hash256{});

    for (const auto failure : {
            q512::testing::Sha256FailurePoint::Allocation,
            q512::testing::Sha256FailurePoint::Initialization,
            q512::testing::Sha256FailurePoint::Update,
            q512::testing::Sha256FailurePoint::Finalization}) {
        q512::testing::SetSha256FailurePoint(failure);
        q512::Hash256 unchanged{};
        unchanged.fill(0xa5);
        q512::Hash256 output = unchanged;
        Q512_REQUIRE(!q512::TryHash256Bytes(input, output));
        Q512_REQUIRE(output == unchanged);

        bool threw = false;
        try {
            static_cast<void>(q512::Hash256Bytes(input));
        }
        catch (const q512::HashFailure&) {
            threw = true;
        }
        Q512_REQUIRE(threw);
    }

    q512::testing::SetSha256FailurePoint(
        q512::testing::Sha256FailurePoint::None);
    Q512_REQUIRE(q512::Hash256Bytes(input) == expected);
}

void TestRandomXFailureRejectsValidation()
{
    const q512::Block genesis = q512::BuildGenesisBlock();
    Q512_REQUIRE(q512::ValidateBlockStructure(genesis, 0));

    q512::testing::SetRandomXFailurePoint(
        q512::testing::RandomXFailurePoint::Calculation);
    const auto result = q512::ValidateBlockStructureDetailed(genesis, 0);
    Q512_REQUIRE(!result);
    Q512_REQUIRE(result.reason == q512::RejectReason::BadPow);
    q512::testing::SetRandomXFailurePoint(
        q512::testing::RandomXFailurePoint::None);
    Q512_REQUIRE(q512::ValidateBlockStructure(genesis, 0));
}

void TestCanonicalCoinbaseHeight()
{
    const q512::Transaction first = Coinbase(1);
    const q512::Transaction second = Coinbase(2);
    Q512_REQUIRE(q512::ValidateCoinbaseTransaction(first, 1));
    Q512_REQUIRE(q512::ValidateCoinbaseTransaction(second, 2));
    Q512_REQUIRE(q512::TransactionId(first) !=
        q512::TransactionId(second));

    auto malformed = first;
    malformed.fee = 2;
    Q512_REQUIRE(!q512::ValidateCoinbaseTransaction(malformed, 1));

    malformed = first;
    malformed.signature_algorithm =
        q512::SignatureAlgorithm::SLH_DSA_SHA2_192S_RESERVED;
    Q512_REQUIRE(!q512::ValidateCoinbaseTransaction(malformed, 1));

    malformed = first;
    malformed.public_key = {1};
    Q512_REQUIRE(!q512::ValidateCoinbaseTransaction(malformed, 1));

    malformed = first;
    malformed.signature = {1};
    Q512_REQUIRE(!q512::ValidateCoinbaseTransaction(malformed, 1));

    malformed = first;
    malformed.payload.version = q512::ENCRYPTED_PAYLOAD_VERSION;
    Q512_REQUIRE(!q512::ValidateCoinbaseTransaction(malformed, 1));

    const q512::Bytes encoded = q512::SerializeTransaction(first);
    std::size_t offset = 0;
    q512::Transaction decoded;
    Q512_REQUIRE(q512::DeserializeTransaction(encoded, offset, decoded));
    Q512_REQUIRE(offset == encoded.size());
    Q512_REQUIRE(q512::SerializeTransaction(decoded) == encoded);
    Q512_REQUIRE(q512::ValidateCoinbaseTransaction(decoded, 1));

    const q512::Transaction genesis = q512::BuildGenesisCoinbase(
        q512::MainnetParams());
    Q512_REQUIRE(genesis.fee == 0);
    Q512_REQUIRE(genesis.signature_algorithm ==
        q512::SignatureAlgorithm::ML_DSA_87);
    Q512_REQUIRE(q512::ValidateCoinbaseTransaction(genesis, 0));
}

void TestLaunchAndDeploymentPolicies()
{
    const auto& mainnet = q512::MainnetParams();
    const auto& testnet = q512::TestnetParams();
    const auto& regtest = q512::RegtestParams();

    Q512_REQUIRE(mainnet.genesis_status ==
        q512::GenesisStatus::ProvisionalDevelopment);
    Q512_REQUIRE(testnet.genesis_status ==
        q512::GenesisStatus::ProvisionalDevelopment);
    Q512_REQUIRE(regtest.genesis_status ==
        q512::GenesisStatus::RegressionTest);
    Q512_REQUIRE(!q512::ValidateNodeLaunchPolicy(mainnet, false));
    Q512_REQUIRE(
        q512::ValidateNodeLaunchPolicy(mainnet, true) ==
        q512::BuildAllowsProvisionalMainnet());
    Q512_REQUIRE(q512::ValidateNodeLaunchPolicy(testnet, false));
    Q512_REQUIRE(q512::ValidateNodeLaunchPolicy(regtest, false));

    auto accidental = mainnet;
    accidental.genesis_status = q512::GenesisStatus::FinalLaunch;
    Q512_REQUIRE(!q512::IsFinalMainnetLaunchConfiguration(accidental));
    Q512_REQUIRE(!q512::ValidateNodeLaunchPolicy(accidental, true));

    auto final_candidate = accidental;
    final_candidate.genesis_bits = 0x1e00ffff;
    final_candidate.pow_limit_bits = 0x1f7fffff;
    Q512_REQUIRE(q512::IsFinalMainnetLaunchConfiguration(
        final_candidate));
    Q512_REQUIRE(q512::ValidateNodeLaunchPolicy(
        final_candidate, false));

    constexpr std::array<q512::ConsensusDeployment, 2> duplicate{{
        {q512::ConsensusFeature::MergeMiningV1, 1, 10, 20},
        {q512::ConsensusFeature::MergeMiningV1, 1, 30, 40}
    }};
    static_assert(!q512::HasUniqueConsensusDeployments(
        duplicate.data(), duplicate.size()));
    auto ambiguous = mainnet;
    ambiguous.deployments = duplicate.data();
    ambiguous.deployment_count = duplicate.size();
    Q512_REQUIRE(!q512::ValidateChainParameters(ambiguous));

    constexpr std::array<q512::ConsensusDeployment, 1> unknown{{
        {static_cast<q512::ConsensusFeature>(0xffff), 1, 10, 20}
    }};
    static_assert(!q512::HasValidConsensusDeployments(
        unknown.data(), unknown.size()));
    auto unsupported = mainnet;
    unsupported.deployments = unknown.data();
    unsupported.deployment_count = unknown.size();
    Q512_REQUIRE(!q512::ValidateChainParameters(unsupported));

    auto near_limit = accidental;
    near_limit.pow_limit_bits = 0x1f7fffff;
    near_limit.genesis_bits = 0x1f010000;
    Q512_REQUIRE(!q512::IsFinalMainnetLaunchConfiguration(near_limit));
}

void TestPermanentLegacyOwnershipFormat()
{
    static_assert(q512::LEGACY_OWNER_COMMITMENT_SIZE == 32);
    const q512::Bytes public_key{1, 2, 3};
    const q512::Hash256 commitment =
        q512::OwnerCommitment(public_key);
    Q512_REQUIRE(commitment.size() ==
        q512::LEGACY_OWNER_COMMITMENT_SIZE);

    auto coinbase = Coinbase(1);
    coinbase.outputs.front().script.resize(
        q512::LEGACY_OWNER_COMMITMENT_SIZE - 1);
    const auto result = q512::ValidateCoinbaseTransactionDetailed(
        coinbase, 1);
    Q512_REQUIRE(!result);
    Q512_REQUIRE(result.reason == q512::RejectReason::BadOwner);
}

void MineHeader(q512::Block& block)
{
    for (std::uint64_t nonce = 0; nonce < 10'000'000; ++nonce) {
        block.header.nonce = nonce;
        if (q512::CheckProofOfWork(block.header)) {
            return;
        }
    }
    Q512_REQUIRE(false);
}

std::uint32_t BranchBits(
    const std::vector<q512::Block>& branch,
    const q512::ChainParams& params)
{
    const std::uint64_t height = branch.size();
    if (height <= q512::ASERT_BOOTSTRAP_BLOCKS) {
        return params.genesis_bits;
    }

    std::array<std::uint64_t, 3> timestamps{{
        branch[height - 1].header.timestamp,
        branch[height - 2].header.timestamp,
        branch[height - 3].header.timestamp
    }};
    std::sort(timestamps.begin(), timestamps.end());

    std::uint32_t bits = 0;
    const std::uint64_t anchor_height = q512::ASERT_BOOTSTRAP_BLOCKS;
    Q512_REQUIRE(branch.size() > anchor_height);
    Q512_REQUIRE(branch[anchor_height].header.timestamp >= params.target_spacing);
    Q512_REQUIRE(q512::CalculateASERTWorkRequired(
        branch[anchor_height].header.bits,
        branch[anchor_height].header.timestamp - params.target_spacing,
        timestamps[1],
        height - 1 - anchor_height,
        params,
        bits));
    return bits;
}

q512::Block MineBranchBlock(
    const std::vector<q512::Block>& branch,
    std::uint64_t timestamp,
    q512::Byte marker,
    const q512::ChainParams& params)
{
    const std::uint64_t height = branch.size();
    q512::Block block;
    block.header.previous_block = q512::BlockHashOf(branch.back());
    block.header.timestamp = timestamp;
    block.header.bits = BranchBits(branch, params);
    block.transactions.push_back(Coinbase(height));
    block.transactions.front().outputs.front().script[1] = marker;
    block.header.merkle_root =
        q512::ComputeMerkleRoot(block.transactions);
    MineHeader(block);
    return block;
}

void TestAsertBranchReorgAndRecovery()
{
    q512::ChainParams params = q512::MainnetParams();
    /* Short half-life keeps this branch-mechanics fixture inexpensive. */
    params.genesis_bits = 0x200fffff;
    params.pow_limit_bits = q512::TRIVIAL_REGTEST_POW_BITS;
    params.asert_half_life = 60;
    params.genesis_timestamp = 1'000'000;

    q512::Block genesis = q512::BuildGenesisBlock(params);
    MineHeader(genesis);
    params.genesis_nonce = genesis.header.nonce;
    params.genesis_hash = q512::BlockHashOf(genesis);

    const auto path = std::filesystem::temp_directory_path() /
        "q512-asert-branch-recovery";
    std::error_code ec;
    std::filesystem::remove_all(path, ec);

    q512::NodeDB db;
    Q512_REQUIRE(db.Open(path.string()));
    q512::ChainState chain(params);
    Q512_REQUIRE(chain.InitializeGenesis(genesis));
    Q512_REQUIRE(db.PutBlockAndTip(
        params.genesis_hash, q512::SerializeBlock(genesis)));

    std::vector<q512::Block> shared{genesis};
    for (std::uint64_t height = 1; height <= 3; ++height) {
        const auto block = MineBranchBlock(
            shared,
            params.genesis_timestamp + height * params.target_spacing,
            0x10,
            params);
        Q512_REQUIRE(q512::AcceptAndPersistBlock(db, chain, block) ==
            q512::BlockProcessingResult::Accepted);
        shared.push_back(block);
    }

    std::vector<q512::Block> slow = shared;
    for (std::uint64_t height = 4; height <= 6; ++height) {
        const auto block = MineBranchBlock(
            slow,
            slow.back().header.timestamp + 240,
            0x20,
            params);
        Q512_REQUIRE(q512::AcceptAndPersistBlock(db, chain, block) ==
            q512::BlockProcessingResult::Accepted);
        slow.push_back(block);
    }
    const q512::BlockHash slow_tip = q512::BlockHashOf(slow.back());
    Q512_REQUIRE(chain.Tip() == slow_tip);

    std::vector<q512::Block> fast = shared;
    for (std::uint64_t height = 4; height <= 6; ++height) {
        const auto block = MineBranchBlock(
            fast,
            fast.back().header.timestamp + 60,
            0x30,
            params);
        Q512_REQUIRE(q512::AcceptAndPersistBlock(db, chain, block) ==
            q512::BlockProcessingResult::Accepted);
        fast.push_back(block);
    }
    Q512_REQUIRE(fast.back().header.bits != slow.back().header.bits);
    Q512_REQUIRE(q512::WorkForBits(fast.back().header.bits) >
        q512::WorkForBits(slow.back().header.bits));
    const q512::BlockHash fast_tip = q512::BlockHashOf(fast.back());
    Q512_REQUIRE(chain.Tip() == fast_tip);

    /*
     * A single two-hour outlier has no immediate DAA effect. Once it
     * occupies the three-sample window, its influence is bounded to a
     * one-block (120-second) schedule offset rather than two hours.
     */
    std::vector<q512::Block> outlier = shared;
    outlier.push_back(MineBranchBlock(
        outlier,
        shared.back().header.timestamp + 2 * 60 * 60,
        0x40,
        params));
    Q512_REQUIRE(outlier.back().header.bits == params.genesis_bits);
    Q512_REQUIRE(q512::AcceptAndPersistBlock(
        db, chain, outlier.back()) == q512::BlockProcessingResult::Accepted);
    outlier.push_back(MineBranchBlock(
        outlier,
        params.genesis_timestamp + 5 * params.target_spacing,
        0x40,
        params));
    Q512_REQUIRE(outlier.back().header.bits == params.genesis_bits);
    Q512_REQUIRE(q512::AcceptAndPersistBlock(
        db, chain, outlier.back()) == q512::BlockProcessingResult::Accepted);
    outlier.push_back(MineBranchBlock(
        outlier,
        params.genesis_timestamp + 6 * params.target_spacing,
        0x40,
        params));
    Q512_REQUIRE(outlier.back().header.bits != params.genesis_bits);
    Q512_REQUIRE(q512::WorkForBits(outlier.back().header.bits) <
        q512::WorkForBits(params.genesis_bits));
    Q512_REQUIRE(q512::AcceptAndPersistBlock(
        db, chain, outlier.back()) == q512::BlockProcessingResult::Accepted);
    Q512_REQUIRE(chain.Tip() == fast_tip);

    q512::BlockHash persisted_tip{};
    Q512_REQUIRE(
        db.GetTip(persisted_tip) == q512::DbReadResult::Found);
    Q512_REQUIRE(persisted_tip == fast_tip);
    db.Close();

    Q512_REQUIRE(db.Open(path.string()));
    q512::ChainState recovered(params);
    Q512_REQUIRE(q512::RecoverPersistedChain(
        db, params, persisted_tip, recovered));
    Q512_REQUIRE(recovered.Tip() == fast_tip);
    Q512_REQUIRE(recovered.Height() == 6);
    Q512_REQUIRE(recovered.HasBlock(slow_tip));
    Q512_REQUIRE(recovered.HasBlock(
        q512::BlockHashOf(outlier.back())));

    /* Raw storage preserves an inactive proof fixture byte-for-byte. */
    q512::Block inactive_fixture = genesis;
    inactive_fixture.header.merge_mining_format =
        q512::MergeMiningFormat::Q512V1;
    inactive_fixture.auxiliary_proof.parent_chain_id = 1;
    inactive_fixture.auxiliary_proof.parent_consensus_version = 1;
    inactive_fixture.auxiliary_proof.parent_identity = {1};
    inactive_fixture.auxiliary_proof.parent_header = {2};
    inactive_fixture.auxiliary_proof.parent_commitment_proof = {3};
    inactive_fixture.auxiliary_proof.child_commitment[0] = 4;
    inactive_fixture.auxiliary_proof.parent_pow_proof = {5};
    const q512::Bytes inactive_bytes =
        q512::SerializeBlock(inactive_fixture);
    Q512_REQUIRE(!inactive_bytes.empty());
    const q512::BlockHash inactive_key =
        q512::Hash256Bytes(inactive_bytes);
    Q512_REQUIRE(db.PutBlock(inactive_key, inactive_bytes));
    q512::Bytes recovered_bytes;
    Q512_REQUIRE(db.GetBlock(inactive_key, recovered_bytes));
    Q512_REQUIRE(recovered_bytes == inactive_bytes);
    q512::Block recovered_fixture;
    Q512_REQUIRE(q512::DeserializeBlock(
        recovered_bytes, recovered_fixture));
    Q512_REQUIRE(recovered_fixture.auxiliary_proof ==
        inactive_fixture.auxiliary_proof);
    Q512_REQUIRE(!q512::ValidateBlockStructure(
        recovered_fixture, 0, params));
    db.Close();
    std::filesystem::remove_all(path, ec);
}

void TestLaunchMainnetRejectsDevtestChain()
{
    const auto& launch = q512::LaunchMainnetParams();
    const auto& devtest = q512::DevtestMainnetParams();

    /* Separate wire identity: magic, hello chain id and genesis all differ. */
    Q512_REQUIRE(launch.network == q512::Network::Mainnet);
    Q512_REQUIRE(devtest.network == q512::Network::Mainnet);
    Q512_REQUIRE(launch.network_magic != devtest.network_magic);
    Q512_REQUIRE(launch.chain_id != devtest.chain_id);
    Q512_REQUIRE(launch.genesis_hash != devtest.genesis_hash);
    for (const auto* other : {&q512::TestnetParams(), &q512::RegtestParams()}) {
        Q512_REQUIRE(launch.network_magic != other->network_magic);
        Q512_REQUIRE(launch.chain_id != other->chain_id);
    }
#if Q512_ENABLE_PROVISIONAL_MAINNET
    Q512_REQUIRE(&q512::MainnetParams() == &devtest);
#else
    Q512_REQUIRE(&q512::MainnetParams() == &launch);
#endif

    /* The launch chain is final and starts without any development flag;
       the devtest chain still needs its flag in a devtest build. */
    Q512_REQUIRE(launch.genesis_status == q512::GenesisStatus::FinalLaunch);
    Q512_REQUIRE(launch.genesis_bits == q512::LAUNCH_GENESIS_BITS);
    Q512_REQUIRE(launch.pow_limit_bits == q512::LAUNCH_POW_LIMIT_BITS);
    Q512_REQUIRE(launch.target_spacing == 120);
    Q512_REQUIRE(launch.asert_half_life == 3600);
    Q512_REQUIRE(launch.default_p2p_port == 51212);
    Q512_REQUIRE(launch.default_rpc_port == 51213);
    Q512_REQUIRE(launch.address_hrp == "q5");
    Q512_REQUIRE(q512::IsFinalMainnetLaunchConfiguration(launch));
    Q512_REQUIRE(q512::ValidateNodeLaunchPolicy(launch, false));
    Q512_REQUIRE(!q512::ValidateNodeLaunchPolicy(devtest, false));
    Q512_REQUIRE(q512::ValidateNodeLaunchPolicy(devtest, true) ==
        q512::BuildAllowsProvisionalMainnet());

    /* Genesis difficulty: about 15,000,000 expected hashes per block. */
    const q512::PowInteger work = q512::WorkForBits(launch.genesis_bits);
    Q512_REQUIRE(work >= 14'900'000 && work <= 15'100'000);

    /* Full 25-coin reward from block 1, one fifth less each 262,800 blocks,
       1-coin tail; no premine (genesis outputs are worthless). */
    Q512_REQUIRE(q512::BlockSubsidy(1, launch) == 25 * q512::COIN);
    Q512_REQUIRE(q512::BlockSubsidy(262'799, launch) == 25 * q512::COIN);
    Q512_REQUIRE(q512::BlockSubsidy(262'800, launch) == 20 * q512::COIN);
    Q512_REQUIRE(q512::BlockSubsidy(100'000'000, launch) == q512::COIN);

    const q512::Block launch_genesis = q512::BuildGenesisBlock(launch);
    Q512_REQUIRE(q512::BlockHashOf(launch_genesis) == launch.genesis_hash);
    Q512_REQUIRE(q512::CheckProofOfWork(launch_genesis.header));

    /* The frozen nonce needs more than 32 bits: it must survive header
       serialization, hashing and validation as a full 64-bit field. */
    Q512_REQUIRE(launch.genesis_nonce > 0xffffffffULL);
    Q512_REQUIRE(launch_genesis.header.nonce == launch.genesis_nonce);
    {
        const q512::Bytes header_bytes =
            q512::SerializeBlockHeader(launch_genesis.header);
        std::size_t header_offset = 0;
        q512::BlockHeader decoded_header;
        Q512_REQUIRE(q512::DeserializeBlockHeader(
            header_bytes, header_offset, decoded_header));
        Q512_REQUIRE(decoded_header.nonce == launch.genesis_nonce);
        Q512_REQUIRE(q512::SerializeBlockHeader(decoded_header) == header_bytes);
    }
    const auto& coinbase = launch_genesis.transactions.front();
    Q512_REQUIRE(coinbase.outputs.size() == 2);
    Q512_REQUIRE(coinbase.outputs[0].value == 0);
    Q512_REQUIRE(coinbase.outputs[0].script == q512::Bytes{0x51});
    Q512_REQUIRE(coinbase.outputs[1].value == 0);
    q512::Bytes message{q512::GENESIS_MESSAGE_MARKER};
    message.insert(message.end(),
        q512::LAUNCH_GENESIS_MESSAGE.begin(),
        q512::LAUNCH_GENESIS_MESSAGE.end());
    Q512_REQUIRE(coinbase.outputs[1].script == message);
    Q512_REQUIRE(q512::ValidateCoinbaseTransaction(coinbase, 0));

    /* Message outputs must be worthless, marked, and never look like an
       ownership commitment; none are allowed after genesis. */
    auto bad = coinbase;
    bad.outputs[1].value = 1;
    Q512_REQUIRE(!q512::ValidateCoinbaseTransaction(bad, 0));
    bad = coinbase;
    bad.outputs[1].script.resize(q512::LEGACY_OWNER_COMMITMENT_SIZE);
    Q512_REQUIRE(!q512::ValidateCoinbaseTransaction(bad, 0));
    bad = coinbase;
    bad.outputs[1].script[0] = 0x52;
    Q512_REQUIRE(!q512::ValidateCoinbaseTransaction(bad, 0));
    bad = coinbase;
    bad.fee = 1;
    Q512_REQUIRE(!q512::ValidateCoinbaseTransaction(bad, 1));

    /* A fresh launch-mainnet node refuses the devtest genesis and any
       devtest block, and keeps its own genesis as the only block. */
    const q512::Block devtest_genesis = q512::BuildGenesisBlock(devtest);
    Q512_REQUIRE(q512::BlockHashOf(devtest_genesis) == devtest.genesis_hash);

    q512::ChainState rejected_genesis(launch);
    Q512_REQUIRE(!rejected_genesis.InitializeGenesis(devtest_genesis));

    q512::ChainState devtest_chain(devtest);
    Q512_REQUIRE(devtest_chain.InitializeGenesis(devtest_genesis));
    std::vector<q512::Block> branch{devtest_genesis};
    const q512::Block devtest_block = MineBranchBlock(
        branch, devtest.genesis_timestamp + devtest.target_spacing, 0x31, devtest);
    Q512_REQUIRE(devtest_chain.AddBlockDetailed(devtest_block).IsValid());
    Q512_REQUIRE(devtest_chain.Height() == 1);

    q512::ChainState launch_chain(launch);
    Q512_REQUIRE(launch_chain.InitializeGenesis(launch_genesis));
    Q512_REQUIRE(!launch_chain.AddBlockDetailed(devtest_block).IsValid());
    Q512_REQUIRE(!launch_chain.AddBlockDetailed(devtest_genesis).IsValid());
    Q512_REQUIRE(launch_chain.Height() == 0);
    Q512_REQUIRE(launch_chain.Tip() == launch.genesis_hash);
    Q512_REQUIRE(!launch_chain.HasBlock(q512::BlockHashOf(devtest_block)));
    Q512_REQUIRE(!launch_chain.HasBlock(devtest.genesis_hash));
}

} // namespace


int main()
{
    TestHashFailuresFailClosed();
    TestRandomXFailureRejectsValidation();
    TestCanonicalCoinbaseHeight();
    TestLaunchAndDeploymentPolicies();
    TestPermanentLegacyOwnershipFormat();
    TestAsertBranchReorgAndRecovery();
    TestLaunchMainnetRejectsDevtestChain();
    return 0;
}
