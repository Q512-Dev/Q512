#include "test_require.hpp"

#include "chain/block.hpp"
#include "chain/chain.hpp"
#include "consensus/activation.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/genesis.hpp"
#include "consensus/merge_mining.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"

#include <array>
#include <filesystem>
#include <string>
#include <unistd.h>

namespace {

q512::Transaction Coinbase(
    std::uint64_t height,
    const q512::ChainParams& params,
    q512::Byte branch)
{
    q512::Transaction tx;
    tx.fee = height;
    q512::TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    tx.inputs.push_back(input);

    q512::TxOutput output;
    output.value = q512::BlockSubsidy(height, params);
    output.script.assign(32, branch);
    output.script[0] = static_cast<q512::Byte>(height);
    tx.outputs.push_back(output);
    return tx;
}

q512::Block Mine(
    const q512::Block& parent,
    std::uint64_t height,
    const q512::ChainParams& params,
    q512::MergeMiningFormat format,
    q512::Byte branch)
{
    q512::Block block;
    block.header.previous_block = q512::BlockHashOf(parent);
    block.header.timestamp =
        parent.header.timestamp + params.target_spacing;
    block.header.bits = params.genesis_bits;
    block.header.merge_mining_format = format;

    block.transactions.push_back(
        Coinbase(height, params, branch));
    block.header.merkle_root =
        q512::ComputeMerkleRoot(block.transactions);

    if (format == q512::MergeMiningFormat::Q512V1) {
        block.auxiliary_proof.parent_chain_id = 0x4243;
        block.auxiliary_proof.parent_consensus_version = 1;
        block.auxiliary_proof.parent_identity = {branch};
        block.auxiliary_proof.parent_header = {
            branch, static_cast<q512::Byte>(height)};
        block.auxiliary_proof.parent_commitment_proof = {0x01};
        block.auxiliary_proof.parent_pow_proof = {0x02};
    }

    for (std::uint64_t nonce = 0; nonce < 1000000; ++nonce) {
        block.header.nonce = nonce;

        if (format == q512::MergeMiningFormat::Q512V1) {
            block.auxiliary_proof.child_commitment =
                q512::ComputeAuxiliaryChildCommitment(block.header);
            block.header.merge_mining_commitment =
                q512::ComputeAuxiliaryProofCommitment(
                    block.auxiliary_proof);
        }

        if (q512::CheckProofOfWork(block.header)) {
            return block;
        }
    }

    Q512_REQUIRE(false);
    return block;
}

} // namespace

