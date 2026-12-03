#include "test_require.hpp"

#include "chain/block.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>

namespace {

q512::Bytes Hex(const std::string& text)
{
    Q512_REQUIRE((text.size() % 2) == 0);
    q512::Bytes result;
    result.reserve(text.size() / 2);

    const auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        Q512_REQUIRE(false);
        return 0;
    };

    for (std::size_t i = 0; i < text.size(); i += 2) {
        result.push_back(static_cast<q512::Byte>(
            (digit(text[i]) << 4) | digit(text[i + 1])));
    }
    return result;
}

q512::Hash256 Hash(const std::string& text)
{
    const q512::Bytes bytes = Hex(text);
    Q512_REQUIRE(bytes.size() == q512::Hash256{}.size());
    q512::Hash256 result{};
    std::copy(bytes.begin(), bytes.end(), result.begin());
    return result;
}

q512::Transaction GoldenTransaction()
{
    q512::Transaction tx;
    q512::TxInput input;
    for (std::size_t i = 0; i < input.previous.txid.size(); ++i) {
        input.previous.txid[i] = static_cast<q512::Byte>(i);
    }
    input.previous.index = 0x78563412;
    input.sequence = 0x0a0b0c0d;
    tx.inputs.push_back(input);

    q512::TxOutput output;
    output.value = 5000;
    output.script = {0xaa, 0xbb};
    tx.outputs.push_back(output);
    tx.fee = 7;
    tx.payload.version = q512::ENCRYPTED_PAYLOAD_VERSION_LEGACY;
    tx.public_key = {0x01, 0x02};
    tx.signature = {0x03, 0x04, 0x05};
    return tx;
}

