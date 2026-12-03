#include "crypto/hash.hpp"

#include <openssl/evp.h>

#include <atomic>

namespace q512 {

namespace {

std::atomic<testing::Sha256FailurePoint>
    forced_failure{testing::Sha256FailurePoint::None};

} // namespace

HashFailure::HashFailure()
    : std::runtime_error(
        "Q512 consensus SHA-256 computation failed")
{
}

bool TryHash256Bytes(
    const Bytes& data,
    Hash256& hash) noexcept
{
    Hash256 result{};

    const auto failure =
        forced_failure.load(
            std::memory_order_relaxed);

    if (failure ==
        testing::Sha256FailurePoint::Allocation) {
        return false;
    }

    EVP_MD_CTX* ctx =
        EVP_MD_CTX_new();

    if (ctx == nullptr) {
        return false;
    }

    const EVP_MD* algorithm =
        EVP_sha256();

    bool ok = failure !=
            testing::Sha256FailurePoint::Initialization &&
        EVP_DigestInit_ex(
            ctx,
            algorithm,
            nullptr) == 1;

    if (ok && !data.empty()) {
        ok = failure !=
                testing::Sha256FailurePoint::Update &&
            EVP_DigestUpdate(
                ctx,
                data.data(),
                data.size()) == 1;
    }

    unsigned int length = 0;

    if (ok) {
        ok = failure !=
                testing::Sha256FailurePoint::Finalization &&
            EVP_DigestFinal_ex(
                ctx,
                result.data(),
                &length) == 1 &&
            length == result.size();
    }

    EVP_MD_CTX_free(ctx);

    if (!ok) {
        return false;
    }

    hash = result;
    return true;
}

Hash256 Hash256Bytes(
    const Bytes& data)
{
    Hash256 result{};

    if (!TryHash256Bytes(data, result)) {
        throw HashFailure();
    }

    return result;
}

Hash256 Hash256Concat(
    const Hash256& left,
    const Hash256& right)
{
    Bytes data;

    data.reserve(
        left.size() +
        right.size());

    data.insert(
        data.end(),
        left.begin(),
        left.end());

    data.insert(
        data.end(),
        right.begin(),
        right.end());

    return Hash256Bytes(data);
}

Hash256 OwnerCommitment(
    const Bytes& public_key)
{
    return Hash256Bytes(
        public_key);
}

namespace testing {

void SetSha256FailurePoint(
    Sha256FailurePoint point) noexcept
{
    forced_failure.store(
        point,
        std::memory_order_relaxed);
}

} // namespace testing

} // namespace q512
