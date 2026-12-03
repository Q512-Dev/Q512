#include "test_require.hpp"

#include <algorithm>
#include <cstdint>
#include <set>
#include <vector>

#include "core/serialize.hpp"
#include "consensus/pow.hpp"
#include "node/sync.hpp"

using namespace q512;

static BlockHash SyntheticHash(
    std::uint64_t height,
    Byte branch)
{
    BlockHash hash{};

    for (unsigned i = 0; i < 8; ++i) {
        hash[i] = static_cast<Byte>(
            (height >> (i * 8)) & 0xff);
    }

    hash[8] = branch;
    hash[31] = 0xa5;
    return hash;
}

static std::vector<BlockHash> LinearHistory(
    std::size_t count,
    Byte branch)
{
    std::vector<BlockHash> history;
    history.reserve(count);

    for (std::size_t height = 0;
         height < count;
         ++height) {
        history.push_back(
            SyntheticHash(height, branch));
    }

    return history;
}

static Block SizedTransportBlock(
    std::size_t target_size)
{
    Block block;
    block.transactions.emplace_back();
    block.transactions.front().outputs.resize(MAX_TRANSACTION_OUTPUTS);

    /* Keep one wide CompactSize script available for exact final tuning. */
    block.transactions.front().outputs.front().script.resize(300, 0x51);
    std::size_t size = SerializeBlock(block).size();
    Q512_REQUIRE(size < target_size);

    std::size_t output = 1;
    while (target_size - size > MAX_OUTPUT_SCRIPT_SIZE + 2) {
        block.transactions.front().outputs[output++].script.resize(
            MAX_OUTPUT_SCRIPT_SIZE, 0x51);
        size = SerializeBlock(block).size();
    }

    const std::size_t remaining = target_size - size;
    if (remaining <= MAX_OUTPUT_SCRIPT_SIZE - 300) {
        block.transactions.front().outputs.front().script.resize(
            300 + remaining, 0x51);
    } else {
        Q512_REQUIRE(remaining >= 3);
        block.transactions.front().outputs[output].script.resize(
            remaining - 2, 0x51);
    }

    Q512_REQUIRE(SerializeBlock(block).size() == target_size);
    return block;
}

