#include "test_require.hpp"
#include <cstdint>
#include <iostream>

#include "chain/chain.hpp"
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
    std::uint64_t spacing = 120)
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

int main()
{
    const auto genesis =
        MakeGenesis();

    q512::ChainState chain;

    Q512_REQUIRE(!chain.HasTip());
    Q512_REQUIRE(chain.Height() == 0);

    Q512_REQUIRE(
        chain.InitializeGenesis(genesis)
    );

    Q512_REQUIRE(chain.HasTip());
    Q512_REQUIRE(chain.Height() == 0);

    Q512_REQUIRE(
        chain.Tip() ==
        q512::BlockHashOf(genesis)
    );

    Q512_REQUIRE(
        chain.HasBlock(
            q512::BlockHashOf(genesis))
    );

    Q512_REQUIRE(chain.TipWork() > 0);

    // Genesis cannot be initialized twice.
    Q512_REQUIRE(
        !chain.InitializeGenesis(genesis)
    );

    /*
     * The fixed genesis output is intentionally non-spendable.
     * Establish the first normal, owner-committed coinbase.
     */
    const q512::Amount genesis_value =
        q512::BlockSubsidy(
            0,
            q512::MainnetParams());

    const auto block1 =
        MakeNextBlock(
            genesis,
            1);

    Q512_REQUIRE(
        chain.AddBlock(block1)
    );

    Q512_REQUIRE(chain.Height() == 1);

    Q512_REQUIRE(
        chain.Tip() ==
        q512::BlockHashOf(block1)
    );

    /* A coinbase is not spendable one block after creation. */
    const auto block1_output =
        CoinbaseOutPoint(block1);

    const auto immature_spend =
        MakeSpendBlock(
            block1,
            2,
            block1_output,
            genesis_value,
            50);

    const auto immature_result =
        chain.AddBlockDetailed(immature_spend);

    Q512_REQUIRE(!immature_result);
    Q512_REQUIRE(
        immature_result.reason ==
        q512::RejectReason::ImmatureCoinbase);

    const auto block2 =
        MakeNextBlock(block1, 2);

    Q512_REQUIRE(chain.AddBlock(block2));

    Q512_REQUIRE(chain.Height() == 2);

    Q512_REQUIRE(
        chain.Tip() ==
        q512::BlockHashOf(block2)
    );

    q512::UtxoEntry active_entry;
    Q512_REQUIRE(chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(block1), active_entry));

    /*
     * Build a competing branch from genesis.
     *
     * The fork establishes its own normal coinbase output.
     */
    auto fork1 =
        MakeNextBlock(
            genesis,
            1,
            121);

    /* Distinguish the same-height coinbase txid while retaining ownership. */
    fork1.transactions.front().outputs[1].script[1] = 0xf1;
    fork1.header.merkle_root =
        q512::ComputeMerkleRoot(fork1.transactions);
    MineBlock(fork1);

    Q512_REQUIRE(
        chain.AddBlock(fork1)
    );

    Q512_REQUIRE(
        chain.HasBlock(
            q512::BlockHashOf(fork1))
    );

    /*
     * Both branches now have equal work at height 1.
     * block2 remains the active tip.
     */
    Q512_REQUIRE(chain.Height() == 2);

    Q512_REQUIRE(
        chain.Tip() ==
        q512::BlockHashOf(block2)
    );
    Q512_REQUIRE(chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(block1), active_entry));
    Q512_REQUIRE(!chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(fork1), active_entry));

    const auto fork2 =
        MakeNextBlock(fork1, 2);

    Q512_REQUIRE(
        chain.AddBlock(fork2)
    );

    /*
     * Both branches are now height 2 with equal cumulative work.
     * The lexicographically lower tip hash is selected, independent of
     * which block arrived first.
     */
    Q512_REQUIRE(chain.Height() == 2);
    {
        const auto fork2_hash = q512::BlockHashOf(fork2);
        const auto block2_hash = q512::BlockHashOf(block2);
        Q512_REQUIRE(chain.Tip() == (fork2_hash < block2_hash ? fork2_hash : block2_hash));
    }

    /*
     * Extend the fork. It becomes the best chain.
     */
    const auto fork3 =
        MakeNextBlock(fork2, 3);

    Q512_REQUIRE(
        chain.AddBlock(fork3)
    );

    Q512_REQUIRE(chain.Height() == 3);

    Q512_REQUIRE(
        chain.Tip() ==
        q512::BlockHashOf(fork3)
    );
    Q512_REQUIRE(!chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(block1), active_entry));
    Q512_REQUIRE(chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(fork1), active_entry));
    Q512_REQUIRE(chain.GetUtxoEntry(
        q512::BlockHashOf(block1), CoinbaseOutPoint(block1), active_entry));

    /*
     * Duplicate blocks must not be accepted twice.
     */
    Q512_REQUIRE(
        !chain.AddBlock(fork3)
    );

    /*
     * Mature a coinbase, spend it, then replace that block with a longer
     * branch that never spent it. Disconnect must restore the exact stable
     * txid outpoint and its coinbase-origin/maturity metadata.
     */
    std::vector<q512::Block> maturity_branch{
        genesis, fork1, fork2, fork3};
    for (std::uint64_t height = 4; height <= 100; ++height) {
        maturity_branch.push_back(
            MakeNextBlock(maturity_branch.back(), height));
        Q512_REQUIRE(chain.AddBlock(maturity_branch.back()));
    }

    const auto immature_at_100 = MakeSpendBlock(
        maturity_branch[99], 100, CoinbaseOutPoint(fork1), genesis_value, 50);
    const auto immature_fork_result = chain.AddBlockDetailed(immature_at_100);
    Q512_REQUIRE(!immature_fork_result);
    Q512_REQUIRE(immature_fork_result.reason ==
        q512::RejectReason::ImmatureCoinbase);

    const auto side100 = MakeNextBlock(maturity_branch[99], 100, 121);
    Q512_REQUIRE(chain.AddBlock(side100));

    const auto spend101 = MakeSpendBlock(
        maturity_branch[100], 101, CoinbaseOutPoint(fork1), genesis_value, 50);
    Q512_REQUIRE(chain.AddBlock(spend101));
    const q512::OutPoint spend_output{
        q512::TransactionId(spend101.transactions[1]), 0};
    Q512_REQUIRE(!chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(fork1), active_entry));
    Q512_REQUIRE(chain.GetUtxoEntry(chain.Tip(), spend_output, active_entry));

    const auto side101 = MakeNextBlock(side100, 101);
    const auto side102 = MakeNextBlock(side101, 102);
    Q512_REQUIRE(chain.AddBlock(side101));
    Q512_REQUIRE(chain.AddBlock(side102));
    Q512_REQUIRE(chain.Tip() == q512::BlockHashOf(side102));
    Q512_REQUIRE(chain.GetUtxoEntry(
        chain.Tip(), CoinbaseOutPoint(fork1), active_entry));
    Q512_REQUIRE(active_entry.coinbase);
    Q512_REQUIRE(active_entry.originating_height == 1);
    Q512_REQUIRE(!chain.GetUtxoEntry(chain.Tip(), spend_output, active_entry));

    /*
     * Wrong previous hash must fail.
     */
    auto bad_prev = block1;

    bad_prev.header.previous_block = {};

    Q512_REQUIRE(
        !chain.AddBlock(bad_prev)
    );

    /*
     * Old timestamp must fail against its actual parent.
     */
    auto bad_time = block1;

    bad_time.header.timestamp =
        genesis.header.timestamp;

    Q512_REQUIRE(
        !chain.AddBlock(bad_time)
    );

    /*
     * Wrong difficulty must fail.
     */
    auto bad_bits = block1;

    bad_bits.header.bits =
        0x03000001;

    Q512_REQUIRE(
        !chain.AddBlock(bad_bits)
    );

    /*
     * The first three post-genesis blocks use the anchor bits. From
     * height four onward, equilibrium timestamps preserve that target.
     */
    q512::ChainState difficulty_chain(q512::MainnetParams());
    Q512_REQUIRE(difficulty_chain.InitializeGenesis(genesis));
    q512::Block difficulty_parent = genesis;

    for (std::uint64_t height = 1; height < 3; ++height) {
        q512::Block next = MakeNextBlock(difficulty_parent, height);
        Q512_REQUIRE(difficulty_chain.AddBlock(next));
        difficulty_parent = std::move(next);
    }

    auto wrong_before_boundary =
        MakeNextBlock(difficulty_parent, 3);
    wrong_before_boundary.header.bits = 0x207ffffe;
    MineBlock(wrong_before_boundary);
    auto difficulty_result =
        difficulty_chain.AddBlockDetailed(wrong_before_boundary);
    Q512_REQUIRE(!difficulty_result);
    Q512_REQUIRE(difficulty_result.reason ==
        q512::RejectReason::BadDifficulty);

    q512::Block block3 = MakeNextBlock(difficulty_parent, 3);
    Q512_REQUIRE(difficulty_chain.AddBlock(block3));

    q512::Block block4 = MakeNextBlock(block3, 4);
    Q512_REQUIRE(difficulty_chain.AddBlock(block4));
    Q512_REQUIRE(difficulty_chain.Height() == 4);

    return 0;
}
