#include "test_require.hpp"

#include "core/serialize.hpp"
#include "node/sync.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {

using namespace q512;

constexpr std::size_t MUTATIONS_PER_PARSER = 1000;
constexpr std::size_t MAX_GENERATED_SIZE = 512;

BlockHash Hash(Byte tag)
{
    BlockHash hash{};
    hash[0] = tag;
    hash[31] = static_cast<Byte>(tag ^ 0xa5);
    return hash;
}

Block BlockSeed(std::uint64_t nonce)
{
    Block block;
    block.header.nonce = nonce;
    block.transactions.push_back(Transaction{});
    return block;
}

std::uint64_t Next(std::uint64_t& state)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

Bytes Mutate(const Bytes& seed, std::size_t iteration, std::uint64_t stream)
{
    std::uint64_t state = stream ^
        (0x9e3779b97f4a7c15ULL * (iteration + 1));
    Bytes bytes = seed;

    switch (iteration % 7) {
    case 0:
        if (!bytes.empty()) {
            bytes[Next(state) % bytes.size()] ^=
                static_cast<Byte>(1U << (Next(state) % 8));
        }
        break;
    case 1:
        bytes.resize(bytes.empty() ? 0 : Next(state) % (bytes.size() + 1));
        break;
    case 2:
        if (bytes.size() < MAX_GENERATED_SIZE) {
            bytes.push_back(static_cast<Byte>(Next(state)));
        }
        break;
    case 3:
        if (bytes.size() < MAX_GENERATED_SIZE) {
            const std::size_t at = bytes.empty()
                ? 0
                : Next(state) % (bytes.size() + 1);
            bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                static_cast<Byte>(Next(state)));
        }
        break;
    case 4:
        if (!bytes.empty()) {
            bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(
                Next(state) % bytes.size()));
        }
        break;
    case 5:
        if (!bytes.empty()) {
            const std::size_t changes = 1 + Next(state) % 8;
            for (std::size_t i = 0; i < changes; ++i) {
                bytes[Next(state) % bytes.size()] =
                    static_cast<Byte>(Next(state));
            }
        }
        break;
    default:
        bytes.resize(Next(state) % (MAX_GENERATED_SIZE + 1));
        for (Byte& byte : bytes) {
            byte = static_cast<Byte>(Next(state));
        }
        break;
    }

    Q512_REQUIRE(bytes.size() <= MAX_GENERATED_SIZE);
    return bytes;
}

template <typename Exercise>
std::size_t ExerciseSeed(
    const Bytes& seed,
    std::uint64_t stream,
    Exercise exercise)
{
    Q512_REQUIRE(!seed.empty());
    Q512_REQUIRE(seed.size() <= MAX_GENERATED_SIZE);
    std::size_t count = 0;

    for (std::size_t length = 0; length < seed.size(); ++length) {
        exercise(Bytes(seed.begin(), seed.begin() +
            static_cast<std::ptrdiff_t>(length)));
        ++count;
    }
    exercise(seed);
    ++count;

    Bytes trailing = seed;
    trailing.push_back(0x5a);
    exercise(trailing);
    ++count;

    for (std::size_t i = 0; i < MUTATIONS_PER_PARSER; ++i) {
        exercise(Mutate(seed, i, stream));
        ++count;
    }
    return count;
}

void ExerciseLocator(const Bytes& payload)
{
    BlockLocatorRequest request;
    request.locator = {Hash(0xf1)};
    request.start_after = Hash(0xf2);
    const BlockLocatorRequest before = request;
    if (!DeserializeBlockLocatorRequest(payload, request)) {
        Q512_REQUIRE(request.locator == before.locator);
        Q512_REQUIRE(request.start_after == before.start_after);
        return;
    }
    Bytes canonical;
    Q512_REQUIRE(SerializeBlockLocatorRequest(request, canonical));
    Q512_REQUIRE(canonical == payload);
    BlockLocatorRequest round_trip;
    Q512_REQUIRE(DeserializeBlockLocatorRequest(canonical, round_trip));
    Q512_REQUIRE(round_trip.locator == request.locator);
    Q512_REQUIRE(round_trip.start_after == request.start_after);
}

