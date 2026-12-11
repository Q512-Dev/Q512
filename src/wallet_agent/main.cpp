#include "compat/build_info.hpp"
#include "consensus/chain_params.hpp"
#include "miner/rpc_client.hpp"
#include "wallet/agent_safe_adapter.hpp"
#include "wallet/agent_token_store.hpp"
#include "wallet/agent_safe_fs.hpp"
#include "wallet/agent_safe_ipc.hpp"
#include "wallet/agent_safe_submission.hpp"
#include "wallet/agent_safe_service.hpp"
#include "wallet/wallet.hpp"
#include "wallet_cli/wallet_cli.hpp"
#include "crypto/hash.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include <vector>

namespace {

std::atomic<bool> g_stop{false};

void HandleSignal(int)
{
    g_stop.store(true);
}

struct Config
{
    std::string wallet;
    std::string socket;
    std::string token_dir;
    std::string audit;
    std::string state;
    std::string rpc_host{"127.0.0.1"};
    std::uint16_t rpc_port{51213};
    q512::Network network{q512::Network::Mainnet};
    bool unlock{false};
    int password_fd{-1};
};

void Usage()
{
    std::cout
        << "q512-wallet-agent \\\n"
        << "  --wallet=PATH \\\n"
#ifdef _WIN32
        << "  --socket=\\\\.\\pipe\\NAME \\\n"
#else
        << "  --socket=PATH \\\n"
#endif
        << "  --token-dir=PATH \\\n"
        << "  --audit=PATH \\\n"
        << "  [--state=PATH] \\\n"
        << "  [--rpc-host=127.0.0.1] \\\n"
        << "  [--rpc-port=51213] \\\n"
        << "  [--network=mainnet|testnet|regtest] \\\n"
        << "  [--unlock [--password-fd=N]]\n"
        << "\n"
        << "--unlock lets cargo.read decrypt cargo. The wallet password is read\n"
        << "once at start (hidden prompt, or from file descriptor N until EOF;\n"
        << "on Windows use --password-fd=0 and pipe it in), checked, and kept in\n"
        << "memory only. The wallet is unlocked for each cargo.read and locked\n"
        << "again right after. There is no --password= option by design.\n";
}

bool ParsePort(const std::string& value, std::uint16_t& port)
{
    try {
        std::size_t used = 0;
        const unsigned long parsed = std::stoul(value, &used);

        if (used != value.size() ||
            parsed == 0 ||
            parsed > 65535) {
            return false;
        }

        port = static_cast<std::uint16_t>(parsed);
        return true;
    }
    catch (...) {
        return false;
    }
}

bool ParseNetwork(
    const std::string& value,
    q512::Network& network)
{
    if (value == "mainnet") {
        network = q512::Network::Mainnet;
        return true;
    }

    if (value == "testnet") {
        network = q512::Network::Testnet;
        return true;
    }

    if (value == "regtest") {
        network = q512::Network::Regtest;
        return true;
    }

    return false;
}

bool ParseArguments(int argc, char** argv, Config& config)
{
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];

        if (arg == "--help") {
            Usage();
            std::exit(0);
        }

        if (arg == "--version") {
            std::cout << "Q512 wallet agent " << q512::kVersionWithCommit << '\n';
            std::exit(0);
        }

        if (arg == "--unlock") {
            config.unlock = true;
            continue;
        }

        const auto split = arg.find('=');

        if (split == std::string::npos) {
            return false;
        }

        const std::string name = arg.substr(0, split);
        const std::string value = arg.substr(split + 1);

        if (value.empty()) {
            return false;
        }

        if (name == "--wallet") {
            config.wallet = value;
        }
        else if (name == "--socket") {
            config.socket = value;
        }
        else if (name == "--token-dir") {
            config.token_dir = value;
        }
        else if (name == "--audit") {
            config.audit = value;
        }
        else if (name == "--state") {
            config.state = value;
        }
        else if (name == "--rpc-host") {
            config.rpc_host = value;
        }
        else if (name == "--rpc-port") {
            if (!ParsePort(value, config.rpc_port)) {
                return false;
            }
        }
        else if (name == "--password-fd") {
            std::uint16_t fd = 0;
            try {
                std::size_t used = 0;
                const unsigned long parsed = std::stoul(value, &used);
                if (used != value.size() || parsed > 1023) {
                    return false;
                }
                fd = static_cast<std::uint16_t>(parsed);
            }
            catch (...) {
                return false;
            }
            config.password_fd = fd;
        }
        else if (name == "--network") {
            if (!ParseNetwork(value, config.network)) {
                return false;
            }
        }
        else {
            return false;
        }
    }

    return
        !config.wallet.empty() &&
        !config.socket.empty() &&
        !config.token_dir.empty() &&
        !config.audit.empty() &&
        (config.unlock || config.password_fd < 0);
}

