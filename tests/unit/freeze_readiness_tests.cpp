#include "test_require.hpp"

#include "chain/block.hpp"
#include "consensus/activation.hpp"
#include "consensus/algorithms.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/merge_mining.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/address.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/crypto_constants.hpp"

#include <algorithm>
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

} // namespace

int main()
{
    Q512_REQUIRE(static_cast<unsigned>(
        q512::SignatureAlgorithm::ML_DSA_87) == 1);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::SignatureAlgorithm::SLH_DSA_SHA2_192S_RESERVED) == 2);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::KemAlgorithm::ML_KEM_1024) == 1);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::HashAlgorithm::SHA_256) == 1);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::SymmetricEncryptionAlgorithm::AES_256_GCM) == 1);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::KdfAlgorithm::HKDF_SHA256) == 1);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::EncryptedPayloadFormat::LegacyV1) == 1);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::EncryptedPayloadFormat::MlKem1024Aes256GcmV2) == 2);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::AddressFormat::V1) == 1);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::AddressKeyType::ML_DSA_87) == 1);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::MergeMiningFormat::None) == 0);
    Q512_REQUIRE(static_cast<unsigned>(
        q512::MergeMiningFormat::Q512V1) == 1);

    Q512_REQUIRE(q512::IsKnownSignatureAlgorithm(
        q512::SignatureAlgorithm::SLH_DSA_SHA2_192S_RESERVED));
    Q512_REQUIRE(!q512::IsActiveSignatureAlgorithm(
        q512::SignatureAlgorithm::SLH_DSA_SHA2_192S_RESERVED));
    Q512_REQUIRE(q512::IsKnownKemAlgorithm(
        q512::KemAlgorithm::ML_KEM_1024));
    Q512_REQUIRE(q512::IsKnownHashAlgorithm(
        q512::HashAlgorithm::SHA_256));
    Q512_REQUIRE(q512::IsKnownSymmetricEncryptionAlgorithm(
        q512::SymmetricEncryptionAlgorithm::AES_256_GCM));
    Q512_REQUIRE(q512::IsKnownKdfAlgorithm(
        q512::KdfAlgorithm::HKDF_SHA256));
    Q512_REQUIRE(q512::IsKnownEncryptedPayloadFormat(
        q512::EncryptedPayloadFormat::LegacyV1));
    Q512_REQUIRE(q512::IsKnownEncryptedPayloadFormat(
        q512::EncryptedPayloadFormat::MlKem1024Aes256GcmV2));
    Q512_REQUIRE(q512::GetFeatureState(
        q512::MainnetParams(),
        q512::ConsensusFeature::SlhDsaSha2_192s,
        UINT64_MAX - 1) == q512::FeatureState::Inactive);
    Q512_REQUIRE(q512::GetFeatureState(
        q512::MainnetParams(),
        static_cast<q512::ConsensusFeature>(999),
        0) == q512::FeatureState::Unknown);

    const q512::Transaction tx = GoldenTransaction();
    const q512::Bytes tx_vector = Hex(
        "0100000001000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f123456780d0c0b0a01881300000000000002aabb070000000000000001000000000102010203030405");
    Q512_REQUIRE(q512::SerializeTransaction(tx) == tx_vector);
    Q512_REQUIRE(q512::TransactionId(tx) == Hash(
        "af3547a46aab38d2a37fc231370ac1ff40dc1f27a898fda4ee746e01b49074d6"));
    Q512_REQUIRE(q512::TransactionAuthenticationHash(tx) == Hash(
        "14a8d9b36a76718245754a7c691a5342fe76e4c0e7a79a8f6e6b46eb98fdc58a"));
    Q512_REQUIRE(q512::SerializeTransactionForSigning(tx) == Hex(
        "513531322f74782d7369676e2f7631004e4d35510100000001000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f123456780d0c0b0a01881300000000000002aabb070000000000000001000000000102010200"));

    std::size_t offset = 0;
    q512::EncryptedPayload payload;
    payload.version = q512::ENCRYPTED_PAYLOAD_VERSION;
    payload.kem_ciphertext = {1, 2, 3};
    payload.nonce = {4};
    payload.tag = {5};
    payload.ciphertext = {6, 7};
    const q512::Bytes payload_vector = Hex(
        "02010301020301040105020607");
    Q512_REQUIRE(q512::SerializeEncryptedPayload(payload) == payload_vector);
    offset = 0;
    q512::EncryptedPayload decoded_payload;
    Q512_REQUIRE(q512::DeserializeEncryptedPayload(
        payload_vector, offset, decoded_payload));
    q512::Bytes unknown_kem = payload_vector;
    unknown_kem[1] = 99;
    offset = 0;
    Q512_REQUIRE(!q512::DeserializeEncryptedPayload(
        unknown_kem, offset, decoded_payload));

    q512::Transaction reserved = tx;
    reserved.signature_algorithm =
        q512::SignatureAlgorithm::SLH_DSA_SHA2_192S_RESERVED;
    const q512::Bytes reserved_bytes =
        q512::SerializeTransaction(reserved);
    offset = 0;
    q512::Transaction decoded_reserved;
    Q512_REQUIRE(q512::DeserializeTransaction(
        reserved_bytes, offset, decoded_reserved));
    Q512_REQUIRE(decoded_reserved.signature_algorithm ==
        q512::SignatureAlgorithm::SLH_DSA_SHA2_192S_RESERVED);
    const auto reserved_result =
        q512::ValidateTransactionDetailed(decoded_reserved);
    Q512_REQUIRE(!reserved_result);
    Q512_REQUIRE(reserved_result.reason ==
        q512::RejectReason::InactiveFeature);

    q512::Hash256 commitment{};
    for (std::size_t i = 0; i < commitment.size(); ++i) {
        commitment[i] = static_cast<q512::Byte>(i);
    }

    const std::string address = q512::EncodeAddress(
        q512::Network::Mainnet, commitment);
    Q512_REQUIRE(address ==
        "q51qyqszqqpqgpsgpgxquyqjzstpsxsurcszyfpx9q4zct3sxg6rvwp68slkmrsp5");
    q512::AddressPayload address_payload;
    Q512_REQUIRE(q512::DecodeAddress(
        address, q512::Network::Mainnet, address_payload));
    Q512_REQUIRE(address_payload.format == q512::AddressFormat::V1);
    Q512_REQUIRE(address_payload.key_type ==
        q512::AddressKeyType::ML_DSA_87);
    Q512_REQUIRE(address_payload.commitment_hash ==
        q512::HashAlgorithm::SHA_256);
    Q512_REQUIRE(address_payload.owner_commitment == commitment);
    Q512_REQUIRE(!q512::IsValidAddress(
        address, q512::Network::Testnet));

    q512::AuxiliaryProof auxiliary_proof;
    auxiliary_proof.parent_chain_id = 0x01020304;
    auxiliary_proof.parent_consensus_version = 1;
    auxiliary_proof.parent_identity = {1, 2, 3, 4};
    auxiliary_proof.parent_header = {5, 6};
    auxiliary_proof.parent_commitment_proof = {7};
    auxiliary_proof.child_commitment[0] = 8;
    auxiliary_proof.child_commitment_branch.resize(4);
    auxiliary_proof.child_commitment_index = 9;
    auxiliary_proof.parent_pow_proof = {10};
    const auto merge_commitment =
        q512::ComputeAuxiliaryProofCommitment(auxiliary_proof);
    Q512_REQUIRE(merge_commitment != q512::Hash256{});

    q512::BlockHeader header;
    for (std::size_t i = 0; i < 32; ++i) {
        header.previous_block[i] = static_cast<q512::Byte>(0x20 + i);
        header.merkle_root[i] = static_cast<q512::Byte>(0x40 + i);
        header.merge_mining_commitment[i] =
            static_cast<q512::Byte>(0x60 + i);
    }
    header.timestamp = 0x0102030405060708ULL;
    header.bits = 0x1d00ffff;
    header.nonce = 0x1112131415161718ULL;
    header.merge_mining_format = q512::MergeMiningFormat::Q512V1;
    Q512_REQUIRE(q512::SerializeBlockHeader(header) == Hex(
        "01000000202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f0807060504030201ffff001d181716151413121101606162636465666768696a6b6c6d6e6f707172737475767778797a7b7c7d7e7f"));

    q512::Transaction second = tx;
    second.signature.back() ^= 0xff;
    Q512_REQUIRE(q512::ComputeMerkleRoot({tx, second}) == Hash(
        "8155e0b041bd6c478d506dbf9a3e9d201b0752e5646188015b76e7b813f059e7"));

    const auto& mainnet = q512::MainnetParams();
    const auto& testnet = q512::TestnetParams();
    const auto& regtest = q512::RegtestParams();
    Q512_REQUIRE(mainnet.network_magic != testnet.network_magic);
    Q512_REQUIRE(mainnet.chain_id != testnet.chain_id);
    Q512_REQUIRE(mainnet.genesis_hash != testnet.genesis_hash);
    Q512_REQUIRE(testnet.genesis_hash != regtest.genesis_hash);

    Q512_REQUIRE(q512::BlockSubsidy(0, mainnet) == 25 * q512::COIN);
    Q512_REQUIRE(q512::BlockSubsidy(
        mainnet.subsidy_epoch_length, mainnet) == 20 * q512::COIN);
    Q512_REQUIRE(q512::BlockSubsidy(
        100 * mainnet.subsidy_epoch_length, mainnet) == q512::COIN);
    Q512_REQUIRE(q512::COINBASE_MATURITY == 100);
    Q512_REQUIRE(q512::MEDIAN_TIME_PAST_WINDOW == 11);
    Q512_REQUIRE(q512::MoneyRange(q512::MAX_MONEY));
    Q512_REQUIRE(!q512::MoneyRange(q512::MAX_MONEY + 1));

    const q512::Block genesis = q512::BuildGenesisBlock(mainnet);
    Q512_REQUIRE(genesis.transactions.front().outputs.front().value == 0);
    Q512_REQUIRE(genesis.header.merkle_root == Hash(
        "c6eaa0681e8ddf9166cdcf4d4be1e117270ff6559a29f5cb43ecf6e7dbf8dc1f"));
    Q512_REQUIRE(q512::BlockHashOf(genesis) == Hash(
        "4bdbaf2526f327df5aa66785e1ee537faf188a8ae3d0530500f740aac863c501"));
    Q512_REQUIRE(q512::BlockHashOf(genesis) == mainnet.genesis_hash);
    Q512_REQUIRE(q512::SerializeBlockHeader(genesis.header) == Hex(
        "010000000000000000000000000000000000000000000000000000000000000000000000c6eaa0681e8ddf9166cdcf4d4be1e117270ff6559a29f5cb43ecf6e7dbf8dc1f00b9556900000000ffff7f201a00000000000000000000000000000000000000000000000000000000000000000000000000000000"));

    return 0;
}
