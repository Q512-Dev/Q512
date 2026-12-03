#include "node/sync.hpp"

#include "core/serialize.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>

namespace q512 {

bool IsP2PPayloadSizeAllowed(
    std::string_view command,
    std::size_t payload_size) noexcept
{
    if (command == "block") {
        return payload_size <= MAX_SERIALIZED_BLOCK_SIZE;
    }
    if (command == "blocks") {
        return payload_size <= P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE;
    }
    if (command == "tx") {
        return payload_size <= MAX_RELAY_TRANSACTION_SIZE;
    }
    if (command == "txinv") {
        return payload_size <= 4 +
            MAX_TRANSACTION_INVENTORY_ENTRIES * TxId{}.size();
    }
    if (command == "gettx") {
        return payload_size <= 4 +
            MAX_TRANSACTION_REQUEST_ENTRIES * TxId{}.size();
    }
    return payload_size <= P2P_MAX_CONTROL_PAYLOAD_SIZE;
}

namespace {

bool IsNullHash(
    const BlockHash& hash)
{
    return hash == BlockHash{};
}

bool ValidateHashes(
    const std::vector<BlockHash>& hashes,
    std::size_t maximum,
    bool allow_empty)
{
    if ((!allow_empty && hashes.empty()) ||
        hashes.size() > maximum) {
        return false;
    }

    std::set<BlockHash> unique;

    for (const auto& hash : hashes) {
        if (IsNullHash(hash) ||
            !unique.insert(hash).second) {
            return false;
        }
    }

    return true;
}

bool ReadU32LE(
    const Bytes& payload,
    std::size_t& offset,
    std::uint32_t& value)
{
    if (offset > payload.size() ||
        payload.size() - offset < 4) {
        return false;
    }

    value =
        static_cast<std::uint32_t>(payload[offset]) |
        (static_cast<std::uint32_t>(payload[offset + 1]) << 8) |
        (static_cast<std::uint32_t>(payload[offset + 2]) << 16) |
        (static_cast<std::uint32_t>(payload[offset + 3]) << 24);

    offset += 4;
    return true;
}

bool ReadHashValue(
    const Bytes& payload,
    std::size_t& offset,
    BlockHash& hash)
{
    if (offset > payload.size() ||
        payload.size() - offset < hash.size()) {
        return false;
    }

    std::copy_n(
        payload.data() + offset,
        hash.size(),
        hash.data());

    offset += hash.size();
    return true;
}

bool ReadHashVector(
    const Bytes& payload,
    std::size_t& offset,
    std::size_t maximum,
    bool allow_empty,
    std::vector<BlockHash>& hashes)
{
    std::uint32_t count = 0;

    if (!ReadU32LE(payload, offset, count) ||
        count > maximum ||
        (!allow_empty && count == 0)) {
        return false;
    }

    const std::size_t required =
        static_cast<std::size_t>(count) *
        BlockHash{}.size();

    if (offset > payload.size() ||
        required > payload.size() - offset) {
        return false;
    }

    std::vector<BlockHash> decoded;
    decoded.reserve(count);

    for (std::uint32_t i = 0; i < count; ++i) {
        BlockHash hash{};

        if (!ReadHashValue(
                payload,
                offset,
                hash)) {
            return false;
        }

        decoded.push_back(hash);
    }

    if (!ValidateHashes(
            decoded,
            maximum,
            allow_empty)) {
        return false;
    }

    hashes.swap(decoded);
    return true;
}

void WriteHashVector(
    Bytes& payload,
    const std::vector<BlockHash>& hashes)
{
    WriteU32(
        payload,
        static_cast<std::uint32_t>(
            hashes.size()));

    for (const auto& hash : hashes) {
        WriteHash(payload, hash);
    }
}

template <typename HashAtHeight>
bool BuildLocator(
    std::uint64_t tip_height,
    HashAtHeight hash_at_height,
    std::vector<BlockHash>& locator)
{
    locator.clear();

    std::uint64_t height = tip_height;
    std::uint64_t step = 1;

    while (locator.size() <
           MAX_BLOCK_LOCATOR_HASHES) {
        BlockHash hash{};

        if (!hash_at_height(height, hash)) {
            locator.clear();
            return false;
        }

        locator.push_back(hash);

        if (height == 0) {
            break;
        }

        if (locator.size() >=
            BLOCK_LOCATOR_DENSE_HASHES) {
            if (step <=
                std::numeric_limits<std::uint64_t>::max() /
                    2) {
                step *= 2;
            }
            else {
                step =
                    std::numeric_limits<std::uint64_t>::max();
            }
        }

        height = step >= height
            ? 0
            : height - step;
    }

    BlockHash genesis{};

    if (!hash_at_height(0, genesis)) {
        locator.clear();
        return false;
    }

    if (locator.back() != genesis) {
        if (locator.size() ==
            MAX_BLOCK_LOCATOR_HASHES) {
            locator.back() = genesis;
        }
        else {
            locator.push_back(genesis);
        }
    }

    return ValidateHashes(
        locator,
        MAX_BLOCK_LOCATOR_HASHES,
        false);
}

} // namespace

bool BuildBlockLocator(
    const ChainState& chain,
    std::vector<BlockHash>& locator)
{
    if (!chain.HasTip()) {
        locator.clear();
        return false;
    }

    return BuildLocator(
        chain.Height(),
        [&](std::uint64_t height, BlockHash& hash) {
            return chain.GetActiveBlockHash(
                height,
                hash);
        },
        locator);
}

bool FindLocatorCommonAncestor(
    const ChainState& chain,
    const std::vector<BlockHash>& locator,
    BlockHash& ancestor,
    std::uint64_t& height)
{
    if (!ValidateHashes(
            locator,
            MAX_BLOCK_LOCATOR_HASHES,
            false)) {
        return false;
    }

    for (const auto& hash : locator) {
        if (chain.GetActiveBlockHeight(
                hash,
                height)) {
            ancestor = hash;
            return true;
        }
    }

    return false;
}

bool BuildBlockInventory(
    const ChainState& chain,
    const BlockLocatorRequest& request,
    BlockInventory& inventory)
{
    BlockHash common{};
    std::uint64_t common_height = 0;

    if (!FindLocatorCommonAncestor(
            chain,
            request.locator,
            common,
            common_height)) {
        return false;
    }

    inventory = {};
    inventory.base = common;

    std::uint64_t base_height = common_height;
    std::uint64_t continuation_height = 0;

    if (!IsNullHash(request.start_after) &&
        chain.GetActiveBlockHeight(
            request.start_after,
            continuation_height) &&
        continuation_height >= common_height) {
        inventory.base = request.start_after;
        base_height = continuation_height;
    }

    const std::uint64_t tip_height =
        chain.Height();

    if (base_height < tip_height) {
        for (std::uint64_t height = base_height + 1;
             height <= tip_height &&
             inventory.hashes.size() <
                 MAX_INVENTORY_HASHES;
             ++height) {
            BlockHash hash{};

            if (!chain.GetActiveBlockHash(
                    height,
                    hash)) {
                return false;
            }

            inventory.hashes.push_back(hash);

            if (height == tip_height) {
                break;
            }
        }
    }

    inventory.has_more =
        !inventory.hashes.empty() &&
        inventory.hashes.size() <
            tip_height - base_height;

    return true;
}

bool BuildBlockLocatorFromHashes(
    const std::vector<BlockHash>& active_chain,
    std::vector<BlockHash>& locator)
{
    if (active_chain.empty()) {
        locator.clear();
        return false;
    }

    return BuildLocator(
        active_chain.size() - 1,
        [&](std::uint64_t height, BlockHash& hash) {
            if (height >= active_chain.size()) {
                return false;
            }

            hash = active_chain[
                static_cast<std::size_t>(height)];
            return true;
        },
        locator);
}

bool BuildBlockInventoryFromHashes(
    const std::vector<BlockHash>& active_chain,
    const BlockLocatorRequest& request,
    BlockInventory& inventory)
{
    if (active_chain.empty() ||
        !ValidateHashes(
            request.locator,
            MAX_BLOCK_LOCATOR_HASHES,
            false)) {
        return false;
    }

    std::map<BlockHash, std::size_t> heights;

    for (std::size_t height = 0;
         height < active_chain.size();
         ++height) {
        if (IsNullHash(active_chain[height]) ||
            !heights.emplace(
                active_chain[height],
                height).second) {
            return false;
        }
    }

    auto common = heights.end();

    for (const auto& hash : request.locator) {
        common = heights.find(hash);

        if (common != heights.end()) {
            break;
        }
    }

    if (common == heights.end()) {
        return false;
    }

    std::size_t base_height = common->second;
    inventory = {};
    inventory.base = common->first;

    if (!IsNullHash(request.start_after)) {
        const auto continuation =
            heights.find(request.start_after);

        if (continuation != heights.end() &&
            continuation->second >= base_height) {
            base_height = continuation->second;
            inventory.base = continuation->first;
        }
    }

    const std::size_t remaining =
        active_chain.size() - base_height - 1;

    const std::size_t count =
        std::min(
            remaining,
            MAX_INVENTORY_HASHES);

    inventory.hashes.assign(
        active_chain.begin() +
            static_cast<std::ptrdiff_t>(
                base_height + 1),
        active_chain.begin() +
            static_cast<std::ptrdiff_t>(
                base_height + 1 + count));

    inventory.has_more = count < remaining;
    return true;
}

bool SerializeBlockLocatorRequest(
    const BlockLocatorRequest& request,
    Bytes& payload)
{
    if (!ValidateHashes(
            request.locator,
            MAX_BLOCK_LOCATOR_HASHES,
            false)) {
        return false;
    }

    payload.clear();
    WriteHashVector(payload, request.locator);
    WriteHash(payload, request.start_after);

    return payload.size() <=
        P2P_MAX_CONTROL_PAYLOAD_SIZE;
}

bool DeserializeBlockLocatorRequest(
    const Bytes& payload,
    BlockLocatorRequest& request)
{
    std::size_t offset = 0;
    BlockLocatorRequest decoded;

    if (!ReadHashVector(
            payload,
            offset,
            MAX_BLOCK_LOCATOR_HASHES,
            false,
            decoded.locator) ||
        !ReadHashValue(
            payload,
            offset,
            decoded.start_after) ||
        offset != payload.size()) {
        return false;
    }

    request = std::move(decoded);
    return true;
}

bool ValidateBlockLocatorRequest(
    const BlockLocatorRequest& request,
    const BlockHash& genesis)
{
    return !IsNullHash(genesis) &&
        ValidateHashes(
            request.locator,
            MAX_BLOCK_LOCATOR_HASHES,
            false) &&
        request.locator.back() == genesis;
}

bool SerializeBlockInventory(
    const BlockInventory& inventory,
    Bytes& payload)
{
    if (IsNullHash(inventory.base) ||
        !ValidateHashes(
            inventory.hashes,
            MAX_INVENTORY_HASHES,
            true) ||
        (inventory.has_more &&
         inventory.hashes.empty())) {
        return false;
    }

    payload.clear();
    WriteHash(payload, inventory.base);
    WriteU8(payload, inventory.has_more ? 1 : 0);
    WriteHashVector(payload, inventory.hashes);

    return payload.size() <=
        P2P_MAX_CONTROL_PAYLOAD_SIZE;
}

bool DeserializeBlockInventory(
    const Bytes& payload,
    BlockInventory& inventory)
{
    std::size_t offset = 0;
    BlockInventory decoded;

    if (!ReadHashValue(
            payload,
            offset,
            decoded.base) ||
        offset >= payload.size()) {
        return false;
    }

    const Byte more = payload[offset++];

    if (more > 1 ||
        IsNullHash(decoded.base) ||
        !ReadHashVector(
            payload,
            offset,
            MAX_INVENTORY_HASHES,
            true,
            decoded.hashes) ||
        offset != payload.size()) {
        return false;
    }

    decoded.has_more = more == 1;

    if (decoded.has_more &&
        decoded.hashes.empty()) {
        return false;
    }

    if (std::find(
            decoded.hashes.begin(),
            decoded.hashes.end(),
            decoded.base) !=
        decoded.hashes.end()) {
        return false;
    }

    inventory = std::move(decoded);
    return true;
}

bool SerializeHashRequest(
    const std::vector<BlockHash>& hashes,
    Bytes& payload)
{
    if (!ValidateHashes(
            hashes,
            MAX_BLOCKS_PER_BATCH,
            false)) {
        return false;
    }

    payload.clear();
    WriteHashVector(payload, hashes);
    return true;
}

bool DeserializeHashRequest(
    const Bytes& payload,
    std::vector<BlockHash>& hashes)
{
    std::size_t offset = 0;
    std::vector<BlockHash> decoded;

    if (!ReadHashVector(
            payload,
            offset,
            MAX_BLOCKS_PER_BATCH,
            false,
            decoded) ||
        offset != payload.size()) {
        return false;
    }

    hashes.swap(decoded);
    return true;
}

bool SerializeTransactionInventory(
    const std::vector<TxId>& txids,
    Bytes& payload)
{
    if (!ValidateHashes(
            txids,
            MAX_TRANSACTION_INVENTORY_ENTRIES,
            false)) {
        return false;
    }
    payload.clear();
    WriteHashVector(payload, txids);
    return true;
}

bool DeserializeTransactionInventory(
    const Bytes& payload,
    std::vector<TxId>& txids)
{
    std::size_t offset = 0;
    std::vector<TxId> decoded;
    if (!ReadHashVector(
            payload,
            offset,
            MAX_TRANSACTION_INVENTORY_ENTRIES,
            false,
            decoded) ||
        offset != payload.size()) {
        return false;
    }
    txids.swap(decoded);
    return true;
}

bool SerializeTransactionRequest(
    const std::vector<TxId>& txids,
    Bytes& payload)
{
    if (!ValidateHashes(
            txids,
            MAX_TRANSACTION_REQUEST_ENTRIES,
            false)) {
        return false;
    }
    payload.clear();
    WriteHashVector(payload, txids);
    return true;
}

bool DeserializeTransactionRequest(
    const Bytes& payload,
    std::vector<TxId>& txids)
{
    std::size_t offset = 0;
    std::vector<TxId> decoded;
    if (!ReadHashVector(
            payload,
            offset,
            MAX_TRANSACTION_REQUEST_ENTRIES,
            false,
            decoded) ||
        offset != payload.size()) {
        return false;
    }
    txids.swap(decoded);
    return true;
}

bool SerializeBlockBatch(
    const std::vector<Block>& blocks,
    Bytes& payload)
{
    if (blocks.empty() ||
        blocks.size() > MAX_BLOCKS_PER_BATCH) {
        return false;
    }

    payload.clear();
    WriteU32(
        payload,
        static_cast<std::uint32_t>(
            blocks.size()));

    for (const auto& block : blocks) {
        const Bytes serialized =
            SerializeBlock(block);

        if (serialized.empty() ||
            serialized.size() >
                MAX_SERIALIZED_BLOCK_SIZE ||
            payload.size() >
                P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE - 4 -
                    serialized.size()) {
            payload.clear();
            return false;
        }

        WriteU32(
            payload,
            static_cast<std::uint32_t>(
                serialized.size()));

        payload.insert(
            payload.end(),
            serialized.begin(),
            serialized.end());
    }

    return payload.size() <=
        P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE;
}

bool DeserializeBlockBatch(
    const Bytes& payload,
    std::vector<Block>& blocks)
{
    if (payload.size() > P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE) {
        return false;
    }

    std::size_t offset = 0;
    std::uint32_t count = 0;

    if (!ReadU32LE(payload, offset, count) ||
        count == 0 ||
        count > MAX_BLOCKS_PER_BATCH) {
        return false;
    }

    std::vector<Block> decoded;
    decoded.reserve(count);

    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t size = 0;

        if (!ReadU32LE(payload, offset, size) ||
            size == 0 ||
            size > MAX_SERIALIZED_BLOCK_SIZE ||
            offset > payload.size() ||
            size > payload.size() - offset) {
            return false;
        }

        Bytes serialized(
            payload.begin() +
                static_cast<std::ptrdiff_t>(offset),
            payload.begin() +
                static_cast<std::ptrdiff_t>(
                    offset + size));

        Block block;

        if (!DeserializeBlock(
                serialized,
                block)) {
            return false;
        }

        decoded.push_back(
            std::move(block));

        offset += size;
    }

