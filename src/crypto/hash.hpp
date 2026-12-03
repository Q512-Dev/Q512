#pragma once

#include "core/types.hpp"

#include <stdexcept>

namespace q512 {

class HashFailure final : public std::runtime_error
{
public:
    HashFailure();
};

bool TryHash256Bytes(
    const Bytes& data,
    Hash256& hash) noexcept;

Hash256 Hash256Bytes(
    const Bytes& data);

Hash256 Hash256Concat(
    const Hash256& left,
    const Hash256& right);

/*
 * Consensus ownership commitment.
 *
 * This is deliberately named separately from the generic hash
 * primitive so the transaction/UTXO protocol does not depend on
 * the implementation details of the underlying hash function.
 */
Hash256 OwnerCommitment(
    const Bytes& public_key);

namespace testing {

enum class Sha256FailurePoint
{
    None,
    Allocation,
    Initialization,
    Update,
    Finalization
};

void SetSha256FailurePoint(
    Sha256FailurePoint point) noexcept;

} // namespace testing

} // namespace q512
