#include "test_require.hpp"
#include <cstdint>
#include <iostream>

#include "chain/chain.hpp"
#include "chain/checkpoints.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"

static const q512::KeyPair& TestKeyPair()
{
    static const q512::KeyPair keypair =
        q512::GenerateKeyPair();

    Q512_REQUIRE(!keypair.public_key.empty());
    Q512_REQUIRE(!keypair.secret_key.empty());

    return keypair;
}

static q512::Bytes OwnerScript()
{
    const auto owner =
        q512::OwnerCommitment(
            TestKeyPair().public_key);

    return q512::Bytes(
        owner.begin(),
        owner.end());
}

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

    output.script =
        {0x51};

    tx.outputs.push_back(output);

    return tx;
}

static q512::Block MakeGenesis()
{
    const q512::Block genesis =
        q512::BuildGenesisBlock(
            q512::MainnetParams());

    Q512_REQUIRE(
        q512::CheckProofOfWork(
            genesis.header)
    );

    const auto actual =
        q512::BlockHashOf(genesis);

    const auto expected =
        q512::MainnetParams().genesis_hash;

    std::cerr << "GENESIS HASH ACTUAL=";

    for (auto it = actual.rbegin();
         it != actual.rend();
         ++it) {
        std::cerr
            << std::hex
            << static_cast<unsigned>(*it);
    }

    std::cerr << "\n";

    std::cerr << "GENESIS HASH EXPECTED=";

    for (auto it = expected.rbegin();
         it != expected.rend();
         ++it) {
        std::cerr
            << std::hex
            << static_cast<unsigned>(*it);
    }

    std::cerr << "\n";

    Q512_REQUIRE(actual == expected);

    return genesis;
}

static q512::Block MakeNextBlock(
    const q512::Block& previous,
    std::uint64_t height,
    std::uint64_t spacing = 120,
    q512::Byte salt = 0)
{
    const auto& params =
        q512::MainnetParams();

    q512::Block block;

    block.header.version =
        q512::BLOCK_VERSION;

    block.header.previous_block =
        q512::BlockHashOf(previous);

    block.header.timestamp =
        previous.header.timestamp + spacing;

    block.header.bits =
        params.genesis_bits;

    block.transactions.push_back(
        MakeCoinbase(
            q512::BlockSubsidy(
                height,
                params),
            height));

    block.transactions.front().outputs.front().script =
        OwnerScript();

    q512::TxOutput height_marker;
    height_marker.value = 0;
    height_marker.script = q512::Bytes(32, 0x00);
    height_marker.script[0] = static_cast<q512::Byte>(height);
    height_marker.script[1] = salt; /* makes a same-height sibling with identical timing */

    block.transactions.front().outputs.push_back(
        std::move(height_marker));

    block.header.merkle_root =
        q512::ComputeMerkleRoot(
            block.transactions);

    for (std::uint64_t nonce = 0;
         nonce < 1000000;
         ++nonce) {

        block.header.nonce = nonce;

        if (q512::CheckProofOfWork(
                block.header)) {
            return block;
        }
    }

    Q512_REQUIRE(false);
    return block;
}

static q512::Transaction MakeSpend(
    const q512::OutPoint& previous,
    q512::Amount value,
    q512::Amount fee)
{
    q512::Transaction tx;

    tx.version =
        q512::TRANSACTION_VERSION;

    q512::TxInput input;

    input.previous =
        previous;

    input.sequence =
        0xffffffff;

    tx.inputs.push_back(input);

    q512::TxOutput output;

    output.value =
        value;

    output.script = OwnerScript();

    tx.outputs.push_back(output);

    tx.fee =
        static_cast<std::uint64_t>(fee);

    const auto& keypair = TestKeyPair();

    tx.public_key =
        keypair.public_key;

    Q512_REQUIRE(
        q512::SignTransaction(
            tx,
            keypair.secret_key)
    );

    return tx;
}

static q512::OutPoint CoinbaseOutPoint(
    const q512::Block& block,
    std::uint32_t index = 0)
{
    q512::OutPoint outpoint;

    outpoint.txid =
        q512::TransactionId(
            block.transactions.front());

    outpoint.index =
        index;

    return outpoint;
}

