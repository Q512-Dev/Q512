#include "wallet_cli/wallet_cli.hpp"

#include "miner/rpc_client.hpp"
#include "crypto/hash.hpp"

#include <algorithm>
#include <iostream>
#include <map>

namespace {

void Usage()
{
    std::cout << q512::wallet_cli::UsageText();
}

struct PasswordGuard { std::string& value;~PasswordGuard(){q512::wallet_cli::CleansePassword(value);} };
bool AcquirePassword(const q512::wallet_cli::Config&config,std::string&password){return config.password_fd?q512::wallet_cli::ReadPasswordFromFd(*config.password_fd,password):q512::wallet_cli::ReadPasswordInteractively(password);}

bool LoadOutputs(
    const q512::wallet_cli::Config& config,
    const q512::Wallet& wallet,
    std::vector<q512::wallet_cli::UnspentOutput>& outputs,
    q512::WalletBalance& balance)
{
    q512::Bytes commitment;
    if (!q512::wallet_cli::ParseOwnership(
            q512::wallet_cli::OwnershipHex(wallet), config.network, commitment)) return false;
    q512::miner::RpcClient rpc(config.rpc_host, config.rpc_port);
    std::string response;
    return rpc.Call(q512::wallet_cli::BuildListUnspentRequest(commitment), response) &&
        q512::wallet_cli::ParseListUnspentResponse(response, commitment, outputs, balance);
}

bool Rescan(const q512::wallet_cli::Config& config, q512::Wallet& wallet,const std::string&password)
{
    q512::Bytes commitment;
    if (!q512::wallet_cli::ParseOwnership(q512::wallet_cli::OwnershipHex(wallet), config.network, commitment)) return false;
    std::vector<q512::WalletTransactionRecord> records = wallet.History();
    for (auto& record : records) if (record.state == q512::WalletTransactionState::Confirmed) record.state = q512::WalletTransactionState::Orphaned;
    std::map<q512::OutPoint, q512::TxOutput> owned;
    q512::miner::RpcClient rpc(config.rpc_host, config.rpc_port);
    std::uint64_t start = 0, tip = 0;
    do {
        std::string response; std::vector<q512::wallet_cli::ScannedTransaction> scanned; std::uint64_t next = 0;
        if (!rpc.Call(q512::wallet_cli::BuildScanWalletTransactionsRequest(commitment, start), response)) {
            std::cerr << "scan RPC transport failed\n"; return false;
        }
        if (response.find("\"error\"") != std::string::npos) {
            std::cerr << "node returned scan error\n"; return false;
        }
        if (!q512::wallet_cli::ParseScanWalletTransactionsResponse(response, tip, next, scanned)) {
            std::cerr << "scan response malformed\n"; return false;
        }
        if (next <= start) {
            std::cerr << "scan pagination made no progress\n"; return false;
        }
        for (const auto& item : scanned) {
            bool spends = false, creates = false; q512::Amount owned_value = 0, external_value = 0;
            for (const auto& input : item.transaction.inputs) if (owned.erase(input.previous) != 0) spends = true;
            for (std::size_t i = 0; i < item.transaction.outputs.size(); ++i) {
                const auto& output = item.transaction.outputs[i];
                if (output.script == commitment) { owned[{item.txid, static_cast<std::uint32_t>(i)}] = output; owned_value += output.value; creates = true; }
                else external_value += output.value;
            }
            const q512::Hash256 signer = q512::OwnerCommitment(item.transaction.public_key);
            const bool sender = !item.transaction.public_key.empty() && q512::Bytes(signer.begin(), signer.end()) == commitment;
            if (!spends && !creates && !sender) continue;
            auto found = std::find_if(records.begin(), records.end(), [&](const auto& record) { return record.txid == item.txid; });
            q512::WalletTransactionRecord record; if (found != records.end()) record = *found;
            record.txid = item.txid; record.state = q512::WalletTransactionState::Confirmed; record.block_hash = item.block_hash; record.block_height = item.height;
            if (sender) { record.direction = q512::wallet_cli::ClassifyScannedTransactionDirection(true, external_value); record.amount = external_value; record.fee = item.transaction.fee; }
            else { record.direction = q512::WalletTransactionDirection::Incoming; record.amount = owned_value; record.fee = 0; }
            if (found == records.end()) records.push_back(record); else *found = record;
        }
        start = next;
    } while (start <= tip);
    if (!wallet.ReplaceHistory(records, password)) {
        std::cerr << "wallet history persistence failed\n"; return false;
    }
    return true;
}
} // namespace

