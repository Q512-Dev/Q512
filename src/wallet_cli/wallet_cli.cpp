#include "wallet_cli/wallet_cli.hpp"

#include "consensus/consensus.hpp"
#include "core/address.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"

#include <openssl/crypto.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <fcntl.h>
#include <limits>
#ifdef _WIN32
#include <conio.h>
#include <cstdio>
#include <io.h>
#else
#include <termios.h>
#include <unistd.h>
#endif

#include <fstream>

namespace q512::wallet_cli {
namespace {

bool ParseU64(const std::string& text, std::uint64_t& value)
{
    if (text.empty()) return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

std::string Hex(const Bytes& bytes)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string text; text.reserve(bytes.size() * 2);
    for (Byte byte : bytes) { text.push_back(digits[byte >> 4]); text.push_back(digits[byte & 15]); }
    return text;
}

bool DecodeHex(const std::string& text, std::size_t size, Bytes& bytes)
{
    if (text.size() != size * 2) return false;
    const auto digit = [](char c) -> int { if (c >= '0' && c <= '9') return c - '0'; if (c >= 'a' && c <= 'f') return c - 'a' + 10; if (c >= 'A' && c <= 'F') return c - 'A' + 10; return -1; };
    Bytes decoded; decoded.reserve(size);
    for (std::size_t i = 0; i < text.size(); i += 2) { const int high = digit(text[i]); const int low = digit(text[i + 1]); if (high < 0 || low < 0) return false; decoded.push_back(static_cast<Byte>((high << 4) | low)); }
    bytes = std::move(decoded); return true;
}

bool JsonString(
    const std::string& json,
    const std::string& key,
    std::string& value,
    std::size_t from = 0,
    std::size_t maximum_length = 4096)
{
    const std::string marker = "\"" + key + "\":\"";
    const std::size_t begin = json.find(marker, from); if (begin == std::string::npos) return false;
    const std::size_t start = begin + marker.size(); const std::size_t end = json.find('"', start);
    if (end == std::string::npos || end - start > maximum_length) return false;
    value = json.substr(start, end - start); return true;
}

bool JsonU64(const std::string& json, const std::string& key, std::uint64_t& value, std::size_t from = 0)
{
    const std::string marker = "\"" + key + "\":"; const std::size_t begin = json.find(marker, from);
    if (begin == std::string::npos) return false; const char* first = json.data() + begin + marker.size();
    const auto parsed = std::from_chars(first, json.data() + json.size(), value); return parsed.ec == std::errc{};
}

bool JsonBool(const std::string& json, const std::string& key, bool& value, std::size_t from)
{
    const std::string marker = "\"" + key + "\":"; const std::size_t begin = json.find(marker, from);
    if (begin == std::string::npos) return false; const std::size_t start = begin + marker.size();
    if (json.compare(start, 4, "true") == 0) { value = true; return true; }
    if (json.compare(start, 5, "false") == 0) { value = false; return true; }
    return false;
}

#ifndef _WIN32
bool SetTerminalAttributes(int fd,const termios&attributes)
{
    for(;;){if(tcsetattr(fd,TCSAFLUSH,&attributes)==0)return true;if(errno!=EINTR)return false;}
}
#endif
} // namespace

std::string UsageText()
{
    return
        "q512-wallet create --wallet=PATH [--password-fd=N] [--network=mainnet]\n"
        "q512-wallet address --wallet=PATH [--network=mainnet]\n"
        "q512-wallet balance --wallet=PATH [--rpc-host=127.0.0.1] [--rpc-port=51213]\n"
        "q512-wallet listunspent --wallet=PATH [RPC options]\n"
        "q512-wallet history --wallet=PATH [--password-fd=N] [RPC options]\n"
        "q512-wallet rescan --wallet=PATH [--password-fd=N] [RPC options]\n"
        "q512-wallet send --wallet=PATH --recipient=ADDRESS_OR_64_HEX --amount=BASE_UNITS --fee=BASE_UNITS [--password-fd=N] [RPC options]\n"
        "\nExpert mode (off by default; enable with --expert or expert=1 in the file given by --conf=PATH):\n"
        "q512-wallet send ... --cargo=FILE [--cargo=FILE ...] --cargo-key=RECIPIENT_CARGO_KEY --expert\n"
        "q512-wallet unload --wallet=PATH --out=DIR [--height=N --txid=HEX] [--password-fd=N] [RPC options] --expert\n";
}

bool RequiresPassword(Command command) noexcept
{
    return command==Command::Create||command==Command::Send||command==Command::History||command==Command::Rescan||command==Command::Unload;
}

void CleansePassword(std::string& password) noexcept
{
    if(!password.empty())OPENSSL_cleanse(password.data(),password.size());
    password.clear();
}

bool ReadPasswordFromFd(int fd,std::string&password)
{
    CleansePassword(password);
    if(fd<0)return false;
    std::string input;
    char buffer[256];
    bool ok=true;
    for(;;){const ssize_t count=read(fd,buffer,sizeof(buffer));if(count<0&&errno==EINTR)continue;if(count<0){ok=false;break;}if(count==0)break;if(input.size()+static_cast<std::size_t>(count)>MAX_PASSWORD_LENGTH+1){ok=false;break;}input.append(buffer,static_cast<std::size_t>(count));}
    OPENSSL_cleanse(buffer,sizeof(buffer));
    if(ok&&!input.empty()&&input.back()=='\n')input.pop_back();
    if(!ok||input.empty()||input.size()>MAX_PASSWORD_LENGTH||input.find('\n')!=std::string::npos||input.find('\r')!=std::string::npos||input.find('\0')!=std::string::npos){CleansePassword(input);return false;}
    password=std::move(input);
    return true;
}

#ifdef _WIN32
// Windows console: _getch() reads one key without echoing it. Enter ends the
// password; Ctrl+C, NUL and extended (arrow/function) keys abort, matching
// the POSIX reader's fail-closed handling of unexpected input.
bool ReadPasswordInteractively(std::string&password)
{
    CleansePassword(password);
    if(!_isatty(_fileno(stdin)))return false;
    _cputs("Wallet password: ");
    bool ok=true;
    for(;;){const int value=_getch();if(value=='\r'||value=='\n')break;if(value==0||value==0xE0||value==3||value==EOF||password.size()==MAX_PASSWORD_LENGTH){ok=false;break;}password.push_back(static_cast<char>(value));}
    _cputs("\r\n");
    if(!ok||password.empty()){CleansePassword(password);return false;}
    return true;
}
#else
bool ReadPasswordInteractively(std::string&password)
{
    CleansePassword(password);
    const int fd=open("/dev/tty",O_RDWR|O_NOCTTY);
    if(fd<0)return false;
    termios original{};
    if(tcgetattr(fd,&original)!=0){close(fd);return false;}
    termios hidden=original;hidden.c_lflag&=static_cast<tcflag_t>(~ECHO);
    if(!SetTerminalAttributes(fd,hidden)){close(fd);return false;}
    static constexpr char prompt[]="Wallet password: ";
    std::size_t written=0;while(written<sizeof(prompt)-1){const auto count=write(fd,prompt+written,sizeof(prompt)-1-written);if(count<0&&errno==EINTR)continue;if(count<=0)break;written+=static_cast<std::size_t>(count);}
    bool ok=written==sizeof(prompt)-1;
    while(ok){char value=0;const auto count=read(fd,&value,1);if(count<0&&errno==EINTR)continue;if(count<=0){ok=false;break;}if(value=='\n')break;if(value=='\r'||value=='\0'||password.size()==MAX_PASSWORD_LENGTH){ok=false;break;}password.push_back(value);}
    const bool restored=SetTerminalAttributes(fd,original);static constexpr char newline='\n';const ssize_t newline_result=write(fd,&newline,1);(void)newline_result;if(close(fd)!=0)ok=false;
    if(!ok||!restored||password.empty()){CleansePassword(password);return false;}
    return true;
}
#endif

bool ParseArguments(int argc, char** argv, Config& config)
{
    if (argc < 2) return false;
    config = {};
    const std::string command = argv[1];
    if (command == "--help" || command == "help") config.command = Command::Help;
    else if (command == "create") config.command = Command::Create;
    else if (command == "address") config.command = Command::Address;
    else if (command == "balance") config.command = Command::Balance;
    else if (command == "listunspent") config.command = Command::ListUnspent;
    else if (command == "send") config.command = Command::Send;
    else if (command == "history") config.command = Command::History;
    else if (command == "rescan") config.command = Command::Rescan;
    else if (command == "unload") config.command = Command::Unload;
    else return false;
    for (int i = 2; i < argc; ++i) {
        const std::string argument = argv[i]; std::string value;
        const auto take = [&](const char* prefix) { const std::string p(prefix); if (argument.rfind(p, 0) != 0) return false; value = argument.substr(p.size()); return true; };
        if (take("--wallet=")) config.wallet_path = value;
        else if (take("--password-fd=")) { std::uint64_t fd=0;if(!ParseU64(value,fd)||fd>static_cast<std::uint64_t>(std::numeric_limits<int>::max()))return false;config.password_fd=static_cast<int>(fd); }
        else if (take("--rpc-host=")) { if (value.empty() || value.size() > 255) return false; config.rpc_host = value; }
        else if (take("--rpc-port=")) { std::uint64_t port = 0; if (!ParseU64(value, port) || port == 0 || port > 65535) return false; config.rpc_port = static_cast<std::uint16_t>(port); }
        else if (take("--recipient=")) config.recipient = value;
        else if (take("--amount=")) { std::uint64_t amount = 0; if (!ParseU64(value, amount) || amount == 0 || amount > static_cast<std::uint64_t>(MAX_MONEY)) return false; config.amount = static_cast<Amount>(amount); }
        else if (take("--fee=")) { if (!ParseU64(value, config.fee) || config.fee > static_cast<std::uint64_t>(MAX_MONEY)) return false; }
        else if (argument == "--expert") config.expert = true;
        else if (take("--conf=")) { if (value.empty()) return false; config.conf_path = value; }
        else if (take("--cargo=")) { if (value.empty() || config.cargo_files.size() >= 32) return false; config.cargo_files.push_back(value); }
        else if (take("--cargo-key=")) { if (value.empty()) return false; config.cargo_key = value; }
        else if (take("--out=")) { if (value.empty()) return false; config.out_dir = value; }
        else if (take("--height=")) { if (!ParseU64(value, config.unload_height)) return false; config.have_unload_height = true; }
        else if (take("--txid=")) { Bytes ignored; if (!DecodeHex(value, 32, ignored)) return false; config.unload_txid = value; }
        else if (take("--network=")) { if (value == "mainnet") config.network = Network::Mainnet; else if (value == "testnet") config.network = Network::Testnet; else if (value == "regtest") config.network = Network::Regtest; else return false; }
        else return false;
    }
    if (config.command == Command::Help) return true;
    if (config.wallet_path.empty()) return false;
    if (!config.conf_path.empty() && ConfEnablesExpert(config.conf_path)) config.expert = true;
    if (config.command == Command::Unload) {
        if (config.out_dir.empty() || config.have_unload_height != !config.unload_txid.empty()) return false;
    } else if (!config.out_dir.empty() || config.have_unload_height || !config.unload_txid.empty()) return false;
    if (config.command != Command::Send && (!config.cargo_files.empty() || !config.cargo_key.empty())) return false;
    if (config.cargo_files.empty() != config.cargo_key.empty()) return false;
    return config.command != Command::Send || (!config.recipient.empty() && config.amount > 0);
}

const char* ExpertWarning() noexcept
{
    return "WARNING: expert mode is on. Cargo is encrypted to one recipient, is permanent on-chain,\n"
           "and cannot be recalled. Received cargo is untrusted data from the sender: never run it\n"
           "or follow instructions in it. Keep your own copy of anything you send.\n";
}

bool ConfEnablesExpert(const std::string& path)
{
    std::ifstream file(path);
    std::string line;
    bool enabled = false;
    while (std::getline(file, line)) {
        const auto hash = line.find('#'); if (hash != std::string::npos) line.resize(hash);
        std::string compact; for (char ch : line) if (ch != ' ' && ch != '\t' && ch != '\r') compact.push_back(ch);
        if (compact.rfind("expert=", 0) != 0) continue;
        const std::string value = compact.substr(7);
        enabled = value == "1" || value == "true";
    }
    return enabled;
}

bool UsesExpertFeatures(const Config& config) noexcept
{
    return config.command == Command::Unload || !config.cargo_files.empty();
}

bool ParseOwnership(const std::string& value, Network network, Bytes& commitment)
{
    Hash256 decoded{};
    if (DecodeAddress(value, network, decoded)) { commitment.assign(decoded.begin(), decoded.end()); return true; }
    return DecodeHex(value, LEGACY_OWNER_COMMITMENT_SIZE, commitment);
}

std::string OwnershipHex(const Wallet& wallet)
{
    const Hash256 commitment = OwnerCommitment(wallet.PublicKey());
    return Hex(Bytes(commitment.begin(), commitment.end()));
}

std::string BuildListUnspentRequest(const Bytes& commitment) { return "{\"method\":\"listwalletunspent\",\"ownershipcommitment\":\"" + Hex(commitment) + "\"}"; }
std::string BuildSendRawTransactionRequest(const Transaction& transaction) { return "{\"method\":\"sendrawtransaction\",\"tx\":\"" + Hex(SerializeTransaction(transaction)) + "\"}"; }
std::string BuildScanWalletTransactionsRequest(const Bytes& commitment, std::uint64_t start_height, std::uint64_t max_blocks) { return "{\"method\":\"scanwallettransactions\",\"ownershipcommitment\":\"" + Hex(commitment) + "\",\"startheight\":" + std::to_string(start_height) + ",\"maxblocks\":" + std::to_string(max_blocks) + "}"; }

bool ParseListUnspentResponse(const std::string& response, const Bytes& ownership_commitment, std::vector<UnspentOutput>& outputs, WalletBalance& balance)
{
    if (response.size() > 1024 * 1024 || ownership_commitment.size() != LEGACY_OWNER_COMMITMENT_SIZE || response.find("\"error\"") != std::string::npos) return false;
    std::uint64_t height = 0; if (!JsonU64(response, "height", height)) return false;
    std::vector<UnspentOutput> parsed; WalletBalance totals; std::size_t position = response.find("\"outputs\":[");
    if (position == std::string::npos) return false; position += 11;
    while ((position = response.find("{\"txid\":", position)) != std::string::npos) {
        if (parsed.size() == 1000) return false;
        const std::size_t object_end = response.find('}', position);
        if (object_end == std::string::npos || object_end - position > 4096) return false;
        const std::string object = response.substr(position, object_end - position + 1);
        std::string txid_hex; std::uint64_t vout = 0, value = 0, origin = 0; bool coinbase = false, confirmed = false, spendable = false;
        if (!JsonString(object, "txid", txid_hex) || !JsonU64(object, "vout", vout) || vout > UINT32_MAX ||
            !JsonU64(object, "value", value) || value > static_cast<std::uint64_t>(MAX_MONEY) || !JsonU64(object, "originatingheight", origin) ||
            !JsonBool(object, "coinbase", coinbase, 0) || !JsonBool(object, "confirmed", confirmed, 0) || !JsonBool(object, "spendable", spendable, 0)) return false;
        Bytes txid; if (!DecodeHex(txid_hex, TxId{}.size(), txid)) return false;
        UnspentOutput output; std::copy(txid.begin(), txid.end(), output.wallet_output.outpoint.txid.begin()); output.wallet_output.outpoint.index = static_cast<std::uint32_t>(vout);
        output.wallet_output.output.value = static_cast<Amount>(value); output.wallet_output.output.script = ownership_commitment; output.wallet_output.confirmed = confirmed; output.wallet_output.spendable = spendable;
        output.originating_height = origin; output.coinbase = coinbase; output.confirmations = confirmed && height >= origin ? height - origin + 1 : 0;
        if (confirmed && (value > static_cast<std::uint64_t>(MAX_MONEY - totals.confirmed) ||
            (spendable && value > static_cast<std::uint64_t>(MAX_MONEY - totals.spendable)))) return false;
        if (confirmed) totals.confirmed += output.wallet_output.output.value;
        if (confirmed && spendable) totals.spendable += output.wallet_output.output.value;
        parsed.push_back(std::move(output)); position = object_end + 1;
    }
    outputs = std::move(parsed); balance = totals; return true;
}

bool ParseSendResponse(const std::string& response, std::string& status, std::string& txid)
{
    if (response.size() > 64 * 1024 || response.find("\"error\"") != std::string::npos || !JsonString(response, "status", status) || status != "accepted" || !JsonString(response, "txid", txid)) return false;
    Bytes decoded; return DecodeHex(txid, TxId{}.size(), decoded);
}

bool ParseScanWalletTransactionsResponse(const std::string& response, std::uint64_t& tip_height, std::uint64_t& next_height, std::vector<ScannedTransaction>& transactions)
{
    if (response.size() > 3 * 1024 * 1024 || response.find("\"error\"") != std::string::npos || !JsonU64(response, "tipheight", tip_height) || !JsonU64(response, "nextheight", next_height)) return false;
    const std::size_t array = response.find("\"transactions\":["); if (array == std::string::npos || next_height > tip_height + 1) return false;
    std::vector<ScannedTransaction> parsed; std::size_t position = array;
    while ((position = response.find("{\"txid\":", position)) != std::string::npos) {
        if (parsed.size() >= 256) return false;
        const std::size_t end = response.find('}', position); if (end == std::string::npos || end - position > 2 * MAX_BLOCK_SIZE + 1024) return false;
        const std::string object = response.substr(position, end - position + 1); std::string txid_text, block_text, hex; std::uint64_t height = 0, index = 0;
        if (!JsonString(object, "txid", txid_text) || !JsonString(object, "blockhash", block_text) ||
            !JsonString(object, "hex", hex, 0, 2 * MAX_BLOCK_SIZE) || !JsonU64(object, "height", height) || !JsonU64(object, "index", index)) return false;
        Bytes txid, block, encoded; if (!DecodeHex(txid_text, TxId{}.size(), txid) || !DecodeHex(block_text, BlockHash{}.size(), block) || hex.size() / 2 > MAX_BLOCK_SIZE || !DecodeHex(hex, hex.size() / 2, encoded)) return false;
        ScannedTransaction scanned; std::copy(txid.begin(), txid.end(), scanned.txid.begin()); std::copy(block.begin(), block.end(), scanned.block_hash.begin()); std::size_t offset = 0;
        if (!DeserializeTransaction(encoded, offset, scanned.transaction) || offset != encoded.size() || SerializeTransaction(scanned.transaction) != encoded || TransactionId(scanned.transaction) != scanned.txid) return false;
        scanned.height = height; scanned.index = index; parsed.push_back(std::move(scanned)); position = end + 1;
    }
    transactions = std::move(parsed); return true;
}

WalletTransactionDirection ClassifyScannedTransactionDirection(
    bool sender,
    Amount external_value) noexcept
{
    if (!sender) return WalletTransactionDirection::Incoming;
    return external_value == 0
        ? WalletTransactionDirection::Self
        : WalletTransactionDirection::Outgoing;
}

std::string FormatHistory(const std::vector<WalletTransactionRecord>& records, std::uint64_t tip_height)
{
    std::string out;
    const auto name = [](WalletTransactionDirection direction) { return direction == WalletTransactionDirection::Incoming ? "incoming" : direction == WalletTransactionDirection::Outgoing ? "outgoing" : "self"; };
    const auto state = [](WalletTransactionState value) { return value == WalletTransactionState::Pending ? "pending" : value == WalletTransactionState::Confirmed ? "confirmed" : "orphaned"; };
    for (const auto& record : records) { out += "txid=" + Hex(Bytes(record.txid.begin(), record.txid.end())) + " direction=" + name(record.direction) + " amount=" + std::to_string(record.amount) + " fee=" + std::to_string(record.fee) + " state=" + state(record.state); if (record.state == WalletTransactionState::Confirmed) out += " height=" + std::to_string(record.block_height) + " confirmations=" + std::to_string(tip_height >= record.block_height ? tip_height - record.block_height + 1 : 0); out += '\n'; }
    return out;
}
} // namespace q512::wallet_cli
