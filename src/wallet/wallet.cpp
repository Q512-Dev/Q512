#include "wallet/wallet.hpp"

#include "core/address.hpp"
#include "consensus/consensus.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <set>
#include <sys/stat.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif
#include <utility>

namespace q512 {
Bytes SerializeTransaction(const Transaction& transaction);
}

namespace q512 {

namespace {

constexpr std::array<Byte, 8> MAGIC = {
    'Q', '5', 'W', 'L', 'T', '0', '0', '1'
};

constexpr Byte FORMAT_VERSION = 3;
constexpr Byte LEGACY_FORMAT_VERSION = 2;
constexpr Byte KDF_SCRYPT = 1;
constexpr Byte CIPHER_AES_256_GCM = 1;

constexpr std::size_t SALT_SIZE = 16;
constexpr std::size_t NONCE_SIZE = 12;
constexpr std::size_t TAG_SIZE = 16;
constexpr std::size_t MAX_WALLET_FILE_SIZE = 256 * 1024;
constexpr std::size_t MAX_WALLET_CIPHERTEXT_SIZE = 192 * 1024;
constexpr std::size_t MAX_HISTORY_RECORDS = 1000;
constexpr std::uint64_t SCRYPT_N = 1ULL << 15;
constexpr std::uint64_t SCRYPT_R = 8;
constexpr std::uint64_t SCRYPT_P = 1;
constexpr std::uint64_t SCRYPT_MAXMEM = 128ULL * 1024ULL * 1024ULL;

constexpr char KEY_CHECK_MESSAGE[] = "Q512 wallet key check v1";

void Cleanse(Bytes& bytes)
{
    if (!bytes.empty()) {
        OPENSSL_cleanse(bytes.data(), bytes.size());
        bytes.clear();
    }
}

void WriteU64(Bytes& out, std::uint64_t value)
{
    for (int i = 7; i >= 0; --i) {
        out.push_back(static_cast<Byte>((value >> (i * 8)) & 0xffU));
    }
}

void WriteLengthPrefixed(Bytes& out, const Bytes& value)
{
    WriteU64(out, static_cast<std::uint64_t>(value.size()));
    out.insert(out.end(), value.begin(), value.end());
}

bool ReadU8(const Bytes& data, std::size_t& offset, Byte& value)
{
    if (offset >= data.size()) {
        return false;
    }
    value = data[offset++];
    return true;
}

bool ReadU64(const Bytes& data, std::size_t& offset, std::uint64_t& value)
{
    if (offset > data.size() ||
        data.size() - offset < 8) {
        return false;
    }
    value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | data[offset++];
    }
    return true;
}

bool ReadBytes(
    const Bytes& data,
    std::size_t& offset,
    std::uint64_t size,
    Bytes& value)
{
    if (offset > data.size() ||
        size > data.size() - offset) {
        return false;
    }
    value.assign(
        data.begin() + static_cast<std::ptrdiff_t>(offset),
        data.begin() + static_cast<std::ptrdiff_t>(offset + size));
    offset += static_cast<std::size_t>(size);
    return true;
}

bool ReadLengthPrefixed(
    const Bytes& data,
    std::size_t& offset,
    Bytes& value)
{
    std::uint64_t size = 0;
    return ReadU64(data, offset, size) &&
           ReadBytes(data, offset, size, value);
}

void WriteHash(Bytes& out, const Hash256& hash) { out.insert(out.end(), hash.begin(), hash.end()); }
bool ReadHash(const Bytes& data, std::size_t& offset, Hash256& hash) { if (offset > data.size() || data.size() - offset < hash.size()) return false; std::copy_n(data.data() + offset, hash.size(), hash.data()); offset += hash.size(); return true; }

bool WriteHistory(Bytes& out, const std::vector<WalletTransactionRecord>& history)
{
    if (history.size() > MAX_HISTORY_RECORDS) return false;
    WriteU64(out, history.size());
    for (const auto& record : history) {
        if (!MoneyRange(record.amount) || record.fee > static_cast<std::uint64_t>(MAX_MONEY)) return false;
        WriteHash(out, record.txid); out.push_back(static_cast<Byte>(record.direction)); out.push_back(static_cast<Byte>(record.state)); WriteU64(out, static_cast<std::uint64_t>(record.amount)); WriteU64(out, record.fee); WriteHash(out, record.block_hash); WriteU64(out, record.block_height);
    }
    return true;
}

bool ReadHistory(const Bytes& data, std::size_t& offset, std::vector<WalletTransactionRecord>& history)
{
    std::uint64_t count = 0; if (!ReadU64(data, offset, count) || count > MAX_HISTORY_RECORDS) return false;
    std::vector<WalletTransactionRecord> parsed; parsed.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t i = 0; i < count; ++i) {
        WalletTransactionRecord record; Byte direction = 0, state = 0; std::uint64_t amount = 0;
        if (!ReadHash(data, offset, record.txid) || !ReadU8(data, offset, direction) || !ReadU8(data, offset, state) || !ReadU64(data, offset, amount) || amount > static_cast<std::uint64_t>(MAX_MONEY) || !ReadU64(data, offset, record.fee) || record.fee > static_cast<std::uint64_t>(MAX_MONEY) || !ReadHash(data, offset, record.block_hash) || !ReadU64(data, offset, record.block_height)) return false;
        if (direction < static_cast<Byte>(WalletTransactionDirection::Incoming) || direction > static_cast<Byte>(WalletTransactionDirection::Self) || state < static_cast<Byte>(WalletTransactionState::Pending) || state > static_cast<Byte>(WalletTransactionState::Orphaned)) return false;
        record.direction = static_cast<WalletTransactionDirection>(direction); record.state = static_cast<WalletTransactionState>(state); record.amount = static_cast<Amount>(amount); parsed.push_back(std::move(record));
    }
    history = std::move(parsed); return true;
}

