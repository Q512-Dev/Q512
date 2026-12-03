#pragma once

#include "core/types.hpp"

#include <cstddef>
#include <cstdint>

namespace q512 {

inline constexpr std::size_t ML_DSA_87_PUBLIC_KEY_SIZE = 2592;
inline constexpr std::size_t ML_DSA_87_SECRET_KEY_SIZE = 4896;
inline constexpr std::size_t ML_DSA_87_SIGNATURE_SIZE = 4627;

/* Reserved wire bounds; SLH-DSA is not implemented or active. */
inline constexpr std::size_t SLH_DSA_SHA2_192S_PUBLIC_KEY_SIZE = 48;
inline constexpr std::size_t SLH_DSA_SHA2_192S_SIGNATURE_SIZE = 16224;

inline constexpr std::size_t MAX_SIGNATURE_PUBLIC_KEY_SIZE =
    ML_DSA_87_PUBLIC_KEY_SIZE;
inline constexpr std::size_t MAX_SIGNATURE_SIZE =
    SLH_DSA_SHA2_192S_SIGNATURE_SIZE;

inline constexpr std::size_t ML_KEM_1024_PUBLIC_KEY_SIZE = 1568;
inline constexpr std::size_t ML_KEM_1024_SECRET_KEY_SIZE = 3168;
inline constexpr std::size_t ML_KEM_1024_CIPHERTEXT_SIZE = 1568;
inline constexpr std::size_t ML_KEM_1024_SHARED_SECRET_SIZE = 32;

inline constexpr std::size_t AES_256_KEY_SIZE = 32;
inline constexpr std::size_t AES_GCM_NONCE_SIZE = 12;
inline constexpr std::size_t AES_GCM_TAG_SIZE = 16;

inline constexpr std::uint8_t ENCRYPTED_PAYLOAD_VERSION_LEGACY =
    static_cast<std::uint8_t>(EncryptedPayloadFormat::LegacyV1);
inline constexpr std::uint8_t ENCRYPTED_PAYLOAD_VERSION =
    static_cast<std::uint8_t>(
        EncryptedPayloadFormat::MlKem1024Aes256GcmV2);

} // namespace q512