int main()
{
    constexpr std::array<q512::ConsensusDeployment, 1> deployments{{
        {q512::ConsensusFeature::MergeMiningV1, 1, 2, 4}
    }};

    Q512_REQUIRE(q512::EvaluateFeatureState(
        deployments.data(), deployments.size(),
        static_cast<q512::ConsensusFeature>(999), 2, 1) ==
        q512::FeatureState::Unknown);
    Q512_REQUIRE(q512::EvaluateFeatureState(
        deployments.data(), deployments.size(),
        q512::ConsensusFeature::MergeMiningV1, 1, 1) ==
        q512::FeatureState::Inactive);
    Q512_REQUIRE(q512::EvaluateFeatureState(
        deployments.data(), deployments.size(),
        q512::ConsensusFeature::MergeMiningV1, 2, 0) ==
        q512::FeatureState::Inactive);
    Q512_REQUIRE(q512::EvaluateFeatureState(
        deployments.data(), deployments.size(),
        q512::ConsensusFeature::MergeMiningV1, 2, 1) ==
        q512::FeatureState::Active);
    Q512_REQUIRE(q512::EvaluateFeatureState(
        deployments.data(), deployments.size(),
        q512::ConsensusFeature::MergeMiningV1, 3, 1) ==
        q512::FeatureState::Active);
    Q512_REQUIRE(q512::EvaluateFeatureState(
        deployments.data(), deployments.size(),
        q512::ConsensusFeature::MergeMiningV1, 4, 1) ==
        q512::FeatureState::Inactive);
    Q512_REQUIRE(q512::EvaluateFeatureState(
        nullptr, 1, q512::ConsensusFeature::MergeMiningV1, 2, 1) ==
        q512::FeatureState::Unknown);

    constexpr std::array<q512::ConsensusDeployment, 2> duplicates{{
        {q512::ConsensusFeature::MergeMiningV1, 1, 2, 4},
        {q512::ConsensusFeature::MergeMiningV1, 1, 3, 5}
    }};
    static_assert(!q512::HasUniqueConsensusDeployments(
        duplicates.data(), duplicates.size()));
    Q512_REQUIRE(q512::EvaluateFeatureState(
        duplicates.data(), duplicates.size(),
        q512::ConsensusFeature::MergeMiningV1, 3, 1) ==
        q512::FeatureState::Unknown);

    q512::ChainParams params = q512::MainnetParams();
    params.deployments = deployments.data();
    params.deployment_count = deployments.size();

    const q512::Block genesis = q512::BuildGenesisBlock(params);
    q512::ChainState chain(params);
    Q512_REQUIRE(chain.InitializeGenesis(genesis));

    const q512::Block block1 = Mine(
        genesis, 1, params, q512::MergeMiningFormat::None, 0xa1);
    Q512_REQUIRE(chain.AddBlock(block1));

    const q512::Block premature = Mine(
        genesis, 1, params, q512::MergeMiningFormat::Q512V1, 0xb1);
    const auto premature_result = chain.AddBlockDetailed(premature);
    Q512_REQUIRE(!premature_result);
    Q512_REQUIRE(premature_result.reason ==
        q512::RejectReason::InactiveFeature);

    const q512::Block block2 = Mine(
        block1, 2, params, q512::MergeMiningFormat::Q512V1, 0xa2);
    const auto active_unimplemented = chain.AddBlockDetailed(block2);
    Q512_REQUIRE(!active_unimplemented);
    Q512_REQUIRE(active_unimplemented.reason ==
        q512::RejectReason::BadMergeMining);

    const q512::Block native2 = Mine(
        block1, 2, params, q512::MergeMiningFormat::None, 0xa2);
    Q512_REQUIRE(chain.AddBlock(native2));

    const q512::Block block3 = Mine(
        native2, 3, params, q512::MergeMiningFormat::None, 0xa3);
    Q512_REQUIRE(chain.AddBlock(block3));

    const q512::Block expired = Mine(
        block3, 4, params, q512::MergeMiningFormat::Q512V1, 0xa4);
    const auto expired_result = chain.AddBlockDetailed(expired);
    Q512_REQUIRE(!expired_result);
    Q512_REQUIRE(expired_result.reason ==
        q512::RejectReason::InactiveFeature);

    auto noncanonical = block1;
    noncanonical.header.merge_mining_commitment[0] = 1;
    const auto noncanonical_result =
        q512::ValidateBlockStructureDetailed(
            noncanonical, 1, params);
    Q512_REQUIRE(!noncanonical_result);
    Q512_REQUIRE(noncanonical_result.reason ==
        q512::RejectReason::BadMergeMining);

    const auto path = std::filesystem::temp_directory_path() /
        ("q512-activation-" + std::to_string(getpid()));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);

    q512::NodeDB db;
    Q512_REQUIRE(db.Open(path.string()));
    Q512_REQUIRE(db.PutBlockAndTip(
        params.genesis_hash,
        q512::SerializeBlock(genesis)));
    Q512_REQUIRE(db.PutBlock(
        q512::BlockHashOf(block1),
        q512::SerializeBlock(block1)));
    Q512_REQUIRE(db.PutBlock(
        q512::BlockHashOf(native2),
        q512::SerializeBlock(native2)));
    Q512_REQUIRE(db.PutBlock(
        q512::BlockHashOf(block3),
        q512::SerializeBlock(block3)));
    Q512_REQUIRE(db.PutTip(q512::BlockHashOf(block3)));
    db.Close();

    Q512_REQUIRE(db.Open(path.string()));
    q512::ChainState recovered(params);
    Q512_REQUIRE(q512::RecoverPersistedChain(
        db, params, q512::BlockHashOf(block3), recovered));
    Q512_REQUIRE(recovered.Height() == 3);
    Q512_REQUIRE(recovered.Tip() == q512::BlockHashOf(block3));

    const auto recovered_premature =
        recovered.AddBlockDetailed(premature);
    Q512_REQUIRE(!recovered_premature);
    Q512_REQUIRE(recovered_premature.reason ==
        q512::RejectReason::InactiveFeature);

    db.Close();
    std::filesystem::remove_all(path, ec);
    return 0;
}