bool ReadFile(const std::string& path, Bytes& data)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    file.seekg(0, std::ios::end);
    const auto size = file.tellg();
    if (size < 0 ||
        static_cast<std::uint64_t>(size) >
            MAX_WALLET_FILE_SIZE) {
        return false;
    }
    file.seekg(0, std::ios::beg);
    data.resize(static_cast<std::size_t>(size));
    if (!data.empty()) {
        file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (!file) {
            data.clear();
            return false;
        }
    }
    return true;
}

bool SplitWalletPath(
    const std::string& path,
    std::string& parent,
    std::string& target_name)
{
    if (path.empty() || path.back() == '/') {
        return false;
    }

    const auto slash = path.find_last_of('/');

    if (slash == std::string::npos) {
        parent = ".";
        target_name = path;
    }
    else {
        parent = slash == 0 ? "/" : path.substr(0, slash);
        target_name = path.substr(slash + 1);
    }

    return !target_name.empty() &&
        target_name != "." &&
        target_name != "..";
}

#ifdef _WIN32
// Windows: same contract as the POSIX version below. Write a uniquely named
// temp file beside the target, flush it to disk, confirm the target was not
// swapped for something else meanwhile, then replace it in one
// MoveFileEx call with write-through.
bool WindowsRegularFileState(const std::string& path, bool& exists)
{
    const DWORD attributes = GetFileAttributesA(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        exists = false;
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    exists = true;
    return (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
                          FILE_ATTRIBUTE_DEVICE)) == 0;
}

