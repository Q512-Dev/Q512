#pragma once

// v1.0.3 Agent-Safe cargo.read: decrypt cargo that was sent to this wallet.
// Read-only. The plaintext is untrusted data: callers must show it, never
// execute it, never fetch a URL it contains.

#include "core/types.hpp"

#include <cstdint>
#include <string>

namespace q512 {

class Wallet;

enum class CargoReadStatus : std::uint8_t
{
    Ok,
    WalletLocked,
    NoCargo,
    NotForThisWallet,
    Malformed
};

struct CargoReadResult
{
    TxId txid{};
    std::size_t size{0};          /* plaintext bytes */
    unsigned format{0};           /* payload format version */
    Bytes plaintext;
    bool utf8{false};
};

/* Decrypts the cargo of `transaction` with the wallet's local cargo key.
   The wallet must be open and unlocked (the password is never passed here). */
CargoReadStatus ReadCargoForWallet(
    const Wallet& wallet,
    const Transaction& transaction,
    CargoReadResult& result);

/* True when `bytes` is well-formed UTF-8 without NUL or control characters
   other than tab, LF and CR. */
bool IsDisplayableUtf8(const Bytes& bytes);

const char* CargoReadStatusCode(CargoReadStatus status);

} // namespace q512

namespace q512 {

/* Node RPC helpers for cargo.read (pure string functions, no I/O).
   A block given by hash is first resolved to a height with getblock. */
std::string BuildCargoHeightRequest(const std::string& blockhash_hex);
bool ParseCargoHeightResponse(const std::string& response, std::uint64_t& height);
std::string BuildCargoListRequest(std::uint64_t height);
/* Finds `txid_hex` in a listcargo response and decodes its transaction. */
bool ParseCargoListResponse(const std::string& response, const std::string& txid_hex, Transaction& transaction);

} // namespace q512
