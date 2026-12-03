#pragma once

#include <cstdint>

#include "core/types.hpp"

namespace q512 {

void WriteU8(Bytes& out, std::uint8_t value);
void WriteU32(Bytes& out, std::uint32_t value);
void WriteU64(Bytes& out, std::uint64_t value);
void WriteI64(Bytes& out, std::int64_t value);
void WriteCompactSize(Bytes& out, std::uint64_t value);
void WriteBytes(Bytes& out, const Bytes& value);
void WriteHash(Bytes& out, const Hash256& value);

Bytes SerializeOutPoint(const OutPoint& value);
Bytes SerializeEncryptedPayload(const EncryptedPayload& payload);
Bytes SerializeAuxiliaryProof(const AuxiliaryProof& proof);
Bytes SerializeTransaction(const Transaction& tx);
Bytes SerializeTransactionIdentity(const Transaction& tx);
Bytes SerializeBlockHeader(const BlockHeader& header);
Bytes SerializeBlock(const Block& block);

bool DeserializeOutPoint(
    const Bytes& data,
    std::size_t& offset,
    OutPoint& value);

bool ReadCompactSize(
    const Bytes& data,
    std::size_t& offset,
    std::uint64_t& value);

bool DeserializeEncryptedPayload(
    const Bytes& data,
    std::size_t& offset,
    EncryptedPayload& payload);

bool DeserializeAuxiliaryProof(
    const Bytes& data,
    std::size_t& offset,
    AuxiliaryProof& proof);

bool DeserializeTransaction(
    const Bytes& data,
    std::size_t& offset,
    Transaction& tx);

bool DeserializeBlockHeader(
    const Bytes& data,
    std::size_t& offset,
    BlockHeader& header);

bool DeserializeBlock(
    const Bytes& data,
    Block& block);

} // namespace q512
