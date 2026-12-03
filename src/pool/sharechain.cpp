#include "pool/sharechain.hpp"

#include "chain/block.hpp"
#include "consensus/consensus.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "pool/share_target.hpp"

#include <algorithm>
#include <limits>
#include <set>

namespace q512::pool {
namespace {

bool IsZero(const Hash256& hash)
{
    return std::all_of(hash.begin(), hash.end(), [](Byte byte) { return byte == 0; });
}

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

bool ReadU64(const Bytes& data, std::size_t& offset, std::uint64_t& value)
{
    if (offset > data.size() || data.size() - offset < 8) return false;
    value = 0;
    for (unsigned int i = 0; i < 8; ++i)
        value |= static_cast<std::uint64_t>(data[offset + i]) << (8 * i);
    offset += 8;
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

Bytes DomainBytes(const char* domain)
{
    const auto length = std::char_traits<char>::length(domain);
    return Bytes(domain, domain + length);
}

} // namespace

Bytes SerializeShare(const Share& share)
{
    Bytes encoded;
    WriteU32(encoded, share.version);
    WriteHash(encoded, share.previous_share);
    WriteU64(encoded, share.block_height);
    const Bytes header = SerializeBlockHeader(share.header);
    encoded.insert(encoded.end(), header.begin(), header.end());
    WriteBytes(encoded, SerializeTransaction(share.coinbase));
    WriteCompactSize(encoded, share.coinbase_merkle_branch.size());
    for (const Hash256& hash : share.coinbase_merkle_branch) WriteHash(encoded, hash);
    WriteHash(encoded, share.base_ownership_commitment);
    WriteU32(encoded, share.share_bits);
    return encoded;
}

bool DeserializeShare(const Bytes& data, Share& share)
{
    if (data.empty() || data.size() > MAX_SERIALIZED_SHARE_SIZE) return false;
    Share decoded;
    std::size_t offset = 0;
    if (!ReadU32(data, offset, decoded.version) ||
        decoded.version != SHARE_PROTOCOL_VERSION ||
        !ReadHash(data, offset, decoded.previous_share) ||
        !ReadU64(data, offset, decoded.block_height) ||
        !DeserializeBlockHeader(data, offset, decoded.header)) return false;

    std::uint64_t coinbase_size = 0;
    if (!ReadCompactSize(data, offset, coinbase_size) ||
        coinbase_size > MAX_SHARE_COINBASE_SIZE ||
        offset > data.size() || coinbase_size > data.size() - offset) return false;
    const Bytes coinbase_bytes(
        data.begin() + static_cast<std::ptrdiff_t>(offset),
        data.begin() + static_cast<std::ptrdiff_t>(offset + coinbase_size));
    offset += static_cast<std::size_t>(coinbase_size);
    std::size_t coinbase_offset = 0;
    if (!DeserializeTransaction(coinbase_bytes, coinbase_offset, decoded.coinbase) ||
        coinbase_offset != coinbase_bytes.size() ||
        SerializeTransaction(decoded.coinbase) != coinbase_bytes) return false;

    std::uint64_t branch_size = 0;
    if (!ReadCompactSize(data, offset, branch_size) ||
        branch_size > MAX_SHARE_MERKLE_DEPTH ||
        offset > data.size() ||
        branch_size > (data.size() - offset) / Hash256{}.size()) return false;
    decoded.coinbase_merkle_branch.reserve(static_cast<std::size_t>(branch_size));
    for (std::uint64_t i = 0; i < branch_size; ++i) {
        Hash256 hash{};
        if (!ReadHash(data, offset, hash)) return false;
        decoded.coinbase_merkle_branch.push_back(hash);
    }
    if (!ReadHash(data, offset, decoded.base_ownership_commitment) ||
        !ReadU32(data, offset, decoded.share_bits) || offset != data.size() ||
        SerializeShare(decoded) != data) return false;
    share = std::move(decoded);
    return true;
}

Hash256 ShareHash(const Share& share)
{
    Bytes committed = DomainBytes(SHARE_HASH_DOMAIN);
    const Bytes encoded = SerializeShare(share);
    committed.insert(committed.end(), encoded.begin(), encoded.end());
    return Hash256Bytes(committed);
}

Hash256 DeriveParentOwnershipCommitment(
    const Hash256& previous_share,
    const Hash256& base_ownership_commitment)
{
    Bytes committed = DomainBytes(SHARE_PARENT_DOMAIN);
    committed.insert(committed.end(), previous_share.begin(), previous_share.end());
    committed.insert(committed.end(), base_ownership_commitment.begin(),
                     base_ownership_commitment.end());
    return Hash256Bytes(committed);
}

Hash256 SharechainIdentity(const Hash256& genesis_hash)
{
    Bytes committed = DomainBytes(SHARECHAIN_ID_DOMAIN);
    committed.insert(committed.end(), genesis_hash.begin(), genesis_hash.end());
    return Hash256Bytes(committed);
}

bool AssembleCoinbaseMerkleBranch(
    const std::vector<Transaction>& transactions,
    std::vector<Hash256>& branch)
{
    if (transactions.empty()) return false;
    std::vector<Hash256> level;
    level.reserve(transactions.size());
    for (const Transaction& transaction : transactions)
        level.push_back(TransactionAuthenticationHash(transaction));
    std::vector<Hash256> result;
    while (level.size() > 1) {
        if (result.size() == MAX_SHARE_MERKLE_DEPTH) return false;
        result.push_back(level.size() > 1 ? level[1] : level[0]);
        std::vector<Hash256> next;
        next.reserve((level.size() + 1) / 2);
        for (std::size_t i = 0; i < level.size(); i += 2)
            next.push_back(Hash256Concat(level[i],
                i + 1 < level.size() ? level[i + 1] : level[i]));
        level = std::move(next);
    }
    branch = std::move(result);
    return true;
}

bool VerifyCoinbaseMerkleBranch(
    const Transaction& coinbase,
    const std::vector<Hash256>& branch,
    const Hash256& expected_root)
{
    if (branch.size() > MAX_SHARE_MERKLE_DEPTH) return false;
    Hash256 root = TransactionAuthenticationHash(coinbase);
    for (const Hash256& sibling : branch) root = Hash256Concat(root, sibling);
    return root == expected_root;
}

bool ValidateShare(const Share& share)
{
    if (share.version != SHARE_PROTOCOL_VERSION || share.block_height == 0 ||
        share.header.version != BLOCK_VERSION ||
        share.header.merge_mining_format != MergeMiningFormat::None ||
        !IsZero(share.header.merge_mining_commitment) ||
        share.coinbase_merkle_branch.size() > MAX_SHARE_MERKLE_DEPTH ||
        SerializeTransaction(share.coinbase).size() > MAX_SHARE_COINBASE_SIZE ||
        SerializeShare(share).size() > MAX_SERIALIZED_SHARE_SIZE ||
        !ValidateCoinbaseTransaction(share.coinbase, share.block_height)) return false;
    std::uint32_t expected_bits = 0;
    if (!DeriveShareTargetBits(share.header.bits, expected_bits) ||
        share.share_bits != expected_bits) return false;
    const Hash256 expected_commitment = DeriveParentOwnershipCommitment(
        share.previous_share, share.base_ownership_commitment);
    if (share.coinbase.outputs.empty() ||
        share.coinbase.outputs.front().script !=
            Bytes(expected_commitment.begin(), expected_commitment.end()) ||
        !VerifyCoinbaseMerkleBranch(share.coinbase, share.coinbase_merkle_branch,
                                   share.header.merkle_root)) return false;
    Hash256 pow_hash{};
    return PowHash(share.header, pow_hash) &&
        HashMeetsProofTarget(share.share_bits, pow_hash);
}

bool ShareChain::Better(const Node& candidate, const Node* current) const
{
    return current == nullptr || candidate.cumulative_work > current->cumulative_work ||
        (candidate.cumulative_work == current->cumulative_work &&
         candidate.hash < current->hash);
}

bool ShareChain::WouldCycle(const Hash256& hash, const Hash256& parent) const
{
    Hash256 cursor = parent;
    std::size_t steps = 0;
    while (!IsZero(cursor)) {
        if (cursor == hash || ++steps > nodes_.size()) return true;
        const auto it = nodes_.find(cursor);
        if (it == nodes_.end()) return false;
        cursor = it->second.share.previous_share;
    }
    return false;
}

bool ShareChain::Connect(const Share& share, const Hash256& hash, bool& best_changed)
{
    if (nodes_.size() >= MAX_SHARECHAIN_SHARES || WouldCycle(hash, share.previous_share))
        return false;
    PowInteger cumulative = WorkForBits(share.share_bits);
    if (!IsZero(share.previous_share)) {
        const auto parent = nodes_.find(share.previous_share);
        if (parent == nodes_.end()) return false;
        cumulative += parent->second.cumulative_work;
    }
    Node node{share, hash, cumulative};
    const Node* current = nullptr;
    if (!IsZero(best_tip_)) {
        const auto it = nodes_.find(best_tip_);
        if (it != nodes_.end()) current = &it->second;
    }
    auto [inserted, ok] = nodes_.emplace(hash, std::move(node));
    if (!ok) return false;
    if (Better(inserted->second, current)) {
        best_tip_ = hash;
        best_changed = true;
    }
    return true;
}

void ShareChain::ConnectOrphans(const Hash256& parent, bool& best_changed)
{
    std::vector<Hash256> children;
    const auto range = orphans_by_parent_.equal_range(parent);
    for (auto it = range.first; it != range.second; ++it) children.push_back(it->second);
    orphans_by_parent_.erase(range.first, range.second);
    for (const Hash256& child_hash : children) {
        const auto orphan = orphans_.find(child_hash);
        if (orphan == orphans_.end()) continue;
        Share child = std::move(orphan->second);
        orphans_.erase(orphan);
        if (Connect(child, child_hash, best_changed))
            ConnectOrphans(child_hash, best_changed);
    }
}

ShareAddOutcome ShareChain::Add(const Share& share)
{
    ShareAddOutcome outcome;
    if (!ValidateShare(share)) return outcome;
    outcome.hash = ShareHash(share);
    std::lock_guard<std::mutex> lock(mutex_);
    if (nodes_.contains(outcome.hash) || orphans_.contains(outcome.hash)) {
        outcome.result = ShareAddResult::Duplicate;
        return outcome;
    }
    if (!IsZero(share.previous_share) && !nodes_.contains(share.previous_share)) {
        if (orphans_.size() >= MAX_SHARECHAIN_ORPHANS) {
            outcome.result = ShareAddResult::Capacity;
            return outcome;
        }
        orphans_.emplace(outcome.hash, share);
        orphans_by_parent_.emplace(share.previous_share, outcome.hash);
        outcome.result = ShareAddResult::Orphan;
        return outcome;
    }
    if (!Connect(share, outcome.hash, outcome.best_changed)) {
        outcome.result = ShareAddResult::Capacity;
        return outcome;
    }
    outcome.result = ShareAddResult::Accepted;
    ConnectOrphans(outcome.hash, outcome.best_changed);
    return outcome;
}

bool ShareChain::Contains(const Hash256& hash) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return nodes_.contains(hash);
}

Hash256 ShareChain::BestTip() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return best_tip_;
}

