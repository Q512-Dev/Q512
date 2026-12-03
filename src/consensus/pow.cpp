#include "consensus/pow.hpp"

#include "consensus/chain_params.hpp"
#include "core/serialize.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <limits>
#include <mutex>
#include <string_view>

#include <randomx.h>

namespace q512 {

namespace {

constexpr char RANDOMX_KEY_MAINNET[] = "Q512-RandomX-Mainnet-v1";
constexpr char RANDOMX_KEY_TESTNET[] = "Q512-RandomX-Testnet-v1";
constexpr char RANDOMX_KEY_REGTEST[] = "Q512-RandomX-Regtest-v1";

std::atomic<Network> active_pow_network{Network::Mainnet};

bool IsZero(
    const Hash256& value)
{
    for (const auto byte : value) {
        if (byte != 0) {
            return false;
        }
    }

    return true;
}

std::atomic<testing::RandomXFailurePoint>
    forced_failure{testing::RandomXFailurePoint::None};

class RandomXVerifier
{
public:
    ~RandomXVerifier()
    {
        if (vm_ != nullptr) {
            randomx_destroy_vm(vm_);
        }

        if (cache_ != nullptr) {
            randomx_release_cache(cache_);
        }
    }

    bool Hash(
        const Bytes& input,
        Hash256& hash)
    {
        std::lock_guard<std::mutex> lock(mutex_);

        const auto failure =
            forced_failure.load(
                std::memory_order_relaxed);

        if (failure ==
            testing::RandomXFailurePoint::CacheAllocation) {
            return false;
        }

        const Network network =
            active_pow_network.load(std::memory_order_acquire);
        const std::string_view key = RandomXKeyForNetwork(network);

        if (cache_ != nullptr && network != cache_network_) {
            randomx_init_cache(cache_, key.data(), key.size());
            cache_network_ = network;

            if (vm_ != nullptr) {
                randomx_vm_set_cache(vm_, cache_);
            }
        }

        if (cache_ == nullptr) {
            flags_ = randomx_get_flags();
            flags_ = static_cast<randomx_flags>(
                flags_ &
                static_cast<randomx_flags>(
                    ~static_cast<int>(
                        RANDOMX_FLAG_FULL_MEM)));

            cache_ = randomx_alloc_cache(flags_);

            if (cache_ == nullptr) {
                return false;
            }

            randomx_init_cache(
                cache_,
                key.data(),
                key.size());
            cache_network_ = network;
        }

        if (failure ==
            testing::RandomXFailurePoint::VmAllocation) {
            return false;
        }

        if (vm_ == nullptr) {
            vm_ = randomx_create_vm(
                flags_,
                cache_,
                nullptr);

            if (vm_ == nullptr) {
                return false;
            }
        }

        if (failure ==
            testing::RandomXFailurePoint::Calculation) {
            return false;
        }

        Hash256 result{};

        randomx_calculate_hash(
            vm_,
            input.data(),
            input.size(),
            result.data());

        hash = result;
        return true;
    }

private:
    std::mutex mutex_;
    randomx_flags flags_{};
    randomx_cache* cache_{nullptr};
    randomx_vm* vm_{nullptr};
    Network cache_network_{Network::Mainnet};
};

RandomXVerifier& Verifier()
{
    static RandomXVerifier verifier;
    return verifier;
}

} // namespace

std::string_view RandomXKeyForNetwork(
    Network network) noexcept
{
    switch (network) {
    case Network::Mainnet:
        return RANDOMX_KEY_MAINNET;
    case Network::Testnet:
        return RANDOMX_KEY_TESTNET;
    case Network::Regtest:
        return RANDOMX_KEY_REGTEST;
    }

    return RANDOMX_KEY_MAINNET;
}

void SetActivePowNetwork(
    Network network) noexcept
{
    active_pow_network.store(network, std::memory_order_release);
}

Network ActivePowNetwork() noexcept
{
    return active_pow_network.load(std::memory_order_acquire);
}

bool CompactToTarget(
    std::uint32_t bits,
    Hash256& target)
{
    target.fill(0);

    const std::uint32_t exponent =
        bits >> 24;

    const std::uint32_t mantissa =
        bits & 0x007fffff;

    const bool negative =
        (bits & 0x00800000) != 0;

    if (negative || mantissa == 0) {
        return false;
    }

    if (exponent > 34) {
        return false;
    }

    if (exponent <= 3) {
        const std::uint32_t value =
            mantissa >>
            (8 * (3 - exponent));

        for (std::size_t i = 0;
             i < 4;
             ++i) {
            target[i] =
                static_cast<Byte>(
                    (value >> (8 * i)) & 0xff);
        }

        return !IsZero(target);
    }

    const std::size_t offset =
        exponent - 3;

    if (offset + 3 > target.size()) {
        return false;
    }

    target[offset] =
        static_cast<Byte>(
            mantissa & 0xff);

    target[offset + 1] =
        static_cast<Byte>(
            (mantissa >> 8) & 0xff);

    target[offset + 2] =
        static_cast<Byte>(
            (mantissa >> 16) & 0xff);

    return !IsZero(target);
}

PowInteger TargetToInteger(
    const Hash256& target)
{
    PowInteger value = 0;

    for (std::size_t i = target.size();
         i-- > 0;) {

        value <<= 8;
        value += target[i];
    }

    return value;
}

Hash256 IntegerToTarget(
    const PowInteger& value)
{
    Hash256 target{};

    if (value <= 0) {
        return target;
    }

    PowInteger v = value;

    for (std::size_t i = 0;
         i < target.size();
         ++i) {

        target[i] =
            static_cast<Byte>(
                (v & 0xff).convert_to<unsigned int>());

        v >>= 8;

        if (v == 0) {
            break;
        }
    }

    return target;
}

bool TargetToCompact(
    const Hash256& target,
    std::uint32_t& bits)
{
    bits = 0;

    const PowInteger value =
        TargetToInteger(target);

    if (value <= 0) {
        return false;
    }

    std::size_t size = 32;

    while (size > 0 &&
           target[size - 1] == 0) {
        --size;
    }

    if (size == 0) {
        return false;
    }

    std::uint32_t mantissa = 0;

    if (size <= 3) {
        mantissa =
            static_cast<std::uint32_t>(
                value.convert_to<std::uint32_t>())
            << (8 * (3 - size));
    } else {
        mantissa =
            static_cast<std::uint32_t>(
                ((value >> (8 * (size - 3))) &
                 0xffffff)
                    .convert_to<std::uint32_t>());
    }

    std::uint32_t exponent =
        static_cast<std::uint32_t>(size);

    if (mantissa & 0x00800000) {
        mantissa >>= 8;
        ++exponent;
    }

    if (exponent > 34) {
        return false;
    }

    bits =
        (exponent << 24) |
        (mantissa & 0x007fffff);

    Hash256 roundtrip{};
    if (!CompactToTarget(bits, roundtrip)) {
        return false;
    }

    return true;
}

bool CalculateASERTWorkRequired(
    std::uint32_t anchor_bits,
    std::uint64_t anchor_timestamp,
    std::uint64_t observed_timestamp,
    std::uint64_t observed_height,
    const ChainParams& params,
    std::uint32_t& bits)
{
    bits = 0;

    Hash256 anchor_target{};
    Hash256 pow_limit_target{};

    if (!CompactToTarget(
            anchor_bits,
            anchor_target) ||
        !CompactToTarget(
            params.pow_limit_bits,
            pow_limit_target) ||
        params.target_spacing == 0 ||
        params.asert_half_life == 0) {
        return false;
    }

    const PowInteger observed =
        PowInteger(observed_timestamp);
    const PowInteger expected =
        PowInteger(anchor_timestamp) +
        PowInteger(observed_height) *
            params.target_spacing;
    const PowInteger schedule_error =
        observed - expected;

    constexpr std::int64_t RADIX = 1LL << 16;
    constexpr std::int64_t MAX_EXPONENT = 256 * RADIX;

    PowInteger scaled =
        schedule_error * RADIX;
    PowInteger exponent =
        scaled / params.asert_half_life;
    const PowInteger division_remainder =
        scaled % params.asert_half_life;

    /* cpp_int division truncates toward zero; consensus uses floor. */
    if (scaled < 0 && division_remainder != 0) {
        --exponent;
    }

    exponent = std::clamp(
        exponent,
        PowInteger(-MAX_EXPONENT),
        PowInteger(MAX_EXPONENT));

    PowInteger shifts = exponent / RADIX;
    PowInteger fraction = exponent % RADIX;

    if (fraction < 0) {
        fraction += RADIX;
        --shifts;
    }

    const std::uint64_t frac =
        fraction.convert_to<std::uint64_t>();
    const PowInteger frac2 =
        PowInteger(frac) * frac;
    const PowInteger frac3 =
        frac2 * frac;
    const PowInteger factor =
        RADIX +
        ((PowInteger(195766423245049ULL) * frac +
          PowInteger(971821376ULL) * frac2 +
          PowInteger(5127ULL) * frac3 +
          (PowInteger(1) << 47)) >> 48);

    PowInteger target =
        TargetToInteger(anchor_target) * factor;
    target >>= 16;

    const std::int64_t shift =
        shifts.convert_to<std::int64_t>();

    if (shift < 0) {
        target >>= -shift;
    }
    else {
        target <<= shift;
    }

    const PowInteger pow_limit =
        TargetToInteger(pow_limit_target);

    target = std::clamp(
        target,
        PowInteger(1),
        pow_limit);

    const Hash256 target_bytes =
        IntegerToTarget(target);

    return TargetToCompact(
        target_bytes,
        bits);
}

bool PowHash(
    const BlockHeader& header,
    Hash256& hash)
{
    try {
        return Verifier().Hash(
            SerializeBlockHeader(header),
            hash);
    }
    catch (...) {
        return false;
    }
}

bool CheckProofOfWork(
    const BlockHeader& header)
{
    Hash256 hash{};

    if (!PowHash(header, hash)) {
        return false;
    }

    return HashMeetsProofTarget(header.bits, hash);
}

bool HashMeetsProofTarget(
    std::uint32_t bits,
    const Hash256& hash)
{
    Hash256 target{};
    if (!CompactToTarget(bits, target)) {
        return false;
    }
    for (std::size_t i = hash.size();
         i-- > 0;) {

        if (hash[i] < target[i]) {
            return true;
        }

        if (hash[i] > target[i]) {
            return false;
        }
    }

    return true;
}

struct RandomXMiningContext::State
{
    randomx_flags flags{};
    randomx_cache* cache{nullptr};

