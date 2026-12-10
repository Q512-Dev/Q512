#include "chain/checkpoints.hpp"

#include <array>
#include <cstdlib>

namespace q512 {

namespace {

/*
 * Launch mainnet checkpoints (genesis 442d0e84...8b38338).
 *
 * Source: the public block explorer, https://explorer.q512.dev, read-only
 * (/blocks/<height>.html and the block page it points at), fetched in two
 * independent passes on 2026-12-10 with the chain at height 4,090. Every hash
 * was cross-checked by prev/next linkage with the blocks at height-1 and
 * height+1 on the same site, and re-derived from the block header fields
 * (version, previous, merkle root, time, bits, nonce) with this code's own
 * header serialiser and hash. Timestamps are the block header times.
 */
struct RawCheckpoint
{
    std::uint64_t height;
    const char* hash;
    std::uint64_t timestamp;
};

constexpr std::array<RawCheckpoint, 9> LAUNCH_CHECKPOINTS{{
    {500, "3a549fa813248e498464ff1f487cb6f248ce66a2b0075a4f10e78d33ef60dc48", 1796500174}, /* every 500 */
    {1000, "1753935e2296be976bbf7df26a828b1721a4362e42889b3e462f3fc94772f5d0", 1796550891}, /* every 500 */
    {1500, "0ad2ce3920a0baff57f3955878db416d8a2b18e59e7c8702146ea73c0c0425d7", 1796604757}, /* every 500 */
    {2000, "17c9a7b9156faa045a1ecce3567f83b9685cd8edf9aac335a25b0ae4b9b4bd74", 1796664310}, /* every 500 */
    {2500, "d006a243796ff25b0106ce6e3013ba6b49c7d5a0a33d1e52f00ce7a38aecfd4a", 1796723842}, /* every 500 */
    {3000, "19f91ed95dc5396a640ec1bd30ca50d420d44b3c3a2216e46f312d455776e1be", 1796783844}, /* every 500 */
    {3500, "e2a8857b373e1c6736e84fc69a617ee643e52f8b6a27ecba444282e8ab0e4a26", 1796842993}, /* every 500 */
    {3890, "28558f232a64a900cffcc9ec2df719fc9854ab96785af709fbb5b17839c61e8f", 1796890944}, /* tip-200 (tip was 4,090) */
    {4000, "59bfd9dfb56392ffb45963a18ed0ba4fe425e30d521905b0a4a51372f50cef0d", 1796903064}, /* every 500 */
}};

CheckpointTable BuildLaunchTable()
{
    std::vector<Checkpoint> points;
    points.reserve(LAUNCH_CHECKPOINTS.size());
    for (const auto& raw : LAUNCH_CHECKPOINTS) {
        const auto hash = HashFromHex(raw.hash);
        if (!hash) std::abort(); /* a typo in the table above */
        points.push_back({raw.height, *hash, raw.timestamp});
    }
    return CheckpointTable(std::move(points));
}

} // namespace

const CheckpointTable& BuiltinCheckpoints(const ChainParams& params)
{
    static const CheckpointTable launch = BuildLaunchTable();
    static const CheckpointTable none{};
    return params.genesis_hash == LaunchMainnetParams().genesis_hash
        ? launch
        : none;
}

} // namespace q512
