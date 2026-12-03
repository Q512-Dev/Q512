#include "test_require.hpp"

#include <cstdint>
#include <limits>

#include "consensus/chain_params.hpp"
#include "consensus/pow.hpp"

namespace {

using q512::PowInteger;

PowInteger Target(std::uint32_t bits)
{
    q512::Hash256 target{};
    Q512_REQUIRE(q512::CompactToTarget(bits, target));
    return q512::TargetToInteger(target);
}

std::uint32_t Asert(
    std::uint32_t anchor_bits,
    std::uint64_t anchor_timestamp,
    std::uint64_t observed_timestamp,
    std::uint64_t observed_height,
    const q512::ChainParams& params)
{
    std::uint32_t bits = 0;
    Q512_REQUIRE(q512::CalculateASERTWorkRequired(
        anchor_bits, anchor_timestamp, observed_timestamp,
        observed_height, params, bits));
    return bits;
}

void TestCompactRoundTrip()
{
    constexpr std::uint32_t values[] = {
        0x207fffff, 0x1f7fffff, 0x1e0fffff, 0x1d00ffff
    };

    for (const auto bits : values) {
        q512::Hash256 target{};
        Q512_REQUIRE(q512::CompactToTarget(bits, target));
        std::uint32_t encoded = 0;
        Q512_REQUIRE(q512::TargetToCompact(target, encoded));
        q512::Hash256 roundtrip{};
        Q512_REQUIRE(q512::CompactToTarget(encoded, roundtrip));
        Q512_REQUIRE(target == roundtrip);
    }
}

void TestCompactRejectsInvalid()
{
    q512::Hash256 target{};
    Q512_REQUIRE(!q512::CompactToTarget(0x20800001, target));
    Q512_REQUIRE(!q512::CompactToTarget(0x20000000, target));
    Q512_REQUIRE(!q512::CompactToTarget(0x22000001, target));
    std::uint32_t encoded = 0;
    Q512_REQUIRE(!q512::TargetToCompact(target, encoded));
}

void TestCompactDeterministicProperties()
{
    constexpr std::uint32_t mantissas[] = {1, 0x12345, 0x7fffff};

    for (std::uint32_t exponent = 3; exponent <= 32; ++exponent) {
        for (const std::uint32_t mantissa : mantissas) {
            const std::uint32_t bits = (exponent << 24) | mantissa;
            q512::Hash256 target{};
            if (!q512::CompactToTarget(bits, target)) {
                continue;
            }

            std::uint32_t encoded = 0;
            Q512_REQUIRE(q512::TargetToCompact(target, encoded));
            q512::Hash256 roundtrip{};
            Q512_REQUIRE(q512::CompactToTarget(encoded, roundtrip));
            Q512_REQUIRE(roundtrip == target);
        }
    }
}

void TestTargetIntegerConversion()
{
    q512::Hash256 target{};
    Q512_REQUIRE(q512::CompactToTarget(0x207fffff, target));
    const auto integer = q512::TargetToInteger(target);
    Q512_REQUIRE(integer > 0);
    Q512_REQUIRE(q512::IntegerToTarget(integer) == target);
}

void TestAsertEquilibriumAndKnownVectors()
{
    const q512::ChainParams params = q512::MainnetParams();
    constexpr std::uint32_t anchor_bits = 0x1f7fffff;
    constexpr std::uint64_t anchor_time = 1'000'000;
    constexpr std::uint64_t height = 120;
    const std::uint64_t ideal =
        anchor_time + height * params.target_spacing;

    Q512_REQUIRE(Asert(
        anchor_bits, anchor_time, ideal, height, params) == anchor_bits);
    Q512_REQUIRE(Asert(
        anchor_bits, anchor_time, ideal - params.asert_half_life,
        height, params) == 0x1f3fffff);
    Q512_REQUIRE(Asert(
        anchor_bits, anchor_time, ideal + params.asert_half_life,
        height, params) == 0x2000ffff);

    /* Locks the consensus 16.16 fractional-exponent polynomial. */
    Q512_REQUIRE(Asert(
        anchor_bits, anchor_time, ideal + params.asert_half_life / 2,
        height, params) == 0x2000b500);
}

void TestAsertRespondsSmoothly()
{
    const q512::ChainParams params = q512::MainnetParams();
    constexpr std::uint32_t anchor_bits = 0x1f7fffff;
    constexpr std::uint64_t anchor_time = 2'000'000;
    constexpr std::uint64_t height = 120;
    const std::uint64_t ideal =
        anchor_time + height * params.target_spacing;

    const auto twice_fast = Asert(
        anchor_bits, anchor_time,
        anchor_time + height * params.target_spacing / 2,
        height, params);
    const auto ten_times_fast = Asert(
        anchor_bits, anchor_time,
        anchor_time + height * params.target_spacing / 10,
        height, params);
    const auto twice_slow = Asert(
        anchor_bits, anchor_time,
        anchor_time + height * params.target_spacing * 2,
        height, params);
    const auto ten_times_slow = Asert(
        anchor_bits, anchor_time,
        anchor_time + height * params.target_spacing * 10,
        height, params);

    Q512_REQUIRE(Target(ten_times_fast) < Target(twice_fast));
    Q512_REQUIRE(Target(twice_fast) < Target(anchor_bits));
    Q512_REQUIRE(Target(twice_slow) > Target(anchor_bits));
    Q512_REQUIRE(Target(ten_times_slow) > Target(twice_slow));

    const auto small_fast = Asert(
        anchor_bits, anchor_time, ideal - 60, height, params);
    const auto larger_fast = Asert(
        anchor_bits, anchor_time, ideal - 120, height, params);
    Q512_REQUIRE(Target(larger_fast) < Target(small_fast));
    Q512_REQUIRE(Target(small_fast) < Target(anchor_bits));
}

void TestAsertBoundsAndInvalidInputs()
{
    q512::ChainParams params = q512::MainnetParams();
    constexpr std::uint32_t anchor_bits = 0x1f7fffff;

    const auto easiest = Asert(
        anchor_bits, 0, std::numeric_limits<std::uint64_t>::max(),
        0, params);
    Q512_REQUIRE(easiest == params.pow_limit_bits);

    const auto hardest = Asert(
        anchor_bits, std::numeric_limits<std::uint64_t>::max(), 0,
        std::numeric_limits<std::uint64_t>::max(), params);
    Q512_REQUIRE(Target(hardest) >= 1);
    Q512_REQUIRE(Target(hardest) < Target(anchor_bits));

    std::uint32_t bits = 123;
    Q512_REQUIRE(!q512::CalculateASERTWorkRequired(
        0x20000000, 0, 0, 0, params, bits));
    Q512_REQUIRE(bits == 0);

    params.asert_half_life = 0;
    Q512_REQUIRE(!q512::CalculateASERTWorkRequired(
        anchor_bits, 0, 0, 0, params, bits));
}

void TestPowAndFailurePaths()
{
    q512::BlockHeader header;
    header.version = 1;
    header.timestamp = 1;
    header.bits = 0x207fffff;

    q512::Hash256 hash1{};
    q512::Hash256 hash2{};
    q512::SetActivePowNetwork(q512::Network::Mainnet);
    Q512_REQUIRE(q512::PowHash(header, hash1));
    const q512::Hash256 expected_hash{{
        0xfb, 0x57, 0xeb, 0xed, 0x87, 0xde, 0xe8, 0x7b,
        0x3e, 0x97, 0x9f, 0x18, 0xac, 0xef, 0x40, 0xd3,
        0x3b, 0x7c, 0x85, 0x67, 0x87, 0x8a, 0x59, 0x51,
        0x9c, 0x06, 0x4a, 0x9f, 0x64, 0x3d, 0x9e, 0xd4
    }};
    Q512_REQUIRE(hash1 == expected_hash);

    /* Each network has its own RandomX key. */
    const q512::Hash256 expected_testnet_hash{{
        0x02, 0x30, 0x42, 0x38, 0x85, 0x72, 0x76, 0x1d,
        0xb1, 0x44, 0x5b, 0xc9, 0xda, 0x72, 0x02, 0xca,
        0x36, 0xa0, 0xb1, 0xbd, 0x55, 0xb7, 0x88, 0xdb,
        0xd3, 0xd0, 0x32, 0x9e, 0xf9, 0x88, 0xa5, 0x7f
    }};
    const q512::Hash256 expected_regtest_hash{{
        0x03, 0x49, 0xf2, 0x94, 0x79, 0x80, 0x03, 0x67,
        0x75, 0xcb, 0xda, 0x2f, 0x8d, 0x2a, 0xd1, 0xa3,
        0x35, 0x43, 0x12, 0xdc, 0xe9, 0x74, 0x1f, 0xe3,
        0x52, 0xbe, 0xf8, 0xc7, 0xfa, 0x4f, 0x1f, 0x27
    }};
    q512::Hash256 network_hash{};
    q512::SetActivePowNetwork(q512::Network::Testnet);
    Q512_REQUIRE(q512::PowHash(header, network_hash));
    Q512_REQUIRE(network_hash == expected_testnet_hash);
    q512::SetActivePowNetwork(q512::Network::Regtest);
    Q512_REQUIRE(q512::PowHash(header, network_hash));
    Q512_REQUIRE(network_hash == expected_regtest_hash);
    q512::SetActivePowNetwork(q512::Network::Mainnet);
    Q512_REQUIRE(q512::PowHash(header, network_hash));
    Q512_REQUIRE(network_hash == expected_hash);
    header.nonce = 1;
    Q512_REQUIRE(q512::PowHash(header, hash2));
    Q512_REQUIRE(hash1 != hash2);

    bool found = false;
    for (std::uint64_t nonce = 0; nonce < 1'000'000; ++nonce) {
        header.nonce = nonce;
        if (q512::CheckProofOfWork(header)) {
            found = true;
            break;
        }
    }
    Q512_REQUIRE(found);

    header.bits = 0x03000001;
    Q512_REQUIRE(!q512::CheckProofOfWork(header));
    header.bits = 0x207fffff;

    q512::Hash256 unchanged{};
    unchanged.fill(0xa5);
    for (const auto failure : {
            q512::testing::RandomXFailurePoint::CacheAllocation,
            q512::testing::RandomXFailurePoint::VmAllocation,
            q512::testing::RandomXFailurePoint::Calculation}) {
        q512::testing::SetRandomXFailurePoint(failure);
        q512::Hash256 output = unchanged;
        Q512_REQUIRE(!q512::PowHash(header, output));
        Q512_REQUIRE(output == unchanged);
        Q512_REQUIRE(!q512::CheckProofOfWork(header));
    }

    q512::testing::SetRandomXFailurePoint(
        q512::testing::RandomXFailurePoint::None);
    Q512_REQUIRE(q512::PowHash(header, hash1));
}

} // namespace

int main()
{
    TestCompactRoundTrip();
    TestCompactRejectsInvalid();
    TestCompactDeterministicProperties();
    TestTargetIntegerConversion();
    TestAsertEquilibriumAndKnownVectors();
    TestAsertRespondsSmoothly();
    TestAsertBoundsAndInvalidInputs();
    TestPowAndFailurePaths();
    return 0;
}
