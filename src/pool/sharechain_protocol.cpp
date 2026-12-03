#include "pool/sharechain_protocol.hpp"

#include "core/serialize.hpp"

#include <algorithm>

namespace q512::pool::peer {
namespace {

constexpr Byte MAGIC[]{'Q', '5', 'S', '1'};
constexpr std::size_t HEADER_SIZE = 9;

bool ReadU32(const Bytes& data, std::size_t& offset, std::uint32_t& value)
{
    if (offset > data.size() || data.size() - offset < 4) return false;
    value = static_cast<std::uint32_t>(data[offset]) |
        (static_cast<std::uint32_t>(data[offset + 1]) << 8) |
        (static_cast<std::uint32_t>(data[offset + 2]) << 16) |
        (static_cast<std::uint32_t>(data[offset + 3]) << 24);
    offset += 4;
    return true;
}

bool ReadHash(const Bytes& data, std::size_t& offset, Hash256& hash)
{
    if (offset > data.size() || data.size() - offset < hash.size()) return false;
    std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(offset),
                hash.size(), hash.begin());
    offset += hash.size();
    return true;
}

bool ReadShare(const Bytes& data, std::size_t& offset, pool::Share& share)
{
    std::uint64_t size = 0;
    if (!ReadCompactSize(data, offset, size) || size > MAX_SERIALIZED_SHARE_SIZE ||
        offset > data.size() || size > data.size() - offset) return false;
    const Bytes encoded(data.begin() + static_cast<std::ptrdiff_t>(offset),
        data.begin() + static_cast<std::ptrdiff_t>(offset + size));
    offset += static_cast<std::size_t>(size);
    return DeserializeShare(encoded, share) && SerializeShare(share) == encoded;
}

} // namespace

bool SerializePayload(const Message& message, Bytes& payload)
{
    Bytes encoded;
    switch (message.type) {
    case MessageType::Handshake:
        if (message.version != PROTOCOL_VERSION) return false;
        WriteU32(encoded, message.version);
        WriteHash(encoded, message.identity);
        break;
    case MessageType::Tip:
        WriteHash(encoded, message.tip);
        break;
    case MessageType::Share: {
        const Bytes share = SerializeShare(message.share);
        if (share.size() > MAX_SERIALIZED_SHARE_SIZE) return false;
        WriteBytes(encoded, share);
        break;
    }
    case MessageType::Locator:
        if (message.locator.size() > MAX_LOCATOR_HASHES) return false;
        WriteCompactSize(encoded, message.locator.size());
        for (const Hash256& hash : message.locator) WriteHash(encoded, hash);
        break;
    case MessageType::Batch:
        if (message.shares.size() > MAX_SHARES_PER_BATCH) return false;
        WriteCompactSize(encoded, message.shares.size());
        for (const pool::Share& share : message.shares) {
            const Bytes serialized = SerializeShare(share);
            if (serialized.size() > MAX_SERIALIZED_SHARE_SIZE) return false;
            WriteBytes(encoded, serialized);
        }
        break;
    default:
        return false;
    }
    if (encoded.size() > MAX_FRAME_SIZE - HEADER_SIZE) return false;
    payload = std::move(encoded);
    return true;
}

bool DeserializePayload(MessageType type, const Bytes& payload, Message& message)
{
    if (payload.size() > MAX_FRAME_SIZE - HEADER_SIZE) return false;
    Message decoded;
    decoded.type = type;
    std::size_t offset = 0;
    switch (type) {
    case MessageType::Handshake:
        if (!ReadU32(payload, offset, decoded.version) ||
            decoded.version != PROTOCOL_VERSION ||
            !ReadHash(payload, offset, decoded.identity)) return false;
        break;
    case MessageType::Tip:
        if (!ReadHash(payload, offset, decoded.tip)) return false;
        break;
    case MessageType::Share:
        if (!ReadShare(payload, offset, decoded.share)) return false;
        break;
    case MessageType::Locator: {
        std::uint64_t count = 0;
        if (!ReadCompactSize(payload, offset, count) || count > MAX_LOCATOR_HASHES ||
            offset > payload.size() || count > (payload.size() - offset) / 32)
            return false;
        decoded.locator.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i = 0; i < count; ++i) {
            Hash256 hash{};
            if (!ReadHash(payload, offset, hash)) return false;
            decoded.locator.push_back(hash);
        }
        break;
    }
    case MessageType::Batch: {
        std::uint64_t count = 0;
        if (!ReadCompactSize(payload, offset, count) || count > MAX_SHARES_PER_BATCH)
            return false;
        decoded.shares.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i = 0; i < count; ++i) {
            pool::Share share;
            if (!ReadShare(payload, offset, share)) return false;
            decoded.shares.push_back(std::move(share));
        }
        break;
    }
    default:
        return false;
    }
    if (offset != payload.size()) return false;
    Bytes canonical;
    if (!SerializePayload(decoded, canonical) || canonical != payload) return false;
    message = std::move(decoded);
    return true;
}

bool SerializeFrame(const Message& message, Bytes& frame)
{
    Bytes payload;
    if (!SerializePayload(message, payload)) return false;
    Bytes encoded(std::begin(MAGIC), std::end(MAGIC));
    WriteU8(encoded, static_cast<std::uint8_t>(message.type));
    WriteU32(encoded, static_cast<std::uint32_t>(payload.size()));
    encoded.insert(encoded.end(), payload.begin(), payload.end());
    if (encoded.size() > MAX_FRAME_SIZE) return false;
    frame = std::move(encoded);
    return true;
}

bool DeserializeFrame(const Bytes& frame, Message& message)
{
    if (frame.size() < HEADER_SIZE || frame.size() > MAX_FRAME_SIZE ||
        !std::equal(std::begin(MAGIC), std::end(MAGIC), frame.begin())) return false;
    const std::uint8_t raw_type = frame[4];
    if (raw_type < static_cast<std::uint8_t>(MessageType::Handshake) ||
        raw_type > static_cast<std::uint8_t>(MessageType::Batch)) return false;
    std::size_t offset = 5;
    std::uint32_t size = 0;
    if (!ReadU32(frame, offset, size) || size != frame.size() - HEADER_SIZE) return false;
    const Bytes payload(frame.begin() + static_cast<std::ptrdiff_t>(HEADER_SIZE),
                        frame.end());
    return DeserializePayload(static_cast<MessageType>(raw_type), payload, message);
}

} // namespace q512::pool::peer