std::size_t ShareChain::Size() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return nodes_.size();
}

std::size_t ShareChain::OrphanCount() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return orphans_.size();
}

bool ShareChain::Get(const Hash256& hash, Share& share) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = nodes_.find(hash);
    if (it == nodes_.end()) return false;
    share = it->second.share;
    return true;
}

std::vector<Hash256> ShareChain::Locator(std::size_t maximum) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Hash256> locator;
    Hash256 cursor = best_tip_;
    while (!IsZero(cursor) && locator.size() < maximum) {
        locator.push_back(cursor);
        const auto it = nodes_.find(cursor);
        if (it == nodes_.end()) break;
        cursor = it->second.share.previous_share;
    }
    return locator;
}

std::vector<Share> ShareChain::SharesAfterLocator(
    const std::vector<Hash256>& locator,
    std::size_t maximum) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::set<Hash256> known(locator.begin(), locator.end());
    std::vector<Share> reversed;
    Hash256 cursor = best_tip_;
    while (!IsZero(cursor) && !known.contains(cursor)) {
        const auto it = nodes_.find(cursor);
        if (it == nodes_.end()) break;
        reversed.push_back(it->second.share);
        cursor = it->second.share.previous_share;
    }
    std::reverse(reversed.begin(), reversed.end());
    if (reversed.size() > maximum) reversed.resize(maximum);
    return reversed;
}

} // namespace q512::pool
