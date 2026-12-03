#include <algorithm>
#include <limits>
#include <utility>
#include "core/serialize.hpp"

#include "consensus/consensus.hpp"
#include "consensus/algorithms.hpp"
#include "crypto/crypto_constants.hpp"

namespace q512 {

void WriteCompactSize(
    Bytes& out,
    std::uint64_t value)
{
    if (value < 253) {
        WriteU8(
            out,
            static_cast<std::uint8_t>(value));
        return;
    }

    if (value <= 0xffff) {
        WriteU8(out, 253);
        WriteU8(out, static_cast<std::uint8_t>(value & 0xff));
        WriteU8(out, static_cast<std::uint8_t>((value >> 8) & 0xff));
        return;
    }

    if (value <=
        std::numeric_limits<std::uint32_t>::max()) {
        WriteU8(out, 254);
        WriteU32(
            out,
            static_cast<std::uint32_t>(value));
        return;
    }

    WriteU8(out, 255);
    WriteU64(out, value);
}

void WriteU8(
    Bytes& out,
    std::uint8_t value)
{
    out.push_back(value);
}

void WriteU32(
    Bytes& out,
    std::uint32_t value)
{
    out.push_back(
        static_cast<Byte>(value & 0xff));

    out.push_back(
        static_cast<Byte>((value >> 8) & 0xff));

    out.push_back(
        static_cast<Byte>((value >> 16) & 0xff));

    out.push_back(
        static_cast<Byte>((value >> 24) & 0xff));
}

void WriteU64(
    Bytes& out,
    std::uint64_t value)
{
    for (unsigned int i = 0; i < 8; ++i) {
        out.push_back(
            static_cast<Byte>(
                (value >> (i * 8)) & 0xff));
    }
}

void WriteI64(
    Bytes& out,
    std::int64_t value)
{
    WriteU64(
        out,
        static_cast<std::uint64_t>(value));
}

void WriteBytes(
    Bytes& out,
    const Bytes& value)
{
    WriteCompactSize(
        out,
        value.size());

    out.insert(
        out.end(),
        value.begin(),
        value.end());
}

void WriteHash(
    Bytes& out,
    const Hash256& value)
{
    out.insert(
        out.end(),
        value.begin(),
        value.end());
}

Bytes SerializeOutPoint(
    const OutPoint& value)
{
    Bytes out;

    WriteHash(out, value.txid);
    WriteU32(out, value.index);

    return out;
}

Bytes SerializeEncryptedPayload(
    const EncryptedPayload& payload)
{
    Bytes out;
    WriteU8(out, payload.version);

    if (payload.version ==
        ENCRYPTED_PAYLOAD_VERSION) {
        WriteU8(
            out,
            static_cast<std::uint8_t>(
                payload.kem_algorithm));
    }

    WriteBytes(out, payload.kem_ciphertext);
    WriteBytes(out, payload.nonce);
    WriteBytes(out, payload.tag);
    WriteBytes(out, payload.ciphertext);
    return out;
}

Bytes SerializeAuxiliaryProof(
    const AuxiliaryProof& proof)
{
    if (proof.version != AUXILIARY_PROOF_VERSION ||
        proof.parent_identity.size() >
            MAX_AUXILIARY_PARENT_IDENTITY_SIZE ||
        proof.parent_header.size() >
            MAX_AUXILIARY_PARENT_HEADER_SIZE ||
        proof.parent_commitment_proof.size() >
            MAX_AUXILIARY_COMMITMENT_PROOF_SIZE ||
        proof.child_commitment_branch.size() >
            MAX_AUXILIARY_MERKLE_BRANCH ||
        (proof.child_commitment_branch.size() < 64 &&
         proof.child_commitment_index >=
            (std::uint64_t{1} <<
             proof.child_commitment_branch.size())) ||
        proof.parent_pow_proof.size() >
            MAX_AUXILIARY_PARENT_POW_PROOF_SIZE) {
        return {};
    }

    Bytes out;
    WriteU8(out, proof.version);
    WriteU32(out, proof.parent_chain_id);
    WriteU32(out, proof.parent_consensus_version);
    WriteBytes(out, proof.parent_identity);
    WriteBytes(out, proof.parent_header);
    WriteBytes(out, proof.parent_commitment_proof);
    WriteHash(out, proof.child_commitment);
    WriteCompactSize(
        out,
        proof.child_commitment_branch.size());

    for (const auto& hash : proof.child_commitment_branch) {
        WriteHash(out, hash);
    }

    WriteU64(out, proof.child_commitment_index);
    WriteBytes(out, proof.parent_pow_proof);

    if (out.size() > MAX_AUXILIARY_PROOF_SIZE) {
        return {};
    }

    return out;
}

Bytes SerializeTransaction(
    const Transaction& tx)
{
    Bytes out;

    WriteU32(out, tx.version);

    WriteCompactSize(
        out,
        tx.inputs.size());

    for (const auto& input : tx.inputs) {
        const auto previous =
            SerializeOutPoint(input.previous);

        out.insert(
            out.end(),
            previous.begin(),
            previous.end());

        WriteU32(
            out,
            input.sequence);
    }

    WriteCompactSize(
        out,
        tx.outputs.size());

    for (const auto& output : tx.outputs) {
        WriteI64(out, output.value);
        WriteBytes(out, output.script);
    }

    WriteU64(out, tx.fee);

    const Bytes payload =
        SerializeEncryptedPayload(tx.payload);
    out.insert(
        out.end(),
        payload.begin(),
        payload.end());

    WriteU8(
        out,
        static_cast<std::uint8_t>(
            tx.signature_algorithm));

    WriteBytes(out, tx.public_key);
    WriteBytes(out, tx.signature);

    return out;
}

Bytes SerializeTransactionIdentity(
    const Transaction& tx)
{
    Transaction identity = tx;
    identity.signature.clear();
    return SerializeTransaction(identity);
}

Bytes SerializeBlockHeader(
    const BlockHeader& header)
{
    Bytes out;

    WriteU32(out, header.version);

    WriteHash(out, header.previous_block);
    WriteHash(out, header.merkle_root);

    WriteU64(out, header.timestamp);
    WriteU32(out, header.bits);
    WriteU64(out, header.nonce);

    WriteU8(
        out,
        static_cast<std::uint8_t>(
            header.merge_mining_format));

    WriteHash(
        out,
        header.merge_mining_commitment);

    return out;
}

Bytes SerializeBlock(
    const Block& block)
{
    Bytes out =
        SerializeBlockHeader(block.header);

    const bool auxiliary_data_present =
        block.auxiliary_proof.version != AUXILIARY_PROOF_VERSION ||
        block.auxiliary_proof.parent_chain_id != 0 ||
        block.auxiliary_proof.parent_consensus_version != 0 ||
        !block.auxiliary_proof.parent_identity.empty() ||
        !block.auxiliary_proof.parent_header.empty() ||
        !block.auxiliary_proof.parent_commitment_proof.empty() ||
        block.auxiliary_proof.child_commitment != Hash256{} ||
        !block.auxiliary_proof.child_commitment_branch.empty() ||
        block.auxiliary_proof.child_commitment_index != 0 ||
        !block.auxiliary_proof.parent_pow_proof.empty();

    if (block.header.merge_mining_format ==
        MergeMiningFormat::None) {
        if (auxiliary_data_present) {
            return {};
        }
    }
    else if (block.header.merge_mining_format ==
             MergeMiningFormat::Q512V1) {
        const Bytes proof =
            SerializeAuxiliaryProof(
                block.auxiliary_proof);

        if (proof.empty()) {
            return {};
        }

        out.insert(
            out.end(),
            proof.begin(),
            proof.end());
    }
    else {
        return {};
    }

    WriteCompactSize(
        out,
        block.transactions.size());

    for (const auto& tx : block.transactions) {
        const auto serialized =
            SerializeTransaction(tx);

        out.insert(
            out.end(),
            serialized.begin(),
            serialized.end());
    }

    return out;
}

} // namespace q512

