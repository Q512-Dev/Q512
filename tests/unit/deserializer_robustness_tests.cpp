#include "test_require.hpp"

#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "core/serialize.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {

using namespace q512;

constexpr std::size_t DETERMINISTIC_MUTATIONS = 6000;
constexpr std::size_t MAX_MUTATION_SIZE = 512;

Transaction TransactionSeed()
{
    Transaction tx;
    TxInput input;
    for (std::size_t i = 0; i < input.previous.txid.size(); ++i) {
        input.previous.txid[i] = static_cast<Byte>(i);
    }
    input.previous.index = 7;
    input.sequence = 0x12345678;
    tx.inputs.push_back(input);
    tx.outputs.push_back({123456, {0xaa, 0xbb, 0xcc, 0xdd}});
    tx.fee = 42;
    tx.payload.version = ENCRYPTED_PAYLOAD_VERSION;
    tx.payload.kem_ciphertext = {1, 2, 3, 4, 5};
    tx.payload.nonce = {6, 7, 8};
    tx.payload.tag = {9, 10, 11, 12};
    tx.payload.ciphertext = {13, 14, 15, 16, 17, 18};
    tx.public_key = {19, 20, 21, 22, 23};
    tx.signature = {24, 25, 26, 27, 28, 29};
    return tx;
}

std::uint64_t Next(std::uint64_t& state)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

Bytes DeterministicMutation(
    const Bytes& seed,
    std::size_t iteration,
    std::uint64_t stream)
{
    std::uint64_t state =
        stream ^ (0x9e3779b97f4a7c15ULL * (iteration + 1));
    Bytes bytes = seed;
    const std::size_t mode = iteration % 8;

    if (mode == 0 && !bytes.empty()) {
        const std::size_t at = Next(state) % bytes.size();
        bytes[at] ^= static_cast<Byte>(1U << (Next(state) % 8));
    }
    else if (mode == 1) {
        bytes.resize(bytes.empty() ? 0 : Next(state) % (bytes.size() + 1));
    }
    else if (mode == 2 && bytes.size() < MAX_MUTATION_SIZE) {
        bytes.push_back(static_cast<Byte>(Next(state)));
    }
    else if (mode == 3 && bytes.size() < MAX_MUTATION_SIZE) {
        const std::size_t at = bytes.empty()
            ? 0
            : Next(state) % (bytes.size() + 1);
        bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(at),
            static_cast<Byte>(Next(state)));
    }
    else if (mode == 4 && !bytes.empty()) {
        const std::size_t at = Next(state) % bytes.size();
        bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(at));
    }
    else if (mode == 5 && !bytes.empty()) {
        const std::size_t changes = 1 + Next(state) % 8;
        for (std::size_t i = 0; i < changes; ++i) {
            bytes[Next(state) % bytes.size()] = static_cast<Byte>(Next(state));
        }
    }
    else if (mode == 6) {
        bytes.resize(Next(state) % (MAX_MUTATION_SIZE + 1));
        for (Byte& byte : bytes) {
            byte = static_cast<Byte>(Next(state));
        }
    }
    else {
        static const std::vector<Bytes> compact_sizes{
            {0xfc},
            {0xfd, 0xfc, 0x00},
            {0xfd, 0xfd, 0x00},
            {0xfe, 0xff, 0xff, 0x00, 0x00},
            {0xfe, 0x00, 0x00, 0x01, 0x00},
            {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}
        };
        const Bytes& replacement = compact_sizes[Next(state) % compact_sizes.size()];
        const std::size_t at = bytes.empty() ? 0 : Next(state) % bytes.size();
        bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(at),
            replacement.begin(), replacement.end());
        if (bytes.size() > MAX_MUTATION_SIZE) {
            bytes.resize(MAX_MUTATION_SIZE);
        }
    }
    return bytes;
}

void ExerciseTransaction(const Bytes& bytes)
{
    std::size_t offset = 0;
    Transaction decoded;
    if (!DeserializeTransaction(bytes, offset, decoded)) {
        return;
    }

    Q512_REQUIRE(offset <= bytes.size());
    const Bytes canonical = SerializeTransaction(decoded);
    Q512_REQUIRE(canonical.size() == offset);
    Q512_REQUIRE(std::equal(
        canonical.begin(), canonical.end(), bytes.begin()));

    std::size_t canonical_offset = 0;
    Transaction round_trip;
    Q512_REQUIRE(DeserializeTransaction(
        canonical, canonical_offset, round_trip));
    Q512_REQUIRE(canonical_offset == canonical.size());
    Q512_REQUIRE(SerializeTransaction(round_trip) == canonical);
}

