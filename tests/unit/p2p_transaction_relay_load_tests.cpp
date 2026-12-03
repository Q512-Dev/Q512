#include "test_require.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <unistd.h>

#include "chain/block.hpp"
#include "chain/chain.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"
#include "node/block_processor.hpp"
#include "node/block_template.hpp"
#include "node/db.hpp"
#include "node/mempool.hpp"
#include "node/p2p.hpp"

using namespace q512;

namespace {

constexpr std::size_t TRANSACTION_COUNT = 128;
constexpr std::size_t RELAY_WAVE_SIZE = 16;
constexpr Amount TRANSACTION_FEE = 100;

void Mine(Block& block)
{
    for (std::uint64_t nonce = 0;
         nonce != UINT64_MAX;
         ++nonce) {

        block.header.nonce = nonce;

        if (CheckProofOfWork(block.header)) {
            return;
        }
    }

    Q512_REQUIRE(false);
}

Bytes Owner(const KeyPair& key)
{
    const Hash256 hash =
        OwnerCommitment(key.public_key);

    return Bytes(hash.begin(), hash.end());
}

void InitializeNode(
    NodeDB& db,
    ChainState& chain,
    const std::string& path,
    const Block& genesis)
{
    std::filesystem::remove_all(path);

    Q512_REQUIRE(db.Open(path));
    Q512_REQUIRE(chain.InitializeGenesis(genesis));

    Bytes undo;

    Q512_REQUIRE(
        chain.GetUndoData(
            chain.Tip(),
            undo));

    Q512_REQUIRE(
        db.PutBlockUndoAndTip(
            BlockHashOf(genesis),
            SerializeBlock(genesis),
            undo));
}

bool WaitPeerCount(
    P2PServer& server,
    std::size_t expected)
{
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(10);

    while (std::chrono::steady_clock::now() <
           deadline) {

        if (server.GetPeerAddresses().size() ==
            expected) {
            return true;
        }

        std::this_thread::sleep_for(
            std::chrono::milliseconds(20));
    }

    return server.GetPeerAddresses().size() ==
        expected;
}

bool WaitMempoolCount(
    Mempool& mempool,
    std::size_t expected)
{
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(30);

    while (std::chrono::steady_clock::now() <
           deadline) {

        if (mempool.Count() == expected) {
            return true;
        }

        std::this_thread::sleep_for(
            std::chrono::milliseconds(20));
    }

    return mempool.Count() == expected;
}

bool WaitTip(
    ChainState& chain,
    std::mutex& chain_mutex,
    const BlockHash& expected_hash,
    std::uint64_t expected_height)
{
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(30);

    while (std::chrono::steady_clock::now() <
           deadline) {

        {
            std::lock_guard<std::mutex> lock(
                chain_mutex);

            if (chain.Height() == expected_height &&
                chain.Tip() == expected_hash) {
                return true;
            }
        }

        std::this_thread::sleep_for(
            std::chrono::milliseconds(20));
    }

    std::lock_guard<std::mutex> lock(chain_mutex);

    return chain.Height() == expected_height &&
        chain.Tip() == expected_hash;
}

Block BuildNextCoinbaseBlock(
    ChainState& chain,
    std::mutex& chain_mutex,
    const Bytes& owner)
{
    NextBlockSnapshot snapshot;

    {
        std::lock_guard<std::mutex> lock(
            chain_mutex);

        Q512_REQUIRE(
            chain.GetNextBlockSnapshot(
                snapshot));
    }

    CoinbaseOnlyBlockTemplate candidate;

    Q512_REQUIRE(
        AssembleCoinbaseOnlyBlockTemplate(
            snapshot,
            owner,
            snapshot.minimum_timestamp,
            candidate));

    Block block =
        std::move(candidate.block);

    Mine(block);

    return block;
}

Transaction Spend(
    const TxId& funding_txid,
    std::uint32_t index,
    Amount value,
    const Bytes& owner,
    const KeyPair& key,
    const ChainParams& params)
{
    Q512_REQUIRE(value > TRANSACTION_FEE);

    Transaction transaction;
    transaction.version = TRANSACTION_VERSION;

    TxInput input;
    input.previous.txid = funding_txid;
    input.previous.index = index;
    transaction.inputs.push_back(input);

    TxOutput output;
    output.value =
        value - TRANSACTION_FEE;
    output.script = owner;
    transaction.outputs.push_back(
        std::move(output));

    transaction.fee =
        static_cast<std::uint64_t>(
            TRANSACTION_FEE);

    transaction.public_key =
        key.public_key;

    Q512_REQUIRE(
        SignTransaction(
            transaction,
            key.secret_key,
            params));

    return transaction;
}

} // namespace

