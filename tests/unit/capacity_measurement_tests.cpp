#include "test_require.hpp"
#include "compat/net.hpp"

#include "chain/block.hpp"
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
#include "node/sync.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

namespace {

using namespace q512;
using Clock = std::chrono::steady_clock;

constexpr std::uint64_t FINAL_HEIGHT = 1000;
constexpr std::size_t COINBASE_OUTPUTS = 8;
constexpr std::size_t FUNDING_OUTPUTS = 129;
constexpr std::size_t MEMPOOL_CAPACITY = 128;

struct CheckpointMeasurement
{
    std::uint64_t height{0};
    std::uint64_t acceptance_ms{0};
    std::uint64_t recovery_ms{0};
    std::size_t utxos{0};
    std::size_t block_indexes{0};
    std::size_t rss_kib{0};
};

std::uint64_t Milliseconds(Clock::duration duration)
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(duration).count());
}

std::size_t ResidentKiB()
{
#ifdef _WIN32
    // Resident-size reporting reads /proc/self/statm; not available here.
    return 0;
#else
    std::ifstream statm("/proc/self/statm");
    std::size_t pages = 0;
    std::size_t resident = 0;
    if (!(statm >> pages >> resident)) {
        return 0;
    }
    const long page_size = sysconf(_SC_PAGESIZE);
    return page_size > 0
        ? resident * static_cast<std::size_t>(page_size) / 1024
        : 0;
#endif
}

Bytes OwnerScript(const KeyPair& keypair)
{
    const Hash256 commitment = OwnerCommitment(keypair.public_key);
    return Bytes(commitment.begin(), commitment.end());
}

void Mine(Block& block)
{
    for (std::uint64_t nonce = 0; ; ++nonce) {
        block.header.nonce = nonce;
        if (CheckProofOfWork(block.header)) {
            return;
        }
        Q512_REQUIRE(nonce != std::numeric_limits<std::uint64_t>::max());
    }
}

std::vector<Amount> SplitAmount(Amount amount, std::size_t count)
{
    Q512_REQUIRE(count > 0);
    std::vector<Amount> values(count, amount / static_cast<Amount>(count));
    values.front() += amount % static_cast<Amount>(count);
    return values;
}

Block NextBlock(
    ChainState& chain,
    const Bytes& owner,
    std::uint64_t timestamp,
    std::size_t output_count,
    std::vector<Amount>* values = nullptr)
{
    NextBlockSnapshot snapshot;
    Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot));
    CoinbaseOnlyBlockTemplate block_template;
    Q512_REQUIRE(AssembleCoinbaseOnlyBlockTemplate(
        snapshot, owner, timestamp, block_template));

    Block block = std::move(block_template.block);
    const std::vector<Amount> split = SplitAmount(
        block.transactions.front().outputs.front().value, output_count);
    block.transactions.front().outputs.clear();
    for (const Amount value : split) {
        block.transactions.front().outputs.push_back({value, owner});
    }
    block.header.merkle_root = ComputeMerkleRoot(block.transactions);
    Mine(block);
    if (values != nullptr) {
        *values = split;
    }
    return block;
}

Transaction Spend(
    const OutPoint& previous,
    Amount value,
    std::uint64_t fee,
    const KeyPair& keypair,
    const Bytes& owner)
{
    Q512_REQUIRE(value >= static_cast<Amount>(fee));
    Transaction transaction;
    transaction.inputs.push_back({previous, 0xffffffff});
    transaction.outputs.push_back(
        {value - static_cast<Amount>(fee), owner});
    transaction.fee = fee;
    transaction.public_key = keypair.public_key;
    Q512_REQUIRE(SignTransaction(transaction, keypair.secret_key));
    return transaction;
}

} // namespace

