#pragma once

#include "consensus/pow.hpp"
#include "core/types.hpp"

#include <cstddef>
#include <map>
#include <mutex>
#include <vector>

namespace q512::pool {

inline constexpr std::uint32_t SHARE_PROTOCOL_VERSION = 1;
inline constexpr std::size_t MAX_SHARE_MERKLE_DEPTH = 32;
inline constexpr std::size_t MAX_SHARE_COINBASE_SIZE = 64 * 1024;
inline constexpr std::size_t MAX_SERIALIZED_SHARE_SIZE = 128 * 1024;
inline constexpr std::size_t MAX_SHARECHAIN_SHARES = 4096;
inline constexpr std::size_t MAX_SHARECHAIN_ORPHANS = 256;
inline constexpr char SHARE_HASH_DOMAIN[] = "Q512-P2Q512-Share-v1";
inline constexpr char SHARE_PARENT_DOMAIN[] = "Q512-P2Q512-Parent-v1";
inline constexpr char SHARECHAIN_ID_DOMAIN[] = "Q512-P2Q512-Sharechain-v1";

struct Share {
    std::uint32_t version{SHARE_PROTOCOL_VERSION};
    Hash256 previous_share{};
    std::uint64_t block_height{0};
    BlockHeader header{};
    Transaction coinbase{};
    std::vector<Hash256> coinbase_merkle_branch;
    Hash256 base_ownership_commitment{};
    std::uint32_t share_bits{0};

};

Bytes SerializeShare(const Share& share);
bool DeserializeShare(const Bytes& data, Share& share);
Hash256 ShareHash(const Share& share);
Hash256 DeriveParentOwnershipCommitment(
    const Hash256& previous_share,
    const Hash256& base_ownership_commitment);
Hash256 SharechainIdentity(const Hash256& genesis_hash);
bool AssembleCoinbaseMerkleBranch(
    const std::vector<Transaction>& transactions,
    std::vector<Hash256>& branch);
bool VerifyCoinbaseMerkleBranch(
    const Transaction& coinbase,
    const std::vector<Hash256>& branch,
    const Hash256& expected_root);
bool ValidateShare(const Share& share);

enum class ShareAddResult {
    Accepted,
    Orphan,
    Duplicate,
    Invalid,
    Capacity
};

struct ShareAddOutcome {
    ShareAddResult result{ShareAddResult::Invalid};
    bool best_changed{false};
    Hash256 hash{};
};

class ShareChain {
public:
    ShareAddOutcome Add(const Share& share);
    bool Contains(const Hash256& hash) const;
    Hash256 BestTip() const;
    std::size_t Size() const;
    std::size_t OrphanCount() const;
    bool Get(const Hash256& hash, Share& share) const;
    std::vector<Hash256> Locator(std::size_t maximum) const;
    std::vector<Share> SharesAfterLocator(
        const std::vector<Hash256>& locator,
        std::size_t maximum) const;

private:
    struct Node {
        Share share;
        Hash256 hash{};
        PowInteger cumulative_work{0};
    };

    bool Better(const Node& candidate, const Node* current) const;
    bool Connect(const Share& share, const Hash256& hash, bool& best_changed);
    bool WouldCycle(const Hash256& hash, const Hash256& parent) const;
    void ConnectOrphans(const Hash256& parent, bool& best_changed);

    mutable std::mutex mutex_;
    std::map<Hash256, Node> nodes_;
    std::map<Hash256, Share> orphans_;
    std::multimap<Hash256, Hash256> orphans_by_parent_;
    Hash256 best_tip_{};
};

} // namespace q512::pool