bool AtomicWrite(const std::string& path, const Bytes& data)
{
    if (path.empty() || path.back() == '/' || path.back() == '\\') {
        return false;
    }
    const auto separator = path.find_last_of("/\\");
    const std::string target_name =
        separator == std::string::npos ? path : path.substr(separator + 1);
    if (target_name.empty() || target_name == "." || target_name == ".." ||
        target_name.find(':') != std::string::npos) {
        return false;
    }

    bool initially_exists = false;
    if (!WindowsRegularFileState(path, initially_exists)) {
        return false;
    }

    static constexpr char HEX[] = "0123456789abcdef";
    int temp_fd = -1;
    std::string temp_path;
    for (unsigned attempt = 0; attempt < 16 && temp_fd < 0; ++attempt) {
        std::array<Byte, 16> random{};
        if (RAND_bytes(random.data(), random.size()) != 1) {
            return false;
        }
        temp_path = path + ".tmp.";
        for (const Byte value : random) {
            temp_path.push_back(HEX[value >> 4]);
            temp_path.push_back(HEX[value & 0x0f]);
        }
        temp_fd = _open(
            temp_path.c_str(),
            _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY | _O_NOINHERIT,
            _S_IREAD | _S_IWRITE);
        if (temp_fd < 0 && errno != EEXIST) {
            return false;
        }
    }
    if (temp_fd < 0) {
        return false;
    }

    std::size_t written = 0;
    while (written < data.size()) {
        const std::size_t remaining = data.size() - written;
        const unsigned chunk = remaining > 0x40000000u
            ? 0x40000000u : static_cast<unsigned>(remaining);
        const int result = _write(temp_fd, data.data() + written, chunk);
        if (result <= 0) {
            _close(temp_fd);
            DeleteFileA(temp_path.c_str());
            return false;
        }
        written += static_cast<std::size_t>(result);
    }

    const bool file_durable = _commit(temp_fd) == 0;
    const bool file_closed = _close(temp_fd) == 0;
    if (!file_durable || !file_closed) {
        DeleteFileA(temp_path.c_str());
        return false;
    }

    bool now_exists = false;
    if (!WindowsRegularFileState(path, now_exists) ||
        now_exists != initially_exists) {
        DeleteFileA(temp_path.c_str());
        return false;
    }

    if (!MoveFileExA(
            temp_path.c_str(),
            path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(temp_path.c_str());
        return false;
    }
    return true;
}
#else
bool AtomicWrite(const std::string& path, const Bytes& data)
{
    std::string parent;
    std::string target_name;

    if (!SplitWalletPath(path, parent, target_name)) {
        return false;
    }

    const int directory_fd = open(
        parent.c_str(),
        O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (directory_fd < 0) {
        return false;
    }

    struct stat destination{};
    const int initial_destination_result = fstatat(
            directory_fd,
            target_name.c_str(),
            &destination,
            AT_SYMLINK_NOFOLLOW);
    if (initial_destination_result == 0) {
        if (!S_ISREG(destination.st_mode)) {
            close(directory_fd);
            return false;
        }
    }
    else if (errno != ENOENT) {
        close(directory_fd);
        return false;
    }

    static constexpr char HEX[] = "0123456789abcdef";
    int temp_fd = -1;
    std::string temp_name;
    for (unsigned attempt = 0; attempt < 16 && temp_fd < 0; ++attempt) {
        std::array<Byte, 16> random{};
        if (RAND_bytes(random.data(), random.size()) != 1) {
            close(directory_fd);
            return false;
        }
        temp_name = target_name + ".tmp.";
        temp_name.reserve(temp_name.size() + random.size() * 2);
        for (const Byte value : random) {
            temp_name.push_back(HEX[value >> 4]);
            temp_name.push_back(HEX[value & 0x0f]);
        }
        temp_fd = openat(
            directory_fd,
            temp_name.c_str(),
            O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW,
            S_IRUSR | S_IWUSR);
        if (temp_fd < 0 && errno != EEXIST) {
            close(directory_fd);
            return false;
        }
    }
    if (temp_fd < 0) {
        close(directory_fd);
        return false;
    }

    const auto cleanup = [&]() {
        if (temp_fd >= 0) {
            close(temp_fd);
            temp_fd = -1;
        }
        unlinkat(directory_fd, temp_name.c_str(), 0);
        close(directory_fd);
    };

    std::size_t written = 0;
    while (written < data.size()) {
        const ssize_t result = write(
            temp_fd,
            data.data() + written,
            data.size() - written);
        if (result < 0 && errno == EINTR) {
            continue;
        }
        if (result <= 0) {
            cleanup();
            return false;
        }
        written += static_cast<std::size_t>(result);
    }

    const bool file_durable = fsync(temp_fd) == 0;
    const bool file_closed = close(temp_fd) == 0;
    if (!file_durable || !file_closed) {
        temp_fd = -1;
        unlinkat(directory_fd, temp_name.c_str(), 0);
        close(directory_fd);
        return false;
    }
    temp_fd = -1;

    struct stat replacement{};
    const int destination_result = fstatat(
            directory_fd,
            target_name.c_str(),
            &replacement,
            AT_SYMLINK_NOFOLLOW);
    const bool destination_changed =
        initial_destination_result == 0
            ? destination_result != 0 ||
                  !S_ISREG(replacement.st_mode) ||
                  replacement.st_dev != destination.st_dev ||
                  replacement.st_ino != destination.st_ino
            : destination_result == 0 || errno != ENOENT;
    if (destination_changed) {
        unlinkat(directory_fd, temp_name.c_str(), 0);
        close(directory_fd);
        return false;
    }

    if (renameat(
            directory_fd,
            temp_name.c_str(),
            directory_fd,
            target_name.c_str()) != 0) {
        unlinkat(directory_fd, temp_name.c_str(), 0);
        close(directory_fd);
        return false;
    }

    const bool durable = fsync(directory_fd) == 0;
    const bool closed = close(directory_fd) == 0;
    return durable && closed;
}
#endif

bool DerivePasswordKey(
    const std::string& password,
    const Byte* salt,
    std::size_t salt_size,
    Bytes& key)
{
    key.resize(AES_256_KEY_SIZE);
    const int ok = EVP_PBE_scrypt(
        password.data(), password.size(), salt, salt_size,
        SCRYPT_N, SCRYPT_R, SCRYPT_P, SCRYPT_MAXMEM,
        key.data(), key.size());
    if (ok != 1) {
        Cleanse(key);
        return false;
    }
    return true;
}

bool EncryptPayload(
    const Bytes& plaintext,
    const Bytes& aad,
    const std::string& password,
    const Bytes& salt,
    const Bytes& nonce,
    Bytes& ciphertext,
    Bytes& tag)
{
    Bytes key;
    if (!DerivePasswordKey(password, salt.data(), salt.size(), key)) {
        return false;
    }

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (ctx == nullptr) {
        Cleanse(key);
        return false;
    }

    ciphertext.resize(plaintext.size() + EVP_MAX_BLOCK_LENGTH);
    tag.resize(TAG_SIZE);

    bool ok =
        EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) > 0 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(nonce.size()), nullptr) > 0 &&
        EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data()) > 0;

    int written = 0;
    if (ok && !aad.empty()) {
        ok = EVP_EncryptUpdate(ctx, nullptr, &written, aad.data(), static_cast<int>(aad.size())) > 0;
    }

    written = 0;
    if (ok && !plaintext.empty()) {
        ok = EVP_EncryptUpdate(ctx, ciphertext.data(), &written, plaintext.data(), static_cast<int>(plaintext.size())) > 0;
    }

    int final_written = 0;
    if (ok) {
        ok = EVP_EncryptFinal_ex(ctx, ciphertext.data() + written, &final_written) > 0;
    }

    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, TAG_SIZE, tag.data()) > 0;
    }

    EVP_CIPHER_CTX_free(ctx);
    Cleanse(key);

    if (!ok) {
        ciphertext.clear();
        tag.clear();
        return false;
    }

    ciphertext.resize(static_cast<std::size_t>(written + final_written));
    return true;
}

