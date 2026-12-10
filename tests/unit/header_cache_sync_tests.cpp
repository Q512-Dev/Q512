#include "test_require.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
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


struct Node
{
    std::string path;
    NodeDB db;
    ChainState chain{MainnetParams()};
    std::mutex chain_mutex;
    std::unique_ptr<P2PServer> p2p;

    explicit Node(const std::string& p) : path(p)
    {
        std::filesystem::remove_all(path);
        Q512_REQUIRE(db.Open(path));
        Q512_REQUIRE(chain.InitializeGenesis(Genesis()));
        p2p = std::make_unique<P2PServer>(
            db, chain, chain_mutex,
            [this](const Block& block) {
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
        Q512_REQUIRE(AcceptAndPersistBlock(db, chain, block) ==
                     BlockProcessingResult::Accepted);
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

int main()
{
    const std::uint16_t base =
        static_cast<std::uint16_t>(42000 + (getpid() % 8000) * 2);
    const std::uint16_t port_a = base;
    const std::uint16_t port_b = static_cast<std::uint16_t>(base + 1);

    constexpr std::uint64_t kBlocks = 6;
    std::vector<Block> blocks{Genesis()};
    for (std::uint64_t h = 1; h <= kBlocks; ++h) blocks.push_back(Mine(blocks.back(), h));

    Node a("test-header-cache-a");
    Node b("test-header-cache-b");
    Node late("test-header-cache-late");
    for (std::uint64_t h = 1; h <= kBlocks; ++h) {
        a.Add(blocks[h]);
        b.Add(blocks[h]);
    }
    Q512_REQUIRE(a.p2p->Start(port_a));
    Q512_REQUIRE(b.p2p->Start(port_b));
    Q512_REQUIRE(late.p2p->Start(0));

    /* The late node has two peers that both know the whole chain. */
    Q512_REQUIRE(late.p2p->Connect("127.0.0.1", port_a));
    Q512_REQUIRE(late.p2p->Connect("127.0.0.1", port_b));
    Q512_REQUIRE(WaitUntil([&]() { return late.Height() == kBlocks; }, std::chrono::seconds(90)));

    const std::uint64_t checks = late.p2p->GetHeaderPowCheckCount();
    std::cout << "late node header PoW checks=" << checks
              << " chain length=" << kBlocks << '\n';
    /* Without the shared cache this would be up to 2x the chain length. */
    Q512_REQUIRE(checks == kBlocks);
    Q512_REQUIRE(checks >= 1);

    /* Forced drop of both peers, then re-sync: the node-wide cache survives,
       so re-requesting the same headers costs no new RandomX checks. */
    /* Add more blocks on both sources so the re-dialled peers really send
       headers again (a re-sync that finds nothing new would prove nothing). */
    Block previous = blocks.back();
    for (std::uint64_t h = kBlocks + 1; h <= kBlocks + 3; ++h) {
        previous = Mine(previous, h);
        a.Add(previous);
        b.Add(previous);
    }
    late.p2p->Stop();
    Q512_REQUIRE(late.p2p->Start(0));
    Q512_REQUIRE(late.p2p->Connect("127.0.0.1", port_a));
    Q512_REQUIRE(late.p2p->Connect("127.0.0.1", port_b));
    Q512_REQUIRE(WaitUntil([&]() { return late.Height() == kBlocks + 3; }, std::chrono::seconds(90)));
    const std::uint64_t checks_after = late.p2p->GetHeaderPowCheckCount();
    std::cout << "after drop + re-sync header PoW checks=" << checks_after
              << " (expected " << kBlocks + 3 << ")\n";
    /* Only the 3 new headers were hashed; the 6 old ones came from the cache. */
    Q512_REQUIRE(checks_after == kBlocks + 3);

    /* Progress fields (additive) are present in getblockchaininfo. */
    {
        Mempool mempool;
        RPCServer rpc(late.db, late.chain, late.chain_mutex, *late.p2p, mempool);
        const std::string info = rpc.HandleRequest("{\"method\":\"getblockchaininfo\"}");
        for (const char* field : {"\"chain\":", "\"blocks\":", "\"height\":", "\"bestblockhash\":",
                                  "\"syncpeers\":", "\"syncstatus\":",
                                  "\"syncstage\":", "\"headersverified\":", "\"headerstotal\":",
                                  "\"headerstotalestimated\":", "\"headerpowchecks\":"}) {
            if (info.find(field) == std::string::npos) {
                std::cerr << "missing field " << field << " in " << info << '\n';
                Q512_REQUIRE(false);
            }
        }
        const std::string peers = rpc.HandleRequest("{\"method\":\"getpeerinfo\"}");
        for (const char* field : {"\"addr\":", "\"startheight\":", "\"lastrecv\":",
                                  "\"syncstage\":", "\"headersverified\":"}) {
            if (peers.find(field) == std::string::npos) {
                std::cerr << "missing field " << field << " in " << peers << '\n';
                Q512_REQUIRE(false);
            }
        }
        const P2PSyncProgress progress = late.p2p->GetSyncProgress();
        Q512_REQUIRE(progress.headers_verified >= kBlocks);
    }

    a.Close();
    b.Close();
    late.Close();
    std::cout << "header_cache_sync_tests: ok\n";
    return 0;
}
