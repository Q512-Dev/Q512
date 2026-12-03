#pragma once

#include "core/types.hpp"

namespace q512 {

constexpr bool IsKnownSignatureAlgorithm(
    SignatureAlgorithm algorithm)
{
    return algorithm == SignatureAlgorithm::ML_DSA_87 ||
        algorithm ==
            SignatureAlgorithm::SLH_DSA_SHA2_192S_RESERVED;
}

constexpr bool IsActiveSignatureAlgorithm(
    SignatureAlgorithm algorithm)
{
    return algorithm == SignatureAlgorithm::ML_DSA_87;
}

constexpr bool IsKnownKemAlgorithm(
    KemAlgorithm algorithm)
{
    return algorithm == KemAlgorithm::ML_KEM_1024;
}

constexpr bool IsActiveKemAlgorithm(
    KemAlgorithm algorithm)
{
    return algorithm == KemAlgorithm::ML_KEM_1024;
}

constexpr bool IsKnownHashAlgorithm(
    HashAlgorithm algorithm)
{
    return algorithm == HashAlgorithm::SHA_256;
}

constexpr bool IsActiveHashAlgorithm(
    HashAlgorithm algorithm)
{
    return algorithm == HashAlgorithm::SHA_256;
}

constexpr bool IsKnownSymmetricEncryptionAlgorithm(
    SymmetricEncryptionAlgorithm algorithm)
{
    return algorithm ==
        SymmetricEncryptionAlgorithm::AES_256_GCM;
}

constexpr bool IsKnownKdfAlgorithm(
    KdfAlgorithm algorithm)
{
    return algorithm == KdfAlgorithm::HKDF_SHA256;
}

constexpr bool IsKnownEncryptedPayloadFormat(
    EncryptedPayloadFormat format)
{
    return format == EncryptedPayloadFormat::LegacyV1 ||
        format == EncryptedPayloadFormat::MlKem1024Aes256GcmV2;
}

constexpr bool IsKnownAddressFormat(
    AddressFormat format)
{
    return format == AddressFormat::V1;
}

constexpr bool IsKnownAddressKeyType(
    AddressKeyType key_type)
{
    return key_type == AddressKeyType::ML_DSA_87;
}

constexpr bool IsKnownMergeMiningFormat(
    MergeMiningFormat format)
{
    return format == MergeMiningFormat::None ||
        format == MergeMiningFormat::Q512V1;
}

} // namespace q512