bool DecryptPayload(
    const Bytes& ciphertext,
    const Bytes& aad,
    const std::string& password,
    const Bytes& salt,
    const Bytes& nonce,
    const Bytes& tag,
    Bytes& plaintext)
{
    if (tag.size() != TAG_SIZE || nonce.size() != NONCE_SIZE) {
        return false;
    }

    Bytes key;
    if (!DerivePasswordKey(password, salt.data(), salt.size(), key)) {
        return false;
    }

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (ctx == nullptr) {
        Cleanse(key);
        return false;
    }

    plaintext.resize(ciphertext.size() + EVP_MAX_BLOCK_LENGTH);

    bool ok =
        EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) > 0 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(nonce.size()), nullptr) > 0 &&
        EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data()) > 0;

    int written = 0;
    if (ok && !aad.empty()) {
        ok = EVP_DecryptUpdate(ctx, nullptr, &written, aad.data(), static_cast<int>(aad.size())) > 0;
    }

    written = 0;
    if (ok && !ciphertext.empty()) {
        ok = EVP_DecryptUpdate(ctx, plaintext.data(), &written, ciphertext.data(), static_cast<int>(ciphertext.size())) > 0;
    }

    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, TAG_SIZE, const_cast<Byte*>(tag.data())) > 0;
    }

    int final_written = 0;
    if (ok) {
        ok = EVP_DecryptFinal_ex(ctx, plaintext.data() + written, &final_written) > 0;
    }

    EVP_CIPHER_CTX_free(ctx);
    Cleanse(key);

    if (!ok) {
        Cleanse(plaintext);
        return false;
    }

    plaintext.resize(static_cast<std::size_t>(written + final_written));
    return true;
}

bool VerifyKeyMaterial(
    const Bytes& public_key,
    const Bytes& secret_key,
    const Bytes& encryption_public_key,
    const Bytes& encryption_secret_key)
{
    if (public_key.size() !=
            ML_DSA_87_PUBLIC_KEY_SIZE ||
        secret_key.size() !=
            ML_DSA_87_SECRET_KEY_SIZE ||
        encryption_public_key.size() !=
            ML_KEM_1024_PUBLIC_KEY_SIZE ||
        encryption_secret_key.size() !=
            ML_KEM_1024_SECRET_KEY_SIZE) {
        return false;
    }

    /*
     * Verify the ML-DSA signing keypair.
     */
    const KeyPair keypair{
        public_key,
        secret_key
    };

    const Bytes check_message(
        reinterpret_cast<const Byte*>(
            KEY_CHECK_MESSAGE),
        reinterpret_cast<const Byte*>(
            KEY_CHECK_MESSAGE) +
            sizeof(KEY_CHECK_MESSAGE) - 1);

    const Signature signature =
        q512::Sign(
            check_message,
            keypair);

    if (signature.bytes.empty() ||
        !q512::Verify(
            check_message,
            signature,
            public_key)) {
        return false;
    }

    return ValidateEncryptionKeyPair(
        EncryptionKeyPair{
            encryption_public_key,
            encryption_secret_key});
}

} // namespace

Wallet::~Wallet()
{
    Close();
}

bool Wallet::Create(const std::string& path, const std::string& password)
{
    Close();
    if (path.empty() || password.empty()) return false;

    const KeyPair signing = GenerateKeyPair();
    const EncryptionKeyPair encryption = GenerateEncryptionKeyPair();
    if (signing.public_key.empty() || signing.secret_key.empty() ||
        encryption.public_key.empty() || encryption.secret_key.empty()) return false;

    path_ = path;
    public_key_ = signing.public_key;
    encryption_public_key_ = encryption.public_key;
    secret_key_ = signing.secret_key;
    encryption_secret_key_ = encryption.secret_key;
    open_ = true;
    locked_ = false;

    if (!EncryptAndWrite(path_, password)) {
        Close();
        return false;
    }
    return true;
}

bool Wallet::Open(const std::string& path)
{
    Close();
    if (path.empty() || !LoadFile(path)) return false;
    path_ = path;
    open_ = true;
    locked_ = true;
    return true;
}

bool Wallet::LoadFile(const std::string& path)
{
    Bytes file;
    if (!ReadFile(path, file) || file.size() < MAGIC.size() ||
        !std::equal(MAGIC.begin(), MAGIC.end(), file.begin())) return false;

    std::size_t offset = MAGIC.size();
    Byte version = 0, kdf = 0, cipher = 0;
    if (!ReadU8(file, offset, version) || !ReadU8(file, offset, kdf) ||
        !ReadU8(file, offset, cipher) || (version != FORMAT_VERSION && version != LEGACY_FORMAT_VERSION) ||
        kdf != KDF_SCRYPT || cipher != CIPHER_AES_256_GCM) return false;

    Bytes salt, nonce, public_key, encryption_public_key;
    if (!ReadLengthPrefixed(file, offset, salt) || !ReadLengthPrefixed(file, offset, nonce) ||
        !ReadLengthPrefixed(file, offset, public_key) || !ReadLengthPrefixed(file, offset, encryption_public_key)) return false;

    if (salt.size() != SALT_SIZE || nonce.size() != NONCE_SIZE ||
        public_key.size() != ML_DSA_87_PUBLIC_KEY_SIZE ||
        encryption_public_key.size() != ML_KEM_1024_PUBLIC_KEY_SIZE) return false;

    std::uint64_t ciphertext_size = 0;
    if (!ReadU64(file, offset, ciphertext_size) ||
        ciphertext_size > MAX_WALLET_CIPHERTEXT_SIZE) return false;
    Bytes ciphertext;
    if (!ReadBytes(file, offset, ciphertext_size, ciphertext)) return false;

    Bytes tag;
    if (!ReadLengthPrefixed(file, offset, tag) || tag.size() != TAG_SIZE || offset != file.size()) return false;

    public_key_ = std::move(public_key);
    encryption_public_key_ = std::move(encryption_public_key);
    return true;
}

