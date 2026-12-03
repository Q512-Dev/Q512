#pragma once

#include "core/types.hpp"
#include "crypto/encryption.hpp"
#include "crypto/pq.hpp"

#include <cstdint>

namespace q512 {

/*
 * Stable wallet key-provider boundary.
 *
 * Client/UI code should depend on these capabilities rather than
 * assuming private keys are always software-managed. Future Android
 * Keystore, Apple Secure Enclave, hardware-wallet, or other providers
 * can implement the same contract without changing transaction code.
 */
enum class WalletBackendType : std::uint8_t {
    SoftwareEncrypted = 1,
    AndroidKeystore = 2,
    AppleSecureEnclave = 3,
    HardwareWallet = 4
};

struct WalletCapabilities {
    std::uint32_t format_version{1};
    SignatureAlgorithm signature_algorithm{
        SignatureAlgorithm::ML_DSA_87
    };
    KemAlgorithm kem_algorithm{
        KemAlgorithm::ML_KEM_1024
    };
    WalletBackendType backend{
        WalletBackendType::SoftwareEncrypted
    };
    bool can_sign{true};
    bool can_decrypt_notes{true};
    bool supports_export{true};
    bool supports_backup{true};
};

/*
 * Future platform/hardware providers implement this interface.
 * Raw private keys are intentionally not part of the interface.
 */
class WalletKeyProvider
{
public:
    virtual ~WalletKeyProvider() = default;

    virtual WalletBackendType BackendType() const = 0;
    virtual WalletCapabilities Capabilities() const = 0;

    virtual bool IsLocked() const = 0;

    virtual bool Sign(
        const Bytes& message,
        Signature& signature) = 0;

    virtual bool DecryptNote(
        const EncryptedData& encrypted,
        Bytes& plaintext) = 0;
};

} // namespace q512
