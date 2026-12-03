#include "test_require.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include <unistd.h>

#include "chain/chain.hpp"
#include "chain/block.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/pow.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/crypto_constants.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"
#include "node/block_processor.hpp"
#include "node/block_template.hpp"
#include "node/db.hpp"
#include "node/mempool.hpp"
#include "node/p2p.hpp"

using namespace q512;

static Transaction Coinbase(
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

static Block Genesis()
{
    const Block b =
        BuildGenesisBlock(MainnetParams());

    Q512_REQUIRE(CheckProofOfWork(b.header));
    Q512_REQUIRE(
        BlockHashOf(b) ==
        MainnetParams().genesis_hash);

    return b;
}

static Block Mine(
    const Block& prev,
    std::uint64_t height)
{
    const auto& p = MainnetParams();

    Block b;

    b.header.version = BLOCK_VERSION;
    b.header.previous_block =
        BlockHashOf(prev);
    b.header.timestamp =
        prev.header.timestamp + 120;
    b.header.bits = p.genesis_bits;

    b.transactions.push_back(
        Coinbase(BlockSubsidy(height, p), height));

    b.transactions.front().outputs.front().script =
        Bytes(32, 0x00);

    b.transactions.front().outputs.front().script[0] =
        static_cast<Byte>(height);

    b.header.merkle_root =
        ComputeMerkleRoot(b.transactions);

    for (std::uint64_t nonce = 0;
         nonce < 10000000;
         ++nonce) {

        b.header.nonce = nonce;

        if (CheckProofOfWork(b.header)) {
            return b;
        }
    }

    Q512_REQUIRE(false);
    return b;
}


static void MineInPlace(Block& block)
{
    for (std::uint64_t nonce = 0;
         nonce < 10000000;
         ++nonce) {

        block.header.nonce = nonce;

        if (CheckProofOfWork(block.header)) {
            return;
        }
    }

    Q512_REQUIRE(false);
}

static Bytes OwnerScript(const KeyPair& keypair)
{
    const Hash256 owner =
        OwnerCommitment(keypair.public_key);

    return Bytes(owner.begin(), owner.end());
}

static Transaction LargeSpend(
    const OutPoint& previous,
    Amount input_value,
    Amount fee,
    const KeyPair& keypair)
{
    Q512_REQUIRE(input_value >= fee);

    Transaction transaction;
    transaction.version = TRANSACTION_VERSION;

    TxInput input;
    input.previous = previous;
    transaction.inputs.push_back(input);

    /*
     * Trim 48 outputs so the larger ML-DSA-87 key and signature keep each
     * spend at the size the 99%-full block-template check was tuned for.
     */
    constexpr std::size_t OUTPUT_COUNT =
        MAX_TRANSACTION_OUTPUTS - 48;

    const Amount available = input_value - fee;
    const Amount share = available / OUTPUT_COUNT;
    const Bytes owner = OwnerScript(keypair);

    for (std::size_t i = 0;
         i < OUTPUT_COUNT;
         ++i) {

        TxOutput output;
        output.value =
            i == 0
                ? available -
                    share * (OUTPUT_COUNT - 1)
                : share;
        output.script = owner;

        transaction.outputs.push_back(
            std::move(output));
    }

    transaction.fee =
        static_cast<std::uint64_t>(fee);
    transaction.public_key = keypair.public_key;

    Q512_REQUIRE(
        SignTransaction(
            transaction,
            keypair.secret_key));

    return transaction;
}

static Transaction ExactSizeSpend(
    const OutPoint& previous,
    Amount input_value,
    Amount fee,
    const KeyPair& keypair,
    std::size_t target_size)
{
    Q512_REQUIRE(input_value >= fee);

    Transaction transaction;
    transaction.version = TRANSACTION_VERSION;
    transaction.inputs.push_back({previous, 0xffffffff});
    transaction.fee = static_cast<std::uint64_t>(fee);
    transaction.payload.version = ENCRYPTED_PAYLOAD_VERSION;
    transaction.payload.kem_algorithm = KemAlgorithm::ML_KEM_1024;
    transaction.payload.kem_ciphertext.assign(
        ML_KEM_1024_CIPHERTEXT_SIZE, 0x42);
    transaction.payload.nonce.assign(AES_GCM_NONCE_SIZE, 0x43);
    transaction.payload.tag.assign(AES_GCM_TAG_SIZE, 0x44);
    transaction.public_key = keypair.public_key;

    /* ML-DSA-87 signatures have a fixed canonical wire length. Use a
     * placeholder while selecting the output/payload lengths, then sign the
     * one exact-size transaction normally. */
    transaction.signature.assign(ML_DSA_87_SIGNATURE_SIZE, 0);

    const Bytes owner = OwnerScript(keypair);
    std::size_t ciphertext_size = 0;
    bool found = false;

    for (std::size_t output_count = 1;
         output_count <= MAX_TRANSACTION_OUTPUTS;
         ++output_count) {
        transaction.outputs.push_back({0, owner});
        transaction.payload.ciphertext.clear();

        const std::size_t base_size =
            SerializeTransaction(transaction).size();
        if (base_size > target_size) {
            break;
        }

        const std::size_t growth = target_size - base_size;
        if (growth <= 252) {
            ciphertext_size = growth;
        }
        else if (growth >= 255 &&
                 growth <= MAX_ENCRYPTED_PAYLOAD_SIZE + 2) {
            /* CompactSize grows from one to three bytes at 253. */
            ciphertext_size = growth - 2;
        }
        else {
            continue;
        }

        transaction.payload.ciphertext.assign(ciphertext_size, 0x45);
        if (SerializeTransaction(transaction).size() == target_size) {
            found = true;
            break;
        }
    }

    Q512_REQUIRE(found);
    Q512_REQUIRE(
        transaction.outputs.size() <= MAX_TRANSACTION_OUTPUTS);
    Q512_REQUIRE(ciphertext_size <= MAX_ENCRYPTED_PAYLOAD_SIZE);

    const Amount available = input_value - fee;
    const Amount share = available /
        static_cast<Amount>(transaction.outputs.size());
    Q512_REQUIRE(share > 0);
    transaction.outputs.front().value =
        available - share * static_cast<Amount>(
            transaction.outputs.size() - 1);
    for (std::size_t i = 1; i < transaction.outputs.size(); ++i) {
        transaction.outputs[i].value = share;
    }

    transaction.signature.clear();
    Q512_REQUIRE(SignTransaction(transaction, keypair.secret_key));
    Q512_REQUIRE(SerializeTransaction(transaction).size() == target_size);
    Q512_REQUIRE(ValidateTransaction(transaction, MainnetParams()));
    return transaction;
}

static void TestNearMaxBlockSyncAndRecovery(
    std::uint16_t port1,
    std::uint16_t port2,
    const std::string& path1,
    const std::string& path2)
{
    std::filesystem::remove_all(path1);
    std::filesystem::remove_all(path2);

    const Block genesis = Genesis();

    NodeDB db1;
    NodeDB db2;

    Q512_REQUIRE(db1.Open(path1));
    Q512_REQUIRE(db2.Open(path2));

    ChainState chain1(MainnetParams());
    ChainState chain2(MainnetParams());

    Q512_REQUIRE(
        chain1.InitializeGenesis(genesis));
    Q512_REQUIRE(
        chain2.InitializeGenesis(genesis));

    Bytes genesis_undo1;
    Bytes genesis_undo2;

    Q512_REQUIRE(
        chain1.GetUndoData(
            chain1.Tip(),
            genesis_undo1));

    Q512_REQUIRE(
        chain2.GetUndoData(
            chain2.Tip(),
            genesis_undo2));

    Q512_REQUIRE(
        db1.PutBlockUndoAndTip(
            BlockHashOf(genesis),
            SerializeBlock(genesis),
            genesis_undo1));

    Q512_REQUIRE(
        db2.PutBlockUndoAndTip(
            BlockHashOf(genesis),
            SerializeBlock(genesis),
            genesis_undo2));

    std::mutex chain1_mutex;
    std::mutex chain2_mutex;

    const KeyPair keypair = GenerateKeyPair();

    Q512_REQUIRE(
        !keypair.public_key.empty());

    Q512_REQUIRE(
        !keypair.secret_key.empty());

    const Bytes owner = OwnerScript(keypair);

    constexpr std::size_t FUNDING_OUTPUTS = 24;

    Block funding = Mine(genesis, 1);

    const Amount subsidy =
        BlockSubsidy(1, MainnetParams());

    const Amount share =
        subsidy /
        static_cast<Amount>(FUNDING_OUTPUTS);

    std::vector<Amount> funding_values(
        FUNDING_OUTPUTS,
        share);

    funding_values.front() =
        subsidy -
        share *
            static_cast<Amount>(
                FUNDING_OUTPUTS - 1);

    funding.transactions.front().outputs.clear();

    for (const Amount value : funding_values) {
        TxOutput output;
        output.value = value;
        output.script = owner;

        funding.transactions.front().outputs.push_back(
            std::move(output));
    }

    funding.header.merkle_root =
        ComputeMerkleRoot(
            funding.transactions);

    MineInPlace(funding);

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            funding) ==
        BlockProcessingResult::Accepted);

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db2,
            chain2,
            funding) ==
        BlockProcessingResult::Accepted);

    Block latest = funding;

    for (std::uint64_t height = 2;
         height <= COINBASE_MATURITY;
         ++height) {

        Block block =
            Mine(latest, height);

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db1,
                chain1,
                block) ==
            BlockProcessingResult::Accepted);

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db2,
                chain2,
                block) ==
            BlockProcessingResult::Accepted);

        latest = std::move(block);
    }

    Q512_REQUIRE(
        chain1.Height() == COINBASE_MATURITY);

    Q512_REQUIRE(
        chain2.Height() == COINBASE_MATURITY);

    Q512_REQUIRE(
        chain1.Tip() == chain2.Tip());

    Mempool mempool1;

    std::vector<Transaction> large_transactions;
    large_transactions.reserve(
        FUNDING_OUTPUTS - 6);

    const TxId funding_txid =
        TransactionId(
            funding.transactions.front());

    for (std::uint32_t index = 6;
         index < FUNDING_OUTPUTS;
         ++index) {

        OutPoint previous;
        previous.txid = funding_txid;
        previous.index = index;

        Transaction transaction =
            LargeSpend(
                previous,
                funding_values[index],
                1,
                keypair);

        const std::size_t transaction_size =
            SerializeTransaction(
                transaction).size();

        Q512_REQUIRE(
            transaction_size <
            256 * 1024);

        Q512_REQUIRE(
            mempool1.Admit(
                transaction,
                chain1,
                chain1_mutex) ==
            MempoolAdmissionResult::Accepted);

        large_transactions.push_back(
            std::move(transaction));
    }

    NextBlockSnapshot snapshot;
    std::vector<MempoolEntry> entries;

    {
        std::lock_guard<std::mutex> lock(
            chain1_mutex);

        Q512_REQUIRE(
            chain1.GetNextBlockSnapshot(
                snapshot));

        Q512_REQUIRE(
            mempool1.GetTemplateSnapshot(
                chain1,
                entries));
    }

    const std::size_t initial_candidate_count =
        entries.size();

    Q512_REQUIRE(
        initial_candidate_count ==
        large_transactions.size());

    CoinbaseOnlyBlockTemplate fat_template;

    Q512_REQUIRE(
        BuildMempoolAwareBlockTemplate(
            snapshot,
            owner,
            snapshot.minimum_timestamp,
            std::move(entries),
            fat_template));

    const std::size_t fat_selected_count =
        fat_template.selected_transactions.size();

    const std::size_t fat_size =
        SerializeBlock(
            fat_template.block).size();

    Q512_REQUIRE(fat_selected_count > 0);

    Q512_REQUIRE(
        fat_selected_count < initial_candidate_count);

    Q512_REQUIRE(
        fat_size <= MAX_BLOCK_SIZE);

    Q512_REQUIRE(
        fat_size * 100 >=
        MAX_BLOCK_SIZE * 99);

    const std::size_t filler_size =
        MAX_BLOCK_SIZE - fat_size;

    OutPoint filler_previous;
    filler_previous.txid = funding_txid;
    filler_previous.index = 5;

    const Transaction filler =
        ExactSizeSpend(
            filler_previous,
            funding_values[filler_previous.index],
            1,
            keypair,
            filler_size);

    Q512_REQUIRE(
        mempool1.Admit(
            filler,
            chain1,
            chain1_mutex) ==
        MempoolAdmissionResult::Accepted);

    NextBlockSnapshot exact_snapshot;
    std::vector<MempoolEntry> exact_entries;

    {
        std::lock_guard<std::mutex> lock(
            chain1_mutex);

        Q512_REQUIRE(
            chain1.GetNextBlockSnapshot(
                exact_snapshot));

        Q512_REQUIRE(
            mempool1.GetTemplateSnapshot(
                chain1,
                exact_entries));
    }

    const std::size_t candidate_count =
        exact_entries.size();

    Q512_REQUIRE(
        candidate_count ==
        initial_candidate_count + 1);

    CoinbaseOnlyBlockTemplate exact_template;

    Q512_REQUIRE(
        BuildMempoolAwareBlockTemplate(
            exact_snapshot,
            owner,
            exact_snapshot.minimum_timestamp,
            std::move(exact_entries),
            exact_template));

    const std::size_t exact_size =
        SerializeBlock(
            exact_template.block).size();

    Q512_REQUIRE(exact_size == MAX_BLOCK_SIZE);

    Q512_REQUIRE(
        std::any_of(
            exact_template.selected_transactions.begin(),
            exact_template.selected_transactions.end(),
            [&](const MempoolEntry& entry) {
                return entry.txid == TransactionId(filler);
            }));

    const Transaction* leftover = nullptr;

    for (const Transaction& transaction :
         large_transactions) {

        const TxId id =
            TransactionId(transaction);

        const bool selected =
            std::any_of(
                exact_template.selected_transactions.begin(),
                exact_template.selected_transactions.end(),
                [&](const MempoolEntry& entry) {
                    return entry.txid == id;
                });

        if (!selected) {
            leftover = &transaction;
            break;
        }
    }

    Q512_REQUIRE(leftover != nullptr);

    Block over_limit = exact_template.block;

    over_limit.transactions.front()
        .outputs.front().value +=
        static_cast<Amount>(leftover->fee);

    over_limit.transactions.push_back(
        *leftover);

    over_limit.header.merkle_root =
        ComputeMerkleRoot(
            over_limit.transactions);

    MineInPlace(over_limit);

    const std::size_t over_size =
        SerializeBlock(over_limit).size();

    Q512_REQUIRE(
        over_size > MAX_BLOCK_SIZE);

    const ValidationResult over_validation =
        ValidateBlockStructureDetailed(
            over_limit,
            exact_snapshot.next_height,
            chain1.Params());

    Q512_REQUIRE(
        over_validation.reason ==
        RejectReason::Oversize);

    const BlockHash before_tip =
        chain1.Tip();

    const std::uint64_t before_height =
        chain1.Height();

    const std::size_t before_utxos =
        chain1.ActiveUtxoCount();

    const std::size_t before_block_indexes =
        chain1.BlockIndexCount();

    const std::size_t before_undo_entries =
        chain1.UndoEntryCount();

    const std::size_t before_mempool_count =
        mempool1.Count();

    const std::size_t before_mempool_bytes =
        mempool1.TotalBytes();

    BlockHash before_persisted_tip{};
    Q512_REQUIRE(
        db1.GetTip(before_persisted_tip) ==
        DbReadResult::Found);
    Q512_REQUIRE(before_persisted_tip == before_tip);

    std::vector<std::pair<BlockHash, Bytes>> before_persisted_blocks;
    Q512_REQUIRE(
        db1.GetAllBlocks(before_persisted_blocks));

    const BlockHash over_hash =
        BlockHashOf(over_limit);

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            mempool1,
            over_limit) ==
        BlockProcessingResult::Rejected);

    Q512_REQUIRE(
        chain1.Tip() == before_tip);

    Q512_REQUIRE(
        chain1.Height() == before_height);

    Q512_REQUIRE(
        chain1.ActiveUtxoCount() == before_utxos);

    Q512_REQUIRE(
        chain1.BlockIndexCount() == before_block_indexes);

    Q512_REQUIRE(
        chain1.UndoEntryCount() == before_undo_entries);

    Q512_REQUIRE(
        mempool1.Count() == before_mempool_count);

    Q512_REQUIRE(
        mempool1.TotalBytes() == before_mempool_bytes);

    Q512_REQUIRE(
        !db1.HasBlock(over_hash));

    BlockHash after_persisted_tip{};
    Q512_REQUIRE(
        db1.GetTip(after_persisted_tip) ==
        DbReadResult::Found);
    Q512_REQUIRE(
        after_persisted_tip == before_persisted_tip);

    std::vector<std::pair<BlockHash, Bytes>> after_persisted_blocks;
    Q512_REQUIRE(
        db1.GetAllBlocks(after_persisted_blocks));
    Q512_REQUIRE(
        after_persisted_blocks == before_persisted_blocks);

    for (const Transaction& transaction : large_transactions) {
        Q512_REQUIRE(
            mempool1.Contains(TransactionId(transaction)));
        std::uint64_t validated_fee = 0;
        Q512_REQUIRE(
            chain1.ValidateTransactionAgainstActiveUtxos(
                transaction,
                validated_fee));
        Q512_REQUIRE(validated_fee == transaction.fee);
    }
    Q512_REQUIRE(mempool1.Contains(TransactionId(filler)));
    std::uint64_t filler_fee = 0;
    Q512_REQUIRE(
        chain1.ValidateTransactionAgainstActiveUtxos(
            filler,
            filler_fee));
    Q512_REQUIRE(filler_fee == filler.fee);

    /* A routine coinbase-only block must remain immediately admissible after
     * the oversized candidate fails closed. */
    CoinbaseOnlyBlockTemplate ordinary_template;
    Q512_REQUIRE(
        AssembleCoinbaseOnlyBlockTemplate(
            exact_snapshot,
            owner,
            exact_snapshot.minimum_timestamp,
            ordinary_template));
    Block ordinary_block = ordinary_template.block;
    MineInPlace(ordinary_block);
    const BlockHash ordinary_hash =
        BlockHashOf(ordinary_block);
    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            mempool1,
            ordinary_block) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(
        chain1.Height() == COINBASE_MATURITY + 1);
    Q512_REQUIRE(chain1.Tip() == ordinary_hash);
    Q512_REQUIRE(db1.HasBlock(ordinary_hash));
    Q512_REQUIRE(
        mempool1.Count() == before_mempool_count);
    Q512_REQUIRE(
        mempool1.TotalBytes() == before_mempool_bytes);

    NextBlockSnapshot accepted_snapshot;
    std::vector<MempoolEntry> accepted_entries;

    {
        std::lock_guard<std::mutex> lock(
            chain1_mutex);
        Q512_REQUIRE(
            chain1.GetNextBlockSnapshot(
                accepted_snapshot));
        Q512_REQUIRE(
            mempool1.GetTemplateSnapshot(
                chain1,
                accepted_entries));
    }

    Q512_REQUIRE(
        accepted_entries.size() == candidate_count);

    CoinbaseOnlyBlockTemplate accepted_template;
    Q512_REQUIRE(
        BuildMempoolAwareBlockTemplate(
            accepted_snapshot,
            owner,
            accepted_snapshot.minimum_timestamp,
            std::move(accepted_entries),
            accepted_template));

    const std::size_t accepted_size =
        SerializeBlock(accepted_template.block).size();
    Q512_REQUIRE(accepted_size == MAX_BLOCK_SIZE);

    const std::size_t selected_count =
        accepted_template.selected_transactions.size();
    Q512_REQUIRE(selected_count > 0);
    Q512_REQUIRE(selected_count < candidate_count);

    Block fat_block = accepted_template.block;

    MineInPlace(fat_block);

    const BlockHash fat_hash =
        BlockHashOf(fat_block);

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            mempool1,
            fat_block) ==
        BlockProcessingResult::Accepted);

    Q512_REQUIRE(
        chain1.Height() ==
        COINBASE_MATURITY + 2);

    Q512_REQUIRE(
        db1.HasBlock(fat_hash));

    std::vector<MempoolEntry> remaining;

    {
        std::lock_guard<std::mutex> lock(
            chain1_mutex);

        Q512_REQUIRE(
            mempool1.GetTemplateSnapshot(
                chain1,
                remaining));
    }

    Q512_REQUIRE(
        remaining.size() ==
        candidate_count - selected_count);

    P2PServer p2p1(
        db1,
        chain1,
        chain1_mutex,
        [&](const Block& block) {
            return AcceptAndPersistBlock(
                db1,
                chain1,
                block);
        });

    P2PServer p2p2(
        db2,
        chain2,
        chain2_mutex,
        [&](const Block& block) {
            return AcceptAndPersistBlock(
                db2,
                chain2,
                block);
        });

    Q512_REQUIRE(p2p1.Start(port1));
    Q512_REQUIRE(p2p2.Start(port2));

    Q512_REQUIRE(
        p2p2.Connect(
            "127.0.0.1",
            port1));

    bool synced = false;

    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::minutes(2);

    while (std::chrono::steady_clock::now() <
           deadline) {

        {
            std::lock_guard<std::mutex> lock(
                chain2_mutex);

            if (chain2.Height() ==
                    COINBASE_MATURITY + 2 &&
                chain2.Tip() == fat_hash) {

                synced = true;
            }
        }

        if (synced) {
            break;
        }

        std::this_thread::sleep_for(
            std::chrono::milliseconds(100));
    }

    Q512_REQUIRE(synced);

    Q512_REQUIRE(
        db2.HasBlock(fat_hash));

    Q512_REQUIRE(
        db2.HasBlock(ordinary_hash));

    p2p1.Stop();
    p2p2.Stop();

    db2.Close();

    Q512_REQUIRE(
        db2.Open(path2));

    BlockHash stored_tip{};

    Q512_REQUIRE(
        db2.GetTip(stored_tip) ==
        DbReadResult::Found);

    Q512_REQUIRE(
        stored_tip == fat_hash);

    ChainState recovered(MainnetParams());

    Q512_REQUIRE(
        RecoverPersistedChain(
            db2,
            MainnetParams(),
            stored_tip,
            recovered));

    Q512_REQUIRE(
        recovered.Height() ==
        COINBASE_MATURITY + 2);

    Q512_REQUIRE(
        recovered.Tip() == fat_hash);

    Q512_REQUIRE(
        recovered.HasBlock(fat_hash));

    Q512_REQUIRE(
        db2.HasBlock(fat_hash));

    std::cout
        << "golden_corral_2"
        << " initial_block_bytes=" << fat_size
        << " block_bytes=" << accepted_size
        << " max_bytes=" << MAX_BLOCK_SIZE
        << " fill_bp="
        << (accepted_size * 10000 / MAX_BLOCK_SIZE)
        << " filler_bytes=" << filler_size
        << " selected=" << selected_count
        << " candidates=" << candidate_count
        << " leftovers=" << remaining.size()
        << " over_limit_bytes=" << over_size
        << " recovered_height="
        << recovered.Height()
        << '\n';

    db1.Close();
    db2.Close();

    std::filesystem::remove_all(path1);
    std::filesystem::remove_all(path2);
}