bool Wallet::Unlock(const std::string& password)
{
    if (!open_ || password.empty()) return false;

    Bytes file;
    if (!ReadFile(path_, file) || file.size() < MAGIC.size() ||
        !std::equal(MAGIC.begin(), MAGIC.end(), file.begin())) return false;

    std::size_t offset = MAGIC.size();
    Byte version = 0, kdf = 0, cipher = 0;
    if (!ReadU8(file, offset, version) || !ReadU8(file, offset, kdf) || !ReadU8(file, offset, cipher) ||
        (version != FORMAT_VERSION && version != LEGACY_FORMAT_VERSION) || kdf != KDF_SCRYPT || cipher != CIPHER_AES_256_GCM) return false;

    Bytes salt, nonce, public_key, encryption_public_key;
    if (!ReadLengthPrefixed(file, offset, salt) || !ReadLengthPrefixed(file, offset, nonce) ||
        !ReadLengthPrefixed(file, offset, public_key) || !ReadLengthPrefixed(file, offset, encryption_public_key)) return false;

    std::uint64_t ciphertext_size = 0;
    if (!ReadU64(file, offset, ciphertext_size) ||
        ciphertext_size > MAX_WALLET_CIPHERTEXT_SIZE) return false;
    Bytes ciphertext;
    if (!ReadBytes(file, offset, ciphertext_size, ciphertext)) return false;

    Bytes tag;
    if (!ReadLengthPrefixed(file, offset, tag) || offset != file.size()) return false;
    if (salt.size() != SALT_SIZE || nonce.size() != NONCE_SIZE ||
        public_key.size() != ML_DSA_87_PUBLIC_KEY_SIZE ||
        encryption_public_key.size() != ML_KEM_1024_PUBLIC_KEY_SIZE || tag.size() != TAG_SIZE) return false;

    const std::size_t aad_size = offset -
        (sizeof(std::uint64_t) + ciphertext.size() +
         sizeof(std::uint64_t) + tag.size());
    Bytes aad(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(aad_size));

    Bytes plaintext;
    if (!DecryptPayload(ciphertext, aad, password, salt, nonce, tag, plaintext)) return false;

    std::size_t plain_offset = 0;
    Byte plain_version = 0;
    if (!ReadU8(plaintext, plain_offset, plain_version) || plain_version != version) {
        Cleanse(plaintext);
        return false;
    }

    Bytes secret_key, encryption_secret_key;
    if (!ReadLengthPrefixed(plaintext, plain_offset, secret_key) ||
        !ReadLengthPrefixed(plaintext, plain_offset, encryption_secret_key) ||
        secret_key.size() != ML_DSA_87_SECRET_KEY_SIZE ||
        encryption_secret_key.size() !=
            ML_KEM_1024_SECRET_KEY_SIZE) {
        Cleanse(secret_key);
        Cleanse(encryption_secret_key);
        Cleanse(plaintext);
        return false;
    }

    std::vector<WalletTransactionRecord> history;
    if ((version == FORMAT_VERSION && (!ReadHistory(plaintext, plain_offset, history) || plain_offset != plaintext.size())) ||
        (version == LEGACY_FORMAT_VERSION && plain_offset != plaintext.size())) {
        Cleanse(secret_key); Cleanse(encryption_secret_key); Cleanse(plaintext); return false;
    }
    const bool valid = VerifyKeyMaterial(public_key, secret_key, encryption_public_key, encryption_secret_key);
    Cleanse(plaintext);
    if (!valid) {
        Cleanse(secret_key);
        Cleanse(encryption_secret_key);
        return false;
    }

    Cleanse(secret_key_);
    Cleanse(encryption_secret_key_);
    secret_key_ = std::move(secret_key);
    encryption_secret_key_ = std::move(encryption_secret_key);
    public_key_ = std::move(public_key);
    encryption_public_key_ = std::move(encryption_public_key);
    history_ = std::move(history);
    locked_ = false;
    return true;
}

void Wallet::Lock()
{
    Cleanse(secret_key_);
    Cleanse(encryption_secret_key_);
    locked_ = true;
}

bool Wallet::IsLocked() const { return !open_ || locked_; }
bool Wallet::IsOpen() const { return open_; }

bool Wallet::ChangePassword(const std::string& old_password, const std::string& new_password)
{
    if (!open_ || locked_ || old_password.empty() || new_password.empty()) return false;

    Wallet verification;
    if (!verification.Open(path_) || !verification.Unlock(old_password)) return false;
    return EncryptAndWrite(path_, new_password);
}

bool Wallet::EncryptAndWrite(const std::string& path, const std::string& password) const
{
    Bytes file;
    if (!BuildEncryptedFile(history_, password, file)) return false;
    const bool ok = AtomicWrite(path, file);
    Cleanse(file);
    return ok;
}