static void MineBlock(
    q512::Block& block)
{
    for (std::uint64_t nonce = 0;
         nonce < 1000000;
         ++nonce) {

        block.header.nonce =
            nonce;

        if (q512::CheckProofOfWork(
                block.header)) {
            return;
        }
    }

    Q512_REQUIRE(false);
}

static q512::Block MakeSpendBlock(
    const q512::Block& previous,
    std::uint64_t height,
    const q512::OutPoint& spend,
    q512::Amount input_value,
    q512::Amount fee)
{
    const auto& params =
        q512::MainnetParams();

    q512::Block block;

    block.header.version =
        q512::BLOCK_VERSION;

    block.header.previous_block =
        q512::BlockHashOf(previous);

    block.header.timestamp =
        previous.header.timestamp + 120;

    block.header.bits =
        params.genesis_bits;

    block.transactions.push_back(
        MakeCoinbase(
            q512::BlockSubsidy(
                height,
                params),
            height));

    block.transactions.front().outputs.front().script =
        OwnerScript();

    q512::TxOutput height_marker;
    height_marker.value = 0;
    height_marker.script = q512::Bytes(32, 0x00);
    height_marker.script[0] = static_cast<q512::Byte>(height);

    block.transactions.front().outputs.push_back(
        std::move(height_marker));

    block.transactions.push_back(
        MakeSpend(
            spend,
            input_value - fee,
            fee));

    block.header.merkle_root =
        q512::ComputeMerkleRoot(
            block.transactions);

    MineBlock(block);

    return block;
}

using q512::Block;
using q512::BlockHash;
using q512::Checkpoint;
using q512::CheckpointTable;
using q512::RejectReason;

static Checkpoint Point(std::uint64_t height, const Block& block)
{
    return Checkpoint{height, q512::BlockHashOf(block), block.header.timestamp};
}

static RejectReason Add(q512::ChainState& chain, const Block& block)
{
    return chain.AddBlockDetailed(block).reason;
}

/* A spend block whose transaction signature is corrupted after signing. The
 * merkle root is recomputed and the block re-mined, so every other check passes. */
static Block MakeBadSignatureSpendBlock(
    const Block& previous,
    std::uint64_t height,
    const q512::OutPoint& spend,
    q512::Amount input_value,
    q512::Amount fee,
    q512::Amount extra_output = 0)
{
    Block block = MakeSpendBlock(previous, height, spend, input_value, fee);
    auto& tx = block.transactions[1];
    Q512_REQUIRE(!tx.signature.empty());
    tx.signature[tx.signature.size() / 2] ^= 0x5a;
    tx.outputs.front().value += extra_output;
    block.header.merkle_root = q512::ComputeMerkleRoot(block.transactions);
    MineBlock(block);
    return block;
}