int main()
{
    const std::uint16_t port1 =
        static_cast<std::uint16_t>(
            40000 + (getpid() % 9000) * 2);

    const std::uint16_t port2 = port1 + 1;

    const std::string path1 =
        "test-p2p-sync-node1";

    const std::string path2 =
        "test-p2p-sync-node2";

    std::filesystem::remove_all(path1);
    std::filesystem::remove_all(path2);

    const Block g = Genesis();
    const Block b1 = Mine(g, 1);
    const Block b2 = Mine(b1, 2);
    const Block b3 = Mine(b2, 3);

    NodeDB db1;
    NodeDB db2;

    Q512_REQUIRE(db1.Open(path1));
    Q512_REQUIRE(db2.Open(path2));

    ChainState chain1(MainnetParams());
    ChainState chain2(MainnetParams());

    Q512_REQUIRE(chain1.InitializeGenesis(g));
    Q512_REQUIRE(chain2.InitializeGenesis(g));

    Q512_REQUIRE(
        db1.PutBlockAndTip(
            BlockHashOf(g),
            SerializeBlock(g)));

    Q512_REQUIRE(
        db2.PutBlockAndTip(
            BlockHashOf(g),
            SerializeBlock(g)));

    /*
     * Node 1 has a three-block chain.
     */
    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            b1) == BlockProcessingResult::Accepted);

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            b2) == BlockProcessingResult::Accepted);

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            b3) == BlockProcessingResult::Accepted);

    std::mutex chain1_mutex;
    std::mutex chain2_mutex;

    Q512_REQUIRE(chain1.Height() == 3);
    Q512_REQUIRE(chain1.Tip() == BlockHashOf(b3));

    P2PServer p2p1(
        db1,
        chain1,
        chain1_mutex,
        [&](const Block& block) {
            return AcceptAndPersistBlock(
                db1,
                chain1,
                block);
        });

    P2PServer p2p2(
        db2,
        chain2,
        chain2_mutex,
        [&](const Block& block) {
            return AcceptAndPersistBlock(
                db2,
                chain2,
                block);
        });

    Q512_REQUIRE(p2p1.Start(port1));
    Q512_REQUIRE(p2p2.Start(port2));

    /*
     * Node 2 connects with only genesis.
     *
     * Hello exchange must trigger getblocks,
     * and Node 1 must send b1, b2, b3.
     */
    Q512_REQUIRE(
        p2p2.Connect(
            "127.0.0.1",
            port1));

    bool synced = false;

    const auto sync_deadline =
        std::chrono::steady_clock::now() +
        std::chrono::minutes(2);

    while (std::chrono::steady_clock::now() <
           sync_deadline) {

        if (chain2.Height() == 3 &&
            chain2.Tip() == chain1.Tip()) {

            synced = true;
            break;
        }

        std::this_thread::sleep_for(
            std::chrono::milliseconds(100));
    }

    Q512_REQUIRE(synced);

    Q512_REQUIRE(
        db2.HasBlock(
            BlockHashOf(b1)));

    Q512_REQUIRE(
        db2.HasBlock(
            BlockHashOf(b2)));

    Q512_REQUIRE(
        db2.HasBlock(
            BlockHashOf(b3)));

    p2p1.Stop();
    p2p2.Stop();

    db1.Close();
    db2.Close();

    std::filesystem::remove_all(path1);
    std::filesystem::remove_all(path2);

    TestNearMaxBlockSyncAndRecovery(
        static_cast<std::uint16_t>(port1 + 4),
        static_cast<std::uint16_t>(port2 + 4),
        path1,
        path2);

    return 0;
}