int main(int argc, char** argv)
{
    q512::wallet_cli::Config config;
    if (!q512::wallet_cli::ParseArguments(argc, argv, config)) { Usage(); return 1; }
    if (config.command == q512::wallet_cli::Command::Help) { Usage(); return 0; }

    q512::Wallet wallet;
    if (config.command == q512::wallet_cli::Command::Create) {
        std::string password;PasswordGuard guard{password};if(!AcquirePassword(config,password))return 1;
        if (!wallet.Create(config.wallet_path, password)) { std::cerr << "wallet creation failed\n"; return 1; }
        std::cout << "address=" << wallet.Address(config.network) << '\n'
                  << "ownership_commitment=" << q512::wallet_cli::OwnershipHex(wallet) << '\n';
        return 0;
    }

    if (!wallet.Open(config.wallet_path)) { std::cerr << "wallet open failed\n"; return 1; }
    if (config.command == q512::wallet_cli::Command::Address) {
        std::cout << "address=" << wallet.Address(config.network) << '\n'
                  << "ownership_commitment=" << q512::wallet_cli::OwnershipHex(wallet) << '\n';
        return 0;
    }

    if (config.command == q512::wallet_cli::Command::History || config.command == q512::wallet_cli::Command::Rescan) {
        std::string password;PasswordGuard guard{password};if(!AcquirePassword(config,password))return 1;
        if (!wallet.Unlock(password)) { std::cerr << "wallet unlock failed\n"; return 1; }
        if (config.command == q512::wallet_cli::Command::Rescan && !Rescan(config, wallet,password)) { std::cerr << "wallet rescan failed\n"; return 1; }
        std::uint64_t tip = 0;
        if (config.command == q512::wallet_cli::Command::History) {
            q512::Bytes commitment; std::string response; std::vector<q512::wallet_cli::ScannedTransaction> ignored; std::uint64_t next = 0;
            q512::miner::RpcClient rpc(config.rpc_host, config.rpc_port);
            if (!q512::wallet_cli::ParseOwnership(q512::wallet_cli::OwnershipHex(wallet), config.network, commitment) || !rpc.Call(q512::wallet_cli::BuildScanWalletTransactionsRequest(commitment, 0, 1), response) || !q512::wallet_cli::ParseScanWalletTransactionsResponse(response, tip, next, ignored)) { std::cerr << "wallet history query failed\n"; return 1; }
        }
        std::cout << q512::wallet_cli::FormatHistory(wallet.History(), tip); return 0;
    }

    std::vector<q512::wallet_cli::UnspentOutput> outputs;
    q512::WalletBalance balance;
    if (!LoadOutputs(config, wallet, outputs, balance)) { std::cerr << "wallet UTXO query failed\n"; return 1; }
    if (config.command == q512::wallet_cli::Command::Balance) {
        std::cout << "confirmed=" << balance.confirmed << '\n'
                  << "spendable=" << balance.spendable << '\n';
        return 0;
    }
    if (config.command == q512::wallet_cli::Command::ListUnspent) {
        for (const auto& output : outputs) {
            const auto& point = output.wallet_output.outpoint;
            std::cout << "txid=";
            static constexpr char digits[] = "0123456789abcdef";
            for (q512::Byte byte : point.txid) std::cout << digits[byte >> 4] << digits[byte & 15];
            std::cout << " vout=" << point.index << " value=" << output.wallet_output.output.value
                      << " height=" << output.originating_height << " confirmations=" << output.confirmations
                      << " coinbase=" << (output.coinbase ? "true" : "false")
                      << " spendable=" << (output.wallet_output.spendable ? "true" : "false") << '\n';
        }
        return 0;
    }

    std::string password;PasswordGuard guard{password};if(!AcquirePassword(config,password))return 1;
    if (!wallet.Unlock(password)) { std::cerr << "wallet unlock failed\n"; return 1; }
    q512::Bytes recipient;
    if (!q512::wallet_cli::ParseOwnership(config.recipient, config.network, recipient)) { std::cerr << "invalid recipient\n"; return 1; }
    std::vector<q512::WalletOutput> available; available.reserve(outputs.size());
    for (const auto& output : outputs) available.push_back(output.wallet_output);
    q512::Transaction transaction;
    if (!wallet.CreateSpend(available, recipient, config.amount, config.fee, transaction, q512::ParamsForNetwork(config.network))) { std::cerr << "unable to create spend\n"; return 1; }
    q512::miner::RpcClient rpc(config.rpc_host, config.rpc_port);
    std::string response, status, txid;
    if (!rpc.Call(q512::wallet_cli::BuildSendRawTransactionRequest(transaction), response) ||
        !q512::wallet_cli::ParseSendResponse(response, status, txid)) { std::cerr << "transaction rejected: " << response << '\n'; return 1; }
    if (!wallet.RecordPendingOutgoing(transaction, password)) { std::cerr << "wallet history write failed\n"; return 1; }
    std::cout << "status=" << status << '\n' << "txid=" << txid << '\n';
    return 0;
}
