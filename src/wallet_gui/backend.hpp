// Non-UI side of the wallet GUI: q512.conf, the RPC status poller, wallet
// history scanning, payments (with optional encrypted cargo) and unloading.
#pragma once

#include "core/types.hpp"
#include "wallet/wallet.hpp"
#include "wallet_cli/wallet_cli.hpp"
#include "wallet_gui/cargo.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace q512::gui {

// ---- q512.conf -------------------------------------------------------------
struct NodeConf
{
    std::string path;
    bool exists{false};
    std::string datadir{"data"};
    std::uint16_t port{51212};
    std::uint16_t rpcport{51213};
    std::vector<std::string> addnodes;
};
NodeConf LoadNodeConf(const std::string& path);
// Adds "addnode=<endpoint>" unless an identical active line is present.
bool AppendAddnode(const std::string& path, const std::string& endpoint, std::string& message);

// ---- small helpers ---------------------------------------------------------
std::string FormatCoins(Amount units, int min_decimals = 2);
bool ParseCoins(const std::string& text, Amount& units);
std::string HexOf(const Bytes& bytes);
std::string HexOf(const Hash256& hash);
// Accepts a q51 address or 64 hex characters.
bool ParsePayout(const std::string& text, Bytes& commitment);
// Miner stdout: both the 5 s aggregate "threads=N hashes=H H/s=R"
// and the per-block "height=N hashes=H H/s=R submit=..." lines.
bool ParseMinerLine(const std::string& line, double& hs, std::uint64_t& hashes, bool& have_hs, bool& have_hashes);
enum class MinerSubmitKind { None, Accepted, SideChain, Other };
MinerSubmitKind ParseMinerSubmit(const std::string& line);
std::string JsonField(const std::string& json, const std::string& key); // raw value text
std::string PrettyJson(const std::string& json);
// "getblock hash=ab.." -> {"method":"getblock","hash":"ab.."}; raw JSON passes through.
bool ConsoleToJson(const std::string& line, std::string& json, std::string& error);

// ---- history ---------------------------------------------------------------
struct HistoryRow
{
    TxId txid{};
    std::uint64_t height{0};
    WalletTransactionDirection direction{WalletTransactionDirection::Incoming};
    Amount amount{0};          // Incoming: paid to us; Sent: paid out; Self: the amount paid to ourselves
    std::uint64_t fee{0};
    bool coinbase{false};
    bool cargo{false};
};

// ---- status poller ---------------------------------------------------------
struct NodeStatus
{
    bool online{false};
    std::uint64_t height{0};
    std::string tip;
    std::string genesis;
    std::uint64_t tiptime{0};
    std::size_t peers{0};
    std::vector<std::string> peer_addrs;
    /* v1.0.1 node sync report (sync_known=false for an older node). */
    bool sync_known{false};
    bool synced{false};
    bool mining_ready{true};
    std::uint64_t peer_height{0};
    std::uint64_t behind{0};
    std::string sync_status;
    std::string upnp;             // node's UPnP status ("" for older nodes)
    std::string node_version;     // software version from getblockchaininfo ("1.0.1")
    std::string node_commit;      // short build commit from the node
    std::uint32_t bits{0};
    std::uint64_t mempool{0};
    bool wallet_ok{false};
    Amount confirmed{0};
    Amount spendable{0};
    std::size_t utxos{0};
    bool history_ready{false};
    std::vector<HistoryRow> history;   // newest first
    std::uint64_t polls{0};
};

class StatusPoller
{
public:
    StatusPoller() = default;
    ~StatusPoller();
    void Start(std::uint16_t rpc_port);
    void Stop();
    void SetWalletCommitment(const Bytes& commitment);   // empty = no wallet
    void Poke();                                         // poll now
    NodeStatus Snapshot();

private:
    void Loop();
    void PollOnce();
    void ScanHistory(std::uint64_t tip_height, const std::string& tip_hash);

    std::uint16_t rpc_port_{51213};
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::condition_variable wake_;
    bool poke_{false};
    NodeStatus status_;
    Bytes commitment_;
    // history scan state (poller thread only, copied out under mutex_)
    Bytes scanned_for_;
    std::uint64_t next_scan_height_{0};
    std::string scanned_tip_;
    std::chrono::steady_clock::time_point last_full_scan_{};
    std::vector<HistoryRow> rows_;
    std::vector<std::pair<OutPoint, Amount>> owned_;
};

// ---- payments --------------------------------------------------------------
struct PreparedPayment
{
    Transaction transaction;
    std::string recipient;
    Amount amount{0};
    std::uint64_t fee{0};
    std::size_t size{0};
    std::size_t cargo_bytes{0};
};

// Unlocks the wallet, builds and signs the payment, locks it again.
bool PreparePayment(Wallet& wallet, std::uint16_t rpc_port, const std::string& password,
                    const std::string& recipient, Amount amount, WalletFeePolicy policy,
                    const Bytes& packed_cargo, const Bytes& cargo_key,
                    PreparedPayment& out, std::string& error);
bool BroadcastPayment(Wallet& wallet, std::uint16_t rpc_port, const std::string& password,
                      const PreparedPayment& payment, std::string& txid, std::string& error);

// ---- cargo unloading -------------------------------------------------------
struct UnloadResult
{
    std::size_t transactions_scanned{0};
    std::size_t cargos_found{0};
    std::size_t cargos_opened{0};
    std::size_t files_written{0};
    std::string folder;
};
bool UnloadCargo(Wallet& wallet, std::uint16_t rpc_port, const std::string& password,
                 const std::string& out_dir, UnloadResult& result, std::string& error);
// Unloads only the cargo in one transaction (block height + txid from History).
bool UnloadCargoOf(Wallet& wallet, std::uint16_t rpc_port, const std::string& password,
                   const std::string& out_dir, std::uint64_t height, const TxId& txid,
                   UnloadResult& result, std::string& error);

} // namespace q512::gui
