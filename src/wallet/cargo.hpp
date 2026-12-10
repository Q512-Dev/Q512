// Encrypted cargo: up to 512 bytes of plaintext that ride inside a payment,
// encrypted with ML-KEM-1024 + AES-256-GCM to one recipient's cargo key.
//
// Cargo is a short note channel, not a storage locker: senders and
// recipients keep their own copies of anything they care about.
//
// Shared by q512-gui and q512-wallet (v1.0.3).
//
// Several small files can share one cargo. They are packed as:
//   "Q5C1" | count:u8 | { name_len:u8 | name | size:u16le | bytes } * count
// Anything that does not start with the magic is unpacked as one raw blob.
#pragma once

#include "core/types.hpp"
#include "crypto/encryption.hpp"
#include "wallet/wallet.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace q512::cargo {

inline constexpr std::size_t CARGO_CAPACITY = 512;
inline constexpr std::size_t CARGO_HEADER_SIZE = 5;     // magic + count
inline constexpr std::size_t CARGO_ENTRY_OVERHEAD = 3;  // name_len + size
inline constexpr std::size_t CARGO_MAX_NAME = 48;
inline constexpr std::size_t CARGO_MAX_FILES = 32;

struct CargoFile
{
    std::string name;
    Bytes data;
};

// Strips folders and unsafe characters; never returns an empty name.
std::string SafeCargoFileName(const std::string& name);

// Bytes the packed cargo will use (header included). 0 for no files.
std::size_t PackedCargoSize(const std::vector<CargoFile>& files);

bool PackCargo(
    const std::vector<CargoFile>& files,
    Bytes& packed,
    std::string& error);

bool UnpackCargo(
    const Bytes& packed,
    std::vector<CargoFile>& files);

// Encrypt packed cargo to a recipient cargo key (ML-KEM-1024 public key).
bool SealCargo(
    const Bytes& packed,
    const Bytes& recipient_cargo_key,
    EncryptedPayload& payload,
    std::string& error);

bool HasCargo(const Transaction& transaction);
EncryptedData CargoCiphertext(const EncryptedPayload& payload);

// Cargo key text: "q51k" + hex of the ML-KEM-1024 public key. Plain hex
// is accepted too, and whitespace/newlines are ignored when parsing.
std::string FormatCargoKey(const Bytes& public_key);
bool ParseCargoKey(const std::string& text, Bytes& public_key);

enum class CargoOpenStatus { NoCargo, NotForThisWallet, Opened };

// Decrypts and unpacks cargo addressed to an unlocked wallet. The files are
// untrusted data from the sender.
CargoOpenStatus OpenCargo(const Wallet& wallet, const Transaction& transaction, std::vector<CargoFile>& files);

// Writes files into folder (created if needed) under SafeCargoFileName names.
bool WriteCargoFiles(const std::string& folder, const std::vector<CargoFile>& files,
                     std::size_t& written, std::string& error);

} // namespace q512::cargo