void TestGoldenVectors()
{
    const q512::Transaction tx = GoldenTransaction();
    Q512_REQUIRE(q512::SerializeOutPoint(tx.inputs.front().previous) == Hex(
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f12345678"));

    q512::EncryptedPayload payload;
    payload.version = q512::ENCRYPTED_PAYLOAD_VERSION;
    payload.kem_ciphertext = {1, 2, 3};
    payload.nonce = {4};
    payload.tag = {5};
    payload.ciphertext = {6, 7};
    const q512::Bytes payload_vector = Hex("02010301020301040105020607");
    Q512_REQUIRE(q512::SerializeEncryptedPayload(payload) == payload_vector);
    std::size_t payload_offset = 0;
    q512::EncryptedPayload decoded_payload;
    Q512_REQUIRE(q512::DeserializeEncryptedPayload(
        payload_vector, payload_offset, decoded_payload));
    Q512_REQUIRE(payload_offset == payload_vector.size());

    const q512::Bytes tx_vector = Hex(
        "0100000001000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f123456780d0c0b0a01881300000000000002aabb070000000000000001000000000102010203030405");
    Q512_REQUIRE(q512::SerializeTransaction(tx) == tx_vector);
    Q512_REQUIRE(q512::TransactionId(tx) == Hash(
        "af3547a46aab38d2a37fc231370ac1ff40dc1f27a898fda4ee746e01b49074d6"));
    Q512_REQUIRE(q512::TransactionAuthenticationHash(tx) == Hash(
        "14a8d9b36a76718245754a7c691a5342fe76e4c0e7a79a8f6e6b46eb98fdc58a"));
    Q512_REQUIRE(q512::SerializeTransactionForSigning(tx) == Hex(
        "513531322f74782d7369676e2f7631004e4d35510100000001000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f123456780d0c0b0a01881300000000000002aabb070000000000000001000000000102010200"));

    std::size_t tx_offset = 0;
    q512::Transaction decoded_tx;
    Q512_REQUIRE(q512::DeserializeTransaction(
        tx_vector, tx_offset, decoded_tx));
    Q512_REQUIRE(tx_offset == tx_vector.size());
    Q512_REQUIRE(q512::SerializeTransaction(decoded_tx) == tx_vector);

    q512::BlockHeader header;
    for (std::size_t i = 0; i < 32; ++i) {
        header.previous_block[i] = static_cast<q512::Byte>(0x20 + i);
        header.merkle_root[i] = static_cast<q512::Byte>(0x40 + i);
        header.merge_mining_commitment[i] = static_cast<q512::Byte>(0x60 + i);
    }
    header.timestamp = 0x0102030405060708ULL;
    header.bits = 0x1d00ffff;
    header.nonce = 0x1112131415161718ULL;
    header.merge_mining_format =
        q512::MergeMiningFormat::Q512V1;
    const q512::Bytes header_vector = Hex(
        "01000000202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f0807060504030201ffff001d181716151413121101606162636465666768696a6b6c6d6e6f707172737475767778797a7b7c7d7e7f");
    Q512_REQUIRE(q512::SerializeBlockHeader(header) == header_vector);
    q512::Block header_block;
    header_block.header = header;
    Q512_REQUIRE(q512::BlockHashOf(header_block) == Hash(
        "270899b7bdb1a896a3ab2e6b898b38589bcc069e01a8a3bfd0ad802da6c940d0"));

    q512::Transaction second = tx;
    second.signature.back() ^= 0xff;
    Q512_REQUIRE(q512::ComputeMerkleRoot({tx, second}) == Hash(
        "8155e0b041bd6c478d506dbf9a3e9d201b0752e5646188015b76e7b813f059e7"));

    const q512::Block genesis =
        q512::BuildGenesisBlock(q512::MainnetParams());
    Q512_REQUIRE(q512::SerializeBlockHeader(genesis.header) == Hex(
        "010000000000000000000000000000000000000000000000000000000000000000000000c6eaa0681e8ddf9166cdcf4d4be1e117270ff6559a29f5cb43ecf6e7dbf8dc1f00b9556900000000ffff7f201a00000000000000000000000000000000000000000000000000000000000000000000000000000000"));
    Q512_REQUIRE(q512::BlockHashOf(genesis) == Hash(
        "4bdbaf2526f327df5aa66785e1ee537faf188a8ae3d0530500f740aac863c501"));
}

void TestCompactSizeCanonicality()
{
    const struct {
        std::uint64_t value;
        q512::Bytes encoded;
    } vectors[] = {
        {0, {0x00}},
        {252, {0xfc}},
        {253, {0xfd, 0xfd, 0x00}},
        {65535, {0xfd, 0xff, 0xff}},
        {65536, {0xfe, 0x00, 0x00, 0x01, 0x00}},
        {UINT32_MAX, {0xfe, 0xff, 0xff, 0xff, 0xff}},
        {static_cast<std::uint64_t>(UINT32_MAX) + 1,
            {0xff, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}},
        {UINT64_MAX,
            {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}}
    };

    for (const auto& vector : vectors) {
        q512::Bytes encoded;
        q512::WriteCompactSize(encoded, vector.value);
        Q512_REQUIRE(encoded == vector.encoded);
        std::size_t offset = 0;
        std::uint64_t decoded = 0;
        Q512_REQUIRE(q512::ReadCompactSize(encoded, offset, decoded));
        Q512_REQUIRE(offset == encoded.size());
        Q512_REQUIRE(decoded == vector.value);
    }

    const q512::Bytes invalid[] = {
        {0xfd, 0xfc, 0x00},
        {0xfe, 0xff, 0xff, 0x00, 0x00},
        {0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00},
        {0xfd}, {0xfd, 0xfd}, {0xfe, 0x00, 0x00, 0x01},
        {0xff, 0x00, 0x00, 0x00, 0x00, 0x01}
    };

    for (const auto& encoded : invalid) {
        std::size_t offset = 0;
        std::uint64_t decoded = 0;
        Q512_REQUIRE(!q512::ReadCompactSize(encoded, offset, decoded));
    }
}

void TestSignedAmountDecodeBoundaries()
{
    const auto decode_amount = [](std::uint64_t raw, q512::Amount& value) {
        q512::Transaction tx;
        tx.outputs.push_back({0, {}});
        q512::Bytes bytes = q512::SerializeTransaction(tx);
        constexpr std::size_t amount_offset = 6;
        for (unsigned int i = 0; i < 8; ++i) {
            bytes[amount_offset + i] =
                static_cast<q512::Byte>((raw >> (8 * i)) & 0xff);
        }

        std::size_t offset = 0;
        q512::Transaction decoded;
        if (!q512::DeserializeTransaction(bytes, offset, decoded)) {
            return false;
        }

        value = decoded.outputs.front().value;
        return offset == bytes.size();
    };

    q512::Amount value = -1;
    Q512_REQUIRE(decode_amount(0, value));
    Q512_REQUIRE(value == 0);
    Q512_REQUIRE(decode_amount(123456, value));
    Q512_REQUIRE(value == 123456);
    Q512_REQUIRE(decode_amount(
        static_cast<std::uint64_t>(INT64_MAX), value));
    Q512_REQUIRE(value == INT64_MAX);
    Q512_REQUIRE(!decode_amount(
        static_cast<std::uint64_t>(INT64_MAX) + 1, value));
    Q512_REQUIRE(!decode_amount(UINT64_MAX, value));
}

void TestAuxiliaryProofContainer()
{
    const q512::Block native =
        q512::BuildGenesisBlock(q512::MainnetParams());
    const q512::Bytes native_bytes = q512::SerializeBlock(native);
    q512::Block decoded_native;
    Q512_REQUIRE(q512::DeserializeBlock(native_bytes, decoded_native));
    Q512_REQUIRE(q512::SerializeBlockHeader(decoded_native.header) ==
        q512::SerializeBlockHeader(native.header));
    Q512_REQUIRE(q512::SerializeBlock(decoded_native) == native_bytes);

    q512::Block forbidden_native = native;
    forbidden_native.auxiliary_proof.parent_chain_id = 1;
    Q512_REQUIRE(q512::SerializeBlock(forbidden_native).empty());
    forbidden_native = native;
    forbidden_native.auxiliary_proof.version = 2;
    Q512_REQUIRE(q512::SerializeBlock(forbidden_native).empty());

    q512::Block auxiliary = native;
    auxiliary.header.merge_mining_format =
        q512::MergeMiningFormat::Q512V1;
    auxiliary.auxiliary_proof.parent_chain_id = 0x11223344;
    auxiliary.auxiliary_proof.parent_consensus_version = 7;
    auxiliary.auxiliary_proof.parent_identity = {1, 2};
    auxiliary.auxiliary_proof.parent_header = {3, 4, 5};
    auxiliary.auxiliary_proof.parent_commitment_proof = {6};
    auxiliary.auxiliary_proof.child_commitment[0] = 7;
    auxiliary.auxiliary_proof.child_commitment_branch.resize(4);
    auxiliary.auxiliary_proof.child_commitment_index = 8;
    auxiliary.auxiliary_proof.parent_pow_proof = {9, 10};

    const q512::Bytes auxiliary_bytes = q512::SerializeBlock(auxiliary);
    Q512_REQUIRE(!auxiliary_bytes.empty());
    q512::Block decoded_auxiliary;
    Q512_REQUIRE(q512::DeserializeBlock(
        auxiliary_bytes, decoded_auxiliary));
    Q512_REQUIRE(decoded_auxiliary.auxiliary_proof ==
        auxiliary.auxiliary_proof);
    Q512_REQUIRE(q512::SerializeBlock(decoded_auxiliary) ==
        auxiliary_bytes);

    q512::Bytes trailing = auxiliary_bytes;
    trailing.push_back(0);
    Q512_REQUIRE(!q512::DeserializeBlock(trailing, decoded_auxiliary));

    auxiliary.auxiliary_proof.parent_header.resize(
        q512::MAX_AUXILIARY_PARENT_HEADER_SIZE + 1);
    Q512_REQUIRE(q512::SerializeBlock(auxiliary).empty());

    q512::Block unknown = native;
    unknown.header.merge_mining_format =
        static_cast<q512::MergeMiningFormat>(99);
    Q512_REQUIRE(q512::SerializeBlock(unknown).empty());
}

void TestAdversarialBounds()
{
    q512::Bytes data = q512::SerializeTransaction(GoldenTransaction());
    data[0] = 2;
    std::size_t offset = 0;
    q512::Transaction tx;
    Q512_REQUIRE(!q512::DeserializeTransaction(data, offset, tx));

    data = {1, 0, 0, 0, 253};
    q512::WriteU32(data, 1);
    offset = 0;
    Q512_REQUIRE(!q512::DeserializeTransaction(data, offset, tx));

    data = {1, 0, 0, 0, 253};
    q512::WriteU32(data,
        static_cast<std::uint32_t>(q512::MAX_TRANSACTION_INPUTS + 1));
    offset = 0;
    Q512_REQUIRE(!q512::DeserializeTransaction(data, offset, tx));

    data.clear();
    q512::WriteU32(data, q512::TRANSACTION_VERSION);
    q512::WriteU8(data, 0);
    q512::WriteU8(data, 1);
    q512::WriteI64(data, 1);
    q512::WriteU8(data, 253);
    q512::WriteU32(data,
        static_cast<std::uint32_t>(q512::MAX_OUTPUT_SCRIPT_SIZE + 1));
    offset = 0;
    Q512_REQUIRE(!q512::DeserializeTransaction(data, offset, tx));

    q512::Bytes bad_payload = Hex("026300000000");
    q512::EncryptedPayload payload;
    offset = 0;
    Q512_REQUIRE(!q512::DeserializeEncryptedPayload(
        bad_payload, offset, payload));

    data = q512::SerializeTransaction(q512::Transaction{});
    data[data.size() - 3] = 99;
    offset = 0;
    Q512_REQUIRE(!q512::DeserializeTransaction(data, offset, tx));

    q512::Bytes oversized_block(q512::MAX_BLOCK_SIZE + 1, 0);
    q512::Block block;
    Q512_REQUIRE(!q512::DeserializeBlock(oversized_block, block));

    data = q512::SerializeBlockHeader(q512::BlockHeader{});
    data[88] = 99;
    std::size_t header_offset = 0;
    q512::BlockHeader header;
    Q512_REQUIRE(!q512::DeserializeBlockHeader(
        data, header_offset, header));

    data = q512::SerializeBlockHeader(q512::BlockHeader{});
    q512::WriteU8(data, 253);
    q512::WriteU32(data,
        static_cast<std::uint32_t>(q512::MAX_BLOCK_TRANSACTIONS + 1));
    Q512_REQUIRE(!q512::DeserializeBlock(data, block));
}

} // namespace

int main()
{
    TestGoldenVectors();
    TestCompactSizeCanonicality();
    TestSignedAmountDecodeBoundaries();
    TestAuxiliaryProofContainer();
    TestAdversarialBounds();
    return 0;
}