    if (offset != payload.size()) {
        return false;
    }

    blocks.swap(decoded);
    return true;
}

bool ValidateInventoryResponse(
    const BlockLocatorRequest& request,
    const BlockInventory& inventory)
{
    if (IsNullHash(inventory.base) ||
        !ValidateHashes(
            inventory.hashes,
            MAX_INVENTORY_HASHES,
            true) ||
        (inventory.has_more &&
         inventory.hashes.empty())) {
        return false;
    }

    const bool requested_continuation =
        !IsNullHash(request.start_after) &&
        inventory.base == request.start_after;

    const bool locator_fallback =
        std::find(
            request.locator.begin(),
            request.locator.end(),
            inventory.base) !=
        request.locator.end();

    if (!requested_continuation &&
        !locator_fallback) {
        return false;
    }

    return std::find(
               inventory.hashes.begin(),
               inventory.hashes.end(),
               inventory.base) ==
        inventory.hashes.end();
}

InventoryProgress EvaluateInventoryProgress(
    const BlockLocatorRequest& request,
    const BlockInventory& inventory,
    const BlockHash& previous_cursor)
{
    if (!ValidateInventoryResponse(
            request,
            inventory)) {
        return InventoryProgress::Invalid;
    }

    if (inventory.hashes.empty()) {
        return InventoryProgress::Complete;
    }

    const BlockHash& cursor =
        inventory.hashes.back();

    if (cursor == previous_cursor ||
        (!IsNullHash(request.start_after) &&
         cursor == request.start_after)) {
        return InventoryProgress::NoProgress;
    }

    return InventoryProgress::Progress;
}

