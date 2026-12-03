#pragma once

#include "pool/sharechain.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace q512::pool::peer {

inline constexpr std::uint32_t PROTOCOL_VERSION = 1;
inline constexpr std::size_t MAX_PEERS = 8;
inline constexpr std::size_t MAX_FRAME_SIZE = 1100 * 1024;
inline constexpr std::size_t MAX_LOCATOR_HASHES = 32;
inline constexpr std::size_t MAX_SHARES_PER_BATCH = 8;

enum class MessageType : std::uint8_t {
    Handshake = 1,
    Tip = 2,
    Share = 3,
    Locator = 4,
    Batch = 5
};

struct Message {
    MessageType type{MessageType::Handshake};
    std::uint32_t version{PROTOCOL_VERSION};
    Hash256 identity{};
    Hash256 tip{};
    pool::Share share{};
    std::vector<Hash256> locator;
    std::vector<pool::Share> shares;
};

bool SerializePayload(const Message& message, Bytes& payload);
bool DeserializePayload(MessageType type, const Bytes& payload, Message& message);
bool SerializeFrame(const Message& message, Bytes& frame);
bool DeserializeFrame(const Bytes& frame, Message& message);

} // namespace q512::pool::peer
