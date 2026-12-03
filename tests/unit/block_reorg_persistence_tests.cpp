#include "test_require.hpp"
#include <filesystem>
#include <string>

#include "chain/chain.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"
#include "node/sync.hpp"

using namespace q512;

static Transaction MakeCoinbase(
    Amount value,
    std::uint64_t height)
{
    Transaction tx;
    tx.version = TRANSACTION_VERSION;
    tx.fee = height;

    TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    tx.inputs.push_back(input);

    TxOutput output;
    output.value = value;
    output.script = {0x51};
    tx.outputs.push_back(output);

    return tx;
}

static Block MakeGenesis()
{
    const Block block =
        BuildGenesisBlock(MainnetParams());

    Q512_REQUIRE(CheckProofOfWork(block.header));
    Q512_REQUIRE(
        BlockHashOf(block) ==
        MainnetParams().genesis_hash);

    return block;
}

static Block MineNext(
    const Block& previous,
    std::uint64_t height,
    std::uint64_t spacing = 120)
{
    const auto& params = MainnetParams();

    Block block;

    block.header.version = BLOCK_VERSION;
    block.header.previous_block =
        BlockHashOf(previous);

    block.header.timestamp =
        previous.header.timestamp + spacing;

    block.header.bits =
        params.genesis_bits;

    block.transactions.push_back(
        MakeCoinbase(
            BlockSubsidy(height, params),
            height));

    block.transactions.front().outputs.front().script =
        Bytes(32, 0x00);

    block.transactions.front().outputs.front().script[0] =
        static_cast<Byte>(height);

    block.header.merkle_root =
        ComputeMerkleRoot(block.transactions);

    for (std::uint64_t nonce = 0;
         nonce < 10000000;
         ++nonce) {

        block.header.nonce = nonce;

        if (CheckProofOfWork(block.header)) {
            return block;
        }
    }

    Q512_REQUIRE(false);
    return block;
}

static void AssertPersisted(
    NodeDB& db,
    const BlockHash& hash)
{
    Bytes serialized;

    Q512_REQUIRE(
        db.GetBlock(
            hash,
            serialized));

    Q512_REQUIRE(!serialized.empty());
}