namespace q512 {

namespace {

bool ReadU8(
    const Bytes& data,
    std::size_t& offset,
    std::uint8_t& value)
{
    if (offset >= data.size()) {
        return false;
    }

    value = data[offset++];
    return true;
}

bool ReadU32(
    const Bytes& data,
    std::size_t& offset,
    std::uint32_t& value)
{
    if (offset > data.size() ||
        data.size() - offset < 4) {
        return false;
    }

    value =
        static_cast<std::uint32_t>(data[offset]) |
        (static_cast<std::uint32_t>(data[offset + 1]) << 8) |
        (static_cast<std::uint32_t>(data[offset + 2]) << 16) |
        (static_cast<std::uint32_t>(data[offset + 3]) << 24);

    offset += 4;
    return true;
}

bool ReadU16(
    const Bytes& data,
    std::size_t& offset,
    std::uint16_t& value)
{
    if (offset > data.size() ||
        data.size() - offset < 2) {
        return false;
    }

    value =
        static_cast<std::uint16_t>(data[offset]) |
        static_cast<std::uint16_t>(data[offset + 1] << 8);
    offset += 2;
    return true;
}

bool ReadU64(
    const Bytes& data,
    std::size_t& offset,
    std::uint64_t& value)
{
    if (offset > data.size() ||
        data.size() - offset < 8) {
        return false;
    }

    value = 0;

    for (unsigned int i = 0; i < 8; ++i) {
        value |=
            static_cast<std::uint64_t>(
                data[offset + i])
            << (i * 8);
    }

    offset += 8;
    return true;
}

bool ReadI64(
    const Bytes& data,
    std::size_t& offset,
    std::int64_t& value)
{
    std::uint64_t raw = 0;

    if (!ReadU64(data, offset, raw)) {
        return false;
    }

    if (raw > static_cast<std::uint64_t>(
            std::numeric_limits<std::int64_t>::max())) {
        return false;
    }

    value = static_cast<std::int64_t>(raw);

    return true;
}

bool ReadCompactSizeInternal(
    const Bytes& data,
    std::size_t& offset,
    std::uint64_t& value)
{
    std::uint8_t prefix = 0;

    if (!ReadU8(data, offset, prefix)) {
        return false;
    }

    if (prefix < 253) {
        value = prefix;
        return true;
    }

    if (prefix == 253) {
        std::uint16_t v = 0;

        if (!ReadU16(data, offset, v)) {
            return false;
        }

        if (v < 253) {
            return false;
        }

        value = v;
        return true;
    }

    if (prefix == 254) {
        std::uint32_t v = 0;

        if (!ReadU32(data, offset, v) ||
            v <= std::numeric_limits<std::uint16_t>::max()) {
            return false;
        }

        value = v;
        return true;
    }

    if (prefix == 255) {
        if (!ReadU64(data, offset, value) ||
            value <=
                std::numeric_limits<std::uint32_t>::max()) {
            return false;
        }

        return true;
    }

    return false;
}

bool ReadBytes(
    const Bytes& data,
    std::size_t& offset,
    Bytes& value,
    std::size_t maximum_size)
{
    std::uint64_t size = 0;

    if (!ReadCompactSizeInternal(
            data,
            offset,
            size)) {
        return false;
    }

    if (offset > data.size() ||
        size > maximum_size ||
        size >
        static_cast<std::uint64_t>(
            data.size() - offset)) {
        return false;
    }

    value.assign(
        data.begin() + offset,
        data.begin() + offset +
            static_cast<std::size_t>(size));

    offset +=
        static_cast<std::size_t>(size);

    return true;
}

bool ReadHash(
    const Bytes& data,
    std::size_t& offset,
    Hash256& value)
{
    if (offset > data.size() ||
        data.size() - offset <
        value.size()) {
        return false;
    }

    std::copy_n(
        data.begin() + offset,
        value.size(),
        value.begin());

    offset += value.size();

    return true;
}

} // namespace

bool ReadCompactSize(
    const Bytes& data,
    std::size_t& offset,
    std::uint64_t& value)
{
    return ReadCompactSizeInternal(
        data,
        offset,
        value);
}

bool DeserializeOutPoint(
    const Bytes& data,
    std::size_t& offset,
    OutPoint& value)
{
    return
        ReadHash(
            data,
            offset,
            value.txid) &&
        ReadU32(
            data,
            offset,
            value.index);
}

bool DeserializeEncryptedPayload(
    const Bytes& data,
    std::size_t& offset,
    EncryptedPayload& payload)
{
    EncryptedPayload decoded;

    if (!ReadU8(
            data,
            offset,
            decoded.version)) {
        return false;
    }

    if (decoded.version ==
        ENCRYPTED_PAYLOAD_VERSION) {
        std::uint8_t kem_algorithm = 0;

        if (!ReadU8(
                data,
                offset,
                kem_algorithm)) {
            return false;
        }

        decoded.kem_algorithm =
            static_cast<KemAlgorithm>(
                kem_algorithm);

        if (!IsKnownKemAlgorithm(
                decoded.kem_algorithm)) {
            return false;
        }
    }
    else if (decoded.version !=
             ENCRYPTED_PAYLOAD_VERSION_LEGACY) {
        return false;
    }

    if (!ReadBytes(
            data,
            offset,
            decoded.kem_ciphertext,
            ML_KEM_1024_CIPHERTEXT_SIZE) ||
        !ReadBytes(
            data,
            offset,
            decoded.nonce,
            AES_GCM_NONCE_SIZE) ||
        !ReadBytes(
            data,
            offset,
            decoded.tag,
            AES_GCM_TAG_SIZE) ||
        !ReadBytes(
            data,
            offset,
            decoded.ciphertext,
            MAX_ENCRYPTED_PAYLOAD_SIZE)) {
        return false;
    }

    payload = std::move(decoded);
    return true;
}

bool DeserializeAuxiliaryProof(
    const Bytes& data,
    std::size_t& offset,
    AuxiliaryProof& proof)
{
    const std::size_t begin = offset;
    AuxiliaryProof decoded;

    if (!ReadU8(
            data,
            offset,
            decoded.version) ||
        decoded.version != AUXILIARY_PROOF_VERSION ||
        !ReadU32(
            data,
            offset,
            decoded.parent_chain_id) ||
        !ReadU32(
            data,
            offset,
            decoded.parent_consensus_version) ||
        !ReadBytes(
            data,
            offset,
            decoded.parent_identity,
            MAX_AUXILIARY_PARENT_IDENTITY_SIZE) ||
        !ReadBytes(
            data,
            offset,
            decoded.parent_header,
            MAX_AUXILIARY_PARENT_HEADER_SIZE) ||
        !ReadBytes(
            data,
            offset,
            decoded.parent_commitment_proof,
            MAX_AUXILIARY_COMMITMENT_PROOF_SIZE) ||
        !ReadHash(
            data,
            offset,
            decoded.child_commitment)) {
        return false;
    }

    std::uint64_t branch_count = 0;

    if (!ReadCompactSizeInternal(
            data,
            offset,
            branch_count) ||
        branch_count > MAX_AUXILIARY_MERKLE_BRANCH ||
        branch_count >
            (data.size() - offset) / Hash256{}.size()) {
        return false;
    }

    decoded.child_commitment_branch.reserve(
        static_cast<std::size_t>(branch_count));

    for (std::uint64_t i = 0; i < branch_count; ++i) {
        Hash256 hash{};

        if (!ReadHash(data, offset, hash)) {
            return false;
        }

        decoded.child_commitment_branch.push_back(hash);
    }

    if (!ReadU64(
            data,
            offset,
            decoded.child_commitment_index) ||
        (decoded.child_commitment_branch.size() < 64 &&
         decoded.child_commitment_index >=
            (std::uint64_t{1} <<
             decoded.child_commitment_branch.size())) ||
        !ReadBytes(
            data,
            offset,
            decoded.parent_pow_proof,
            MAX_AUXILIARY_PARENT_POW_PROOF_SIZE) ||
        offset < begin ||
        offset - begin > MAX_AUXILIARY_PROOF_SIZE) {
        return false;
    }

    proof = std::move(decoded);
    return true;
}

bool DeserializeTransaction(
    const Bytes& data,
    std::size_t& offset,
    Transaction& tx)
{
    Transaction decoded;

    if (!ReadU32(
            data,
            offset,
            decoded.version) ||
        decoded.version !=
            TRANSACTION_VERSION) {
        return false;
    }

    std::uint64_t input_count = 0;

    if (!ReadCompactSizeInternal(
            data,
            offset,
            input_count)) {
        return false;
    }

    if (input_count > MAX_TRANSACTION_INPUTS ||
        input_count >
            (data.size() - offset) / 40) {
        return false;
    }

    decoded.inputs.reserve(
        static_cast<std::size_t>(
            input_count));

    for (std::uint64_t i = 0;
         i < input_count;
         ++i) {

        TxInput input;

        if (!DeserializeOutPoint(
                data,
                offset,
                input.previous) ||
            !ReadU32(
                data,
                offset,
                input.sequence)) {
            return false;
        }

        decoded.inputs.push_back(
            std::move(input));
    }

    std::uint64_t output_count = 0;

    if (!ReadCompactSizeInternal(
            data,
            offset,
            output_count)) {
        return false;
    }

    if (output_count > MAX_TRANSACTION_OUTPUTS ||
        output_count >
            (data.size() - offset) / 9) {
        return false;
    }

    decoded.outputs.reserve(
        static_cast<std::size_t>(
            output_count));

    for (std::uint64_t i = 0;
         i < output_count;
         ++i) {

        TxOutput output;

        if (!ReadI64(
                data,
                offset,
                output.value) ||
            !ReadBytes(
                data,
                offset,
                output.script,
                MAX_OUTPUT_SCRIPT_SIZE)) {
            return false;
        }

        decoded.outputs.push_back(
            std::move(output));
    }

    if (!ReadU64(
            data,
            offset,
            decoded.fee) ||
        decoded.fee >
            static_cast<std::uint64_t>(MAX_MONEY)) {
        return false;
    }

    if (!DeserializeEncryptedPayload(
            data,
            offset,
            decoded.payload)) {
        return false;
    }

    std::uint8_t algorithm = 0;

    if (!ReadU8(
            data,
            offset,
            algorithm)) {
        return false;
    }

    const auto signature_algorithm =
        static_cast<SignatureAlgorithm>(algorithm);

    if (!IsKnownSignatureAlgorithm(
            signature_algorithm)) {
        return false;
    }

    decoded.signature_algorithm = signature_algorithm;

    if (!ReadBytes(
            data,
            offset,
            decoded.public_key,
            MAX_SIGNATURE_PUBLIC_KEY_SIZE) ||
        !ReadBytes(
            data,
            offset,
            decoded.signature,
            MAX_SIGNATURE_SIZE)) {
        return false;
    }

    tx = std::move(decoded);
    return true;
}

bool DeserializeBlockHeader(
    const Bytes& data,
    std::size_t& offset,
    BlockHeader& header)
{
    BlockHeader decoded;

    if (!(
        ReadU32(
            data,
            offset,
            decoded.version) &&
        ReadHash(
            data,
            offset,
            decoded.previous_block) &&
        ReadHash(
            data,
            offset,
            decoded.merkle_root) &&
        ReadU64(
            data,
            offset,
            decoded.timestamp) &&
        ReadU32(
            data,
            offset,
            decoded.bits) &&
        ReadU64(
            data,
            offset,
            decoded.nonce))) {
        return false;
    }

    std::uint8_t merge_mining_format = 0;

    if (!ReadU8(
            data,
            offset,
            merge_mining_format)) {
        return false;
    }

    decoded.merge_mining_format =
        static_cast<MergeMiningFormat>(
            merge_mining_format);

    if (!IsKnownMergeMiningFormat(
            decoded.merge_mining_format) ||
        !(
        ReadHash(
            data,
            offset,
            decoded.merge_mining_commitment))) {
        return false;
    }

    if (decoded.version != BLOCK_VERSION) {
        return false;
    }

    header = decoded;
    return true;
}

bool DeserializeBlock(
    const Bytes& data,
    Block& block)
{
    if (data.empty() ||
        data.size() > MAX_BLOCK_SIZE) {
        return false;
    }

    std::size_t offset = 0;

    Block decoded;

    if (!DeserializeBlockHeader(
            data,
            offset,
            decoded.header)) {
        return false;
    }

    if (decoded.header.merge_mining_format ==
            MergeMiningFormat::Q512V1 &&
        !DeserializeAuxiliaryProof(
            data,
            offset,
            decoded.auxiliary_proof)) {
        return false;
    }

    std::uint64_t tx_count = 0;

    if (!ReadCompactSizeInternal(
            data,
            offset,
            tx_count)) {
        return false;
    }

    if (tx_count == 0 ||
        tx_count > MAX_BLOCK_TRANSACTIONS ||
        tx_count > data.size() - offset) {
        return false;
    }

    decoded.transactions.reserve(
        static_cast<std::size_t>(
            tx_count));

    for (std::uint64_t i = 0;
         i < tx_count;
         ++i) {

        Transaction tx;

        if (!DeserializeTransaction(
                data,
                offset,
                tx)) {
            return false;
        }

        decoded.transactions.push_back(
            std::move(tx));
    }

    if (offset != data.size()) {
        return false;
    }

    block = std::move(decoded);
    return true;
}

} // namespace q512
