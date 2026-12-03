#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

#include "chain/chain.hpp"
#include "consensus/consensus.hpp"
#include "core/types.hpp"

namespace q512 {

inline constexpr std::size_t P2P_MAX_CONTROL_PAYLOAD_SIZE =
    2 * 1024 * 1024;
inline constexpr std::size_t MAX_SERIALIZED_BLOCK_SIZE =
    MAX_BLOCK_SIZE;
/* u32 block count + u32 serialized size are transport framing. */
inline constexpr std::size_t P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE =
    MAX_SERIALIZED_BLOCK_SIZE + 8;
inline constexpr std::size_t P2P_MAX_MESSAGE_PAYLOAD_SIZE =
    P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE;
inline constexpr std::size_t P2P_MESSAGE_HEADER_SIZE = 20;
inline constexpr std::size_t P2P_MAX_WIRE_MESSAGE_SIZE =
    P2P_MESSAGE_HEADER_SIZE + P2P_MAX_MESSAGE_PAYLOAD_SIZE;
inline constexpr std::size_t MAX_BLOCK_LOCATOR_HASHES = 64;
inline constexpr std::size_t BLOCK_LOCATOR_DENSE_HASHES = 10;
inline constexpr std::size_t MAX_INVENTORY_HASHES = 128;
inline constexpr std::size_t MAX_HEADERS_PER_MESSAGE = 2000;
inline constexpr std::size_t MAX_BLOCKS_PER_BATCH = 16;
inline constexpr std::size_t MAX_TRANSACTION_INVENTORY_ENTRIES = 128;
inline constexpr std::size_t MAX_TRANSACTION_REQUEST_ENTRIES = 32;
inline constexpr std::size_t MAX_OUTSTANDING_TRANSACTION_REQUESTS = 128;
inline constexpr std::size_t MAX_RELAY_TRANSACTION_SIZE = 256 * 1024;
inline constexpr unsigned MAX_NO_PROGRESS_ROUNDS = 2;

bool IsP2PPayloadSizeAllowed(
    std::string_view command,
    std::size_t payload_size) noexcept;

struct BlockLocatorRequest
{
    std::vector<BlockHash> locator{};
    BlockHash start_after{};
};

struct BlockInventory
{
    BlockHash base{};
    std::vector<BlockHash> hashes{};
    bool has_more{false};
};

enum class InventoryProgress
{
    Invalid,
    Complete,
    Progress,
    NoProgress
};

bool BuildBlockLocator(
    const ChainState& chain,
    std::vector<BlockHash>& locator);

bool FindLocatorCommonAncestor(
    const ChainState& chain,
    const std::vector<BlockHash>& locator,
    BlockHash& ancestor,
    std::uint64_t& height);

bool BuildBlockInventory(
    const ChainState& chain,
    const BlockLocatorRequest& request,
    BlockInventory& inventory);

/* Pure-history variants keep sync algorithms testable without sockets. */
bool BuildBlockLocatorFromHashes(
    const std::vector<BlockHash>& active_chain,
    std::vector<BlockHash>& locator);

bool BuildBlockInventoryFromHashes(
    const std::vector<BlockHash>& active_chain,
    const BlockLocatorRequest& request,
    BlockInventory& inventory);

bool SerializeBlockLocatorRequest(
    const BlockLocatorRequest& request,
    Bytes& payload);

bool DeserializeBlockLocatorRequest(
    const Bytes& payload,
    BlockLocatorRequest& request);

bool ValidateBlockLocatorRequest(
    const BlockLocatorRequest& request,
    const BlockHash& genesis);

bool SerializeBlockInventory(
    const BlockInventory& inventory,
    Bytes& payload);

bool DeserializeBlockInventory(
    const Bytes& payload,
    BlockInventory& inventory);

bool SerializeHashRequest(
    const std::vector<BlockHash>& hashes,
    Bytes& payload);

bool DeserializeHashRequest(
    const Bytes& payload,
    std::vector<BlockHash>& hashes);

bool SerializeTransactionInventory(
    const std::vector<TxId>& txids,
    Bytes& payload);

bool DeserializeTransactionInventory(
    const Bytes& payload,
    std::vector<TxId>& txids);

bool SerializeTransactionRequest(
    const std::vector<TxId>& txids,
    Bytes& payload);

bool DeserializeTransactionRequest(
    const Bytes& payload,
    std::vector<TxId>& txids);

bool SerializeBlockBatch(
    const std::vector<Block>& blocks,
    Bytes& payload);

bool SerializeHeaders(
    const std::vector<BlockHeader>& headers,
    bool has_more,
    Bytes& payload);

bool DeserializeHeaders(
    const Bytes& payload,
    std::vector<BlockHeader>& headers,
    bool& has_more);

bool DeserializeBlockBatch(
    const Bytes& payload,
    std::vector<Block>& blocks);

bool ValidateInventoryResponse(
    const BlockLocatorRequest& request,
    const BlockInventory& inventory);

InventoryProgress EvaluateInventoryProgress(
    const BlockLocatorRequest& request,
    const BlockInventory& inventory,
    const BlockHash& previous_cursor);

bool UpdateNoProgressCounter(
    bool made_progress,
    unsigned& no_progress_rounds);

} // namespace q512