int main()
{
    const std::string path =
        "test-block-reorg-db";

    std::filesystem::remove_all(path);

    const Block genesis =
        MakeGenesis();

    const Block a =
        MineNext(genesis, 1);

    const Block b =
        MineNext(a, 2);

    /*
     * Competing branch:
     *
     * genesis -> c -> d -> e
     */
    const Block c =
        MineNext(genesis, 1, 121);

    const Block d =
        MineNext(c, 2);

    const Block e =
        MineNext(d, 3);

    /* One more block on the winning branch so it stays strictly heavier
     * after a child is later attached to b. Equal work would otherwise
     * follow the lower-hash tip (HasMoreChainWork). */
    const Block f =
        MineNext(e, 4);

    const BlockHash a_hash =
        BlockHashOf(a);

    const BlockHash b_hash =
        BlockHashOf(b);

    const BlockHash c_hash =
        BlockHashOf(c);

    const BlockHash d_hash =
        BlockHashOf(d);

    const BlockHash e_hash =
        BlockHashOf(e);

    const BlockHash f_hash =
        BlockHashOf(f);

    {
        NodeDB db;
        Q512_REQUIRE(db.Open(path));

        ChainState chain(MainnetParams());

        Q512_REQUIRE(
            chain.InitializeGenesis(
                genesis));

        Q512_REQUIRE(
            db.PutBlockAndTip(
                MainnetParams().genesis_hash,
                SerializeBlock(genesis)));

        /*
         * Main branch initially wins.
         */
        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db,
                chain,
                a) == BlockProcessingResult::Accepted);

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db,
                chain,
                b) == BlockProcessingResult::Accepted);

        Q512_REQUIRE(
            chain.Tip() == b_hash);

        /* Preserve the losing peer's view for a non-socket sync. */
        ChainState losing_peer = chain;

        /*
         * Add competing branch.
         *
         * c and d are side-chain blocks.
         */
        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db,
                chain,
                c) == BlockProcessingResult::Accepted);

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db,
                chain,
                d) == BlockProcessingResult::Accepted);

        Q512_REQUIRE(
            chain.Tip() == b_hash);

        /* A failed atomic reorg write must restore the old live branch. */
        {
            NodeDB closed_db;
            ChainState failed_reorg = chain;
            const std::size_t old_utxos = failed_reorg.ActiveUtxoCount();
            const std::size_t old_undo = failed_reorg.UndoEntryCount();
            Q512_REQUIRE(
                AcceptAndPersistBlock(closed_db, failed_reorg, e) ==
                BlockProcessingResult::PersistenceFailed);
            Q512_REQUIRE(failed_reorg.Tip() == b_hash);
            Q512_REQUIRE(!failed_reorg.HasBlock(e_hash));
            Q512_REQUIRE(failed_reorg.ActiveUtxoCount() == old_utxos);
            Q512_REQUIRE(failed_reorg.UndoEntryCount() == old_undo);
        }

        /*
         * e gives the competing branch greater cumulative work.
         * This must trigger a reorg.
         */
        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db,
                chain,
                e) == BlockProcessingResult::Accepted);

        Q512_REQUIRE(
            chain.Tip() == e_hash);

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db,
                chain,
                f) == BlockProcessingResult::Accepted);

        Q512_REQUIRE(
            chain.Tip() == f_hash);

        /*
         * The losing branch advertises a locator. The winner finds
         * genesis as their shared ancestor and supplies its branch.
         * Applying that branch through the canonical processor must
         * converge the losing peer by cumulative work.
         */
        BlockLocatorRequest sync_request;

        Q512_REQUIRE(
            BuildBlockLocator(
                losing_peer,
                sync_request.locator));

        BlockInventory sync_inventory;

        Q512_REQUIRE(
            BuildBlockInventory(
                chain,
                sync_request,
                sync_inventory));

        Q512_REQUIRE(
            sync_inventory.base ==
            MainnetParams().genesis_hash);

        Q512_REQUIRE(
            sync_inventory.hashes ==
            std::vector<BlockHash>{
                c_hash,
                d_hash,
                e_hash,
                f_hash});

        for (const Block* block :
             std::vector<const Block*>{&c, &d, &e, &f}) {
            Q512_REQUIRE(
                AcceptAndPersistBlock(
                    db,
                    losing_peer,
                    *block) ==
                BlockProcessingResult::Accepted);
        }

        Q512_REQUIRE(
            losing_peer.Tip() == f_hash);

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db,
                losing_peer,
                e) ==
            BlockProcessingResult::AlreadyKnown);

        /*
         * Every accepted block must remain persisted.
         */
        AssertPersisted(db, a_hash);
        AssertPersisted(db, b_hash);
        AssertPersisted(db, c_hash);
        AssertPersisted(db, d_hash);
        AssertPersisted(db, e_hash);
        AssertPersisted(db, f_hash);

        /*
         * Persistent active tip must be the reorged tip.
         */
        BlockHash stored_tip{};

        Q512_REQUIRE(
            db.GetTip(
                stored_tip) == q512::DbReadResult::Found);

        Q512_REQUIRE(
            stored_tip == f_hash);

        db.Close();
    }

    /*
     * Restart and recover every persisted block.
     *
     * This must reconstruct:
     *
     *   genesis -> a -> b
     *
     * and:
     *
     *   genesis -> c -> d -> e -> f
     *
     * The active tip must remain f, while the old branch remains
     * available as a valid side chain.
     */
    {
        NodeDB db;
        Q512_REQUIRE(db.Open(path));

        BlockHash stored_tip{};

        Q512_REQUIRE(
            db.GetTip(
                stored_tip) == q512::DbReadResult::Found);

        Q512_REQUIRE(
            stored_tip == f_hash);

        ChainState recovered_chain(MainnetParams());

        Q512_REQUIRE(
            RecoverPersistedChain(
                db,
                MainnetParams(),
                stored_tip,
                recovered_chain));

        /*
         * Active chain was correctly restored.
         */
        Q512_REQUIRE(
            recovered_chain.Tip() ==
            f_hash);

        Q512_REQUIRE(
            recovered_chain.Height() ==
            4);

        /*
         * Both branches were restored into ChainState.
         */
        Q512_REQUIRE(
            recovered_chain.HasBlock(
                a_hash));

        Q512_REQUIRE(
            recovered_chain.HasBlock(
                b_hash));

        Q512_REQUIRE(
            recovered_chain.HasBlock(
                c_hash));

        Q512_REQUIRE(
            recovered_chain.HasBlock(
                d_hash));

        Q512_REQUIRE(
            recovered_chain.HasBlock(
                e_hash));

        Q512_REQUIRE(
            recovered_chain.HasBlock(
                f_hash));

        /*
         * The old branch must remain usable after restart.
         *
         * Build a child of b and ensure consensus can attach it
         * to the recovered side chain.
         */
        const Block b_child =
            MineNext(b, 3);

        const BlockHash b_child_hash =
            BlockHashOf(b_child);

        Q512_REQUIRE(
            recovered_chain.AddBlock(
                b_child));

        Q512_REQUIRE(
            recovered_chain.HasBlock(
                b_child_hash));

        /*
         * The f branch still has greater cumulative work (four blocks
         * versus three). Equal work would use the lower-hash tie-break.
         */
        Q512_REQUIRE(
            recovered_chain.Tip() ==
            f_hash);

        db.Close();
    }

    std::filesystem::remove_all(path);

    return 0;
}