int main()
{
    const ChainParams params =
        RegtestParams();

    const KeyPair key =
        GenerateKeyPair();

    Q512_REQUIRE(!key.public_key.empty());
    Q512_REQUIRE(!key.secret_key.empty());

    const Bytes owner =
        Owner(key);

    const Block genesis =
        BuildGenesisBlock(params);

    Q512_REQUIRE(
        CheckProofOfWork(genesis.header));

    const std::string path1 =
        "test-p2p-transaction-relay-load-node1";

    const std::string path2 =
        "test-p2p-transaction-relay-load-node2";

    const std::string path3 =
        "test-p2p-transaction-relay-load-node3";

    NodeDB db1;
    NodeDB db2;
    NodeDB db3;

    ChainState chain1(params);
    ChainState chain2(params);
    ChainState chain3(params);

    std::mutex chain1_mutex;
    std::mutex chain2_mutex;
    std::mutex chain3_mutex;

    Mempool mempool1;
    Mempool mempool2;
    Mempool mempool3;

    InitializeNode(
        db1,
        chain1,
        path1,
        genesis);

    InitializeNode(
        db2,
        chain2,
        path2,
        genesis);

    InitializeNode(
        db3,
        chain3,
        path3,
        genesis);

    /*
     * Create one height-1 funding coinbase with enough independent
     * outputs to feed the relay-load test.
     */
    Block funding =
        BuildNextCoinbaseBlock(
            chain1,
            chain1_mutex,
            owner);

    const Amount subsidy =
        BlockSubsidy(
            1,
            params);

    const Amount share =
        subsidy /
        static_cast<Amount>(
            TRANSACTION_COUNT);

    Q512_REQUIRE(share > TRANSACTION_FEE);

    std::vector<Amount> funding_values(
        TRANSACTION_COUNT,
        share);

    funding_values.front() =
        subsidy -
        share *
            static_cast<Amount>(
                TRANSACTION_COUNT - 1);

    funding.transactions.front().outputs.clear();

    for (const Amount value : funding_values) {
        TxOutput output;
        output.value = value;
        output.script = owner;

        funding.transactions.front()
            .outputs.push_back(
                std::move(output));
    }

    funding.header.merkle_root =
        ComputeMerkleRoot(
            funding.transactions);

    Mine(funding);

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            mempool1,
            funding) ==
        BlockProcessingResult::Accepted);

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db2,
            chain2,
            mempool2,
            funding) ==
        BlockProcessingResult::Accepted);

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db3,
            chain3,
            mempool3,
            funding) ==
        BlockProcessingResult::Accepted);

    /*
     * Mature the funding outputs on all three nodes.
     */
    for (std::uint64_t height = 2;
         height <= COINBASE_MATURITY;
         ++height) {

        Block block =
            BuildNextCoinbaseBlock(
                chain1,
                chain1_mutex,
                owner);

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db1,
                chain1,
                mempool1,
                block) ==
            BlockProcessingResult::Accepted);

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db2,
                chain2,
                mempool2,
                block) ==
            BlockProcessingResult::Accepted);

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db3,
                chain3,
                mempool3,
                block) ==
            BlockProcessingResult::Accepted);
    }

    Q512_REQUIRE(
        chain1.Height() ==
        COINBASE_MATURITY);

    Q512_REQUIRE(
        chain2.Height() ==
        chain1.Height());

    Q512_REQUIRE(
        chain3.Height() ==
        chain1.Height());

    Q512_REQUIRE(
        chain2.Tip() ==
        chain1.Tip());

    Q512_REQUIRE(
        chain3.Tip() ==
        chain1.Tip());

    const TxId funding_txid =
        TransactionId(
            funding.transactions.front());

    std::vector<Transaction> transactions;
    transactions.reserve(
        TRANSACTION_COUNT);

    for (std::uint32_t index = 0;
         index < TRANSACTION_COUNT;
         ++index) {

        Transaction transaction =
            Spend(
                funding_txid,
                index,
                funding_values[index],
                owner,
                key,
                params);

        Q512_REQUIRE(
            SerializeTransaction(
                transaction).size() <
            256 * 1024);

        transactions.push_back(
            std::move(transaction));
    }

    const auto handler1 =
        [&](const Block& block) {
            return AcceptAndPersistBlock(
                db1,
                chain1,
                mempool1,
                block);
        };

    const auto handler2 =
        [&](const Block& block) {
            return AcceptAndPersistBlock(
                db2,
                chain2,
                mempool2,
                block);
        };

    const auto handler3 =
        [&](const Block& block) {
            return AcceptAndPersistBlock(
                db3,
                chain3,
                mempool3,
                block);
        };

    P2PServer p2p1(
        db1,
        chain1,
        chain1_mutex,
        handler1,
        &mempool1);

    P2PServer p2p2(
        db2,
        chain2,
        chain2_mutex,
        handler2,
        &mempool2);

    P2PServer p2p3(
        db3,
        chain3,
        chain3_mutex,
        handler3,
        &mempool3);

    const std::uint16_t port1 =
        static_cast<std::uint16_t>(
            45000 +
            (getpid() % 500) * 3);

    const std::uint16_t port2 =
        static_cast<std::uint16_t>(
            port1 + 1);

    const std::uint16_t port3 =
        static_cast<std::uint16_t>(
            port1 + 2);

    Q512_REQUIRE(p2p1.Start(port1));
    Q512_REQUIRE(p2p2.Start(port2));
    Q512_REQUIRE(p2p3.Start(port3));

    /*
     * Line topology only:
     *
     *     Node 1 <-> Node 2 <-> Node 3
     *
     * Node 1 and Node 3 never connect directly.
     */
    Q512_REQUIRE(
        p2p2.Connect(
            "127.0.0.1",
            port1));

    Q512_REQUIRE(
        p2p3.Connect(
            "127.0.0.1",
            port2));

    Q512_REQUIRE(
        WaitPeerCount(
            p2p1,
            1));

    Q512_REQUIRE(
        WaitPeerCount(
            p2p2,
            2));

    Q512_REQUIRE(
        WaitPeerCount(
            p2p3,
            1));

    /*
     * Give the hello exchange time to become relay-ready.
     */
    std::this_thread::sleep_for(
        std::chrono::milliseconds(250));

    /*
     * Admit locally on Node 1 and relay in bounded waves.
     * Node 2 must request/admit each transaction and automatically
     * announce it onward to Node 3.
     */
    for (std::size_t index = 0;
         index < transactions.size();
         ++index) {

        Q512_REQUIRE(
            mempool1.Admit(
                transactions[index],
                chain1,
                chain1_mutex) ==
            MempoolAdmissionResult::Accepted);

        p2p1.BroadcastTransaction(
            transactions[index]);

        const std::size_t delivered =
            index + 1;

        if (delivered % RELAY_WAVE_SIZE == 0 ||
            delivered == TRANSACTION_COUNT) {

            Q512_REQUIRE(
                WaitMempoolCount(
                    mempool2,
                    delivered));

            Q512_REQUIRE(
                WaitMempoolCount(
                    mempool3,
                    delivered));
        }
    }

    Q512_REQUIRE(
        mempool1.Count() ==
        TRANSACTION_COUNT);

    Q512_REQUIRE(
        mempool2.Count() ==
        TRANSACTION_COUNT);

    Q512_REQUIRE(
        mempool3.Count() ==
        TRANSACTION_COUNT);

    const std::size_t relay_bytes =
        mempool1.TotalBytes();

    Q512_REQUIRE(
        mempool2.TotalBytes() ==
        relay_bytes);

    Q512_REQUIRE(
        mempool3.TotalBytes() ==
        relay_bytes);

    Q512_REQUIRE(
        p2p1.GetTransactionAdmissionAttemptCount() ==
        0);

    Q512_REQUIRE(
        p2p2.GetTransactionAdmissionAttemptCount() ==
        TRANSACTION_COUNT);

    Q512_REQUIRE(
        p2p3.GetTransactionAdmissionAttemptCount() ==
        TRANSACTION_COUNT);

    /*
     * Reannounce every transaction. Already-known inventory must not
     * cause another admission pass downstream.
     */
    const std::size_t node2_attempts_before =
        p2p2.GetTransactionAdmissionAttemptCount();

    const std::size_t node3_attempts_before =
        p2p3.GetTransactionAdmissionAttemptCount();

    for (const Transaction& transaction :
         transactions) {

        p2p1.BroadcastTransaction(
            transaction);
    }

    std::this_thread::sleep_for(
        std::chrono::milliseconds(500));

    Q512_REQUIRE(
        p2p2.GetTransactionAdmissionAttemptCount() ==
        node2_attempts_before);

    Q512_REQUIRE(
        p2p3.GetTransactionAdmissionAttemptCount() ==
        node3_attempts_before);

    Q512_REQUIRE(
        mempool2.Count() ==
        TRANSACTION_COUNT);

    Q512_REQUIRE(
        mempool3.Count() ==
        TRANSACTION_COUNT);

    /*
     * Build one block from Node 1's converged mempool.
     */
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

    Q512_REQUIRE(
        entries.size() ==
        TRANSACTION_COUNT);

    CoinbaseOnlyBlockTemplate block_template;

    Q512_REQUIRE(
        BuildMempoolAwareBlockTemplate(
            snapshot,
            owner,
            snapshot.minimum_timestamp,
            std::move(entries),
            block_template));

    Q512_REQUIRE(
        block_template.selected_transactions.size() ==
        TRANSACTION_COUNT);

    Q512_REQUIRE(
        block_template.block.transactions.size() ==
        TRANSACTION_COUNT + 1);

    const std::size_t block_bytes =
        SerializeBlock(
            block_template.block).size();

    Q512_REQUIRE(
        block_bytes <=
        MAX_BLOCK_SIZE);

    Block block =
        std::move(block_template.block);

    Mine(block);

    const BlockHash block_hash =
        BlockHashOf(block);

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            mempool1,
            block) ==
        BlockProcessingResult::Accepted);

    Q512_REQUIRE(
        mempool1.Count() == 0);

    /*
     * One broadcast into the line topology must advance Node 2 and
     * then Node 3 through normal peer propagation.
     */
    p2p1.BroadcastBlock(block);

    Q512_REQUIRE(
        WaitTip(
            chain2,
            chain2_mutex,
            block_hash,
            COINBASE_MATURITY + 1));

    Q512_REQUIRE(
        WaitTip(
            chain3,
            chain3_mutex,
            block_hash,
            COINBASE_MATURITY + 1));

    Q512_REQUIRE(
        WaitMempoolCount(
            mempool2,
            0));

    Q512_REQUIRE(
        WaitMempoolCount(
            mempool3,
            0));

    Q512_REQUIRE(
        db1.HasBlock(block_hash));

    Q512_REQUIRE(
        db2.HasBlock(block_hash));

    Q512_REQUIRE(
        db3.HasBlock(block_hash));

    std::cout
        << "golden_corral_3"
        << " transactions=" << TRANSACTION_COUNT
        << " relay_bytes=" << relay_bytes
        << " block_bytes=" << block_bytes
        << " node1_attempts="
        << p2p1.GetTransactionAdmissionAttemptCount()
        << " node2_attempts="
        << p2p2.GetTransactionAdmissionAttemptCount()
        << " node3_attempts="
        << p2p3.GetTransactionAdmissionAttemptCount()
        << " node1_mempool=" << mempool1.Count()
        << " node2_mempool=" << mempool2.Count()
        << " node3_mempool=" << mempool3.Count()
        << " height=" << chain1.Height()
        << '\n';

    p2p1.Stop();
    p2p2.Stop();
    p2p3.Stop();

    db1.Close();
    db2.Close();
    db3.Close();

    std::filesystem::remove_all(path1);
    std::filesystem::remove_all(path2);
    std::filesystem::remove_all(path3);

    return 0;
}