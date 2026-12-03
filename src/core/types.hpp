#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace q512 {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

using Hash256 = std::array<Byte, 32>;

using TxId = Hash256;
using BlockHash = Hash256;

using Amount = std::int64_t;

constexpr Amount COIN = 100000000;

enum class Network : std::uint8_t {
    Mainnet = 0,
    Testnet = 1,
    Regtest = 2
};

enum class SignatureAlgorithm : std::uint8_t {
    ML_DSA_87 = 1,
    SLH_DSA_SHA2_192S_RESERVED = 2
};

enum class KemAlgorithm : std::uint8_t {
    ML_KEM_1024 = 1
};

enum class HashAlgorithm : std::uint8_t {
    SHA_256 = 1
};

enum class SymmetricEncryptionAlgorithm : std::uint8_t {
    AES_256_GCM = 1
};

enum class KdfAlgorithm : std::uint8_t {
    HKDF_SHA256 = 1
};

enum class EncryptedPayloadFormat : std::uint8_t {
    LegacyV1 = 1,
    MlKem1024Aes256GcmV2 = 2
};

enum class AddressFormat : std::uint8_t {
    V1 = 1
};

enum class AddressKeyType : std::uint8_t {
    ML_DSA_87 = 1
};

enum class MergeMiningFormat : std::uint8_t {
    None = 0,
    Q512V1 = 1
};

struct OutPoint {
    TxId txid{};
    std::uint32_t index{0};

    bool operator==(const OutPoint&) const = default;
    bool operator<(const OutPoint& other) const noexcept
    {
        if (txid != other.txid) {
            return txid < other.txid;
        }

        return index < other.index;
    }
};

struct TxInput {
    OutPoint previous{};
    std::uint32_t sequence{0xffffffff};
};

struct TxOutput {
    Amount value{0};
    Bytes script;
};

// Ciphertext is opaque to consensus; applications assign payload meaning.
struct EncryptedPayload {
    std::uint8_t version{1};

    KemAlgorithm kem_algorithm{
        KemAlgorithm::ML_KEM_1024
    };

    // ML-KEM-1024 encapsulation ciphertext.
    Bytes kem_ciphertext;

    // AES-256-GCM nonce.
    Bytes nonce;

    // AES-256-GCM authentication tag.
    Bytes tag;

    // Encrypted application payload.
    Bytes ciphertext;
};

struct Transaction {
    std::uint32_t version{1};
    std::vector<TxInput> inputs;
    std::vector<TxOutput> outputs;
    std::uint64_t fee{0};

    EncryptedPayload payload;

    SignatureAlgorithm signature_algorithm{
        SignatureAlgorithm::ML_DSA_87
    };

    Bytes public_key;
    Bytes signature;
};

struct BlockHeader {
    std::uint32_t version{1};

    BlockHash previous_block{};
    Hash256 merkle_root{};

    std::uint64_t timestamp{0};
    std::uint32_t bits{0};
    std::uint64_t nonce{0};

    MergeMiningFormat merge_mining_format{
        MergeMiningFormat::None
    };

    Hash256 merge_mining_commitment{};
};

/*
 * Canonical container reserved for an activated auxiliary proof format.
 * Parent-chain-specific interpretation remains gated by deployment state,
 * but every allocation is bounded by consensus constants during decoding.
 */
struct AuxiliaryProof {
    std::uint8_t version{1};
    std::uint32_t parent_chain_id{0};
    std::uint32_t parent_consensus_version{0};
    Bytes parent_identity;
    Bytes parent_header;
    Bytes parent_commitment_proof;
    Hash256 child_commitment{};
    std::vector<Hash256> child_commitment_branch;
    std::uint64_t child_commitment_index{0};
    Bytes parent_pow_proof;

    bool operator==(const AuxiliaryProof&) const = default;
};

struct Block {
    BlockHeader header;
    AuxiliaryProof auxiliary_proof;
    std::vector<Transaction> transactions;
};

} // namespace q512
