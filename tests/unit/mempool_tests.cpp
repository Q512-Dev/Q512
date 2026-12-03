#include "test_require.hpp"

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

#include <atomic>
#include <barrier>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

using namespace q512;

void Mine(Block& block)
{
    for (std::uint64_t nonce = 0; ; ++nonce) {
        block.header.nonce = nonce;
        if (CheckProofOfWork(block.header)) return;
        Q512_REQUIRE(nonce != std::numeric_limits<std::uint64_t>::max());
    }
}

Bytes OwnerScript(const KeyPair& keypair)
{
    const Hash256 owner = OwnerCommitment(keypair.public_key);
    return Bytes(owner.begin(), owner.end());
}

Transaction Spend(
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
    TxOutput output;
    output.value = input_value - fee;
    output.script = OwnerScript(keypair);
    transaction.outputs.push_back(std::move(output));
    transaction.fee = static_cast<std::uint64_t>(fee);
    transaction.public_key = keypair.public_key;
    Q512_REQUIRE(SignTransaction(transaction, keypair.secret_key));
    return transaction;
}

Block Candidate(
    const NextBlockSnapshot& snapshot,
    const Bytes& owner,
    std::uint64_t timestamp,
    const std::vector<Transaction>& transactions)
{
    CoinbaseOnlyBlockTemplate block_template;
    Q512_REQUIRE(AssembleCoinbaseOnlyBlockTemplate(
        snapshot, owner, timestamp, block_template));
    Block block = std::move(block_template.block);
    block.transactions.insert(
        block.transactions.end(), transactions.begin(), transactions.end());
    block.header.merkle_root = ComputeMerkleRoot(block.transactions);
    Mine(block);
    return block;
}

Block CandidateOnParent(
    NextBlockSnapshot snapshot,
    const BlockHash& parent,
    const Bytes& owner,
    std::uint64_t timestamp,
    const std::vector<Transaction>& transactions)
{
    snapshot.tip_hash = parent;
    return Candidate(snapshot, owner, timestamp, transactions);
}

/* df3b970: equal work prefers the lexicographically lower block hash.
 * Remine a same-height side block until it cannot evict the incumbent. */
Block SideBlockLosingEqualWorkTie(
    const NextBlockSnapshot& snapshot,
    const BlockHash& parent,
    const Bytes& owner,
    std::uint64_t timestamp,
    const std::vector<Transaction>& transactions,
    const BlockHash& incumbent_hash)
{
    for (std::uint64_t offset = 0; offset < 10000; ++offset) {
        const Block block = CandidateOnParent(
            snapshot, parent, owner, timestamp + offset, transactions);
        if (!(BlockHashOf(block) < incumbent_hash)) {
            return block;
        }
    }
    Q512_REQUIRE(false);
    return Block{};
}

struct Fixture
{
    std::string path;
    KeyPair keypair;
    Bytes owner;
    NodeDB db;
    ChainState chain{MainnetParams()};
    std::mutex chain_mutex;
    Block funding_block;
    Block last_block;
    std::vector<Amount> funding_values;

    Fixture()
        : path("/tmp/q512-mempool-" +
               std::to_string(static_cast<long long>(getpid())))
    {
        std::filesystem::remove_all(path);
        keypair = GenerateKeyPair();
        Q512_REQUIRE(!keypair.public_key.empty());
        Q512_REQUIRE(!keypair.secret_key.empty());
        owner = OwnerScript(keypair);

        Q512_REQUIRE(db.Open(path));
        const Block genesis = BuildGenesisBlock(chain.Params());
        Q512_REQUIRE(chain.InitializeGenesis(genesis));
        Bytes undo;
        Q512_REQUIRE(chain.GetUndoData(chain.Params().genesis_hash, undo));
        Q512_REQUIRE(db.PutBlockUndoAndTip(
            chain.Params().genesis_hash, SerializeBlock(genesis), undo));
        last_block = genesis;

        for (std::uint64_t height = 1; height <= COINBASE_MATURITY; ++height) {
            NextBlockSnapshot snapshot;
            Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot));
            Block block = Candidate(
                snapshot,
                owner,
                last_block.header.timestamp + chain.Params().target_spacing,
                {});

