#pragma once

#include "wallet/wallet.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace q512::wallet_cli {

inline constexpr std::size_t MAX_PASSWORD_LENGTH = 1024;

enum class Command { Help, Create, Address, Balance, ListUnspent, Send, History, Rescan, Unload };

struct Config
{
    Command command{Command::Help};
    std::string wallet_path{};
    std::optional<int> password_fd{};
    std::string rpc_host{"127.0.0.1"};
    std::uint16_t rpc_port{51213};
    Network network{Network::Mainnet};
    std::string recipient{};
    Amount amount{0};
    std::uint64_t fee{0};
    // v1.0.3 expert mode (cargo). Off unless --expert or expert=1 in --conf.
    bool expert{false};
    std::string conf_path{};
    std::vector<std::string> cargo_files{};
    std::string cargo_key{};
    std::string out_dir{};
    bool have_unload_height{false};
    std::uint64_t unload_height{0};
    std::string unload_txid{};
};

// Warning printed whenever expert mode is on.
const char* ExpertWarning() noexcept;
// True when the conf file has expert=1 (or true). Missing file is false.
bool ConfEnablesExpert(const std::string& path);
// True when the command line uses expert-only features.
bool UsesExpertFeatures(const Config& config) noexcept;

struct UnspentOutput
{
    WalletOutput wallet_output{};
    std::uint64_t originating_height{0};
    bool coinbase{false};
    std::uint64_t confirmations{0};
};

struct ScannedTransaction
{
    Transaction transaction{};
    TxId txid{};
    BlockHash block_hash{};
    std::uint64_t height{0};
    std::uint64_t index{0};
};

bool ParseArguments(int argc, char** argv, Config& config);
std::string UsageText();
bool RequiresPassword(Command command) noexcept;
bool ReadPasswordFromFd(int fd, std::string& password);
bool ReadPasswordInteractively(std::string& password);
void CleansePassword(std::string& password) noexcept;
bool ParseOwnership(const std::string& value, Network network, Bytes& commitment);
std::string OwnershipHex(const Wallet& wallet);
std::string BuildListUnspentRequest(const Bytes& commitment);
std::string BuildSendRawTransactionRequest(const Transaction& transaction);
std::string BuildScanWalletTransactionsRequest(const Bytes& commitment, std::uint64_t start_height, std::uint64_t max_blocks = 16);
bool ParseListUnspentResponse(
    const std::string& response,
    const Bytes& ownership_commitment,
    std::vector<UnspentOutput>& outputs,
    WalletBalance& balance);
bool ParseSendResponse(const std::string& response, std::string& status, std::string& txid);
bool ParseScanWalletTransactionsResponse(const std::string& response, std::uint64_t& tip_height, std::uint64_t& next_height, std::vector<ScannedTransaction>& transactions);
WalletTransactionDirection ClassifyScannedTransactionDirection(
    bool sender,
    Amount external_value) noexcept;
std::string FormatHistory(const std::vector<WalletTransactionRecord>& records, std::uint64_t tip_height);

} // namespace q512::wallet_cli
