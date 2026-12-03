#include "test_require.hpp"
#include <filesystem>

#include "chain/chain.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"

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
    const Block genesis =
        BuildGenesisBlock(MainnetParams());

    Q512_REQUIRE(CheckProofOfWork(genesis.header));
    Q512_REQUIRE(
        BlockHashOf(genesis) ==
        MainnetParams().genesis_hash);

    return genesis;
}

static Block MakeNextBlock(
    const Block& previous,
    std::uint64_t height)
{
    const auto& params = MainnetParams();

    Block block;

    block.header.version = BLOCK_VERSION;
    block.header.previous_block = BlockHashOf(previous);
    block.header.timestamp =
        previous.header.timestamp + 120;
    block.header.bits = params.genesis_bits;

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
         nonce < 1000000;
         ++nonce) {

        block.header.nonce = nonce;

        if (CheckProofOfWork(block.header)) {
            return block;
        }
    }

    Q512_REQUIRE(false);
    return block;
}

int main()
{
    const std::string path =
        "test-block-persistence-db";

    std::filesystem::remove_all(path);

    const auto genesis = MakeGenesis();
    const auto block1 = MakeNextBlock(genesis, 1);

    const BlockHash block1_hash =
        BlockHashOf(block1);

    /* Undo encoding preserves a historical outpoint replaced in one block. */
    UtxoDelta replacement_delta;
    OutPoint replaced{};
    replaced.txid[0] = 0x42;
    replacement_delta.spent.emplace(
        replaced, UtxoEntry{TxOutput{7, Bytes(32, 1)}, 3, false});
    replacement_delta.created.emplace(
        replaced, UtxoEntry{TxOutput{5, Bytes(32, 2)}, 9, false});
    Bytes replacement_bytes;
    UtxoDelta replacement_round_trip;
    Q512_REQUIRE(SerializeUtxoDelta(replacement_delta, replacement_bytes));
    Q512_REQUIRE(DeserializeUtxoDelta(
        replacement_bytes, replacement_round_trip));
    Q512_REQUIRE(replacement_round_trip.spent.size() == 1);
    Q512_REQUIRE(replacement_round_trip.created.size() == 1);

    /* Persisted UTXO values accept the exact monetary boundary. */
    UtxoDelta maximum_delta;
    OutPoint maximum_point{};
    maximum_point.txid[0] = 0x43;
    maximum_delta.created.emplace(
        maximum_point,
        UtxoEntry{TxOutput{MAX_MONEY, Bytes(32, 3)}, 10, false});
    Bytes maximum_bytes;
    UtxoDelta maximum_round_trip;
    Q512_REQUIRE(SerializeUtxoDelta(maximum_delta, maximum_bytes));
    Q512_REQUIRE(DeserializeUtxoDelta(
        maximum_bytes, maximum_round_trip));
    Q512_REQUIRE(
        maximum_round_trip.created.at(maximum_point).output.value ==
        MAX_MONEY);

    /* Persisted decoding rejects MAX_MONEY + 1 transactionally before it
     * reaches state. The first created entry's value begins at byte 45. */
    Bytes excessive_bytes = maximum_bytes;
    Q512_REQUIRE(excessive_bytes.size() > 52);
    const std::uint64_t excessive_value =
        static_cast<std::uint64_t>(MAX_MONEY) + 1;
    for (unsigned i = 0; i < 8; ++i) {
        excessive_bytes[45 + i] =
            static_cast<Byte>((excessive_value >> (8 * i)) & 0xff);
    }
    UtxoDelta unchanged = maximum_round_trip;
    Q512_REQUIRE(!DeserializeUtxoDelta(excessive_bytes, unchanged));
    Q512_REQUIRE(
        unchanged.created.at(maximum_point).output.value == MAX_MONEY);

    /*
     * First process lifetime.
     */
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

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db,
                chain,
                block1) ==
            BlockProcessingResult::Accepted);

        Q512_REQUIRE(
            chain.Height() == 1);

        Q512_REQUIRE(
            chain.Tip() == block1_hash);

        /* Known sync blocks are benign and do not change state. */
        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db,
                chain,
                block1) ==
            BlockProcessingResult::AlreadyKnown);

        Q512_REQUIRE(chain.Height() == 1);
        Q512_REQUIRE(chain.Tip() == block1_hash);

        /*
         * Verify the block is physically persisted.
         */
        Bytes serialized;

        Q512_REQUIRE(
            db.GetBlock(
                block1_hash,
                serialized));

        Q512_REQUIRE(!serialized.empty());

        Bytes serialized_undo;
        UtxoDelta undo;
        Q512_REQUIRE(
            db.GetUndo(block1_hash, serialized_undo) == DbReadResult::Found);
        Q512_REQUIRE(DeserializeUtxoDelta(serialized_undo, undo));
        Q512_REQUIRE(undo.spent.empty());
        Q512_REQUIRE(undo.created.size() == 1);

        /*
         * Verify the active tip is persisted.
         */
        BlockHash stored_tip{};

        Q512_REQUIRE(
            db.GetTip(
                stored_tip) == q512::DbReadResult::Found);

        Q512_REQUIRE(
            stored_tip == block1_hash);

        db.Close();
    }

    /*
     * Second process lifetime.
     */
    {
        NodeDB db;

        Q512_REQUIRE(db.Open(path));

        BlockHash stored_tip{};

        Q512_REQUIRE(
            db.GetTip(
                stored_tip) == q512::DbReadResult::Found);

        Q512_REQUIRE(
            stored_tip == block1_hash);

        ChainState chain(MainnetParams());

        Q512_REQUIRE(
            RecoverPersistedChain(
                db,
                MainnetParams(),
                stored_tip,
                chain));

        Q512_REQUIRE(
            chain.Height() == 1);

        Q512_REQUIRE(
            chain.Tip() == block1_hash);

        db.Close();
    }

    /*
     * A failed durable write must not publish the candidate chain.
     */
    {
        NodeDB closed_db;
        ChainState chain(MainnetParams());

        Q512_REQUIRE(chain.InitializeGenesis(genesis));

        const BlockHash original_tip = chain.Tip();
        const std::size_t original_utxos = chain.ActiveUtxoCount();
        const std::size_t original_undo = chain.UndoEntryCount();

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                closed_db,
                chain,
                block1) ==
            BlockProcessingResult::PersistenceFailed);

        Q512_REQUIRE(chain.Height() == 0);
        Q512_REQUIRE(chain.Tip() == original_tip);
        Q512_REQUIRE(!chain.HasBlock(block1_hash));
        Q512_REQUIRE(chain.ActiveUtxoCount() == original_utxos);
        Q512_REQUIRE(chain.UndoEntryCount() == original_undo);
    }

    std::filesystem::remove_all(path);

    return 0;
}