            if (height == 1) {
                const Amount subsidy = BlockSubsidy(height, chain.Params());
                const Amount share = subsidy / 12;
                funding_values.assign(12, share);
                funding_values.front() = subsidy - 11 * share;
                block.transactions.front().outputs.clear();
                for (const Amount value : funding_values) {
                    TxOutput output;
                    output.value = value;
                    output.script = owner;
                    block.transactions.front().outputs.push_back(
                        std::move(output));
                }
                block.header.merkle_root = ComputeMerkleRoot(block.transactions);
                Mine(block);
                funding_block = block;
            }

            Q512_REQUIRE(AcceptAndPersistBlock(db, chain, block) ==
                BlockProcessingResult::Accepted);
            last_block = std::move(block);
        }
        Q512_REQUIRE(chain.Height() == COINBASE_MATURITY);
    }

    ~Fixture()
    {
        db.Close();
        std::filesystem::remove_all(path);
    }

    OutPoint Funding(std::uint32_t index) const
    {
        OutPoint point;
        point.txid = TransactionId(funding_block.transactions.front());
        point.index = index;
        return point;
    }

    OutPoint ImmatureFunding() const
    {
        OutPoint point;
        point.txid = TransactionId(last_block.transactions.front());
        point.index = 0;
        return point;
    }

    NextBlockSnapshot Snapshot()
    {
        std::lock_guard<std::mutex> lock(chain_mutex);
        NextBlockSnapshot snapshot;
        Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot));
        return snapshot;
    }

    Block NextBlock(const std::vector<Transaction>& transactions)
    {
        const NextBlockSnapshot snapshot = Snapshot();
        return Candidate(
            snapshot,
            owner,
            last_block.header.timestamp + chain.Params().target_spacing,
            transactions);
    }

    BlockProcessingResult Accept(Mempool& mempool, const Block& block)
    {
        std::lock_guard<std::mutex> lock(chain_mutex);
        const BlockProcessingResult result =
            AcceptAndPersistBlock(db, chain, mempool, block);
        if (result == BlockProcessingResult::Accepted &&
            chain.Tip() == BlockHashOf(block)) {
            last_block = block;
        }
        return result;
    }
};