int main()
{
    /* Dense recent entries, exponential backoff, and genesis. */
    const auto long_chain =
        LinearHistory(600, 1);

    std::vector<BlockHash> locator;

    Q512_REQUIRE(
        BuildBlockLocatorFromHashes(
            long_chain,
            locator));

    Q512_REQUIRE(!locator.empty());
    Q512_REQUIRE(
        locator.size() <=
        MAX_BLOCK_LOCATOR_HASHES);
    Q512_REQUIRE(
        locator.front() == long_chain.back());
    Q512_REQUIRE(
        locator.back() == long_chain.front());

    for (std::size_t i = 0;
         i < BLOCK_LOCATOR_DENSE_HASHES;
         ++i) {
        Q512_REQUIRE(
            locator[i] ==
            long_chain[
                long_chain.size() - 1 - i]);
    }

    Q512_REQUIRE(
        locator[BLOCK_LOCATOR_DENSE_HASHES] ==
        long_chain[588]);

    /*
     * A gap far larger than 128 must advance through several
     * bounded inventory responses without repeating a range.
     */
    const auto remote_chain =
        LinearHistory(401, 2);

    BlockLocatorRequest request;
    request.locator = {remote_chain.front()};

    std::vector<BlockHash> downloaded;
    BlockHash previous_cursor{};
    std::size_t inventory_batches = 0;

    while (true) {
        BlockInventory inventory;

        Q512_REQUIRE(
            BuildBlockInventoryFromHashes(
                remote_chain,
                request,
                inventory));

        Q512_REQUIRE(
            inventory.hashes.size() <=
            MAX_INVENTORY_HASHES);

        Bytes encoded;
        Q512_REQUIRE(
            SerializeBlockInventory(
                inventory,
                encoded));

        BlockInventory decoded;
        Q512_REQUIRE(
            DeserializeBlockInventory(
                encoded,
                decoded));

        const auto progress =
            EvaluateInventoryProgress(
                request,
                decoded,
                previous_cursor);

        if (decoded.hashes.empty()) {
            Q512_REQUIRE(
                progress ==
                InventoryProgress::Complete);
            break;
        }

        Q512_REQUIRE(
            progress ==
            InventoryProgress::Progress);

        ++inventory_batches;

        for (std::size_t offset = 0;
             offset < decoded.hashes.size();
             offset += MAX_BLOCKS_PER_BATCH) {
            const std::size_t count =
                std::min(
                    MAX_BLOCKS_PER_BATCH,
                    decoded.hashes.size() - offset);

            std::vector<BlockHash> block_request(
                decoded.hashes.begin() +
                    static_cast<std::ptrdiff_t>(offset),
                decoded.hashes.begin() +
                    static_cast<std::ptrdiff_t>(
                        offset + count));

            Bytes getdata;
            Q512_REQUIRE(
                SerializeHashRequest(
                    block_request,
                    getdata));

            std::vector<BlockHash> round_trip;
            Q512_REQUIRE(
                DeserializeHashRequest(
                    getdata,
                    round_trip));
            Q512_REQUIRE(
                round_trip == block_request);
        }

        downloaded.insert(
            downloaded.end(),
            decoded.hashes.begin(),
            decoded.hashes.end());

        previous_cursor = decoded.hashes.back();

        if (!decoded.has_more) {
            break;
        }

        request.start_after = previous_cursor;
    }

    Q512_REQUIRE(inventory_batches == 4);
    Q512_REQUIRE(downloaded.size() == 400);
    Q512_REQUIRE(
        std::equal(
            downloaded.begin(),
            downloaded.end(),
            remote_chain.begin() + 1));

    /*
     * Competing branches select the newest locator entry that is
     * actually on the responder's active history.
     */
    std::vector<BlockHash> winner =
        LinearHistory(351, 3);

    std::vector<BlockHash> loser(
        winner.begin(),
        winner.begin() + 201);

    for (std::uint64_t height = 201;
         height <= 260;
         ++height) {
        loser.push_back(
            SyntheticHash(height, 4));
    }

    BlockLocatorRequest fork_request;

    Q512_REQUIRE(
        BuildBlockLocatorFromHashes(
            loser,
            fork_request.locator));

    BlockHash expected_common{};
    std::size_t expected_height = 0;

    for (const auto& hash :
         fork_request.locator) {
        const auto found =
            std::find(
                winner.begin(),
                winner.end(),
                hash);

        if (found != winner.end()) {
            expected_common = hash;
            expected_height =
                static_cast<std::size_t>(
                    std::distance(
                        winner.begin(),
                        found));
            break;
        }
    }

    Q512_REQUIRE(
        expected_common != BlockHash{});

    BlockInventory fork_inventory;

    Q512_REQUIRE(
        BuildBlockInventoryFromHashes(
            winner,
            fork_request,
            fork_inventory));

    Q512_REQUIRE(
        fork_inventory.base == expected_common);
    Q512_REQUIRE(
        fork_inventory.hashes.front() ==
        winner[expected_height + 1]);
    Q512_REQUIRE(
        fork_inventory.hashes.size() ==
        MAX_INVENTORY_HASHES);
    Q512_REQUIRE(fork_inventory.has_more);

    /* A stale/non-active continuation safely falls back to common. */
    fork_request.start_after = loser.back();

    BlockInventory fallback;
    Q512_REQUIRE(
        BuildBlockInventoryFromHashes(
            winner,
            fork_request,
            fallback));
    Q512_REQUIRE(fallback.base == expected_common);

    /* Repeated cursor data is classified as no progress. */
    Q512_REQUIRE(
        EvaluateInventoryProgress(
            fork_request,
            fallback,
            fallback.hashes.back()) ==
        InventoryProgress::NoProgress);

    /* Oversized counts are rejected before vector allocation. */
    Bytes oversized_locator;
    WriteU32(
        oversized_locator,
        static_cast<std::uint32_t>(
            MAX_BLOCK_LOCATOR_HASHES + 1));

    BlockLocatorRequest decoded_request;
    Q512_REQUIRE(
        !DeserializeBlockLocatorRequest(
            oversized_locator,
            decoded_request));

    BlockLocatorRequest missing_genesis;
    missing_genesis.locator = {
        winner.back(),
        winner[100]
    };

    Q512_REQUIRE(
        !ValidateBlockLocatorRequest(
            missing_genesis,
            winner.front()));

    BlockLocatorRequest valid_locator;
    valid_locator.locator = {
        winner.back(),
        winner.front()
    };

    Q512_REQUIRE(
        ValidateBlockLocatorRequest(
            valid_locator,
            winner.front()));

    Bytes locator_payload;
    Q512_REQUIRE(
        SerializeBlockLocatorRequest(
            valid_locator,
            locator_payload));
    Q512_REQUIRE(
        DeserializeBlockLocatorRequest(
            locator_payload,
            decoded_request));
    Q512_REQUIRE(
        decoded_request.locator ==
        valid_locator.locator);

    Bytes oversized_inventory;
    WriteHash(
        oversized_inventory,
        winner.front());
    WriteU8(oversized_inventory, 0);
    WriteU32(
        oversized_inventory,
        static_cast<std::uint32_t>(
            MAX_INVENTORY_HASHES + 1));

    BlockInventory decoded_inventory;
    Q512_REQUIRE(
        !DeserializeBlockInventory(
            oversized_inventory,
            decoded_inventory));

    Bytes oversized_getdata;
    WriteU32(
        oversized_getdata,
        static_cast<std::uint32_t>(
            MAX_BLOCKS_PER_BATCH + 1));

    std::vector<BlockHash> hashes;
    Q512_REQUIRE(
        !DeserializeHashRequest(
            oversized_getdata,
            hashes));

    Bytes oversized_blocks;
    WriteU32(
        oversized_blocks,
        static_cast<std::uint32_t>(
            MAX_BLOCKS_PER_BATCH + 1));

    std::vector<Block> blocks;
    Q512_REQUIRE(
        !DeserializeBlockBatch(
            oversized_blocks,
            blocks));

    Block first;
    first.header.nonce = 1;
    first.transactions.push_back(Transaction{});

    Block second;
    second.header.nonce = 2;
    second.transactions.push_back(Transaction{});

    Bytes block_batch;
    Q512_REQUIRE(
        SerializeBlockBatch(
            std::vector<Block>{first, second},
            block_batch));

    Q512_REQUIRE(
        DeserializeBlockBatch(
            block_batch,
            blocks));
    Q512_REQUIRE(blocks.size() == 2);
    Q512_REQUIRE(
        BlockHashOf(blocks[0]) ==
        BlockHashOf(first));
    Q512_REQUIRE(
        BlockHashOf(blocks[1]) ==
        BlockHashOf(second));

    block_batch.pop_back();
    Q512_REQUIRE(
        !DeserializeBlockBatch(
            block_batch,
            blocks));

    /* Claimed continuation without inventory is nonsensical. */
    BlockInventory empty_more;
    empty_more.base = winner.front();
    empty_more.has_more = true;

    Bytes invalid;
    Q512_REQUIRE(
        !SerializeBlockInventory(
            empty_more,
            invalid));

    /* Duplicate inventory and getdata hashes are rejected. */
    BlockInventory duplicate_inventory;
    duplicate_inventory.base = winner.front();
    duplicate_inventory.hashes = {
        winner[1],
        winner[1]
    };

    Q512_REQUIRE(
        !SerializeBlockInventory(
            duplicate_inventory,
            invalid));

    Q512_REQUIRE(
        !SerializeHashRequest(
            duplicate_inventory.hashes,
            invalid));

    unsigned no_progress_rounds = 0;
    Q512_REQUIRE(
        UpdateNoProgressCounter(
            false,
            no_progress_rounds));
    Q512_REQUIRE(no_progress_rounds == 1);
    Q512_REQUIRE(
        !UpdateNoProgressCounter(
            false,
            no_progress_rounds));
    Q512_REQUIRE(
        UpdateNoProgressCounter(
            true,
            no_progress_rounds));
    Q512_REQUIRE(no_progress_rounds == 0);

    /* Consensus block bytes and transport framing have separate limits. */
    static_assert(MAX_SERIALIZED_BLOCK_SIZE == MAX_BLOCK_SIZE);
    static_assert(P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE == MAX_BLOCK_SIZE + 8);
    static_assert(P2P_MAX_WIRE_MESSAGE_SIZE ==
        P2P_MESSAGE_HEADER_SIZE + MAX_BLOCK_SIZE + 8);

    const Block below_limit = SizedTransportBlock(MAX_BLOCK_SIZE - 1);
    Block exact_limit = SizedTransportBlock(MAX_BLOCK_SIZE);
    Block over_limit = SizedTransportBlock(MAX_BLOCK_SIZE + 1);
    Q512_REQUIRE(SerializeBlock(below_limit).size() == MAX_BLOCK_SIZE - 1);
    Q512_REQUIRE(SerializeBlock(exact_limit).size() == MAX_BLOCK_SIZE);
    Q512_REQUIRE(!DeserializeBlock(SerializeBlock(over_limit), blocks.emplace_back()));
    blocks.pop_back();

    for (Block* candidate : {&exact_limit, &over_limit}) {
        candidate->header.bits = MainnetParams().genesis_bits;
        candidate->header.merkle_root =
            ComputeMerkleRoot(candidate->transactions);
        for (std::uint64_t nonce = 0; nonce < 1'000'000; ++nonce) {
            candidate->header.nonce = nonce;
            if (CheckProofOfWork(candidate->header)) break;
        }
        Q512_REQUIRE(CheckProofOfWork(candidate->header));
    }
    const auto exact_consensus = ValidateBlockStructureDetailed(
        exact_limit, 1, MainnetParams());
    const auto over_consensus = ValidateBlockStructureDetailed(
        over_limit, 1, MainnetParams());
    Q512_REQUIRE(exact_consensus.reason != RejectReason::Oversize);
    Q512_REQUIRE(over_consensus.reason == RejectReason::Oversize);

    Q512_REQUIRE(IsP2PPayloadSizeAllowed("block", MAX_BLOCK_SIZE));
    Q512_REQUIRE(!IsP2PPayloadSizeAllowed("block", MAX_BLOCK_SIZE + 1));
    Q512_REQUIRE(IsP2PPayloadSizeAllowed(
        "blocks", P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE));
    Q512_REQUIRE(!IsP2PPayloadSizeAllowed(
        "blocks", P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE + 1));
    Q512_REQUIRE(!IsP2PPayloadSizeAllowed(
        "hello", P2P_MAX_CONTROL_PAYLOAD_SIZE + 1));
    Q512_REQUIRE(IsP2PPayloadSizeAllowed(
        "tx", MAX_RELAY_TRANSACTION_SIZE));
    Q512_REQUIRE(!IsP2PPayloadSizeAllowed(
        "tx", MAX_RELAY_TRANSACTION_SIZE + 1));

    std::vector<TxId> transaction_ids{
        SyntheticHash(700, 9),
        SyntheticHash(701, 9)};
    Bytes transaction_inventory;
    Q512_REQUIRE(SerializeTransactionInventory(
        transaction_ids, transaction_inventory));
    std::vector<TxId> decoded_transaction_ids;
    Q512_REQUIRE(DeserializeTransactionInventory(
        transaction_inventory, decoded_transaction_ids));
    Q512_REQUIRE(decoded_transaction_ids == transaction_ids);

    Bytes transaction_request;
    Q512_REQUIRE(SerializeTransactionRequest(
        transaction_ids, transaction_request));
    decoded_transaction_ids.clear();
    Q512_REQUIRE(DeserializeTransactionRequest(
        transaction_request, decoded_transaction_ids));
    Q512_REQUIRE(decoded_transaction_ids == transaction_ids);

    std::vector<TxId> too_many_inventory(
        MAX_TRANSACTION_INVENTORY_ENTRIES + 1);
    for (std::size_t i = 0; i < too_many_inventory.size(); ++i) {
        too_many_inventory[i] = SyntheticHash(800 + i, 10);
    }
    Q512_REQUIRE(!SerializeTransactionInventory(
        too_many_inventory, transaction_inventory));
    Bytes oversized_count;
    WriteU32(oversized_count,
        static_cast<std::uint32_t>(
            MAX_TRANSACTION_REQUEST_ENTRIES + 1));
    Q512_REQUIRE(!DeserializeTransactionRequest(
        oversized_count, decoded_transaction_ids));

    Bytes exact_batch;
    Q512_REQUIRE(SerializeBlockBatch({exact_limit}, exact_batch));
    Q512_REQUIRE(exact_batch.size() == MAX_BLOCK_SIZE + 8);
    Q512_REQUIRE(DeserializeBlockBatch(exact_batch, blocks));
    Q512_REQUIRE(blocks.size() == 1);
    Q512_REQUIRE(SerializeBlock(blocks.front()).size() == MAX_BLOCK_SIZE);

    Bytes malformed_batch = exact_batch;
    /* Corrupt the little-endian per-block length to claim one extra byte. */
    malformed_batch[4] = 0x01;
    malformed_batch[5] = 0x00;
    malformed_batch[6] = 0x20;
    malformed_batch[7] = 0x00;
    Q512_REQUIRE(!DeserializeBlockBatch(malformed_batch, blocks));

    exact_batch.push_back(0);
    Q512_REQUIRE(!DeserializeBlockBatch(exact_batch, blocks));

    return 0;
}
