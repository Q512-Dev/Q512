#include "wallet/cargo.hpp"

#include "consensus/consensus.hpp"
#include "crypto/crypto_constants.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>

namespace q512::cargo {

static_assert(CARGO_CAPACITY == MAX_ENCRYPTED_PAYLOAD_SIZE,
              "cargo capacity must track the consensus payload limit");

namespace {
constexpr Byte MAGIC[4] = {'Q', '5', 'C', '1'};
}

std::string SafeCargoFileName(const std::string& name)
{
    std::string base = name;
    const std::size_t slash = base.find_last_of("/\\");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    std::string out;
    for (const char c : base) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == '.' || c == '-' || c == '_' || c == ' ') out.push_back(c);
        else out.push_back('_');
    }
    while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
    if (out.size() > CARGO_MAX_NAME) {
        const std::size_t dot = out.find_last_of('.');
        std::string ext = (dot != std::string::npos && out.size() - dot <= 8) ? out.substr(dot) : std::string{};
        out = out.substr(0, CARGO_MAX_NAME - ext.size()) + ext;
    }
    if (out.empty()) out = "cargo.bin";
    return out;
}

std::size_t PackedCargoSize(const std::vector<CargoFile>& files)
{
    if (files.empty()) return 0;
    std::size_t total = CARGO_HEADER_SIZE;
    for (const auto& file : files) {
        total += CARGO_ENTRY_OVERHEAD + SafeCargoFileName(file.name).size() + file.data.size();
    }
    return total;
}

bool PackCargo(const std::vector<CargoFile>& files, Bytes& packed, std::string& error)
{
    packed.clear();
    if (files.empty()) return true;
    if (files.size() > CARGO_MAX_FILES) { error = "too many files in one cargo"; return false; }
    const std::size_t size = PackedCargoSize(files);
    if (size > CARGO_CAPACITY) {
        error = "cargo is " + std::to_string(size) + " bytes; the limit is 512";
        return false;
    }
    packed.insert(packed.end(), MAGIC, MAGIC + 4);
    packed.push_back(static_cast<Byte>(files.size()));
    for (const auto& file : files) {
        const std::string name = SafeCargoFileName(file.name);
        packed.push_back(static_cast<Byte>(name.size()));
        packed.insert(packed.end(), name.begin(), name.end());
        packed.push_back(static_cast<Byte>(file.data.size() & 0xff));
        packed.push_back(static_cast<Byte>((file.data.size() >> 8) & 0xff));
        packed.insert(packed.end(), file.data.begin(), file.data.end());
    }
    return true;
}

bool UnpackCargo(const Bytes& packed, std::vector<CargoFile>& files)
{
    files.clear();
    if (packed.empty()) return true;
    const bool tagged = packed.size() >= CARGO_HEADER_SIZE &&
        std::equal(MAGIC, MAGIC + 4, packed.begin());
    if (tagged) {
        std::vector<CargoFile> parsed;
        std::size_t at = 4;
        const std::size_t count = packed[at++];
        bool ok = count <= CARGO_MAX_FILES;
        for (std::size_t i = 0; ok && i < count; ++i) {
            if (at >= packed.size()) { ok = false; break; }
            const std::size_t name_len = packed[at++];
            if (name_len == 0 || name_len > CARGO_MAX_NAME || at + name_len + 2 > packed.size()) { ok = false; break; }
            CargoFile file;
            file.name = SafeCargoFileName(std::string(packed.begin() + at, packed.begin() + at + name_len));
            at += name_len;
            const std::size_t size = packed[at] | (static_cast<std::size_t>(packed[at + 1]) << 8);
            at += 2;
            if (at + size > packed.size()) { ok = false; break; }
            file.data.assign(packed.begin() + at, packed.begin() + at + size);
            at += size;
            parsed.push_back(std::move(file));
        }
        if (ok && at == packed.size()) { files = std::move(parsed); return true; }
    }
    files.push_back({"cargo.bin", packed});
    return true;
}

bool SealCargo(const Bytes& packed, const Bytes& recipient_cargo_key, EncryptedPayload& payload, std::string& error)
{
    if (packed.size() > CARGO_CAPACITY) { error = "cargo is over 512 bytes"; return false; }
    if (recipient_cargo_key.size() != ML_KEM_1024_PUBLIC_KEY_SIZE) { error = "cargo key is not an ML-KEM-1024 public key"; return false; }
    EncryptedData encrypted;
    if (!EncryptPayload(packed, recipient_cargo_key, encrypted)) { error = "cargo encryption failed"; return false; }
    payload.version = encrypted.version;
    payload.kem_algorithm = encrypted.kem_algorithm;
    payload.kem_ciphertext = std::move(encrypted.kem_ciphertext);
    payload.nonce = std::move(encrypted.nonce);
    payload.tag = std::move(encrypted.tag);
    payload.ciphertext = std::move(encrypted.ciphertext);
    return true;
}

bool HasCargo(const Transaction& transaction)
{
    return !transaction.payload.kem_ciphertext.empty();
}

EncryptedData CargoCiphertext(const EncryptedPayload& payload)
{
    EncryptedData data;
    data.version = payload.version;
    data.kem_algorithm = payload.kem_algorithm;
    data.kem_ciphertext = payload.kem_ciphertext;
    data.nonce = payload.nonce;
    data.tag = payload.tag;
    data.ciphertext = payload.ciphertext;
    return data;
}

std::string FormatCargoKey(const Bytes& public_key)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string out = "q51k";
    out.reserve(4 + public_key.size() * 2);
    for (const Byte b : public_key) { out.push_back(digits[b >> 4]); out.push_back(digits[b & 15]); }
    return out;
}

bool ParseCargoKey(const std::string& text, Bytes& public_key)
{
    std::string hex;
    for (const char c : text) if (!std::isspace(static_cast<unsigned char>(c))) hex.push_back(c);
    if (hex.rfind("q51k", 0) == 0) hex.erase(0, 4);
    if (hex.size() != ML_KEM_1024_PUBLIC_KEY_SIZE * 2) return false;
    Bytes out; out.reserve(ML_KEM_1024_PUBLIC_KEY_SIZE);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int hi = nibble(hex[i]), lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<Byte>((hi << 4) | lo));
    }
    public_key = std::move(out);
    return true;
}


CargoOpenStatus OpenCargo(const Wallet& wallet, const Transaction& transaction, std::vector<CargoFile>& files)
{
    files.clear();
    if (!HasCargo(transaction)) return CargoOpenStatus::NoCargo;
    Bytes plain;
    if (!wallet.DecryptNote(CargoCiphertext(transaction.payload), plain)) return CargoOpenStatus::NotForThisWallet;
    UnpackCargo(plain, files);
    return CargoOpenStatus::Opened;
}

bool WriteCargoFiles(const std::string& folder, const std::vector<CargoFile>& files,
                     std::size_t& written, std::string& error)
{
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(folder), ec);
    if (ec) { error = "could not create " + folder; return false; }
    for (const auto& file : files) {
        const auto path = std::filesystem::u8path(folder) / std::filesystem::u8path(SafeCargoFileName(file.name));
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) continue;
        out.write(reinterpret_cast<const char*>(file.data.data()), static_cast<std::streamsize>(file.data.size()));
        if (out) ++written;
    }
    return true;
}

} // namespace q512::cargo