void TestAdmissionAndPolicy(Fixture& fixture)
{
    const Transaction valid = Spend(
        fixture.Funding(0), fixture.funding_values[0], 100, fixture.keypair);
    const TxId valid_id = TransactionId(valid);
    const std::size_t valid_size = SerializeTransaction(valid).size();

    Mempool mempool;
    Q512_REQUIRE(mempool.Admit(valid, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(mempool.Contains(valid_id));
    Q512_REQUIRE(mempool.Count() == 1);
    Q512_REQUIRE(mempool.TotalBytes() == valid_size);
    MempoolEntry entry;
    Q512_REQUIRE(mempool.Get(valid_id, entry));
    Q512_REQUIRE(entry.txid == valid_id);
    Q512_REQUIRE(entry.fee == 100);
    Q512_REQUIRE(entry.serialized_size == valid_size);
    Q512_REQUIRE(SerializeTransaction(entry.transaction) ==
        SerializeTransaction(valid));

    Q512_REQUIRE(mempool.Admit(valid, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Duplicate);

    const Transaction conflict = Spend(
        fixture.Funding(0), fixture.funding_values[0], 101, fixture.keypair);
    Q512_REQUIRE(mempool.Admit(conflict, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Conflict);
    Q512_REQUIRE(mempool.Count() == 1);
    Q512_REQUIRE(mempool.TotalBytes() == valid_size);

    Transaction duplicate_inputs = valid;
    duplicate_inputs.inputs.push_back(duplicate_inputs.inputs.front());
    Q512_REQUIRE(SignTransaction(
        duplicate_inputs, fixture.keypair.secret_key));
    Q512_REQUIRE(mempool.Admit(
        duplicate_inputs, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Invalid);

    OutPoint missing;
    missing.txid.fill(0xa5);
    missing.index = 7;
    const Transaction missing_input = Spend(missing, 1000, 1, fixture.keypair);
    Q512_REQUIRE(mempool.Admit(
        missing_input, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Invalid);

    Transaction invalid_signature = Spend(
        fixture.Funding(1), fixture.funding_values[1], 1, fixture.keypair);
    invalid_signature.signature.front() ^= 1;
    Q512_REQUIRE(mempool.Admit(
        invalid_signature, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Invalid);

    Q512_REQUIRE(mempool.Admit(
        fixture.funding_block.transactions.front(),
        fixture.chain,
        fixture.chain_mutex) == MempoolAdmissionResult::Coinbase);

    const Transaction immature = Spend(
        fixture.ImmatureFunding(),
        fixture.last_block.transactions.front().outputs.front().value,
        1,
        fixture.keypair);
    Q512_REQUIRE(mempool.Admit(
        immature, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Invalid);

    Transaction excessive_output = Spend(
        fixture.Funding(1), fixture.funding_values[1], 1, fixture.keypair);
    excessive_output.outputs.front().value = MAX_MONEY + 1;
    Q512_REQUIRE(SignTransaction(
        excessive_output, fixture.keypair.secret_key));
    Q512_REQUIRE(mempool.Admit(
        excessive_output, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Invalid);

    Transaction overspend = Spend(
        fixture.Funding(1), fixture.funding_values[1], 0, fixture.keypair);
    overspend.outputs.front().value = fixture.funding_values[1] + 1;
    Q512_REQUIRE(SignTransaction(overspend, fixture.keypair.secret_key));
    Q512_REQUIRE(mempool.Admit(
        overspend, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Invalid);

    Mempool too_small(MempoolLimits{10, 1'000'000, valid_size - 1});
    Q512_REQUIRE(too_small.Admit(
        valid, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::TransactionTooLarge);

    const Transaction second = Spend(
        fixture.Funding(1), fixture.funding_values[1], 10, fixture.keypair);
    Mempool count_limited(MempoolLimits{1, 1'000'000, 1'000'000});
    Q512_REQUIRE(count_limited.Admit(
        valid, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(count_limited.Admit(
        second, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::MempoolCountFull);

    const std::size_t second_size = SerializeTransaction(second).size();
    Mempool byte_limited(MempoolLimits{
        10, valid_size + second_size - 1, 1'000'000});
    Q512_REQUIRE(byte_limited.Admit(
        valid, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(byte_limited.Admit(
        second, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::MempoolBytesFull);
    Q512_REQUIRE(byte_limited.Count() == 1);
    Q512_REQUIRE(byte_limited.TotalBytes() == valid_size);

    Q512_REQUIRE(mempool.Remove(valid_id));
    Q512_REQUIRE(!mempool.Remove(valid_id));
    Q512_REQUIRE(mempool.Count() == 0);
    Q512_REQUIRE(mempool.TotalBytes() == 0);
    Q512_REQUIRE(mempool.Admit(
        conflict, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);
}

void TestConcurrentOperations(Fixture& fixture)
{
    const Transaction first = Spend(
        fixture.Funding(0), fixture.funding_values[0], 200, fixture.keypair);
    const Transaction second = Spend(
        fixture.Funding(1), fixture.funding_values[1], 201, fixture.keypair);
    const TxId first_id = TransactionId(first);
    const TxId second_id = TransactionId(second);
    Mempool mempool;
    std::barrier start(3);

    std::thread first_worker([&]() {
        start.arrive_and_wait();
        for (int i = 0; i < 12; ++i) {
            static_cast<void>(mempool.Admit(
                first, fixture.chain, fixture.chain_mutex));
            static_cast<void>(mempool.Contains(first_id));
            static_cast<void>(mempool.Remove(first_id));
        }
    });
    std::thread second_worker([&]() {
        start.arrive_and_wait();
        for (int i = 0; i < 12; ++i) {
            static_cast<void>(mempool.Admit(
                second, fixture.chain, fixture.chain_mutex));
            MempoolEntry entry;
            static_cast<void>(mempool.Get(second_id, entry));
            static_cast<void>(mempool.Remove(second_id));
        }
    });

    start.arrive_and_wait();
    for (int i = 0; i < 100; ++i) {
        Q512_REQUIRE(mempool.Count() <= 2);
        static_cast<void>(mempool.TotalBytes());
    }
    first_worker.join();
    second_worker.join();
    static_cast<void>(mempool.Remove(first_id));
    static_cast<void>(mempool.Remove(second_id));
    Q512_REQUIRE(mempool.Count() == 0);
    Q512_REQUIRE(mempool.TotalBytes() == 0);
}

void TestReorgReconciliation(Fixture& fixture)
{
    const Transaction reinserted = Spend(
        fixture.Funding(4), fixture.funding_values[4], 104, fixture.keypair);
    const Transaction parent = Spend(
        fixture.Funding(5), fixture.funding_values[5], 105, fixture.keypair);
    const Transaction invalidated_disconnected = Spend(
        fixture.Funding(6), fixture.funding_values[6], 106, fixture.keypair);
    const Transaction count_candidate = Spend(
        fixture.Funding(9), fixture.funding_values[9], 109, fixture.keypair);
    const Transaction byte_candidate = Spend(
        fixture.Funding(10), fixture.funding_values[10], 110, fixture.keypair);
    const Transaction old_anchor = Spend(
        fixture.Funding(11), fixture.funding_values[11], 111, fixture.keypair);

    const OutPoint parent_output{TransactionId(parent), 0};
    const Transaction dependent = Spend(
        parent_output, parent.outputs.front().value, 1, fixture.keypair);

    const Transaction new_branch_conflict = Spend(
        fixture.Funding(6), fixture.funding_values[6], 206, fixture.keypair);
    const Transaction new_branch_pool_conflict = Spend(
        fixture.Funding(7), fixture.funding_values[7], 207, fixture.keypair);
    const Transaction existing_invalidated = Spend(
        fixture.Funding(7), fixture.funding_values[7], 208, fixture.keypair);
    const Transaction existing_survivor = Spend(
        fixture.Funding(8), fixture.funding_values[8], 108, fixture.keypair);
    const OutPoint anchor_output{TransactionId(old_anchor), 0};
    const Transaction existing_orphan = Spend(
        anchor_output, old_anchor.outputs.front().value, 1, fixture.keypair);

    Mempool mempool;
    const std::vector<Transaction> old_transactions{
        reinserted,
        parent,
        invalidated_disconnected,
        count_candidate,
        byte_candidate,
        old_anchor
    };
    for (const Transaction& transaction : old_transactions) {
        Q512_REQUIRE(mempool.Admit(
            transaction, fixture.chain, fixture.chain_mutex) ==
            MempoolAdmissionResult::Accepted);
    }

    const NextBlockSnapshot base = fixture.Snapshot();
    const std::uint64_t first_timestamp =
        fixture.last_block.header.timestamp + fixture.chain.Params().target_spacing;
    const Block old_first = Candidate(
        base, fixture.owner, first_timestamp, old_transactions);
    const Block new_first = Candidate(
        base,
        fixture.owner,
        first_timestamp,
        {new_branch_conflict, new_branch_pool_conflict});

    Q512_REQUIRE(fixture.Accept(mempool, old_first) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(mempool.Count() == 0);

    Q512_REQUIRE(mempool.Admit(
        dependent, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);
    const NextBlockSnapshot second_snapshot = fixture.Snapshot();
    const std::uint64_t second_timestamp =
        old_first.header.timestamp + fixture.chain.Params().target_spacing;
    const Block old_second = Candidate(
        second_snapshot, fixture.owner, second_timestamp, {dependent});
    /* new_second is the same height as old_second, so the hash tie-break
     * would sometimes reorg if it is left as the first mined candidate. */
    const Block new_second = SideBlockLosingEqualWorkTie(
        second_snapshot,
        BlockHashOf(new_first),
        fixture.owner,
        second_timestamp,
        {},
        BlockHashOf(old_second));
    Q512_REQUIRE(fixture.Accept(mempool, old_second) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(mempool.Count() == 0);

    Q512_REQUIRE(mempool.Admit(
        existing_invalidated, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(mempool.Admit(
        existing_survivor, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(mempool.Admit(
        existing_orphan, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);

    const std::size_t side_count = mempool.Count();
    const std::size_t side_bytes = mempool.TotalBytes();
    Q512_REQUIRE(fixture.Accept(mempool, new_first) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(fixture.chain.Tip() == BlockHashOf(old_second));
    Q512_REQUIRE(mempool.Count() == side_count);
    Q512_REQUIRE(mempool.TotalBytes() == side_bytes);
    Q512_REQUIRE(fixture.Accept(mempool, new_second) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(fixture.chain.Tip() == BlockHashOf(old_second));
    Q512_REQUIRE(mempool.Count() == side_count);
    Q512_REQUIRE(mempool.TotalBytes() == side_bytes);

    const NextBlockSnapshot third_snapshot = fixture.Snapshot();
    const Block new_third = CandidateOnParent(
        third_snapshot,
        BlockHashOf(new_second),
        fixture.owner,
        old_second.header.timestamp + fixture.chain.Params().target_spacing,
        {});

    fixture.db.Close();
    {
        std::lock_guard<std::mutex> lock(fixture.chain_mutex);
        Q512_REQUIRE(AcceptAndPersistBlock(
            fixture.db, fixture.chain, mempool, new_third) ==
            BlockProcessingResult::PersistenceFailed);
    }
    Q512_REQUIRE(fixture.chain.Tip() == BlockHashOf(old_second));
    Q512_REQUIRE(mempool.Count() == side_count);
    Q512_REQUIRE(mempool.TotalBytes() == side_bytes);
    Q512_REQUIRE(fixture.db.Open(fixture.path));

    Q512_REQUIRE(fixture.Accept(mempool, new_third) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(fixture.chain.Tip() == BlockHashOf(new_third));

    const std::vector<Transaction> expected{
        existing_survivor,
        reinserted,
        parent,
        count_candidate,
        byte_candidate,
        old_anchor
    };
    std::size_t expected_bytes = 0;
    for (const Transaction& transaction : expected) {
        Q512_REQUIRE(mempool.Contains(TransactionId(transaction)));
        expected_bytes += SerializeTransaction(transaction).size();
    }
    Q512_REQUIRE(mempool.Count() == expected.size());
    Q512_REQUIRE(mempool.TotalBytes() == expected_bytes);
    Q512_REQUIRE(!mempool.Contains(TransactionId(invalidated_disconnected)));
    Q512_REQUIRE(!mempool.Contains(TransactionId(existing_invalidated)));
    Q512_REQUIRE(!mempool.Contains(TransactionId(existing_orphan)));
    Q512_REQUIRE(!mempool.Contains(TransactionId(dependent)));
    Q512_REQUIRE(!mempool.Contains(TransactionId(new_branch_conflict)));
    Q512_REQUIRE(!mempool.Contains(TransactionId(new_branch_pool_conflict)));
    Q512_REQUIRE(!mempool.Contains(
        TransactionId(old_first.transactions.front())));
    Q512_REQUIRE(!mempool.Contains(
        TransactionId(old_second.transactions.front())));

    const std::vector<Block> disconnected{old_first, old_second};
    const std::vector<Block> connected{new_first, new_second, new_third};
    {
        std::lock_guard<std::mutex> lock(fixture.chain_mutex);
        Q512_REQUIRE(mempool.ReconcileAfterReorg(
            fixture.chain, disconnected, connected));
    }
    Q512_REQUIRE(mempool.Count() == expected.size());
    Q512_REQUIRE(mempool.TotalBytes() == expected_bytes);

    const std::size_t first_size = SerializeTransaction(reinserted).size();
    Mempool count_limited(MempoolLimits{1, 1'000'000, 1'000'000});
    Mempool byte_limited(MempoolLimits{10, first_size, 1'000'000});
    {
        std::lock_guard<std::mutex> lock(fixture.chain_mutex);
        Q512_REQUIRE(count_limited.ReconcileAfterReorg(
            fixture.chain, disconnected, connected));
        Q512_REQUIRE(byte_limited.ReconcileAfterReorg(
            fixture.chain, disconnected, connected));
    }
    Q512_REQUIRE(count_limited.Count() == 1);
    Q512_REQUIRE(count_limited.Contains(TransactionId(reinserted)));
    Q512_REQUIRE(count_limited.TotalBytes() == first_size);
    Q512_REQUIRE(byte_limited.Count() == 1);
    Q512_REQUIRE(byte_limited.Contains(TransactionId(reinserted)));
    Q512_REQUIRE(byte_limited.TotalBytes() == first_size);

    Q512_REQUIRE(mempool.Remove(TransactionId(reinserted)));
    const Transaction replacement = Spend(
        fixture.Funding(4), fixture.funding_values[4], 304, fixture.keypair);
    Q512_REQUIRE(mempool.Admit(
        replacement, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(mempool.Count() == expected.size());
}

void TestBlockRemovalAndChainRace(Fixture& fixture)
{
    const Transaction included = Spend(
        fixture.Funding(0), fixture.funding_values[0], 10, fixture.keypair);
    const Transaction mempool_conflict = Spend(
        fixture.Funding(1), fixture.funding_values[1], 20, fixture.keypair);
    const Transaction block_conflict = Spend(
        fixture.Funding(1), fixture.funding_values[1], 21, fixture.keypair);
    const Transaction side_transaction = Spend(
        fixture.Funding(2), fixture.funding_values[2], 30, fixture.keypair);

    Mempool mempool;
    Q512_REQUIRE(mempool.Admit(
        included, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(mempool.Admit(
        mempool_conflict, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(mempool.Admit(
        side_transaction, fixture.chain, fixture.chain_mutex) ==
        MempoolAdmissionResult::Accepted);

    const NextBlockSnapshot shared_parent = fixture.Snapshot();
    const std::uint64_t timestamp =
        fixture.last_block.header.timestamp + fixture.chain.Params().target_spacing;
    Block active = Candidate(
        shared_parent, fixture.owner, timestamp, {included, block_conflict});
    Bytes alternate_owner = fixture.owner;
    alternate_owner.front() ^= 1;
    /* Same parent and bits as active: remine until the lower-hash
     * tie-break leaves the already-accepted active tip in place. */
    Block side = SideBlockLosingEqualWorkTie(
        shared_parent,
        shared_parent.tip_hash,
        alternate_owner,
        timestamp,
        {side_transaction},
        BlockHashOf(active));

    const std::size_t before_failed_persistence = mempool.Count();
    const std::uint64_t height_before_failed_persistence = fixture.chain.Height();
    fixture.db.Close();
    {
        std::lock_guard<std::mutex> lock(fixture.chain_mutex);
        Q512_REQUIRE(AcceptAndPersistBlock(
            fixture.db, fixture.chain, mempool, active) ==
            BlockProcessingResult::PersistenceFailed);
    }
    Q512_REQUIRE(fixture.chain.Height() == height_before_failed_persistence);
    Q512_REQUIRE(mempool.Count() == before_failed_persistence);
    Q512_REQUIRE(mempool.Contains(TransactionId(included)));
    Q512_REQUIRE(mempool.Contains(TransactionId(mempool_conflict)));
    Q512_REQUIRE(mempool.Contains(TransactionId(side_transaction)));
    Q512_REQUIRE(fixture.db.Open(fixture.path));

    Q512_REQUIRE(fixture.Accept(mempool, active) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(!mempool.Contains(TransactionId(included)));
    Q512_REQUIRE(!mempool.Contains(TransactionId(mempool_conflict)));
    Q512_REQUIRE(mempool.Contains(TransactionId(side_transaction)));
    Q512_REQUIRE(mempool.Count() == 1);

    Q512_REQUIRE(fixture.Accept(mempool, side) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(fixture.chain.Tip() == BlockHashOf(active));
    Q512_REQUIRE(mempool.Contains(TransactionId(side_transaction)));
    Q512_REQUIRE(mempool.Count() == 1);

    const Transaction raced = Spend(
        fixture.Funding(3), fixture.funding_values[3], 40, fixture.keypair);
    const Transaction chain_winner = Spend(
        fixture.Funding(3), fixture.funding_values[3], 41, fixture.keypair);
    Block next = fixture.NextBlock({chain_winner});
    std::barrier started(2);
    std::atomic<MempoolAdmissionResult> race_result{
        MempoolAdmissionResult::InternalFailure};

    fixture.chain_mutex.lock();
    std::thread admission([&]() {
        started.arrive_and_wait();
        race_result.store(mempool.Admit(
            raced, fixture.chain, fixture.chain_mutex));
    });
    started.arrive_and_wait();
    const BlockProcessingResult accepted =
        AcceptAndPersistBlock(fixture.db, fixture.chain, mempool, next);
    if (accepted == BlockProcessingResult::Accepted) {
        fixture.last_block = next;
    }
    fixture.chain_mutex.unlock();
    admission.join();

    Q512_REQUIRE(accepted == BlockProcessingResult::Accepted);
    Q512_REQUIRE(race_result.load() == MempoolAdmissionResult::Invalid);
    Q512_REQUIRE(!mempool.Contains(TransactionId(raced)));
    Q512_REQUIRE(mempool.Contains(TransactionId(side_transaction)));
}

} // namespace

int main()
{
    Fixture fixture;
    TestAdmissionAndPolicy(fixture);
    TestConcurrentOperations(fixture);
    TestReorgReconciliation(fixture);
    TestBlockRemovalAndChainRace(fixture);
    return 0;
}
