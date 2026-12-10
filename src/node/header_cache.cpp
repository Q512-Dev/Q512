#include "node/header_cache.hpp"

namespace q512 {

VerifiedHeaderCache::VerifiedHeaderCache(std::size_t capacity)
    : capacity_(capacity == 0 ? 1 : capacity)
{
}

void VerifiedHeaderCache::RememberLocked(const BlockHash& hash)
{
    if (!index_.emplace(hash, 0).second) return;
    order_.push_back(hash);
    while (order_.size() > capacity_) {
        index_.erase(order_.front());
        order_.pop_front();
    }
}

bool VerifiedHeaderCache::Check(
    const BlockHash& hash,
    const BlockHeader& header,
    ProofOfWorkCheck check)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (index_.find(hash) != index_.end()) return true;
    ++pow_checks_;
    if (!check(header)) return false;
    RememberLocked(hash);
    return true;
}

void VerifiedHeaderCache::Remember(const BlockHash& hash)
{
    std::lock_guard<std::mutex> lock(mutex_);
    RememberLocked(hash);
}

bool VerifiedHeaderCache::Contains(const BlockHash& hash) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return index_.find(hash) != index_.end();
}

std::size_t VerifiedHeaderCache::Size() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return index_.size();
}

std::uint64_t VerifiedHeaderCache::PowChecks() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return pow_checks_;
}

} // namespace q512
