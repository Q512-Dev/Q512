#pragma once

#include <cstdint>

namespace q512::pool {

inline constexpr std::uint64_t SHARE_TARGET_MULTIPLIER = 256;

bool DeriveShareTargetBits(
    std::uint32_t network_bits,
    std::uint32_t& share_bits);

} // namespace q512::pool