int main()
{
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("q512-capacity-" + std::to_string(q512::net::TestProcessId()));
    std::error_code error;
    std::filesystem::remove_all(path, error);

    NodeDB db;
    Q512_REQUIRE(db.Open(path.string()));
    ChainState chain(MainnetParams());
    const Block genesis = BuildGenesisBlock(chain.Params());
    Q512_REQUIRE(chain.InitializeGenesis(genesis));
    Bytes genesis_undo;
    Q512_REQUIRE(chain.GetUndoData(chain.Params().genesis_hash, genesis_undo));
    Q512_REQUIRE(db.PutBlockUndoAndTip(
        chain.Params().genesis_hash, SerializeBlock(genesis), genesis_undo));

    const KeyPair keypair = GenerateKeyPair();
    Q512_REQUIRE(!keypair.public_key.empty());
    Q512_REQUIRE(!keypair.secret_key.empty());
    const Bytes owner = OwnerScript(keypair);

    Block previous = genesis;
    Block funding_block;
    std::vector<Amount> funding_values;
    std::vector<Block> recent_blocks;
    std::vector<CheckpointMeasurement> measurements;
    const std::array<std::uint64_t, 3> checkpoints{100, 500, 1000};
    std::size_t checkpoint_index = 0;
    Clock::duration segment_acceptance{};

    for (std::uint64_t height = 1; height <= FINAL_HEIGHT; ++height) {
        const std::size_t outputs = height == 1
            ? FUNDING_OUTPUTS
            : COINBASE_OUTPUTS;
        Block block = NextBlock(
            chain,
            owner,
            previous.header.timestamp + chain.Params().target_spacing,
            outputs,
            height == 1 ? &funding_values : nullptr);
        const auto acceptance_started = Clock::now();
        Q512_REQUIRE(AcceptAndPersistBlock(db, chain, block) ==
            BlockProcessingResult::Accepted);
        segment_acceptance += Clock::now() - acceptance_started;
        Q512_REQUIRE(chain.Height() == height);
        Q512_REQUIRE(chain.Tip() == BlockHashOf(block));
        if (height == 1) {
            funding_block = block;
        }
        previous = block;
        recent_blocks.push_back(std::move(block));
        if (recent_blocks.size() > MAX_BLOCKS_PER_BATCH) {
            recent_blocks.erase(recent_blocks.begin());
        }

        if (checkpoint_index < checkpoints.size() &&
            height == checkpoints[checkpoint_index]) {
            const BlockHash tip = chain.Tip();
            ChainState recovered(chain.Params());
            const auto recovery_started = Clock::now();
            Q512_REQUIRE(RecoverPersistedChain(
                db, chain.Params(), tip, recovered));
            const auto recovery_finished = Clock::now();
            Q512_REQUIRE(recovered.Height() == chain.Height());
            Q512_REQUIRE(recovered.Tip() == tip);
            Q512_REQUIRE(recovered.ActiveUtxoCount() ==
                chain.ActiveUtxoCount());
            Q512_REQUIRE(recovered.BlockIndexCount() ==
                chain.BlockIndexCount());
            measurements.push_back({
                height,
                Milliseconds(segment_acceptance),
                Milliseconds(recovery_finished - recovery_started),
                chain.ActiveUtxoCount(),
                chain.BlockIndexCount(),
                ResidentKiB()});
            const CheckpointMeasurement& measurement = measurements.back();
            std::cout << "checkpoint_height=" << measurement.height
                      << " acceptance_ms=" << measurement.acceptance_ms
                      << " recovery_ms=" << measurement.recovery_ms
                      << " utxos=" << measurement.utxos
                      << " block_indexes=" << measurement.block_indexes
                      << " rss_kib=" << measurement.rss_kib << std::endl;
            segment_acceptance = {};
            ++checkpoint_index;
        }
    }

    const std::size_t expected_utxos =
        genesis.transactions.front().outputs.size() + FUNDING_OUTPUTS +
        (FINAL_HEIGHT - 1) * COINBASE_OUTPUTS;
    Q512_REQUIRE(chain.ActiveUtxoCount() == expected_utxos);
    Q512_REQUIRE(chain.BlockIndexCount() == FINAL_HEIGHT + 1);
    Q512_REQUIRE(chain.UndoEntryCount() == expected_utxos);

    Bytes batch_payload;
    Q512_REQUIRE(recent_blocks.size() == MAX_BLOCKS_PER_BATCH);
    Q512_REQUIRE(SerializeBlockBatch(recent_blocks, batch_payload));
    Q512_REQUIRE(batch_payload.size() <= P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE);
    std::vector<Block> decoded_batch;
    Q512_REQUIRE(DeserializeBlockBatch(batch_payload, decoded_batch));
    Q512_REQUIRE(decoded_batch.size() == MAX_BLOCKS_PER_BATCH);
    std::vector<Block> oversized_batch = recent_blocks;
    oversized_batch.push_back(recent_blocks.back());
    Q512_REQUIRE(!SerializeBlockBatch(oversized_batch, batch_payload));

    const TxId funding_txid =
        TransactionId(funding_block.transactions.front());
    std::vector<Transaction> spends;
    spends.reserve(FUNDING_OUTPUTS);
    for (std::size_t i = 0; i < FUNDING_OUTPUTS; ++i) {
        OutPoint previous_output;
        previous_output.txid = funding_txid;
        previous_output.index = static_cast<std::uint32_t>(i);
        spends.push_back(Spend(
            previous_output,
            funding_values[i],
            static_cast<std::uint64_t>(1000 + i),
            keypair,
            owner));
    }

    std::mutex chain_mutex;
    Mempool mempool(MempoolLimits{
        MEMPOOL_CAPACITY, 64 * 1024 * 1024, 256 * 1024});
    const auto mempool_started = Clock::now();
    for (std::size_t i = 0; i < MEMPOOL_CAPACITY; ++i) {
        Q512_REQUIRE(mempool.Admit(
            spends[i], chain, chain_mutex) == MempoolAdmissionResult::Accepted);
    }
    const auto mempool_finished = Clock::now();
    const std::size_t mempool_bytes = mempool.TotalBytes();
    Q512_REQUIRE(mempool.Count() == MEMPOOL_CAPACITY);
    Q512_REQUIRE(mempool.Admit(
        spends.front(), chain, chain_mutex) == MempoolAdmissionResult::Duplicate);
    Q512_REQUIRE(mempool.Count() == MEMPOOL_CAPACITY);
    Q512_REQUIRE(mempool.Admit(
        spends.back(), chain, chain_mutex) ==
        MempoolAdmissionResult::MempoolCountFull);
    Q512_REQUIRE(mempool.Count() == MEMPOOL_CAPACITY);

    const std::size_t transaction_size = SerializeTransaction(spends[0]).size();
    Mempool byte_limited(MempoolLimits{
        2, transaction_size, 256 * 1024});
    Q512_REQUIRE(byte_limited.Admit(
        spends[0], chain, chain_mutex) == MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(byte_limited.Admit(
        spends[1], chain, chain_mutex) == MempoolAdmissionResult::MempoolBytesFull);
    Mempool transaction_limited(MempoolLimits{
        2, 64 * 1024 * 1024, transaction_size - 1});
    Q512_REQUIRE(transaction_limited.Admit(
        spends[0], chain, chain_mutex) ==
        MempoolAdmissionResult::TransactionTooLarge);

    NextBlockSnapshot snapshot;
    std::vector<MempoolEntry> entries;
    const auto snapshot_started = Clock::now();
    {
        std::lock_guard<std::mutex> lock(chain_mutex);
        Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot));
        Q512_REQUIRE(mempool.GetTemplateSnapshot(chain, entries));
    }
    const auto snapshot_finished = Clock::now();
    Q512_REQUIRE(entries.size() == MEMPOOL_CAPACITY);
    CoinbaseOnlyBlockTemplate block_template;
    const auto template_started = Clock::now();
    Q512_REQUIRE(BuildMempoolAwareBlockTemplate(
        snapshot,
        owner,
        snapshot.minimum_timestamp,
        std::move(entries),
        block_template));
    const auto template_finished = Clock::now();
    Q512_REQUIRE(block_template.selected_transactions.size() ==
        MEMPOOL_CAPACITY);
    Q512_REQUIRE(block_template.block.transactions.size() ==
        MEMPOOL_CAPACITY + 1);
    Q512_REQUIRE(SerializeBlock(block_template.block).size() <= MAX_BLOCK_SIZE);
    Q512_REQUIRE(block_template.block.transactions.size() <=
        MAX_BLOCK_TRANSACTIONS);

    std::cout << "mempool_count=" << mempool.Count()
              << " mempool_bytes=" << mempool_bytes
              << " mempool_admission_ms="
              << Milliseconds(mempool_finished - mempool_started)
              << " template_snapshot_ms="
              << Milliseconds(snapshot_finished - snapshot_started)
              << " template_transactions="
              << block_template.selected_transactions.size()
              << " template_bytes="
              << SerializeBlock(block_template.block).size()
              << " template_ms="
              << Milliseconds(template_finished - template_started)
              << " p2p_batch_blocks=" << decoded_batch.size()
              << '\n';

    db.Close();
    std::filesystem::remove_all(path, error);
    return 0;
}