    ~State()
    {
        if (cache != nullptr) randomx_release_cache(cache);
    }
};

struct RandomXMiningWorker::State
{
    randomx_vm* vm{nullptr};

    ~State()
    {
        if (vm != nullptr) randomx_destroy_vm(vm);
    }
};

RandomXMiningContext::RandomXMiningContext() = default;
RandomXMiningContext::~RandomXMiningContext() = default;

bool RandomXMiningContext::Initialize()
{
    if (state_) return true;
    try {
        auto state = std::make_unique<State>();
        state->flags = static_cast<randomx_flags>(
            randomx_get_flags() & static_cast<randomx_flags>(
                ~static_cast<int>(RANDOMX_FLAG_FULL_MEM)));
        state->cache = randomx_alloc_cache(state->flags);
        if (state->cache == nullptr) return false;
        const std::string_view key =
            RandomXKeyForNetwork(ActivePowNetwork());
        randomx_init_cache(state->cache, key.data(), key.size());
        state_ = std::move(state);
        return true;
    }
    catch (...) { return false; }
}

bool RandomXMiningContext::CreateWorker(
    std::unique_ptr<RandomXMiningWorker>& worker)
{
    if (!state_ && !Initialize()) return false;
    try {
        auto state = std::make_unique<RandomXMiningWorker::State>();
        state->vm = randomx_create_vm(state_->flags, state_->cache, nullptr);

        if (state->vm == nullptr &&
            (state_->flags & RANDOMX_FLAG_JIT) != 0) {
            const auto portable_flags = static_cast<randomx_flags>(
                state_->flags &
                static_cast<randomx_flags>(
                    ~static_cast<int>(
                        RANDOMX_FLAG_JIT | RANDOMX_FLAG_SECURE)));

            state->vm = randomx_create_vm(
                portable_flags,
                state_->cache,
                nullptr);
        }

        if (state->vm == nullptr) return false;
        worker = std::unique_ptr<RandomXMiningWorker>(
            new RandomXMiningWorker(std::move(state)));
        return true;
    }
    catch (...) { return false; }
}

RandomXMiningWorker::RandomXMiningWorker(std::unique_ptr<State> state)
    : state_(std::move(state)) {}
RandomXMiningWorker::~RandomXMiningWorker() = default;

bool RandomXMiningWorker::Hash(const BlockHeader& header, Hash256& hash) const
{
    if (!state_ || state_->vm == nullptr) return false;
    try {
        const Bytes serialized = SerializeBlockHeader(header);
        randomx_calculate_hash(state_->vm, serialized.data(), serialized.size(), hash.data());
        return true;
    }
    catch (...) { return false; }
}

PowInteger WorkForBits(
    std::uint32_t bits)
{
    Hash256 target{};

    if (!CompactToTarget(
            bits,
            target)) {
        return 0;
    }

    const PowInteger target_value =
        TargetToInteger(target);

    return
        (PowInteger(1) << 256) /
        (target_value + 1);
}

namespace testing {

void SetRandomXFailurePoint(
    RandomXFailurePoint point) noexcept
{
    forced_failure.store(
        point,
        std::memory_order_relaxed);
}

} // namespace testing

} // namespace q512
