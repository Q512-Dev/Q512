#include "wallet/cargo_read.hpp"

#include "core/transaction_crypto.hpp"
#include "crypto/encryption.hpp"
#include "wallet/wallet.hpp"

namespace q512 {

namespace {

bool HasCargoPayload(const Transaction& tx)
{
    const auto& p = tx.payload;
    return !p.kem_ciphertext.empty() || !p.nonce.empty() ||
           !p.tag.empty() || !p.ciphertext.empty();
}

EncryptedData AsEncryptedData(const EncryptedPayload& p)
{
    EncryptedData data;
    data.version = p.version;
    data.kem_algorithm = p.kem_algorithm;
    data.kem_ciphertext = p.kem_ciphertext;
    data.nonce = p.nonce;
    data.tag = p.tag;
    data.ciphertext = p.ciphertext;
    return data;
}

} // namespace

CargoReadStatus ReadCargoForWallet(
    const Wallet& wallet,
    const Transaction& transaction,
    CargoReadResult& result)
{
    result = CargoReadResult{};
    result.txid = TransactionId(transaction);
    result.format = transaction.payload.version;
    if (!HasCargoPayload(transaction)) return CargoReadStatus::NoCargo;
    if (wallet.IsLocked()) return CargoReadStatus::WalletLocked;
    Bytes plain;
    if (!wallet.DecryptNote(AsEncryptedData(transaction.payload), plain)) {
        return CargoReadStatus::NotForThisWallet;
    }
    result.plaintext = std::move(plain);
    result.size = result.plaintext.size();
    result.utf8 = IsDisplayableUtf8(result.plaintext);
    return CargoReadStatus::Ok;
}

bool IsDisplayableUtf8(const Bytes& bytes)
{
    std::size_t i = 0;
    while (i < bytes.size()) {
        const unsigned char c = bytes[i];
        std::size_t length = 0;
        std::uint32_t cp = 0;
        if (c < 0x80) { length = 1; cp = c; }
        else if ((c & 0xE0) == 0xC0) { length = 2; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { length = 3; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { length = 4; cp = c & 0x07; }
        else return false;
        if (i + length > bytes.size()) return false;
        for (std::size_t k = 1; k < length; ++k) {
            const unsigned char cc = bytes[i + k];
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if ((length == 2 && cp < 0x80) || (length == 3 && cp < 0x800) ||
            (length == 4 && cp < 0x10000) || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
            return false;
        }
        if (cp < 0x20 && cp != '\t' && cp != '\n' && cp != '\r') return false;
        if (cp == 0x7F) return false;
        i += length;
    }
    return true;
}

const char* CargoReadStatusCode(CargoReadStatus status)
{
    switch (status) {
    case CargoReadStatus::Ok: return "ok";
    case CargoReadStatus::WalletLocked: return "wallet_locked";
    case CargoReadStatus::NoCargo: return "no_cargo";
    case CargoReadStatus::NotForThisWallet: return "not_for_this_wallet";
    case CargoReadStatus::Malformed: return "malformed_payload";
    }
    return "internal_error";
}

} // namespace q512

#include "core/serialize.hpp"

namespace q512 {

std::string BuildCargoHeightRequest(const std::string& blockhash_hex)
{
    return "{\"method\":\"getblock\",\"hash\":\"" + blockhash_hex + "\",\"verbosity\":1}";
}

bool ParseCargoHeightResponse(const std::string& response, std::uint64_t& height)
{
    if (response.find("\"error\"") != std::string::npos) return false;
    const std::string key = "\"height\":";
    const auto at = response.find(key);
    if (at == std::string::npos) return false;
    std::size_t i = at + key.size();
    if (i >= response.size() || response[i] < '0' || response[i] > '9') return false;
    std::uint64_t value = 0;
    for (; i < response.size() && response[i] >= '0' && response[i] <= '9'; ++i) {
        value = value * 10 + static_cast<std::uint64_t>(response[i] - '0');
    }
    height = value;
    return true;
}

std::string BuildCargoListRequest(std::uint64_t height)
{
    return "{\"method\":\"listcargo\",\"startheight\":" + std::to_string(height) +
           ",\"maxblocks\":1,\"includehex\":true}";
}

bool ParseCargoListResponse(const std::string& response, const std::string& txid_hex, Transaction& transaction)
{
    const auto at = response.find("\"txid\":\"" + txid_hex + "\"");
    if (at == std::string::npos) return false;
    const auto end_of_entry = response.find("\"txid\":\"", at + 10);
    const auto hex_at = response.find("\"hex\":\"", at);
    if (hex_at == std::string::npos || (end_of_entry != std::string::npos && hex_at > end_of_entry)) return false;
    const std::size_t begin = hex_at + 7;
    const auto close = response.find('"', begin);
    if (close == std::string::npos || (close - begin) % 2 != 0) return false;
    Bytes raw;
    raw.reserve((close - begin) / 2);
    for (std::size_t i = begin; i < close; i += 2) {
        unsigned v = 0;
        for (int n = 0; n < 2; ++n) {
            const char c = response[i + n];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
            else return false;
        }
        raw.push_back(static_cast<Byte>(v));
    }
    std::size_t offset = 0;
    return DeserializeTransaction(raw, offset, transaction) && offset == raw.size();
}

} // namespace q512
