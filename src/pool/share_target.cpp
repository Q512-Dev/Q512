#include "pool/share_target.hpp"

#include "consensus/pow.hpp"

namespace q512::pool {

bool DeriveShareTargetBits(std::uint32_t network_bits, std::uint32_t& share_bits)
{
    Hash256 network_target{};
    Hash256 maximum_target{};
    if (!CompactToTarget(network_bits, network_target) ||
        !CompactToTarget(TRIVIAL_REGTEST_POW_BITS, maximum_target)) return false;
    PowInteger target = TargetToInteger(network_target) * SHARE_TARGET_MULTIPLIER;
    const PowInteger maximum = TargetToInteger(maximum_target);
    if (target > maximum) target = maximum;
    const Hash256 expanded = IntegerToTarget(target);
    std::uint32_t compact = 0;
    if (!TargetToCompact(expanded, compact)) return false;
    Hash256 canonical{};
    if (!CompactToTarget(compact, canonical) ||
        TargetToInteger(canonical) < TargetToInteger(network_target)) return false;
    share_bits = compact;
    return true;
}

} // namespace q512::pool