bool UpdateNoProgressCounter(
    bool made_progress,
    unsigned& no_progress_rounds)
{
    if (made_progress) {
        no_progress_rounds = 0;
        return true;
    }

    if (no_progress_rounds >=
        MAX_NO_PROGRESS_ROUNDS - 1) {
        return false;
    }

    ++no_progress_rounds;
    return true;
}


bool SerializeHeaders(
    const std::vector<BlockHeader>& headers,
    bool has_more,
    Bytes& payload)
{
    if (headers.size() > MAX_HEADERS_PER_MESSAGE) {
        return false;
    }
    payload.clear();
    WriteU32(payload, static_cast<std::uint32_t>(headers.size()));
    payload.push_back(has_more ? 1 : 0);
    for (const auto& header : headers) {
        const Bytes encoded = SerializeBlockHeader(header);
        if (encoded.empty()) {
            payload.clear();
            return false;
        }
        payload.insert(payload.end(), encoded.begin(), encoded.end());
    }
    return true;
}

bool DeserializeHeaders(
    const Bytes& payload,
    std::vector<BlockHeader>& headers,
    bool& has_more)
{
    headers.clear();
    has_more = false;
    if (payload.size() < 5) {
        return false;
    }
    const std::uint32_t count =
        static_cast<std::uint32_t>(payload[0]) |
        (static_cast<std::uint32_t>(payload[1]) << 8) |
        (static_cast<std::uint32_t>(payload[2]) << 16) |
        (static_cast<std::uint32_t>(payload[3]) << 24);
    if (count > MAX_HEADERS_PER_MESSAGE) {
        return false;
    }
    has_more = payload[4] != 0;
    std::size_t offset = 5;
    headers.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        BlockHeader header{};
        if (!DeserializeBlockHeader(payload, offset, header)) {
            return false;
        }
        headers.push_back(header);
    }
    return offset == payload.size();
}

} // namespace q512