bool Wallet::BuildEncryptedFile(const std::vector<WalletTransactionRecord>& history, const std::string& password, Bytes& file) const
{
    if (!open_ || locked_ || public_key_.empty() || encryption_public_key_.empty() ||
        secret_key_.empty() || encryption_secret_key_.empty() || password.empty()) return false;

    Bytes salt(SALT_SIZE), nonce(NONCE_SIZE);
    if (RAND_bytes(salt.data(), salt.size()) != 1 || RAND_bytes(nonce.data(), nonce.size()) != 1) return false;

    Bytes aad;
    aad.insert(aad.end(), MAGIC.begin(), MAGIC.end());
    aad.push_back(FORMAT_VERSION);
    aad.push_back(KDF_SCRYPT);
    aad.push_back(CIPHER_AES_256_GCM);
    WriteLengthPrefixed(aad, salt);
    WriteLengthPrefixed(aad, nonce);
    WriteLengthPrefixed(aad, public_key_);
    WriteLengthPrefixed(aad, encryption_public_key_);

    Bytes plaintext;
    plaintext.push_back(FORMAT_VERSION);
    WriteLengthPrefixed(plaintext, secret_key_);
    WriteLengthPrefixed(plaintext, encryption_secret_key_);
    if (!WriteHistory(plaintext, history)) { Cleanse(plaintext); return false; }

    Bytes ciphertext, tag;
    if (!EncryptPayload(plaintext, aad, password, salt, nonce, ciphertext, tag)) {
        Cleanse(plaintext);
        return false;
    }
    Cleanse(plaintext);

    file = aad;
    WriteU64(file, ciphertext.size());
    file.insert(file.end(), ciphertext.begin(), ciphertext.end());
    WriteLengthPrefixed(file, tag);

    Cleanse(ciphertext);
    Cleanse(tag);
    return true;
}

bool Wallet::ExportEncrypted(const std::string& path) const
{
    if (!open_ || path.empty() || path == path_) return false;
    Bytes file;
    if (!ReadFile(path_, file)) return false;
    return AtomicWrite(path, file);
}

bool Wallet::ImportEncrypted(const std::string& path, const std::string& password)
{
    if (!open_ || path.empty() || password.empty()) return false;

    const std::string destination_path = path_;

    Wallet imported;
    if (!imported.Open(path) || !imported.Unlock(password)) return false;
    if (!imported.ExportEncrypted(destination_path)) return false;
    return Open(destination_path) && Unlock(password);
}

bool Wallet::Backup(const std::string& path) const { return ExportEncrypted(path); }
bool Wallet::Restore(const std::string& path, const std::string& password) { return ImportEncrypted(path, password); }

const Bytes& Wallet::PublicKey() const { return public_key_; }
const Bytes& Wallet::EncryptionPublicKey() const { return encryption_public_key_; }

bool Wallet::GetKeyPair(KeyPair& keypair) const
{
    if (!open_ || locked_) return false;
    keypair.public_key = public_key_;
    keypair.secret_key = secret_key_;
    return true;
}

bool Wallet::GetEncryptionKeyPair(EncryptionKeyPair& keypair) const
{
    if (!open_ || locked_) return false;
    keypair.public_key = encryption_public_key_;
    keypair.secret_key = encryption_secret_key_;
    return true;
}

std::string Wallet::Address(Network network) const
{
    if (!open_ || public_key_.empty()) return {};
    return AddressFromPublicKey(network, public_key_);
}

WalletBackendType Wallet::BackendType() const
{
    return WalletBackendType::SoftwareEncrypted;
}

WalletCapabilities Wallet::Capabilities() const
{
    WalletCapabilities capabilities;
    capabilities.format_version = FORMAT_VERSION;
    capabilities.signature_algorithm = SignatureAlgorithm::ML_DSA_87;
    capabilities.kem_algorithm = KemAlgorithm::ML_KEM_1024;
    capabilities.backend = BackendType();
    capabilities.can_sign = open_ && !locked_;
    capabilities.can_decrypt_notes = open_ && !locked_;
    capabilities.supports_export = open_;
    capabilities.supports_backup = open_;
    return capabilities;
}

bool Wallet::Sign(const Bytes& message, Signature& signature) const
{
    if (!open_ || locked_) return false;
    const KeyPair keypair{public_key_, secret_key_};
    signature = q512::Sign(message, keypair);
    return !signature.bytes.empty();
}

bool Wallet::DecryptNote(const EncryptedData& encrypted, Bytes& plaintext) const
{
    if (!open_ || locked_) return false;
    return q512::DecryptPayload(encrypted, encryption_secret_key_, plaintext);
}

bool Wallet::CreateSpend(
    const std::vector<WalletOutput>& available,
    const Bytes& destination_ownership_commitment,
    Amount amount,
    std::uint64_t fee,
    Transaction& transaction,
    const ChainParams& params) const
{
    return CreateSpend(
        available, destination_ownership_commitment, amount, fee,
        EncryptedPayload{}, transaction, params);
}

bool Wallet::CreateSpend(
    const std::vector<WalletOutput>& available,
    const Bytes& destination_ownership_commitment,
    Amount amount,
    std::uint64_t fee,
    const EncryptedPayload& cargo,
    Transaction& transaction,
    const ChainParams& params) const
{
    if (IsLocked() || !MoneyRange(amount) || amount <= 0 ||
        destination_ownership_commitment.size() != LEGACY_OWNER_COMMITMENT_SIZE ||
        fee > static_cast<std::uint64_t>(MAX_MONEY) ||
        static_cast<std::uint64_t>(amount) >
            static_cast<std::uint64_t>(MAX_MONEY) - fee) return false;
    const Hash256 owner_hash = OwnerCommitment(public_key_);
    const Bytes owner(owner_hash.begin(), owner_hash.end());
    std::uint64_t total = 0;
    std::set<OutPoint> selected;
    Transaction built;
    built.version = TRANSACTION_VERSION;
    for (const WalletOutput& candidate : available) {
        if (!candidate.confirmed || !candidate.spendable ||
            candidate.output.script != owner || !MoneyRange(candidate.output.value)) continue;
        if (!selected.insert(candidate.outpoint).second) continue;
        const std::uint64_t value =
            static_cast<std::uint64_t>(candidate.output.value);
        if (value > static_cast<std::uint64_t>(MAX_MONEY) - total) {
            return false;
        }
        TxInput input; input.previous = candidate.outpoint;
        built.inputs.push_back(input);
        total += value;
        if (total >= static_cast<std::uint64_t>(amount) + fee) break;
    }
    const std::uint64_t required = static_cast<std::uint64_t>(amount) + fee;
    if (total < required || built.inputs.empty()) return false;
    TxOutput recipient; recipient.value = amount; recipient.script = destination_ownership_commitment;
    built.outputs.push_back(std::move(recipient));
    if (total > required) { TxOutput change; change.value = static_cast<Amount>(total - required); change.script = owner; built.outputs.push_back(std::move(change)); }
    built.fee = fee; built.public_key = public_key_;
    // Optional encrypted cargo is covered by the signature like every other field.
    built.payload = cargo;
    if (!SignTransaction(built, secret_key_, params)) return false;
    transaction = std::move(built);
    return true;
}