void ExerciseBlock(const Bytes& bytes)
{
    Block decoded;
    if (!DeserializeBlock(bytes, decoded)) {
        return;
    }

    const Bytes canonical = SerializeBlock(decoded);
    Q512_REQUIRE(canonical == bytes);
    Block round_trip;
    Q512_REQUIRE(DeserializeBlock(canonical, round_trip));
    Q512_REQUIRE(SerializeBlock(round_trip) == canonical);
}

std::size_t TransactionCases()
{
    const Bytes valid = SerializeTransaction(TransactionSeed());
    Q512_REQUIRE(!valid.empty());
    std::size_t count = 0;

    for (std::size_t length = 0; length < valid.size(); ++length) {
        ExerciseTransaction(Bytes(valid.begin(), valid.begin() +
            static_cast<std::ptrdiff_t>(length)));
        ++count;
    }
    ExerciseTransaction(valid);
    ++count;

    Bytes trailing = valid;
    trailing.push_back(0x55);
    std::size_t offset = 0;
    Transaction decoded;
    Q512_REQUIRE(DeserializeTransaction(trailing, offset, decoded));
    Q512_REQUIRE(offset == valid.size());
    ExerciseTransaction(trailing);
    ++count;

    const std::vector<Bytes> declared_count_cases{
        {1, 0, 0, 0, 0xfd, 0xfc, 0x00},
        {1, 0, 0, 0, 0xfe, 0xff, 0xff, 0x00, 0x00},
        {1, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff,
            0xff, 0xff, 0xff, 0xff},
        {1, 0, 0, 0, 0xfd, 0x01, 0x10}
    };
    for (const Bytes& bytes : declared_count_cases) {
        offset = 0;
        Q512_REQUIRE(!DeserializeTransaction(bytes, offset, decoded));
        ExerciseTransaction(bytes);
        ++count;
    }

    for (std::size_t i = 0; i < DETERMINISTIC_MUTATIONS; ++i) {
        ExerciseTransaction(DeterministicMutation(
            valid, i, 0x5452414e53414354ULL));
        ++count;
    }
    return count;
}

std::size_t BlockCases()
{
    const Bytes valid = SerializeBlock(BuildGenesisBlock(MainnetParams()));
    Q512_REQUIRE(!valid.empty());
    std::size_t count = 0;

    for (std::size_t length = 0; length < valid.size(); ++length) {
        const Bytes truncated(valid.begin(), valid.begin() +
            static_cast<std::ptrdiff_t>(length));
        Block decoded;
        Q512_REQUIRE(!DeserializeBlock(truncated, decoded));
        ExerciseBlock(truncated);
        ++count;
    }
    ExerciseBlock(valid);
    ++count;

    Bytes trailing = valid;
    trailing.push_back(0x55);
    Block decoded;
    Q512_REQUIRE(!DeserializeBlock(trailing, decoded));
    ExerciseBlock(trailing);
    ++count;

    Bytes oversized_count{0xfd};
    WriteU8(oversized_count,
        static_cast<std::uint8_t>((MAX_BLOCK_TRANSACTIONS + 1) & 0xff));
    WriteU8(oversized_count,
        static_cast<std::uint8_t>((MAX_BLOCK_TRANSACTIONS + 1) >> 8));
    const std::vector<Bytes> count_encodings{
        {0xfd, 0xfc, 0x00},
        {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
        oversized_count
    };
    const Bytes header = SerializeBlockHeader(BlockHeader{});
    for (const Bytes& count_encoding : count_encodings) {
        Bytes declared_count = header;
        declared_count.insert(declared_count.end(),
            count_encoding.begin(), count_encoding.end());
        Q512_REQUIRE(!DeserializeBlock(declared_count, decoded));
        ExerciseBlock(declared_count);
        ++count;
    }

    for (std::size_t i = 0; i < DETERMINISTIC_MUTATIONS; ++i) {
        ExerciseBlock(DeterministicMutation(
            valid, i, 0x424c4f434b534545ULL));
        ++count;
    }
    return count;
}

} // namespace

int main()
{
    const std::size_t transaction_cases = TransactionCases();
    const std::size_t block_cases = BlockCases();
    std::cout << "Transaction variations: " << transaction_cases << '\n'
              << "Block variations: " << block_cases << '\n';
    return 0;
}
