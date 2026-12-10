#pragma once

#include <string_view>

namespace q512 {

enum class RejectReason
{
    None,
    BadVersion,
    BadPow,
    BadMerkle,
    BadCoinbase,
    BadReward,
    BadSignature,
    BadOwner,
    MissingInput,
    DuplicateInput,
    BadFee,
    BadDifficulty,
    BadTime,
    BadKem,
    BadMergeMining,
    InactiveFeature,
    Oversize,
    DuplicateBlock,
    MissingParent,
    ImmatureCoinbase,
    BadCheckpoint
};

struct ValidationResult
{
    RejectReason reason{RejectReason::None};

    constexpr bool IsValid() const
    {
        return reason == RejectReason::None;
    }

    constexpr explicit operator bool() const
    {
        return IsValid();
    }
};

constexpr std::string_view RejectReasonName(
    RejectReason reason)
{
    switch (reason) {
    case RejectReason::None: return "none";
    case RejectReason::BadVersion: return "bad-version";
    case RejectReason::BadPow: return "bad-pow";
    case RejectReason::BadMerkle: return "bad-merkle";
    case RejectReason::BadCoinbase: return "bad-coinbase";
    case RejectReason::BadReward: return "bad-reward";
    case RejectReason::BadSignature: return "bad-signature";
    case RejectReason::BadOwner: return "bad-owner";
    case RejectReason::MissingInput: return "missing-input";
    case RejectReason::DuplicateInput: return "duplicate-input";
    case RejectReason::BadFee: return "bad-fee";
    case RejectReason::BadDifficulty: return "bad-difficulty";
    case RejectReason::BadTime: return "bad-time";
    case RejectReason::BadKem: return "bad-kem";
    case RejectReason::BadMergeMining: return "bad-merge-mining";
    case RejectReason::InactiveFeature: return "inactive-feature";
    case RejectReason::Oversize: return "oversize";
    case RejectReason::DuplicateBlock: return "duplicate-block";
    case RejectReason::MissingParent: return "missing-parent";
    case RejectReason::ImmatureCoinbase: return "immature-coinbase";
    case RejectReason::BadCheckpoint: return "bad-checkpoint";
    }

    return "unknown";
}

} // namespace q512