static void TestTableLogic()
{
    const Block genesis = MakeGenesis();
    const Block b1 = MakeNextBlock(genesis, 1);
    const CheckpointTable table({
        {500, q512::BlockHashOf(b1), 5},
        {100, q512::BlockHashOf(genesis), 1},
        {100, q512::BlockHashOf(genesis), 1}, /* duplicate height dropped */
        {300, q512::BlockHashOf(b1), 3}});
    Q512_REQUIRE(table.Size() == 3);
    Q512_REQUIRE(table.Points()[0].height == 100 && table.Points()[2].height == 500);
    Q512_REQUIRE(table.At(300) != nullptr && table.At(301) == nullptr);
    Q512_REQUIRE(table.LastAtOrBelow(99) == nullptr);
    Q512_REQUIRE(table.LastAtOrBelow(100)->height == 100);
    Q512_REQUIRE(table.LastAtOrBelow(499)->height == 300);
    Q512_REQUIRE(table.LastAtOrBelow(100000)->height == 500);
    Q512_REQUIRE(table.Last()->height == 500 && table.Last()->timestamp == 5);
    Q512_REQUIRE(table.Accepts(7, q512::BlockHashOf(genesis)));      /* no point there */
    Q512_REQUIRE(table.Accepts(100, q512::BlockHashOf(genesis)));
    Q512_REQUIRE(!table.Accepts(100, q512::BlockHashOf(b1)));
    /* Forks: only allowed at or above the last checkpoint already reached. */
    Q512_REQUIRE(table.AllowsFork(0, 99));        /* none reached yet */
    Q512_REQUIRE(!table.AllowsFork(99, 100));
    Q512_REQUIRE(table.AllowsFork(100, 100));
    Q512_REQUIRE(!table.AllowsFork(250, 350));    /* 300 reached */
    Q512_REQUIRE(table.AllowsFork(300, 350));
    Q512_REQUIRE(table.CoversHeight(500) && !table.CoversHeight(501));
    Q512_REQUIRE(!CheckpointTable{}.CoversHeight(0));

    Q512_REQUIRE(q512::HashFromHex(
        "442d0e84e0796b395871a6030b0fdc1a1f154103fa381bfa9751894da8b38338").value() ==
        q512::LaunchMainnetParams().genesis_hash);
    Q512_REQUIRE(!q512::HashFromHex("zz").has_value());
    Q512_REQUIRE(!q512::HashFromHex(std::string(64, 'g')).has_value());

    /* Built-in table: launch chain only, ascending, every 500 plus one near the tip. */
    const auto& launch = q512::BuiltinCheckpoints(q512::LaunchMainnetParams());
    Q512_REQUIRE(launch.Size() >= 8);
    Q512_REQUIRE(launch.At(500) != nullptr && launch.At(4000) != nullptr);
    Q512_REQUIRE(launch.At(4107) != nullptr);
    for (const auto& point : launch.Points()) {
        Q512_REQUIRE(point.height > 0 && point.timestamp > 1796400133);
    }
#if Q512_ENABLE_PROVISIONAL_MAINNET
    Q512_REQUIRE(q512::BuiltinCheckpoints(q512::MainnetParams()).Empty());
    Q512_REQUIRE(q512::ChainState().Checkpoints().Empty());
#endif
    Q512_REQUIRE(!q512::ChainState(q512::LaunchMainnetParams()).CheckpointSkipSignatures());
}

