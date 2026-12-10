#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "consensus/chain_params.hpp"
#include "core/types.hpp"

namespace q512 {

/*
 * Hardcoded block checkpoints.
 *
 * A checkpoint pins the hash of the block at one height of the one true
 * chain. It never changes what a valid block is; it only lets a node refuse
 * history that does not pass through the pinned blocks:
 *
 *  - a block or header at a checkpoint height must have the checkpoint hash;
 *  - once the active chain has reached a checkpoint, no reorganisation may
 *    disconnect a block at or below that checkpoint;
 *  - optionally (--checkpoint-skip-sigs, default OFF) ML-DSA signature
 *    verification is skipped for blocks at or below the last checkpoint.
 *
 * There is no wire change; v1.0.0 - v1.0.2 peers interoperate unchanged.
 * The table is keyed to the launch genesis hash, so devtest/regtest chains
 * never see mainnet checkpoints.
 */
struct Checkpoint
{
    std::uint64_t height{0};
    BlockHash hash{};
    /* Block timestamp (Unix seconds), for sync-progress estimates. */
    std::uint64_t timestamp{0};
};

class CheckpointTable
{
public:
    CheckpointTable() = default;

    /* Points are sorted by height; duplicate heights are dropped. */
    explicit CheckpointTable(std::vector<Checkpoint> points)
        : points_(std::move(points))
    {
        std::sort(points_.begin(), points_.end(),
                  [](const Checkpoint& a, const Checkpoint& b) {
                      return a.height < b.height;
                  });
        points_.erase(
            std::unique(points_.begin(), points_.end(),
                        [](const Checkpoint& a, const Checkpoint& b) {
                            return a.height == b.height;
                        }),
            points_.end());
    }

    bool Empty() const noexcept { return points_.empty(); }
    std::size_t Size() const noexcept { return points_.size(); }
    const std::vector<Checkpoint>& Points() const noexcept { return points_; }

    /* The checkpoint exactly at this height, or nullptr. */
    const Checkpoint* At(std::uint64_t height) const noexcept
    {
        const auto it = std::lower_bound(
            points_.begin(), points_.end(), height,
            [](const Checkpoint& p, std::uint64_t h) { return p.height < h; });
        return it != points_.end() && it->height == height ? &*it : nullptr;
    }

    /* The highest checkpoint whose height is <= height, or nullptr. */
    const Checkpoint* LastAtOrBelow(std::uint64_t height) const noexcept
    {
        const auto it = std::upper_bound(
            points_.begin(), points_.end(), height,
            [](std::uint64_t h, const Checkpoint& p) { return h < p.height; });
        return it == points_.begin() ? nullptr : &*(it - 1);
    }

    /* The highest checkpoint in the table, or nullptr. */
    const Checkpoint* Last() const noexcept
    {
        return points_.empty() ? nullptr : &points_.back();
    }

    /*
     * True when `hash` is acceptable as the block at `height`: either no
     * checkpoint is set there, or it matches.
     */
    bool Accepts(std::uint64_t height, const BlockHash& hash) const noexcept
    {
        const Checkpoint* point = At(height);
        return point == nullptr || point->hash == hash;
    }

    /*
     * True when a chain whose last common block with the active chain is at
     * `fork_height` may replace an active chain of height `active_height`.
     * Reorganisations that would disconnect a block at or below the last
     * checkpoint the active chain has already reached are refused.
     */
    bool AllowsFork(std::uint64_t fork_height,
                    std::uint64_t active_height) const noexcept
    {
        const Checkpoint* last = LastAtOrBelow(active_height);
        return last == nullptr || fork_height >= last->height;
    }

    /*
     * True when blocks at `height` may skip signature verification under
     * the optional fast-sync mode (only at or below the last checkpoint).
     */
    bool CoversHeight(std::uint64_t height) const noexcept
    {
        const Checkpoint* last = Last();
        return last != nullptr && height <= last->height;
    }

private:
    std::vector<Checkpoint> points_{};
};

namespace checkpoint_detail {

constexpr int HexNibble(char c) noexcept
{
    return c >= '0' && c <= '9' ? c - '0'
         : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10
         : -1;
}

} // namespace checkpoint_detail

/* 64 hex characters (as shown by the explorer) to a hash; nullopt if bad. */
inline std::optional<Hash256> HashFromHex(std::string_view hex) noexcept
{
    if (hex.size() != 64) return std::nullopt;
    Hash256 out{};
    for (std::size_t i = 0; i < 32; ++i) {
        const int hi = checkpoint_detail::HexNibble(hex[2 * i]);
        const int lo = checkpoint_detail::HexNibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        out[i] = static_cast<Byte>((hi << 4) | lo);
    }
    return out;
}

/*
 * The built-in table for a chain: the launch mainnet checkpoints when
 * `params` is the launch chain (matched by genesis hash), empty otherwise.
 */
const CheckpointTable& BuiltinCheckpoints(const ChainParams& params);

} // namespace q512