std::string U8(const std::filesystem::path& path)
{
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

bool EnsurePrivateDirectory(const std::filesystem::path& path)
{
    const auto text = path.u8string();
    return q512::agent_fs::EnsurePrivateDirectory(std::string(text.begin(), text.end()));
}

std::uint64_t CurrentTime()
{
    using namespace std::chrono;

    return static_cast<std::uint64_t>(
        duration_cast<seconds>(
            system_clock::now().time_since_epoch()).count());
}

bool CreateBootstrapToken(
    q512::AgentSafeWalletAdapter& adapter,
    q512::AdapterCapabilities capabilities,
    const std::string& path)
{
    return q512::agent_token::Bootstrap(adapter,capabilities,path);
}

bool RotateToken(
    q512::AgentSafeWalletAdapter& adapter,
    q512::AdapterCapabilities capabilities,
    const std::string& path,
    const std::string& admin_path)
{
    return q512::agent_token::Rotate(adapter,capabilities,path,admin_path);
}

} // namespace

int main(int argc, char** argv)
{
#ifndef _WIN32
    umask(0077);
#endif

    Config config;

    if (!ParseArguments(argc, argv, config)) {
        Usage();
        return 1;
    }

    const std::filesystem::path socket_path(config.socket);
    const std::filesystem::path token_dir(config.token_dir);
    const std::filesystem::path audit_path(config.audit);
    if (config.state.empty()) {
        config.state = config.audit + ".state";
    }
    const std::filesystem::path state_path(config.state);

    std::filesystem::path socket_parent =
        socket_path.parent_path();

    if (socket_parent.empty()) {
        socket_parent = ".";
    }

    std::filesystem::path audit_parent =
        audit_path.parent_path();

    if (audit_parent.empty()) {
        audit_parent = ".";
    }

    std::filesystem::path state_parent =
        state_path.parent_path();

    if (state_parent.empty()) {
        state_parent = ".";
    }

    /* Windows: the socket is a named pipe (\\.\pipe\NAME), protected by
       its own owner-only DACL and peer SID check, so it has no parent dir. */
#ifdef _WIN32
    (void)socket_parent;
    if (!q512::AgentSafeIpcServer::ValidEndpoint(config.socket)) {
        std::cerr << "--socket must be a local pipe name: \\\\.\\pipe\\NAME\n";
        return 1;
    }
    if (
#else
    if (!EnsurePrivateDirectory(socket_parent) ||
#endif
        !EnsurePrivateDirectory(token_dir) ||
        !EnsurePrivateDirectory(audit_parent) ||
        !EnsurePrivateDirectory(state_parent)) {
        std::cerr << "unsafe runtime directory\n";
        return 1;
    }

    q512::Wallet wallet;

    if (!wallet.Open(config.wallet)) {
        std::cerr << "unable to open wallet\n";
        return 1;
    }

    wallet.Lock();

    q512::AgentSafeWalletService service(wallet);

    if (config.unlock) {
        /* The password is read once, checked against the wallet file, and then
           kept in the service (memory only) for per-read unlocking by
           cargo.read. The wallet stays locked between reads. */
        std::string password;
        const bool got =
            config.password_fd >= 0
                ? q512::wallet_cli::ReadPasswordFromFd(
                      config.password_fd,
                      password)
                : q512::wallet_cli::ReadPasswordInteractively(
                      password);

        if (!got) {
            std::cerr << "unable to read the wallet password\n";
            q512::wallet_cli::CleansePassword(password);
            return 1;
        }

        const bool correct = wallet.Unlock(password);
        wallet.Lock();

        if (!correct) {
            std::cerr << "wrong wallet password\n";
            q512::wallet_cli::CleansePassword(password);
            return 1;
        }

        service.SetCargoPassword(password);
        q512::wallet_cli::CleansePassword(password);
    }

    q512::AgentSafeWalletAdapter adapter(
        service,
        config.audit,
        []() {
            return CurrentTime();
        },
        config.state,
        config.network);

    if (!adapter.IsStateReady()) {
        std::cerr << "unable to load secure agent state\n";
        return 1;
    }

    const std::string read_path = U8(token_dir / "read.token");

    const std::string prepare_path = U8(token_dir / "prepare.token");

    const std::string authorize_path = U8(token_dir / "authorize.token");

    const std::string submit_path = U8(token_dir / "submit.token");

    const std::string admin_path = U8(token_dir / "admin.token");

    if (!CreateBootstrapToken(
            adapter,
            q512::Capability(
                q512::WalletCapability::Read),
            read_path) ||
        !CreateBootstrapToken(
            adapter,
            q512::Capability(
                q512::WalletCapability::Prepare),
            prepare_path) ||
        !CreateBootstrapToken(
            adapter,
            q512::Capability(
                q512::WalletCapability::Authorize),
            authorize_path) ||
        !CreateBootstrapToken(
            adapter,
            q512::Capability(
                q512::WalletCapability::Submit),
            submit_path) ||
        !CreateBootstrapToken(
            adapter,
            q512::Capability(
                q512::WalletCapability::Admin) |
            q512::Capability(
                q512::WalletCapability::Read),
            admin_path)) {

        std::cerr
            << "unable to create secure bootstrap token files\n";

        return 1;
    }

    q512::miner::RpcClient rpc(
        config.rpc_host,
        config.rpc_port);

    const q512::Bytes commitment = [&]() {
        const q512::Hash256 hash =
            q512::OwnerCommitment(
                wallet.PublicKey());

        return q512::Bytes(
            hash.begin(),
            hash.end());
    }();

    auto outputs =
        [&](std::vector<q512::WalletOutput>& result) {
            std::string response;

            if (!rpc.Call(
                    q512::wallet_cli::
                        BuildListUnspentRequest(
                            commitment),
                    response)) {
                return false;
            }

            std::vector<
                q512::wallet_cli::UnspentOutput>
                listed;

            q512::WalletBalance balance;

            if (!q512::wallet_cli::
                    ParseListUnspentResponse(
                        response,
                        commitment,
                        listed,
                        balance)) {
                return false;
            }

            result.clear();
            result.reserve(listed.size());

            for (const auto& output : listed) {
                result.push_back(
                    output.wallet_output);
            }

            return true;
        };

    auto submitter =
        [&](const q512::Transaction& transaction) {
            return q512::SubmitTransactionToNode(
                rpc,
                transaction);
        };

    const q512::ChainParams& params =
        q512::ParamsForNetwork(
            config.network);

    q512::AgentSafeIpcServer server(
        adapter,
        config.network,
        params,
        outputs,
        submitter,
        [&](const std::string& name) {
            if(name=="read")return RotateToken(adapter,q512::Capability(q512::WalletCapability::Read),read_path,admin_path);
            if(name=="prepare")return RotateToken(adapter,q512::Capability(q512::WalletCapability::Prepare),prepare_path,admin_path);
            if(name=="authorize")return RotateToken(adapter,q512::Capability(q512::WalletCapability::Authorize),authorize_path,admin_path);
            if(name=="submit")return RotateToken(adapter,q512::Capability(q512::WalletCapability::Submit),submit_path,admin_path);
            if(name=="admin")return RotateToken(adapter,q512::Capability(q512::WalletCapability::Admin)|q512::Capability(q512::WalletCapability::Read),admin_path,admin_path);
            return false;
        });

    server.SetCargoFetcher(
        [&](const q512::AgentSafeIpcServer::CargoLookup& lookup,
            q512::Transaction& transaction,
            std::string& fetch_error) {
            std::uint64_t height = lookup.height;
            std::string response;
            if (!lookup.have_height) {
                if (!rpc.Call(q512::BuildCargoHeightRequest(lookup.blockhash), response) ||
                    !q512::ParseCargoHeightResponse(response, height)) {
                    fetch_error = "block not found";
                    return false;
                }
            }
            response.clear();
            if (!rpc.Call(q512::BuildCargoListRequest(height), response) ||
                !q512::ParseCargoListResponse(response, lookup.txid, transaction)) {
                fetch_error = "transaction not found";
                return false;
            }
            return true;
        });

    std::string error;

    if (!server.Start(config.socket, error)) {
        std::cerr
            << "unable to start wallet agent: "
            << error
            << '\n';

        return 1;
    }

#ifdef _WIN32
    std::signal(SIGINT, HandleSignal);
    std::signal(SIGTERM, HandleSignal);
#else
    struct sigaction action{};
    action.sa_handler = HandleSignal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;

    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);
#endif

    std::cout
        << "Q512 wallet agent ready\n"
        << "socket=" << config.socket << '\n'
        << "wallet_locked="
        << (wallet.IsLocked() ? "true" : "false")
        << '\n'
        << "cargo_unlock="
        << (service.HasCargoPassword() ? "on" : "off")
        << std::endl;

    int result = 0;

    while (!g_stop.load()) {
        error.clear();

        if (!server.ServeOne(error)) {
            if (g_stop.load()) {
                break;
            }

            std::cerr
                << "wallet agent IPC failure: "
                << error
                << '\n';

            result = 1;
            break;
        }
    }

    server.Stop();
    wallet.Lock();

    return result;
}