int main()
{
    TestTableLogic();

    const Block genesis = MakeGenesis();

    /* Main branch A: A[h] is the block at height h (A[0] = genesis). */
    std::vector<Block> A{genesis};
    for (std::uint64_t h = 1; h <= 10; ++h) A.push_back(MakeNextBlock(A.back(), h));
    q512::ChainState base;
    Q512_REQUIRE(base.InitializeGenesis(genesis));
    for (std::uint64_t h = 1; h <= 10; ++h) Q512_REQUIRE(Add(base, A[h]) == RejectReason::None);

    /* 1. Matching checkpoint accepted; mismatching block rejected. */
    {
        std::vector<Block> B{genesis};   /* alternative branch, differs from height 1 */
        for (std::uint64_t h = 1; h <= 6; ++h) B.push_back(MakeNextBlock(B.back(), h, 120, 1));
        q512::ChainState chain;
        chain.SetCheckpoints(CheckpointTable({Point(5, A[5])}));
        Q512_REQUIRE(chain.InitializeGenesis(genesis));
        for (std::uint64_t h = 1; h <= 4; ++h) Q512_REQUIRE(Add(chain, B[h]) == RejectReason::None);
        Q512_REQUIRE(Add(chain, B[5]) == RejectReason::BadCheckpoint);   /* wrong hash at 5 */
        Q512_REQUIRE(!chain.HasBlock(q512::BlockHashOf(B[5])));
        Q512_REQUIRE(chain.Height() == 4);
        /* Headers: the same rule at header level. */
        Q512_REQUIRE(chain.HeadersViolateCheckpoints(4, {q512::BlockHashOf(B[5])}));
        Q512_REQUIRE(!chain.HeadersViolateCheckpoints(4, {q512::BlockHashOf(A[5])}));
        Q512_REQUIRE(!chain.HeadersViolateCheckpoints(2, {q512::BlockHashOf(B[3])})); /* no point at 3 */
        /* The checkpoint block itself is accepted once its real parent is in; here the
         * branch is B, so A[5] has an unknown parent instead (not a checkpoint failure). */
        Q512_REQUIRE(Add(chain, A[5]) == RejectReason::MissingParent);

        q512::ChainState good;
        good.SetCheckpoints(CheckpointTable({Point(5, A[5]), Point(8, A[8])}));
        Q512_REQUIRE(good.InitializeGenesis(genesis));
        for (std::uint64_t h = 1; h <= 10; ++h) Q512_REQUIRE(Add(good, A[h]) == RejectReason::None);
        Q512_REQUIRE(good.Height() == 10);
    }

    /* 2. Reorg protection. */
    {
        /* Active tip 10, checkpoint at 5: a branch leaving the chain below 5 is refused
         * even when it is only a stored side block. */
        q512::ChainState chain = base;
        chain.SetCheckpoints(CheckpointTable({Point(5, A[5])}));
        const Block side4 = MakeNextBlock(A[3], 4, 120, 1);
        Q512_REQUIRE(Add(chain, side4) == RejectReason::BadCheckpoint);
        Q512_REQUIRE(!chain.HasBlock(q512::BlockHashOf(side4)));
        /* A header run replacing active block 4 is refused too; the active one is fine. */
        Q512_REQUIRE(chain.HeadersViolateCheckpoints(3, {q512::BlockHashOf(side4)}));
        Q512_REQUIRE(!chain.HeadersViolateCheckpoints(3, {q512::BlockHashOf(A[4])}));
        /* A fork that starts AT the checkpoint block may still win (nothing at or below 5 is
         * disconnected): 6'..11' beats the active 10. */
        std::vector<Block> E{A[5]};
        for (std::uint64_t h = 6; h <= 11; ++h) E.push_back(MakeNextBlock(E.back(), h, 120, 1));
        for (std::size_t i = 1; i < E.size(); ++i) {
            Q512_REQUIRE(Add(chain, E[i]) == RejectReason::None);
        }
        Q512_REQUIRE(chain.Height() == 11);
        Q512_REQUIRE(chain.Tip() == q512::BlockHashOf(E.back()));

        /* Without the checkpoint the same low fork is accepted (control). */
        q512::ChainState control = base;
        Q512_REQUIRE(Add(control, side4) == RejectReason::None);

        /* Before the chain reaches the checkpoint, reorgs below it are still allowed. */
        std::vector<Block> B{genesis};
        for (std::uint64_t h = 1; h <= 4; ++h) B.push_back(MakeNextBlock(B.back(), h, 120, 1));
        q512::ChainState early;
        early.SetCheckpoints(CheckpointTable({Point(5, A[5])}));
        Q512_REQUIRE(early.InitializeGenesis(genesis));
        for (std::uint64_t h = 1; h <= 3; ++h) Q512_REQUIRE(Add(early, A[h]) == RejectReason::None);
        for (std::uint64_t h = 1; h <= 4; ++h) Q512_REQUIRE(Add(early, B[h]) == RejectReason::None);
        Q512_REQUIRE(early.Tip() == q512::BlockHashOf(B[4]));   /* reorged below the point: allowed */
        Q512_REQUIRE(Add(early, MakeNextBlock(B[4], 5, 120, 1)) == RejectReason::BadCheckpoint);
    }

    /* 3. Persisted-chain recovery: a stale side block at a checkpoint height must not
     * stop startup; an active chain that conflicts with a checkpoint must. */
    {
        const Block side5 = MakeNextBlock(A[4], 5, 120, 1);
        std::vector<std::pair<BlockHash, Block>> persisted;
        for (std::uint64_t h = 0; h <= 6; ++h) {
            persisted.emplace_back(q512::BlockHashOf(A[h]), A[h]);
        }
        persisted.emplace_back(q512::BlockHashOf(side5), side5);
        q512::ChainState ok;
        ok.SetCheckpoints(CheckpointTable({Point(5, A[5])}));
        Q512_REQUIRE(ok.RecoverFromBlocks(persisted, q512::BlockHashOf(A[6])));
        Q512_REQUIRE(ok.Height() == 6);
        q512::ChainState conflict;
        conflict.SetCheckpoints(CheckpointTable({Point(5, side5)}));
        Q512_REQUIRE(!conflict.RecoverFromBlocks(persisted, q512::BlockHashOf(A[6])));
    }

    /* 4. Signature skipping: only at/below the last checkpoint, only with the flag on. */
    {
        const q512::Amount reward = q512::BlockSubsidy(1, q512::MainnetParams());
        std::vector<Block> C{genesis};
        for (std::uint64_t h = 1; h <= 100; ++h) C.push_back(MakeNextBlock(C.back(), h));
        q512::ChainState long_base;
        Q512_REQUIRE(long_base.InitializeGenesis(genesis));
        for (std::uint64_t h = 1; h <= 100; ++h) {
            Q512_REQUIRE(Add(long_base, C[h]) == RejectReason::None);
        }
        const auto spend = CoinbaseOutPoint(C[1]);
        const Block bad = MakeBadSignatureSpendBlock(C[100], 101, spend, reward, 1);
        /* Control: a good spend is accepted, a corrupted signature is not. */
        {
            q512::ChainState chain = long_base;
            Q512_REQUIRE(Add(chain, MakeSpendBlock(C[100], 101, spend, reward, 1)) == RejectReason::None);
            chain = long_base;
            Q512_REQUIRE(Add(chain, bad) == RejectReason::BadSignature);
        }
        /* Flag OFF (default), checkpoint at 101 matching the bad block: still rejected. */
        {
            q512::ChainState chain = long_base;
            Q512_REQUIRE(!chain.CheckpointSkipSignatures());
            chain.SetCheckpoints(CheckpointTable({Point(101, bad)}));
            Q512_REQUIRE(!chain.SkipsSignaturesAt(101));
            Q512_REQUIRE(Add(chain, bad) == RejectReason::BadSignature);
        }
        /* Flag ON, block at the last checkpoint height: signature skipped, block accepted. */
        {
            q512::ChainState chain = long_base;
            chain.SetCheckpointSkipSignatures(true);
            chain.SetCheckpoints(CheckpointTable({Point(101, bad)}));
            Q512_REQUIRE(chain.SkipsSignaturesAt(101) && !chain.SkipsSignaturesAt(102));
            Q512_REQUIRE(Add(chain, bad) == RejectReason::None);
            Q512_REQUIRE(chain.Height() == 101);
        }
        /* Flag ON but the last checkpoint is BELOW the block: checked normally. */
        {
            q512::ChainState chain = long_base;
            chain.SetCheckpointSkipSignatures(true);
            chain.SetCheckpoints(CheckpointTable({Point(100, C[100])}));
            Q512_REQUIRE(Add(chain, bad) == RejectReason::BadSignature);
        }
        /* Flag ON, no checkpoints at all: nothing is skipped. */
        {
            q512::ChainState chain = long_base;
            chain.SetCheckpointSkipSignatures(true);
            Q512_REQUIRE(Add(chain, bad) == RejectReason::BadSignature);
        }
        /* Flag ON: every other rule still runs. A bad-signature block that also overpays
         * (amount rule) is rejected for the amount; a bad merkle root for the merkle. */
        {
            const Block greedy = MakeBadSignatureSpendBlock(C[100], 101, spend, reward, 1, 5);
            q512::ChainState chain = long_base;
            chain.SetCheckpointSkipSignatures(true);
            chain.SetCheckpoints(CheckpointTable({Point(101, greedy)}));
            Q512_REQUIRE(Add(chain, greedy) == RejectReason::BadFee);

            Block bad_merkle = bad;
            bad_merkle.header.merkle_root[0] ^= 1;
            MineBlock(bad_merkle);
            q512::ChainState chain2 = long_base;
            chain2.SetCheckpointSkipSignatures(true);
            chain2.SetCheckpoints(CheckpointTable({Point(101, bad_merkle)}));
            Q512_REQUIRE(Add(chain2, bad_merkle) == RejectReason::BadMerkle);

            Block bad_pow = bad;
            bad_pow.header.nonce = 0;
            while (q512::CheckProofOfWork(bad_pow.header)) ++bad_pow.header.nonce;
            q512::ChainState chain3 = long_base;
            chain3.SetCheckpointSkipSignatures(true);
            chain3.SetCheckpoints(CheckpointTable({Point(101, bad_pow)}));
            Q512_REQUIRE(Add(chain3, bad_pow) == RejectReason::BadPow);
        }
    }

    std::cout << "checkpoint_tests: ok\n";
    return 0;
}