void ExerciseInventory(const Bytes& payload)
{
    BlockInventory inventory;
    inventory.base = Hash(0xf1);
    inventory.hashes = {Hash(0xf2)};
    inventory.has_more = true;
    const BlockInventory before = inventory;
    if (!DeserializeBlockInventory(payload, inventory)) {
        Q512_REQUIRE(inventory.base == before.base);
        Q512_REQUIRE(inventory.hashes == before.hashes);
        Q512_REQUIRE(inventory.has_more == before.has_more);
        return;
    }
    Bytes canonical;
    Q512_REQUIRE(SerializeBlockInventory(inventory, canonical));
    Q512_REQUIRE(canonical == payload);
    BlockInventory round_trip;
    Q512_REQUIRE(DeserializeBlockInventory(canonical, round_trip));
    Q512_REQUIRE(round_trip.base == inventory.base);
    Q512_REQUIRE(round_trip.hashes == inventory.hashes);
    Q512_REQUIRE(round_trip.has_more == inventory.has_more);
}

using HashDecoder = bool (*)(const Bytes&, std::vector<BlockHash>&);
using HashSerializer = bool (*)(const std::vector<BlockHash>&, Bytes&);

void ExerciseHashes(
    const Bytes& payload,
    HashDecoder deserialize,
    HashSerializer serialize)
{
    std::vector<BlockHash> hashes{Hash(0xf1)};
    const std::vector<BlockHash> before = hashes;
    if (!deserialize(payload, hashes)) {
        Q512_REQUIRE(hashes == before);
        return;
    }
    Bytes canonical;
    Q512_REQUIRE(serialize(hashes, canonical));
    Q512_REQUIRE(canonical == payload);
    std::vector<BlockHash> round_trip;
    Q512_REQUIRE(deserialize(canonical, round_trip));
    Q512_REQUIRE(round_trip == hashes);
}

void ExerciseBatch(const Bytes& payload)
{
    std::vector<Block> blocks{BlockSeed(0xf1)};
    const Bytes before = SerializeBlock(blocks.front());
    if (!DeserializeBlockBatch(payload, blocks)) {
        Q512_REQUIRE(blocks.size() == 1);
        Q512_REQUIRE(SerializeBlock(blocks.front()) == before);
        return;
    }
    Bytes canonical;
    Q512_REQUIRE(SerializeBlockBatch(blocks, canonical));
    Q512_REQUIRE(canonical == payload);
    std::vector<Block> round_trip;
    Q512_REQUIRE(DeserializeBlockBatch(canonical, round_trip));
    Bytes second;
    Q512_REQUIRE(SerializeBlockBatch(round_trip, second));
    Q512_REQUIRE(second == canonical);
}

Bytes CountOnly(std::uint32_t count)
{
    Bytes payload;
    WriteU32(payload, count);
    return payload;
}

