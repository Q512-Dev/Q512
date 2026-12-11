#include "test_require.hpp"
#include <cstdlib>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include "compat/net.hpp"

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
#include "node/rpc.hpp"
#include "node/header_cache.hpp"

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
        BuildGenesisBlock(RegtestParams());

    Q512_REQUIRE(CheckProofOfWork(b.header));

    return b;
}

static Block Mine(
    const Block& prev,
    std::uint64_t height)
{
    const auto& p = RegtestParams();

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

    for (std::size_t i = 0; i < 8; ++i) {
        b.transactions.front().outputs.front().script[i] =
            static_cast<Byte>(height >> (8 * i));
    }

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
    Q512_REQUIRE(ValidateTransaction(transaction, RegtestParams()));
    return transaction;
}



struct Node
{
    std::string path;
    NodeDB db;
    ChainState chain{RegtestParams()};
    std::mutex chain_mutex;
    std::unique_ptr<P2PServer> p2p;
    std::atomic<bool> hold_blocks{false};
    std::atomic<std::uint64_t> held{0};

    explicit Node(const std::string& p) : path(p)
    {
        std::filesystem::remove_all(path);
        Q512_REQUIRE(db.Open(path));
        Q512_REQUIRE(chain.InitializeGenesis(Genesis()));
        p2p = std::make_unique<P2PServer>(
            db, chain, chain_mutex,
            [this](const Block& block) {
                if (hold_blocks.load()) {
                    ++held;
                    return BlockProcessingResult::Rejected;
                }
                return AcceptAndPersistBlock(db, chain, block);
            });
    }
    std::uint64_t Height()
    {
        std::lock_guard<std::mutex> lock(chain_mutex);
        return chain.Height();
    }
    void Add(const Block& block)
    {
        const auto r = AcceptAndPersistBlock(db, chain, block);
        if (r != BlockProcessingResult::Accepted) std::cerr << "add failed at chain height " << chain.Height() << " result " << int(r) << "\n";
        Q512_REQUIRE(r == BlockProcessingResult::Accepted);
    }
    void Close()
    {
        p2p->Stop();
        db.Close();
        std::filesystem::remove_all(path);
    }
};

template <typename Predicate>
bool WaitUntil(Predicate predicate, std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return predicate();
}

static std::uint64_t JsonNumber(const std::string& json, const std::string& key)
{
    const auto at = json.find("\"" + key + "\":");
    Q512_REQUIRE(at != std::string::npos);
    return std::strtoull(json.c_str() + at + key.size() + 3, nullptr, 10);
}

int main()
{
    std::cout << std::unitbuf; std::cerr << std::unitbuf; std::cout << "start\n";
    const std::uint16_t port_a =
        static_cast<std::uint16_t>(33000 + (q512::net::TestProcessId() % 5000) * 2);
    constexpr std::uint64_t kBlocks = 2500; /* more than one 2000-header page */

    std::vector<Block> blocks{Genesis()};
    {
        NodeDB tdb; Q512_REQUIRE(tdb.Open("test-sync-log-template"));
        ChainState tchain{RegtestParams()};
        Q512_REQUIRE(tchain.InitializeGenesis(blocks.front()));
        const Bytes owner(32, 0x51);
        Block previous = blocks.front();
        for (std::uint64_t h = 1; h <= kBlocks; ++h) {
            NextBlockSnapshot snapshot;
            Q512_REQUIRE(tchain.GetNextBlockSnapshot(snapshot));
            CoinbaseOnlyBlockTemplate candidate;
            Q512_REQUIRE(AssembleCoinbaseOnlyBlockTemplate(
                snapshot, owner, previous.header.timestamp + RegtestParams().target_spacing, candidate));
            Block block = std::move(candidate.block);
            MineInPlace(block);
            if (h % 250 == 0) std::cout << "built " << h << "\n";
            Q512_REQUIRE(tchain.AddBlock(block));
            blocks.push_back(block);
            previous = std::move(block);
        }
        tdb.Close();
        std::filesystem::remove_all("test-sync-log-template");
    }

    std::cout << "chain built\n";
    Node a("test-sync-log-a");
    Node late("test-sync-log-late");
    for (std::uint64_t h = 1; h <= kBlocks; ++h) a.Add(blocks[h]);
    std::cout << "a filled\n";
    Q512_REQUIRE(a.p2p->Start(port_a));
    Q512_REQUIRE(late.p2p->Start(0));

    /* Hold block acceptance on the late node so it stays in the header
       phase after the first headers page, which is where the total used to
       collapse to the received count. */
    late.hold_blocks = true;
    Q512_REQUIRE(late.p2p->Connect("127.0.0.1", port_a));
    Q512_REQUIRE(WaitUntil([&]() {
        const auto p = late.p2p->GetSyncProgress();
        return p.headers_verified > 0 && p.headers_verified < kBlocks;
    }, std::chrono::seconds(60)));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    const P2PSyncProgress mid = late.p2p->GetSyncProgress();
    std::cout << "mid header phase: verified=" << mid.headers_verified
              << " total=" << mid.headers_total
              << " estimated=" << mid.estimated
              << " best_known=" << mid.best_known_height << '\n';
    Q512_REQUIRE(mid.headers_verified > 0 && mid.headers_verified < kBlocks);
    Q512_REQUIRE(mid.headers_total >= kBlocks);
    Q512_REQUIRE(mid.headers_total > mid.headers_verified);
    Q512_REQUIRE(!mid.estimated);
    Q512_REQUIRE(late.p2p->IsInitialBlockDownload());
    Q512_REQUIRE(!late.p2p->ShouldLogAcceptedBlock(late.Height()));

    {
        Mempool mempool;
        RPCServer rpc(late.db, late.chain, late.chain_mutex, *late.p2p, mempool);
        const std::string info = rpc.HandleRequest("{\"method\":\"getblockchaininfo\"}");
        const std::string peers = rpc.HandleRequest("{\"method\":\"getpeerinfo\"}");
        const std::uint64_t info_total = JsonNumber(info, "headerstotal");
        const std::uint64_t peer_total = JsonNumber(peers, "headerstotal");
        std::cout << "getblockchaininfo headerstotal=" << info_total
                  << " getpeerinfo headerstotal=" << peer_total << '\n';
        Q512_REQUIRE(info_total >= kBlocks);
        Q512_REQUIRE(peer_total == info_total);
    }

    /* Release blocks: the late node catches up and is no longer in IBD. */
    late.hold_blocks = false;
    Q512_REQUIRE(WaitUntil([&]() { return late.Height() == kBlocks; }, std::chrono::seconds(600)));
    Q512_REQUIRE(!late.p2p->IsInitialBlockDownload());
    Q512_REQUIRE(late.p2p->ShouldLogAcceptedBlock(late.Height()));
    const P2PSyncProgress done = late.p2p->GetSyncProgress();
    Q512_REQUIRE(done.headers_total >= kBlocks);

    /* Threshold: exactly 10 behind still counts as caught up. */
    Q512_REQUIRE(SYNC_LOG_CATCHUP_THRESHOLD == 10);

    a.Close();
    late.Close();
    std::cout << "sync_log_progress_tests: ok\n";
    return 0;
}