bool Wallet::CreateSpendWithFeeRate(
    const std::vector<WalletOutput>& available,
    const Bytes& destination_ownership_commitment,
    Amount amount,
    WalletFeePolicy fee_policy,
    Transaction& transaction,
    WalletFeeResult& fee_result,
    const ChainParams& params) const
{
    return CreateSpendWithFeeRate(
        available, destination_ownership_commitment, amount, fee_policy,
        EncryptedPayload{}, transaction, fee_result, params);
}

bool Wallet::CreateSpendWithFeeRate(
    const std::vector<WalletOutput>& available,
    const Bytes& destination_ownership_commitment,
    Amount amount,
    WalletFeePolicy fee_policy,
    const EncryptedPayload& cargo,
    Transaction& transaction,
    WalletFeeResult& fee_result,
    const ChainParams& params) const
{
    if (fee_policy.base_units_per_byte == 0) return false;

    std::uint64_t fee = 0;
    for (std::size_t iteration = 1;
         iteration <= WALLET_FEE_CONVERGENCE_LIMIT;
         ++iteration) {
        Transaction candidate;
        if (!CreateSpend(
                available,
                destination_ownership_commitment,
                amount,
                fee,
                cargo,
                candidate,
                params)) {
            return false;
        }

        const std::size_t serialized_size =
            SerializeTransaction(candidate).size();
        if (serialized_size == 0 ||
            fee_policy.base_units_per_byte >
                static_cast<std::uint64_t>(MAX_MONEY) / serialized_size) {
            return false;
        }
        const std::uint64_t required_fee =
            fee_policy.base_units_per_byte * serialized_size;
        if (fee >= required_fee) {
            transaction = std::move(candidate);
            fee_result = {
                fee_policy.priority,
                fee_policy.base_units_per_byte,
                fee,
                serialized_size,
                iteration};
            return true;
        }
        fee = required_fee;
    }
    return false;
}

bool Wallet::PrepareSpendWithFeeRate(
    const std::vector<WalletOutput>& available,
    const Bytes& destination_ownership_commitment,
    Amount amount,
    WalletFeePolicy fee_policy,
    Transaction& unsigned_transaction,
    WalletFeeResult& fee_result) const
{
    if (!open_ || !MoneyRange(amount) || amount <= 0 ||
        destination_ownership_commitment.size() !=
            LEGACY_OWNER_COMMITMENT_SIZE ||
        fee_policy.base_units_per_byte == 0) {
        return false;
    }

    const Hash256 owner_hash = OwnerCommitment(public_key_);
    const Bytes owner(owner_hash.begin(), owner_hash.end());
    std::uint64_t fee = 0;

    for (std::size_t iteration = 1;
         iteration <= WALLET_FEE_CONVERGENCE_LIMIT;
         ++iteration) {
        if (static_cast<std::uint64_t>(amount) >
            static_cast<std::uint64_t>(MAX_MONEY) - fee) {
            return false;
        }

        Transaction candidate;
        candidate.version = TRANSACTION_VERSION;
        candidate.public_key = public_key_;
        std::uint64_t total = 0;
        std::set<OutPoint> selected;
        for (const WalletOutput& output : available) {
            if (!output.confirmed || !output.spendable ||
                output.output.script != owner ||
                !MoneyRange(output.output.value) ||
                !selected.insert(output.outpoint).second) {
                continue;
            }
            const std::uint64_t value =
                static_cast<std::uint64_t>(output.output.value);
            if (value > static_cast<std::uint64_t>(MAX_MONEY) - total) {
                return false;
            }
            candidate.inputs.push_back({output.outpoint});
            total += value;
            if (total >= static_cast<std::uint64_t>(amount) + fee) break;
        }

        const std::uint64_t required =
            static_cast<std::uint64_t>(amount) + fee;
        if (candidate.inputs.empty() || total < required) return false;
        candidate.outputs.push_back(
            {amount, destination_ownership_commitment});
        if (total > required) {
            candidate.outputs.push_back(
                {static_cast<Amount>(total - required), owner});
        }
        candidate.fee = fee;

        candidate.signature.assign(ML_DSA_87_SIGNATURE_SIZE, 0);
        const std::size_t serialized_size =
            SerializeTransaction(candidate).size();
        if (serialized_size == 0 ||
            fee_policy.base_units_per_byte >
                static_cast<std::uint64_t>(MAX_MONEY) / serialized_size) {
            return false;
        }
        const std::uint64_t required_fee =
            fee_policy.base_units_per_byte * serialized_size;
        if (fee >= required_fee) {
            candidate.signature.clear();
            unsigned_transaction = std::move(candidate);
            fee_result = {
                fee_policy.priority,
                fee_policy.base_units_per_byte,
                fee,
                serialized_size,
                iteration};
            return true;
        }
        fee = required_fee;
    }
    return false;
}

