#pragma once

#include "core/types.hpp"
#include "consensus/chain_params.hpp"
#include "crypto/encryption.hpp"
#include "crypto/pq.hpp"
#include "wallet/key_provider.hpp"

#include <string>
#include <vector>

namespace q512 {

struct WalletOutput
{
    OutPoint outpoint{};
    TxOutput output{};
    bool confirmed{false};
    bool spendable{false};
};

struct WalletBalance
{
    Amount confirmed{0};
    Amount spendable{0};
};

enum class WalletFeePriority : std::uint8_t
{
    Slow,
    Standard,
    Fast,
    Custom
};

constexpr std::uint64_t WALLET_SLOW_FEE_RATE = 1;
constexpr std::uint64_t WALLET_STANDARD_FEE_RATE = 2;
constexpr std::uint64_t WALLET_FAST_FEE_RATE = 4;
constexpr std::size_t WALLET_FEE_CONVERGENCE_LIMIT = 8;

struct WalletFeePolicy
{
    WalletFeePriority priority{WalletFeePriority::Standard};
    std::uint64_t base_units_per_byte{WALLET_STANDARD_FEE_RATE};

    static constexpr WalletFeePolicy Slow() noexcept
    {
        return {WalletFeePriority::Slow, WALLET_SLOW_FEE_RATE};
    }
    static constexpr WalletFeePolicy Standard() noexcept
    {
        return {WalletFeePriority::Standard, WALLET_STANDARD_FEE_RATE};
    }
    static constexpr WalletFeePolicy Fast() noexcept
    {
        return {WalletFeePriority::Fast, WALLET_FAST_FEE_RATE};
    }
    static constexpr WalletFeePolicy Custom(std::uint64_t rate) noexcept
    {
        return {WalletFeePriority::Custom, rate};
    }
};

struct WalletFeeResult
{
    WalletFeePriority priority{WalletFeePriority::Standard};
    std::uint64_t base_units_per_byte{0};
    std::uint64_t fee{0};
    std::size_t serialized_size{0};
    std::size_t iterations{0};
};

enum class WalletTransactionDirection : std::uint8_t { Incoming = 1, Outgoing = 2, Self = 3 };
enum class WalletTransactionState : std::uint8_t { Pending = 1, Confirmed = 2, Orphaned = 3 };

struct WalletTransactionRecord
{
    TxId txid{};
    WalletTransactionDirection direction{WalletTransactionDirection::Incoming};
    WalletTransactionState state{WalletTransactionState::Pending};
    Amount amount{0};
    std::uint64_t fee{0};
    BlockHash block_hash{};
    std::uint64_t block_height{0};
};

struct PendingHistoryArtifact
{
    Hash256 proposal_id{};
    TxId txid{};
    Hash256 transaction_authentication_hash{};
    Hash256 base_wallet_hash{};
    Bytes encrypted_wallet_file{};
    WalletTransactionRecord record{};
    bool consumed{false};
};

class Wallet
{
public:
    Wallet() = default;
    ~Wallet();

    Wallet(const Wallet&) = delete;
    Wallet& operator=(const Wallet&) = delete;

    bool Create(const std::string& path, const std::string& password);
    bool Open(const std::string& path);

    bool Unlock(const std::string& password);
    void Lock();
    bool IsLocked() const;
    bool IsOpen() const;

    bool ChangePassword(
        const std::string& old_password,
        const std::string& new_password);

    bool ExportEncrypted(
        const std::string& path) const;

    bool ImportEncrypted(
        const std::string& path,
        const std::string& password);

    bool Backup(
        const std::string& path) const;

    bool Restore(
        const std::string& path,
        const std::string& password);

    const Bytes& PublicKey() const;
    const Bytes& EncryptionPublicKey() const;

    bool GetKeyPair(KeyPair& keypair) const;
    bool GetEncryptionKeyPair(EncryptionKeyPair& keypair) const;

    std::string Address(Network network) const;

    /* Stable client/platform capability boundary. */
    WalletBackendType BackendType() const;
    WalletCapabilities Capabilities() const;

    /*
     * Client-facing signing/decryption operations. These keep future
     * platform-backed keys behind the wallet API instead of exposing
     * private-key storage to GUI/mobile code.
     */
    bool Sign(
        const Bytes& message,
        Signature& signature) const;

    bool DecryptNote(
        const EncryptedData& encrypted,
        Bytes& plaintext) const;

    bool CreateSpend(
        const std::vector<WalletOutput>& available,
        const Bytes& destination_ownership_commitment,
        Amount amount,
        std::uint64_t fee,
        Transaction& transaction,
        const ChainParams& params = MainnetParams()) const;

    bool CreateSpendWithFeeRate(
        const std::vector<WalletOutput>& available,
        const Bytes& destination_ownership_commitment,
        Amount amount,
        WalletFeePolicy fee_policy,
        Transaction& transaction,
        WalletFeeResult& fee_result,
        const ChainParams& params = MainnetParams()) const;

    /*
     * Same as above, but attaches an already-encrypted cargo payload
     * (at most MAX_ENCRYPTED_PAYLOAD_SIZE bytes of ciphertext) before the
     * transaction is signed. Fees grow with the cargo size automatically.
     */
    bool CreateSpend(
        const std::vector<WalletOutput>& available,
        const Bytes& destination_ownership_commitment,
        Amount amount,
        std::uint64_t fee,
        const EncryptedPayload& cargo,
        Transaction& transaction,
        const ChainParams& params = MainnetParams()) const;

    bool CreateSpendWithFeeRate(
        const std::vector<WalletOutput>& available,
        const Bytes& destination_ownership_commitment,
        Amount amount,
        WalletFeePolicy fee_policy,
        const EncryptedPayload& cargo,
        Transaction& transaction,
        WalletFeeResult& fee_result,
        const ChainParams& params = MainnetParams()) const;

    bool PrepareSpendWithFeeRate(
        const std::vector<WalletOutput>& available,
        const Bytes& destination_ownership_commitment,
        Amount amount,
        WalletFeePolicy fee_policy,
        Transaction& unsigned_transaction,
        WalletFeeResult& fee_result) const;

    WalletBalance Balance(
        const std::vector<WalletOutput>& outputs) const;

    const std::vector<WalletTransactionRecord>& History() const;
    bool RecordPendingOutgoing(const Transaction& transaction, const std::string& password, const ChainParams& params = MainnetParams());
    bool PreparePendingHistoryArtifact(const Hash256& proposal_id, const Transaction& transaction, const std::string& password, PendingHistoryArtifact& artifact, const ChainParams& params = MainnetParams());
    bool CommitPendingHistoryArtifact(PendingHistoryArtifact& artifact, const Hash256& proposal_id, const Transaction& transaction);
    bool ReplaceHistory(const std::vector<WalletTransactionRecord>& records, const std::string& password);

    void Close();

private:
    bool LoadFile(const std::string& path);
    bool EncryptAndWrite(
        const std::string& path,
        const std::string& password) const;
    bool BuildEncryptedFile(const std::vector<WalletTransactionRecord>& history, const std::string& password, Bytes& file) const;

    std::string path_;
    Bytes public_key_;
    Bytes encryption_public_key_;
    Bytes secret_key_;
    Bytes encryption_secret_key_;
    bool open_{false};
    bool locked_{true};
    std::vector<WalletTransactionRecord> history_;
};

} // namespace q512
