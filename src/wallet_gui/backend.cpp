#include "wallet_gui/backend.hpp"

#include <cstdlib>

#include "consensus/consensus.hpp"
#include "core/address.hpp"
#include "core/serialize.hpp"
#include "crypto/hash.hpp"
#include "miner/rpc_client.hpp"
#include "wallet_gui/platform.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <sstream>

namespace q512::gui {

namespace {

std::string Trim(const std::string& text)
{
    std::size_t a = 0, b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    return text.substr(a, b - a);
}

std::string Lower(std::string text)
{
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool ParsePort(const std::string& text, std::uint16_t& port)
{
    if (text.empty() || text.size() > 5) return false;
    unsigned value = 0;
    for (char c : text) { if (!std::isdigit(static_cast<unsigned char>(c))) return false; value = value * 10 + static_cast<unsigned>(c - '0'); }
    if (value == 0 || value > 65535) return false;
    port = static_cast<std::uint16_t>(value);
    return true;
}

std::uint64_t ToU64(const std::string& text)
{
    std::uint64_t value = 0;
    for (char c : text) { if (!std::isdigit(static_cast<unsigned char>(c))) break; value = value * 10 + static_cast<std::uint64_t>(c - '0'); }
    return value;
}

std::string Unquote(const std::string& value)
{
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') return value.substr(1, value.size() - 2);
    return value;
}

} // namespace

// ---- q512.conf -------------------------------------------------------------

NodeConf LoadNodeConf(const std::string& path)
{
    NodeConf conf;
    conf.path = path;
    std::vector<std::uint8_t> raw;
    if (!ReadWholeFile(path, raw, 1 << 20)) return conf;
    conf.exists = true;
    std::istringstream in(std::string(raw.begin(), raw.end()));
    std::string line;
    while (std::getline(in, line)) {
        const std::size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        line = Trim(line);
        const std::size_t eq = line.find('=');
        if (line.empty() || eq == std::string::npos) continue;
        const std::string key = Lower(Trim(line.substr(0, eq)));
        const std::string value = Trim(line.substr(eq + 1));
        if (key == "datadir") conf.datadir = value;
        else if (key == "port" || key == "p2pport") ParsePort(value, conf.port);
        else if (key == "rpcport") ParsePort(value, conf.rpcport);
        else if (key == "addnode" || key == "connect" || key == "seed") conf.addnodes.push_back(value);
    }
    return conf;
}

bool AppendAddnode(const std::string& path, const std::string& endpoint, std::string& message)
{
    const NodeConf conf = LoadNodeConf(path);
    if (!conf.exists) { message = "q512.conf not found next to the program"; return false; }
    for (const auto& existing : conf.addnodes) {
        if (Lower(existing) == Lower(endpoint)) { message = "already in q512.conf"; return true; }
    }
    std::vector<std::uint8_t> raw;
    ReadWholeFile(path, raw, 1 << 20);
    const bool crlf = std::search(raw.begin(), raw.end(), std::begin("\r\n"), std::begin("\r\n") + 2) != raw.end();
    const std::string nl = crlf ? "\r\n" : "\n";
    if (!raw.empty() && raw.back() != '\n') raw.insert(raw.end(), nl.begin(), nl.end());
    const std::string add = "addnode=" + endpoint + nl;
    raw.insert(raw.end(), add.begin(), add.end());
    if (!WriteWholeFile(path, raw)) { message = "could not write q512.conf"; return false; }
    message = "saved to q512.conf";
    return true;
}

// ---- helpers ---------------------------------------------------------------

std::string FormatCoins(Amount units, int min_decimals)
{
    const bool negative = units < 0;
    const std::uint64_t value = negative ? static_cast<std::uint64_t>(-(units + 1)) + 1 : static_cast<std::uint64_t>(units);
    std::string whole = std::to_string(value / static_cast<std::uint64_t>(COIN));
    std::string frac = std::to_string(value % static_cast<std::uint64_t>(COIN));
    frac.insert(0, 8 - frac.size(), '0');
    while (static_cast<int>(frac.size()) > min_decimals && frac.back() == '0') frac.pop_back();
    // thousands separators
    std::string grouped;
    for (std::size_t i = 0; i < whole.size(); ++i) {
        if (i != 0 && (whole.size() - i) % 3 == 0) grouped.push_back(',');
        grouped.push_back(whole[i]);
    }
    return (negative ? "-" : "") + grouped + (frac.empty() ? "" : "." + frac);
}

bool ParseCoins(const std::string& input, Amount& units)
{
    std::string text;
    for (char c : input) if (c != ',' && c != ' ') text.push_back(c);
    if (text.empty()) return false;
    const std::size_t dot = text.find('.');
    const std::string whole = text.substr(0, dot);
    std::string frac = dot == std::string::npos ? std::string{} : text.substr(dot + 1);
    if ((whole.empty() && frac.empty()) || frac.size() > 8 || whole.size() > 11) return false;
    for (char c : whole) if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    for (char c : frac) if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    frac.append(8 - frac.size(), '0');
    const std::uint64_t value = ToU64(whole.empty() ? "0" : whole) * static_cast<std::uint64_t>(COIN) + ToU64(frac);
    if (value == 0 || value > static_cast<std::uint64_t>(MAX_MONEY)) return false;
    units = static_cast<Amount>(value);
    return true;
}

std::string HexOf(const Bytes& bytes)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (Byte b : bytes) { out.push_back(digits[b >> 4]); out.push_back(digits[b & 15]); }
    return out;
}

std::string HexOf(const Hash256& hash) { return HexOf(Bytes(hash.begin(), hash.end())); }

bool ParsePayout(const std::string& input, Bytes& commitment)
{
    const std::string text = Trim(input);
    if (text.empty()) return false;
    return wallet_cli::ParseOwnership(text, Network::Mainnet, commitment) &&
        commitment.size() == LEGACY_OWNER_COMMITMENT_SIZE;
}

std::string JsonField(const std::string& json, const std::string& key)
{
    const std::string needle = "\"" + key + "\":";
    const std::size_t at = json.find(needle);
    if (at == std::string::npos) return {};
    std::size_t i = at + needle.size();
    while (i < json.size() && json[i] == ' ') ++i;
    if (i >= json.size()) return {};
    if (json[i] == '"') {
        std::size_t j = i + 1;
        while (j < json.size() && json[j] != '"') { if (json[j] == '\\') ++j; ++j; }
        return json.substr(i + 1, j - i - 1);
    }
    std::size_t j = i;
    while (j < json.size() && json[j] != ',' && json[j] != '}' && json[j] != ']') ++j;
    return Trim(json.substr(i, j - i));
}

std::string PrettyJson(const std::string& json)
{
    std::string out;
    int depth = 0;
    bool in_string = false, escaped = false;
    auto newline = [&] { out.push_back('\n'); out.append(static_cast<std::size_t>(depth) * 2, ' '); };
    for (std::size_t i = 0; i < json.size(); ++i) {
        const char c = json[i];
        if (in_string) {
            // Long hex blobs are shortened so the console stays readable.
            out.push_back(c);
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        switch (c) {
        case '"': in_string = true; out.push_back(c); break;
        case '{': case '[':
            out.push_back(c);
            if (i + 1 < json.size() && (json[i + 1] == '}' || json[i + 1] == ']')) { out.push_back(json[++i]); break; }
            ++depth; newline(); break;
        case '}': case ']': --depth; newline(); out.push_back(c); break;
        case ',': out.push_back(c); newline(); break;
        case ':': out += ": "; break;
        default: if (!std::isspace(static_cast<unsigned char>(c))) out.push_back(c);
        }
    }
    return out;
}

bool ConsoleToJson(const std::string& input, std::string& json, std::string& error)
{
    const std::string line = Trim(input);
    if (line.empty()) { error = "empty command"; return false; }
    if (line.front() == '{') { json = line; return true; }
    std::istringstream in(line);
    std::string method;
    in >> method;
    for (char c : method) if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') { error = "bad method name"; return false; }
    json = "{\"method\":\"" + method + "\"";
    std::string token;
    while (in >> token) {
        const std::size_t eq = token.find('=');
        if (eq == std::string::npos || eq == 0) { error = "arguments look like key=value (got '" + token + "')"; return false; }
        const std::string key = token.substr(0, eq);
        std::string value = token.substr(eq + 1);
        for (char c : key) if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') { error = "bad key '" + key + "'"; return false; }
        const bool numeric = !value.empty() && std::all_of(value.begin(), value.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
        if (value == "true" || value == "false" || numeric) json += ",\"" + key + "\":" + value;
        else {
            std::string escaped;
            for (char c : Unquote(value)) { if (c == '"' || c == '\\') escaped.push_back('\\'); escaped.push_back(c); }
            json += ",\"" + key + "\":\"" + escaped + "\"";
        }
    }
    json += "}";
    return true;
}

// ---- status poller ---------------------------------------------------------

StatusPoller::~StatusPoller() { Stop(); }

void StatusPoller::Start(std::uint16_t rpc_port)
{
    rpc_port_ = rpc_port;
    stop_ = false;
    thread_ = std::thread([this] { Loop(); });
}

void StatusPoller::Stop()
{
    stop_ = true;
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void StatusPoller::SetWalletCommitment(const Bytes& commitment)
{
    std::lock_guard<std::mutex> lock(mutex_);
    commitment_ = commitment;
    poke_ = true;
    wake_.notify_all();
}

void StatusPoller::Poke()
{
    std::lock_guard<std::mutex> lock(mutex_);
    poke_ = true;
    wake_.notify_all();
}

NodeStatus StatusPoller::Snapshot()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

void StatusPoller::Loop()
{
    while (!stop_) {
        PollOnce();
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait_for(lock, std::chrono::milliseconds(2000), [this] { return stop_.load() || poke_; });
        poke_ = false;
    }
}

void StatusPoller::PollOnce()
{
    miner::RpcClient rpc("127.0.0.1", rpc_port_, 2500);
    NodeStatus next;
    std::string response;
    if (!rpc.Call("{\"method\":\"getblockchaininfo\"}", response) || response.find("\"bestblockhash\"") == std::string::npos) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto polls = status_.polls;
        const auto history = status_.history;
        const bool ready = status_.history_ready;
        status_ = NodeStatus{};
        status_.polls = polls + 1;
        status_.history = history;
        status_.history_ready = ready;
        return;
    }
    next.online = true;
    next.height = ToU64(JsonField(response, "height"));
    next.tip = JsonField(response, "bestblockhash");
    next.genesis = JsonField(response, "genesis");
    next.tiptime = ToU64(JsonField(response, "tiptime"));
    next.bits = static_cast<std::uint32_t>(ToU64(JsonField(response, "bits")));
    {
        const std::string synced = JsonField(response, "synced");
        if (synced == "true" || synced == "false") {
            next.sync_known = true;
            next.synced = synced == "true";
            next.mining_ready = JsonField(response, "miningready") != "false";
            next.peer_height = ToU64(JsonField(response, "peerheight"));
            next.behind = ToU64(JsonField(response, "behind"));
            next.sync_status = JsonField(response, "syncstatus");
            next.upnp = JsonField(response, "upnp");
        }
    }
    next.node_version = JsonField(response, "version");
    next.node_commit = JsonField(response, "commit");
    if (rpc.Call("{\"method\":\"getpeerinfo\"}", response)) {
        std::size_t at = 0;
        while ((at = response.find("\"addr\":\"", at)) != std::string::npos) {
            at += 8;
            const std::size_t end = response.find('"', at);
            if (end == std::string::npos) break;
            next.peer_addrs.push_back(response.substr(at, end - at));
            at = end;
        }
        next.peers = next.peer_addrs.size();
    }
    if (rpc.Call("{\"method\":\"getmininginfo\"}", response)) {
        next.mempool = ToU64(JsonField(response, "mempooltransactions"));
    }
    Bytes commitment;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        commitment = commitment_;
    }
    if (!commitment.empty()) {
        std::vector<wallet_cli::UnspentOutput> outputs;
        WalletBalance balance;
        if (rpc.Call(wallet_cli::BuildListUnspentRequest(commitment), response) &&
            wallet_cli::ParseListUnspentResponse(response, commitment, outputs, balance)) {
            next.wallet_ok = true;
            next.confirmed = balance.confirmed;
            next.spendable = balance.spendable;
            next.utxos = outputs.size();
        }
        if (commitment != scanned_for_) {
            scanned_for_ = commitment;
            next_scan_height_ = 0;
            rows_.clear();
            owned_.clear();
            scanned_tip_.clear();
        }
        ScanHistory(next.height, next.tip);
        next.history_ready = !scanned_tip_.empty();
        next.history.assign(rows_.rbegin(), rows_.rend());
    }
    std::lock_guard<std::mutex> lock(mutex_);
    next.polls = status_.polls + 1;
    status_ = std::move(next);
}

void StatusPoller::ScanHistory(std::uint64_t tip_height, const std::string& tip_hash)
{
    if (tip_hash == scanned_tip_) return;
    const auto now = std::chrono::steady_clock::now();
    std::map<OutPoint, Amount> owned(owned_.begin(), owned_.end());
    std::vector<HistoryRow> rows = rows_;   // committed only if the scan completes
    std::uint64_t start = next_scan_height_;
    // A tip at or below what we already scanned means a reorg: start over.
    // A full rescan also runs every 2 minutes to drop orphaned rows.
    bool full = false;
    if (start > tip_height + 1 || (start == tip_height + 1 && !scanned_tip_.empty()) ||
        now - last_full_scan_ > std::chrono::minutes(2)) {
        start = 0;
        rows.clear();
        owned.clear();
        full = true;
    }
    miner::RpcClient rpc("127.0.0.1", rpc_port_, 5000);
    while (start <= tip_height && !stop_) {
        std::string response;
        std::vector<wallet_cli::ScannedTransaction> scanned;
        std::uint64_t tip = 0, next = 0;
        if (!rpc.Call(wallet_cli::BuildScanWalletTransactionsRequest(scanned_for_, start), response) ||
            !wallet_cli::ParseScanWalletTransactionsResponse(response, tip, next, scanned) || next <= start) {
            return; // try again next poll
        }
        for (const auto& item : scanned) {
            bool spends = false, creates = false;
            Amount owned_value = 0, external_value = 0;
            for (const auto& input : item.transaction.inputs) if (owned.erase(input.previous) != 0) spends = true;
            for (std::size_t i = 0; i < item.transaction.outputs.size(); ++i) {
                const auto& output = item.transaction.outputs[i];
                if (output.script == scanned_for_) { owned[{item.txid, static_cast<std::uint32_t>(i)}] = output.value; owned_value += output.value; creates = true; }
                else external_value += output.value;
            }
            const Hash256 signer = OwnerCommitment(item.transaction.public_key);
            const bool sender = !item.transaction.public_key.empty() && Bytes(signer.begin(), signer.end()) == scanned_for_;
            if (!spends && !creates && !sender) continue;
            HistoryRow row;
            row.txid = item.txid;
            row.height = item.height;
            row.coinbase = item.index == 0;
            row.cargo = HasCargo(item.transaction);
            if (sender) {
                row.direction = wallet_cli::ClassifyScannedTransactionDirection(true, external_value);
                row.fee = item.transaction.fee;
                if (row.direction == WalletTransactionDirection::Self) {
                    // Paid to ourselves: the wallet writes the payment first and
                    // the change (if any) last, so the first output is what was
                    // "sent" and "received"; the rest is change.
                    row.amount = item.transaction.outputs.empty() ? 0 : item.transaction.outputs.front().value;
                }
                else {
                    row.amount = external_value;
                }
            }
            else {
                row.direction = WalletTransactionDirection::Incoming;
                row.amount = owned_value;
            }
            rows.push_back(row);
        }
        start = next;
    }
    if (stop_) return;
    if (full) last_full_scan_ = now;
    rows_ = std::move(rows);
    owned_.assign(owned.begin(), owned.end());
    next_scan_height_ = start;
    scanned_tip_ = tip_hash;
}

// ---- payments --------------------------------------------------------------

namespace {
struct LockGuard { Wallet& wallet; ~LockGuard() { wallet.Lock(); } };
}

bool PreparePayment(Wallet& wallet, std::uint16_t rpc_port, const std::string& password,
                    const std::string& recipient, Amount amount, WalletFeePolicy policy,
                    const Bytes& packed_cargo, const Bytes& cargo_key,
                    PreparedPayment& out, std::string& error)
{
    Bytes destination;
    if (!ParsePayout(recipient, destination)) { error = "That is not a valid q51 address."; return false; }
    EncryptedPayload payload;
    if (!packed_cargo.empty()) {
        if (!SealCargo(packed_cargo, cargo_key, payload, error)) return false;
    }
    const Hash256 own = OwnerCommitment(wallet.PublicKey());
    const Bytes commitment(own.begin(), own.end());
    miner::RpcClient rpc("127.0.0.1", rpc_port, 8000);
    std::string response;
    std::vector<wallet_cli::UnspentOutput> outputs;
    WalletBalance balance;
    if (!rpc.Call(wallet_cli::BuildListUnspentRequest(commitment), response) ||
        !wallet_cli::ParseListUnspentResponse(response, commitment, outputs, balance)) {
        error = "Could not read spendable coins from the node. Is it running?";
        return false;
    }
    if (!wallet.Unlock(password)) { error = "Wrong wallet password."; return false; }
    LockGuard guard{wallet};
    std::vector<WalletOutput> available;
    for (const auto& output : outputs) available.push_back(output.wallet_output);
    Transaction transaction;
    WalletFeeResult fee;
    if (!wallet.CreateSpendWithFeeRate(available, destination, amount, policy, payload, transaction, fee)) {
        error = "Not enough spendable coins for that amount plus the network fee. Mined coins need " +
            std::to_string(COINBASE_MATURITY) + " confirmations before they can be spent.";
        return false;
    }
    out.transaction = std::move(transaction);
    out.recipient = recipient;
    out.amount = amount;
    out.fee = fee.fee;
    out.size = fee.serialized_size;
    out.cargo_bytes = packed_cargo.size();
    return true;
}

bool BroadcastPayment(Wallet& wallet, std::uint16_t rpc_port, const std::string& password,
                      const PreparedPayment& payment, std::string& txid, std::string& error)
{
    miner::RpcClient rpc("127.0.0.1", rpc_port, 8000);
    std::string response, status;
    if (!rpc.Call(wallet_cli::BuildSendRawTransactionRequest(payment.transaction), response) ||
        !wallet_cli::ParseSendResponse(response, status, txid)) {
        const std::string reason = JsonField(response, "error");
        error = "The node rejected the payment" + (reason.empty() ? std::string(".") : ": " + reason);
        return false;
    }
    if (wallet.Unlock(password)) {
        LockGuard guard{wallet};
        wallet.RecordPendingOutgoing(payment.transaction, password);
    }
    return true;
}

// ---- cargo unloading -------------------------------------------------------

namespace {
// Decrypts one scanned transaction's cargo into out_dir. Returns false only on a
// file-system error; cargo that is not for this wallet is skipped.
bool UnloadItem(Wallet& wallet, const wallet_cli::ScannedTransaction& item, const std::string& out_dir,
                UnloadResult& result, std::string& error)
{
    ++result.transactions_scanned;
    std::vector<CargoFile> files;
    const auto status = OpenCargo(wallet, item.transaction, files);
    if (status == CargoOpenStatus::NoCargo) return true;
    ++result.cargos_found;
    if (status == CargoOpenStatus::NotForThisWallet) return true; // not for us
    ++result.cargos_opened;
    const std::string folder = JoinPath(out_dir, std::to_string(item.height) + "-" + HexOf(item.txid).substr(0, 12));
    if (!MakeDirs(folder)) { error = "Could not create " + folder; return false; }
    for (const auto& file : files) {
        if (WriteWholeFile(JoinPath(folder, SafeCargoFileName(file.name)), file.data)) ++result.files_written;
    }
    return true;
}
} // namespace

bool UnloadCargo(Wallet& wallet, std::uint16_t rpc_port, const std::string& password,
                 const std::string& out_dir, UnloadResult& result, std::string& error)
{
    const Hash256 own = OwnerCommitment(wallet.PublicKey());
    const Bytes commitment(own.begin(), own.end());
    if (!wallet.Unlock(password)) { error = "Wrong wallet password."; return false; }
    LockGuard guard{wallet};
    miner::RpcClient rpc("127.0.0.1", rpc_port, 8000);
    std::uint64_t start = 0, tip = 0;
    result.folder = out_dir;
    do {
        std::string response;
        std::vector<wallet_cli::ScannedTransaction> scanned;
        std::uint64_t next = 0;
        if (!rpc.Call(wallet_cli::BuildScanWalletTransactionsRequest(commitment, start), response) ||
            !wallet_cli::ParseScanWalletTransactionsResponse(response, tip, next, scanned) || next <= start) {
            error = "Could not scan the chain. Is the node running?";
            return false;
        }
        for (const auto& item : scanned) {
            if (!UnloadItem(wallet, item, out_dir, result, error)) return false;
        }
        start = next;
    } while (start <= tip);
    return true;
}

bool UnloadCargoOf(Wallet& wallet, std::uint16_t rpc_port, const std::string& password,
                   const std::string& out_dir, std::uint64_t height, const TxId& txid,
                   UnloadResult& result, std::string& error)
{
    const Hash256 own = OwnerCommitment(wallet.PublicKey());
    const Bytes commitment(own.begin(), own.end());
    if (!wallet.Unlock(password)) { error = "Wrong wallet password."; return false; }
    LockGuard guard{wallet};
    miner::RpcClient rpc("127.0.0.1", rpc_port, 8000);
    result.folder = out_dir;
    std::string response;
    std::vector<wallet_cli::ScannedTransaction> scanned;
    std::uint64_t tip = 0, next = 0;
    if (!rpc.Call(wallet_cli::BuildScanWalletTransactionsRequest(commitment, height, 1), response) ||
        !wallet_cli::ParseScanWalletTransactionsResponse(response, tip, next, scanned)) {
        error = "Could not read that block. Is the node running?";
        return false;
    }
    for (const auto& item : scanned) {
        if (item.txid != txid) continue;
        return UnloadItem(wallet, item, out_dir, result, error);
    }
    error = "That transaction is no longer in the active chain.";
    return false;
}

bool ParseMinerLine(const std::string& line, double& hs, std::uint64_t& hashes, bool& have_hs, bool& have_hashes)
{
    have_hs = false;
    have_hashes = false;
    auto value_of = [&](const std::string& key, std::string& value) -> bool {
        std::size_t at = 0;
        while ((at = line.find(key + "=", at)) != std::string::npos) {
            if (at == 0 || line[at - 1] == ' ') {
                const std::size_t begin = at + key.size() + 1;
                const std::size_t end = line.find(' ', begin);
                value = line.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
                return !value.empty();
            }
            at += key.size();
        }
        return false;
    };
    std::string value;
    if (value_of("H/s", value)) {
        char* end = nullptr;
        const double parsed = std::strtod(value.c_str(), &end);
        if (end != value.c_str() && parsed >= 0.0) {
            hs = parsed;
            have_hs = true;
        }
    }
    if (value_of("hashes", value)) {
        char* end = nullptr;
        const unsigned long long parsed = std::strtoull(value.c_str(), &end, 10);
        if (end != value.c_str()) {
            hashes = static_cast<std::uint64_t>(parsed);
            have_hashes = true;
        }
    }
    return have_hs || have_hashes;
}

MinerSubmitKind ParseMinerSubmit(const std::string& line)
{
    std::string value;
    std::size_t at = line.find("submit=");
    if (at == std::string::npos) return MinerSubmitKind::None;
    const std::string rest = line.substr(at + 7);
    if (rest.find("accepted") != std::string::npos) return MinerSubmitKind::Accepted;
    if (rest.find("side-chain") != std::string::npos) return MinerSubmitKind::SideChain;
    return MinerSubmitKind::Other;
}

} // namespace q512::gui