WalletBalance Wallet::Balance(const std::vector<WalletOutput>& outputs) const
{
    WalletBalance balance;
    const Hash256 owner_hash = OwnerCommitment(public_key_);
    const Bytes owner(owner_hash.begin(), owner_hash.end());
    for (const WalletOutput& output : outputs) {
        if (output.output.script != owner || !MoneyRange(output.output.value)) continue;
        if (output.confirmed) balance.confirmed += output.output.value;
        if (output.confirmed && output.spendable) balance.spendable += output.output.value;
    }
    return balance;
}

const std::vector<WalletTransactionRecord>& Wallet::History() const { return history_; }

bool Wallet::RecordPendingOutgoing(const Transaction& transaction, const std::string& password, const ChainParams& params)
{
    if (IsLocked() || password.empty() || !VerifyTransactionSignature(transaction, params)) return false;
    const TxId txid = TransactionId(transaction);
    if (std::any_of(history_.begin(), history_.end(), [&](const auto& record) { return record.txid == txid; })) return true;
    if (history_.size() >= MAX_HISTORY_RECORDS) return false;
    const Hash256 owner_hash = OwnerCommitment(public_key_);
    const Bytes owner(owner_hash.begin(), owner_hash.end());
    Amount amount = 0;
    for (const TxOutput& output : transaction.outputs) if (output.script != owner) amount += output.value;
    if (!MoneyRange(amount)) return false;
    WalletTransactionRecord record; record.txid = txid; record.direction = WalletTransactionDirection::Outgoing; record.state = WalletTransactionState::Pending; record.amount = amount; record.fee = transaction.fee;
    history_.push_back(record);
    if (EncryptAndWrite(path_, password)) return true;
    history_.pop_back(); return false;
}

bool Wallet::PreparePendingHistoryArtifact(const Hash256& proposal_id, const Transaction& transaction, const std::string& password, PendingHistoryArtifact& artifact, const ChainParams& params)
{
    if (IsLocked() || password.empty() || !VerifyTransactionSignature(transaction, params)) return false;
    const TxId txid = TransactionId(transaction);
    const Hash256 owner_hash = OwnerCommitment(public_key_);
    const Bytes owner(owner_hash.begin(), owner_hash.end());
    Amount amount = 0;
    for (const TxOutput& output : transaction.outputs) {
        if (output.script != owner && (!MoneyRange(output.value) || output.value > MAX_MONEY - amount)) return false;
        if (output.script != owner) amount += output.value;
    }
    if (!MoneyRange(amount)) return false;
    WalletTransactionRecord record; record.txid = txid; record.direction = WalletTransactionDirection::Outgoing; record.state = WalletTransactionState::Pending; record.amount = amount; record.fee = transaction.fee;
    std::vector<WalletTransactionRecord> next = history_;
    const auto existing = std::find_if(next.begin(), next.end(), [&](const auto& value) { return value.txid == txid; });
    if (existing == next.end()) next.push_back(record); else record = *existing;
    if (next.size() > MAX_HISTORY_RECORDS) return false;
    Bytes current;
    if (!ReadFile(path_, current)) return false;
    PendingHistoryArtifact prepared;
    prepared.proposal_id = proposal_id; prepared.txid = txid; prepared.transaction_authentication_hash = TransactionAuthenticationHash(transaction); prepared.base_wallet_hash = Hash256Bytes(current); prepared.record = record;
    Cleanse(current);
    if (!BuildEncryptedFile(next, password, prepared.encrypted_wallet_file)) return false;
    artifact = std::move(prepared);
    return true;
}

bool Wallet::CommitPendingHistoryArtifact(PendingHistoryArtifact& artifact, const Hash256& proposal_id, const Transaction& transaction)
{
    if (!open_ || artifact.consumed || artifact.encrypted_wallet_file.empty() || artifact.proposal_id != proposal_id || artifact.txid != TransactionId(transaction) || artifact.transaction_authentication_hash != TransactionAuthenticationHash(transaction)) return false;
    Bytes current;
    if (!ReadFile(path_, current) || Hash256Bytes(current) != artifact.base_wallet_hash) { Cleanse(current); return false; }
    Cleanse(current);
    if (!AtomicWrite(path_, artifact.encrypted_wallet_file)) return false;
    const auto existing = std::find_if(history_.begin(), history_.end(), [&](const auto& value) { return value.txid == artifact.txid; });
    if (existing == history_.end()) history_.push_back(artifact.record); else *existing = artifact.record;
    artifact.consumed = true;
    Cleanse(artifact.encrypted_wallet_file);
    return true;
}

bool Wallet::ReplaceHistory(const std::vector<WalletTransactionRecord>& records, const std::string& password)
{
    if (IsLocked() || password.empty() || records.size() > MAX_HISTORY_RECORDS) return false;
    const auto prior = history_; history_ = records;
    if (EncryptAndWrite(path_, password)) return true;
    history_ = prior; return false;
}

void Wallet::Close()
{
    Lock();
    public_key_.clear();
    encryption_public_key_.clear();
    history_.clear();
    path_.clear();
    open_ = false;
    locked_ = true;
}

} // namespace q512