void TestMalformedDeclarations()
{
    ExerciseLocator(CountOnly(MAX_BLOCK_LOCATOR_HASHES + 1));

    Bytes inventory;
    WriteHash(inventory, Hash(1));
    WriteU8(inventory, 0);
    WriteU32(inventory, MAX_INVENTORY_HASHES + 1);
    ExerciseInventory(inventory);

    ExerciseHashes(CountOnly(MAX_BLOCKS_PER_BATCH + 1),
        DeserializeHashRequest, SerializeHashRequest);
    ExerciseHashes(CountOnly(MAX_TRANSACTION_INVENTORY_ENTRIES + 1),
        DeserializeTransactionInventory, SerializeTransactionInventory);
    ExerciseHashes(CountOnly(MAX_TRANSACTION_REQUEST_ENTRIES + 1),
        DeserializeTransactionRequest, SerializeTransactionRequest);

    ExerciseHashes(CountOnly(1),
        DeserializeHashRequest, SerializeHashRequest);
    ExerciseHashes(CountOnly(1),
        DeserializeTransactionInventory, SerializeTransactionInventory);
    ExerciseHashes(CountOnly(1),
        DeserializeTransactionRequest, SerializeTransactionRequest);

    Bytes batch = CountOnly(1);
    WriteU32(batch, 64);
    batch.push_back(0);
    ExerciseBatch(batch);

    const Bytes block = SerializeBlock(BlockSeed(3));
    const std::size_t header_size = SerializeBlockHeader(BlockHeader{}).size();
    Q512_REQUIRE(header_size < block.size());
    Bytes noncanonical_block = block;
    noncanonical_block.erase(noncanonical_block.begin() +
        static_cast<std::ptrdiff_t>(header_size));
    noncanonical_block.insert(noncanonical_block.begin() +
        static_cast<std::ptrdiff_t>(header_size), {0xfd, 0x01, 0x00});
    Bytes noncanonical_batch = CountOnly(1);
    WriteU32(noncanonical_batch,
        static_cast<std::uint32_t>(noncanonical_block.size()));
    noncanonical_batch.insert(noncanonical_batch.end(),
        noncanonical_block.begin(), noncanonical_block.end());
    ExerciseBatch(noncanonical_batch);
}

} // namespace

int main()
{
    BlockLocatorRequest locator;
    locator.locator = {Hash(1), Hash(2), Hash(3)};
    locator.start_after = Hash(4);
    Bytes locator_seed;
    Q512_REQUIRE(SerializeBlockLocatorRequest(locator, locator_seed));

    BlockInventory inventory;
    inventory.base = Hash(5);
    inventory.hashes = {Hash(6), Hash(7), Hash(8)};
    inventory.has_more = true;
    Bytes inventory_seed;
    Q512_REQUIRE(SerializeBlockInventory(inventory, inventory_seed));

    const std::vector<BlockHash> hashes{Hash(9), Hash(10), Hash(11)};
    Bytes hash_request_seed;
    Bytes tx_inventory_seed;
    Bytes tx_request_seed;
    Q512_REQUIRE(SerializeHashRequest(hashes, hash_request_seed));
    Q512_REQUIRE(SerializeTransactionInventory(hashes, tx_inventory_seed));
    Q512_REQUIRE(SerializeTransactionRequest(hashes, tx_request_seed));

    Bytes batch_seed;
    Q512_REQUIRE(SerializeBlockBatch(
        {BlockSeed(1), BlockSeed(2)}, batch_seed));

    std::size_t variations = 0;
    variations += ExerciseSeed(locator_seed, 0x4c4f4341544f5201ULL,
        ExerciseLocator);
    variations += ExerciseSeed(inventory_seed, 0x494e56454e544f52ULL,
        ExerciseInventory);
    variations += ExerciseSeed(hash_request_seed, 0x4841534852455101ULL,
        [](const Bytes& payload) {
            ExerciseHashes(payload,
                DeserializeHashRequest, SerializeHashRequest);
        });
    variations += ExerciseSeed(tx_inventory_seed, 0x5458494e56454e54ULL,
        [](const Bytes& payload) {
            ExerciseHashes(payload,
                DeserializeTransactionInventory,
                SerializeTransactionInventory);
        });
    variations += ExerciseSeed(tx_request_seed, 0x5458524551554553ULL,
        [](const Bytes& payload) {
            ExerciseHashes(payload,
                DeserializeTransactionRequest,
                SerializeTransactionRequest);
        });
    variations += ExerciseSeed(batch_seed, 0x424c4f434b424154ULL,
        ExerciseBatch);

    TestMalformedDeclarations();
    std::cout << "Structured P2P variations: " << variations << '\n';
    return 0;
}
