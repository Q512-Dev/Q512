#include "chain/chain.hpp"
#include "chain/block.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"
#include "node/endpoint.hpp"
#include "node/mempool.hpp"
#include "node/p2p.hpp"
#include "node/rpc.hpp"
#include "compat/build_info.hpp"
#include "node/seeds.hpp"
#include "node/upnp.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Config
{
    std::string data_dir = "data";
    std::uint16_t p2p_port = 51212;
    std::uint16_t rpc_port = 51213;
    std::vector<q512::NetworkEndpoint> connect_endpoints{};
    bool connect_required{false};   // --connect keeps its original fail-closed behaviour
    bool data_dir_set{false};
    bool p2p_port_set{false};
    bool rpc_port_set{false};
    std::string conf_path{};
    bool conf_explicit{false};
    bool use_seeds{true};            // --no-seeds / seeds=0 skip the built-in seed list
    bool mine_without_peers{false};  // --mine-without-peers / minewithoutpeers=1
    bool upnp{false};                // --upnp / upnp=1: opt-in router port mapping
    bool checkpoint_skip_sigs{false}; // --checkpoint-skip-sigs / checkpointskipsigs=1: DEFAULT OFF
    bool probe_back{true};           // --no-probeback / probeback=0: DEFAULT ON (v1.0.3)
    std::size_t max_inbound{q512::P2P_MAX_INBOUND_PEERS};          // --maxinbound / maxinbound=
    std::size_t max_inbound_per_ip{q512::P2P_MAX_INBOUND_PER_SOURCE}; // --maxinboundperip / maxinboundperip=
    bool max_inbound_set{false};
    bool max_inbound_per_ip_set{false};
#if Q512_ENABLE_PROVISIONAL_MAINNET
    bool allow_provisional_mainnet{false};
#endif
};

void PrintHash(
    const q512::BlockHash& hash)
{
    for (const auto byte : hash) {

        std::cout
            << std::hex
            << std::setw(2)
            << std::setfill('0')
            << static_cast<unsigned int>(byte);
    }

    std::cout << std::dec;
}

bool ParseLimit(
    const std::string& text,
    std::size_t minimum,
    std::size_t maximum,
    std::size_t& out)
{
    if (text.empty() || text.size() > 6 ||
        text.find_first_not_of("0123456789") != std::string::npos) {
        return false;
    }
    const std::size_t value = static_cast<std::size_t>(std::stoul(text));
    if (value < minimum || value > maximum) return false;
    out = value;
    return true;
}

bool ParseArguments(
    int argc,
    char** argv,
    Config& config)
{
    for (int i = 1;
         i < argc;
         ++i) {

        const std::string argument =
            argv[i];

        if (argument ==
            "--help") {

            std::cout
                << "Q512 node\n"
                << "\n"
                << "Options:\n"
                << "  --data-dir=PATH\n"
                << "  --p2p-port=PORT\n"
                << "  --rpc-port=PORT\n"
                << "  --connect=HOST:PORT or [IPv6]:PORT\n"
                << "  --addnode=HOST:PORT or [IPv6]:PORT   (repeatable; keeps retrying)\n"
                << "  --conf=PATH   (default: q512.conf inside the data directory)\n"
                << "  --no-seeds    do not dial the built-in seed node(s)\n"
                << "  --mine-without-peers   let getblocktemplate serve work with no peers\n"
                << "  --upnp        ask the router (UPnP) to forward the P2P port; off by default\n"
                << "  --no-probeback  do not probe inbound peers back on our P2P port to see if they\n"
                << "                  accept connections (probe-back is on by default; see docs/seed-node.md)\n"
                << "  --checkpoint-skip-sigs  faster first sync: skip ML-DSA signature checks for blocks at or\n"
                << "                          below the last built-in checkpoint (off by default; PoW and all\n"
                << "                          other rules still run; see docs/checkpoints.md)\n"
                << "  --maxinbound=N        inbound peer slots (default "
                << q512::P2P_MAX_INBOUND_PEERS << "; when full, the least useful peer is evicted)\n"
                << "  --maxinboundperip=N   inbound connections allowed from one IP (default "
                << q512::P2P_MAX_INBOUND_PER_SOURCE << ")\n"
#if Q512_ENABLE_PROVISIONAL_MAINNET
                << "  --development-allow-provisional-mainnet\n"
#endif
                << "  --version\n"
                << "  --help\n";

            return false;
        }

        if (argument == "--version") {
            std::cout << "Q512 node " << q512::kVersionWithCommit << "\n"
#if Q512_ENABLE_PROVISIONAL_MAINNET
                      << "chain=devtest (development)\n"
#else
                      << "chain=mainnet\n"
#endif
                      << "genesis=";
            PrintHash(q512::MainnetParams().genesis_hash);
            std::cout << '\n';
            return false;
        }

        constexpr const char* DATA_PREFIX =
            "--data-dir=";

        constexpr const char* P2P_PREFIX =
            "--p2p-port=";

        constexpr const char* RPC_PREFIX =
            "--rpc-port=";

        constexpr const char* CONNECT_PREFIX =
            "--connect=";

#if Q512_ENABLE_PROVISIONAL_MAINNET
        if (argument ==
            "--development-allow-provisional-mainnet") {
            config.allow_provisional_mainnet = true;
            continue;
        }
#endif

        if (argument.rfind(
                DATA_PREFIX,
                0) == 0) {

            config.data_dir =
                argument.substr(
                    std::string(DATA_PREFIX).size());
            config.data_dir_set = true;

            if (config.data_dir.empty()) {

                std::cerr
                    << "ERROR: empty data directory\n";

                return false;
            }

            continue;
        }

        if (argument.rfind(
                P2P_PREFIX,
                0) == 0) {

            if (!q512::ParseNetworkPort(
                    argument.substr(
                        std::string(P2P_PREFIX).size()),
                    config.p2p_port)) {

                std::cerr
                    << "ERROR: invalid P2P port\n";

                return false;
            }
            config.p2p_port_set = true;

            continue;
        }

        if (argument.rfind(
                RPC_PREFIX,
                0) == 0) {

            if (!q512::ParseNetworkPort(
                    argument.substr(
                        std::string(RPC_PREFIX).size()),
                    config.rpc_port)) {

                std::cerr
                    << "ERROR: invalid RPC port\n";

                return false;
            }
            config.rpc_port_set = true;

            continue;
        }

        if (argument.rfind(
                CONNECT_PREFIX,
                0) == 0) {

            q512::NetworkEndpoint endpoint{};
            if (!q512::ParseEndpoint(
                    argument.substr(
                        std::string(CONNECT_PREFIX).size()),
                    endpoint)) {

                std::cerr
                    << "ERROR: invalid --connect value; expected HOST:PORT or [IPv6]:PORT\n";

                return false;
            }
            config.connect_endpoints.push_back(endpoint);
            config.connect_required = true;

            continue;
        }

        if (argument.rfind("--addnode=", 0) == 0 ||
            argument.rfind("--seed=", 0) == 0) {
            q512::NetworkEndpoint endpoint{};
            const std::size_t prefix =
                argument.rfind("--seed=", 0) == 0 ? 7 : 10;
            if (!q512::ParseEndpoint(argument.substr(prefix), endpoint)) {
                std::cerr
                    << "ERROR: invalid --addnode/--seed value; expected HOST:PORT or [IPv6]:PORT\n";
                return false;
            }
            config.connect_endpoints.push_back(endpoint);
            continue;
        }

        if (argument.rfind("--maxinbound=", 0) == 0) {
            if (!ParseLimit(argument.substr(13), 1, q512::P2P_MAX_INBOUND_CEILING, config.max_inbound)) {
                std::cerr << "ERROR: invalid --maxinbound value; expected 1-"
                          << q512::P2P_MAX_INBOUND_CEILING << '\n';
                return false;
            }
            config.max_inbound_set = true;
            continue;
        }

        if (argument.rfind("--maxinboundperip=", 0) == 0) {
            if (!ParseLimit(argument.substr(18), 1, q512::P2P_MAX_INBOUND_CEILING, config.max_inbound_per_ip)) {
                std::cerr << "ERROR: invalid --maxinboundperip value; expected 1-"
                          << q512::P2P_MAX_INBOUND_CEILING << '\n';
                return false;
            }
            config.max_inbound_per_ip_set = true;
            continue;
        }

        if (argument == "--no-seeds") {
            config.use_seeds = false;
            continue;
        }

        if (argument == "--upnp") {
            config.upnp = true;
            continue;
        }

        if (argument == "--checkpoint-skip-sigs") {
            config.checkpoint_skip_sigs = true;
            continue;
        }

        if (argument == "--no-probeback") {
            config.probe_back = false;
            continue;
        }

        if (argument == "--mine-without-peers") {
            config.mine_without_peers = true;
            continue;
        }

        if (argument.rfind("--conf=", 0) == 0) {
            config.conf_path = argument.substr(7);
            config.conf_explicit = true;
            if (config.conf_path.empty()) {
                std::cerr << "ERROR: empty --conf path\n";
                return false;
            }
            continue;
        }

        std::cerr
            << "ERROR: unknown argument: "
            << argument
            << '\n';

        return false;
    }

    return true;
}

std::string TrimText(const std::string& text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

// Reads key=value lines (# starts a comment). Command-line values win over
// the file for datadir/port/rpcport; addnode/connect lines add to the list.
bool LoadConfFile(Config& config)
{
    std::string path = config.conf_path;
    if (path.empty()) {
        path = config.data_dir;
        if (!path.empty() && path.back() != '/' && path.back() != '\\') path += '/';
        path += "q512.conf";
    }
    std::ifstream file(path);
    if (!file) {
        if (config.conf_explicit) {
            std::cerr << "ERROR: cannot read config file " << path << '\n';
            return false;
        }
        return true;
    }
    std::string line;
    unsigned number = 0;
    while (std::getline(file, line)) {
        ++number;
        const auto hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        line = TrimText(line);
        if (line.empty()) continue;
        const auto equals = line.find('=');
        if (equals == std::string::npos) {
            std::cerr << "ERROR: " << path << ':' << number << ": expected key=value\n";
            return false;
        }
        std::string key = TrimText(line.substr(0, equals));
        const std::string value = TrimText(line.substr(equals + 1));
        for (auto& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (key == "addnode" || key == "connect" || key == "seed") {
            q512::NetworkEndpoint endpoint{};
            if (!q512::ParseEndpoint(value, endpoint)) {
                std::cerr << "ERROR: " << path << ':' << number << ": invalid " << key << " value\n";
                return false;
            }
            config.connect_endpoints.push_back(endpoint);
        }
        else if (key == "port" || key == "p2pport") {
            if (!config.p2p_port_set && !q512::ParseNetworkPort(value, config.p2p_port)) {
                std::cerr << "ERROR: " << path << ':' << number << ": invalid port\n";
                return false;
            }
        }
        else if (key == "rpcport") {
            if (!config.rpc_port_set && !q512::ParseNetworkPort(value, config.rpc_port)) {
                std::cerr << "ERROR: " << path << ':' << number << ": invalid rpcport\n";
                return false;
            }
        }
        else if (key == "seeds") {
            config.use_seeds = !(value == "0" || value == "false" || value == "no");
        }
        else if (key == "upnp") {
            config.upnp = value == "1" || value == "true" || value == "yes";
        }
        else if (key == "probeback") {
            config.probe_back = !(value == "0" || value == "false" || value == "no");
        }
        else if (key == "checkpointskipsigs") {
            // Only ever turns the option on; the command line cannot be undone by the file.
            if (value == "1" || value == "true" || value == "yes") config.checkpoint_skip_sigs = true;
        }
        else if (key == "maxinbound" || key == "maxinboundperip") {
            const bool per_ip = key == "maxinboundperip";
            std::size_t parsed = 0;
            if (!ParseLimit(value, 1, q512::P2P_MAX_INBOUND_CEILING, parsed)) {
                std::cerr << "ERROR: " << path << ':' << number << ": invalid " << key
                          << " (expected 1-" << q512::P2P_MAX_INBOUND_CEILING << ")\n";
                return false;
            }
            // Command-line values win over the file.
            if (per_ip && !config.max_inbound_per_ip_set) config.max_inbound_per_ip = parsed;
            if (!per_ip && !config.max_inbound_set) config.max_inbound = parsed;
        }
        else if (key == "minewithoutpeers") {
            config.mine_without_peers = value == "1" || value == "true" || value == "yes";
        }
        else if (key == "expert") {
            // Wallet-only setting (q512-wallet expert mode); the node ignores it.
        }
        else if (key == "datadir") {
            // Only honoured when the file was chosen with --conf (the default
            // file lives inside the data directory, so it cannot move it).
            if (config.conf_explicit && !config.data_dir_set && !value.empty())
                config.data_dir = value;
        }
        else {
            std::cerr << "ERROR: " << path << ':' << number << ": unknown setting '" << key << "'\n";
            return false;
        }
    }
    // Remove duplicate peers, keeping order.
    std::vector<q512::NetworkEndpoint> unique;
    std::vector<std::string> seen;
    for (const auto& endpoint : config.connect_endpoints) {
        const std::string text = q512::RenderEndpoint(endpoint);
        if (std::find(seen.begin(), seen.end(), text) != seen.end()) continue;
        seen.push_back(text);
        unique.push_back(endpoint);
    }
    config.connect_endpoints = std::move(unique);
    return true;
}

} // namespace

int main(
    int argc,
    char** argv)
{
    // Flush every line so a GUI reading our stdout through a pipe sees it live.
    std::cout << std::unitbuf;
    Config config;

    if (!ParseArguments(
            argc,
            argv,
            config)) {

        return 1;
    }

    if (!LoadConfFile(config)) {
        return 1;
    }

    const auto& params =
        q512::MainnetParams();

    if (!q512::ValidateNodeLaunchPolicy(
            params,
#if Q512_ENABLE_PROVISIONAL_MAINNET
            config.allow_provisional_mainnet)) {
#else
            false)) {
#endif
#if Q512_ENABLE_PROVISIONAL_MAINNET
        std::cerr
            << "ERROR: this devtest build runs the separate development chain; "
            << "refusing to start without --development-allow-provisional-mainnet\n"
            << "ERROR: use --development-allow-provisional-mainnet only for disposable development chains\n";
#else
        std::cerr
            << "ERROR: mainnet launch parameters failed validation; refusing to start\n";
#endif
        return 1;
    }

    std::cout
        << "Q512 node " << q512::kVersionWithCommit << "\n"
        << "data directory="
        << config.data_dir
        << '\n'
        << "P2P port="
        << config.p2p_port
        << '\n'
        << "RPC port="
        << config.rpc_port
        << '\n';

    for (const auto& endpoint : config.connect_endpoints) {

        std::cout
            << "connect="
            << q512::RenderEndpoint(endpoint)
            << '\n';
    }

    std::cout
        << "opening LMDB...\n";

    q512::NodeDB db;

    if (!db.Open(
            config.data_dir)) {

        std::cerr
            << "ERROR: failed to open LMDB\n";

        return 1;
    }

    q512::ChainState chain(params);
    chain.SetCheckpointSkipSignatures(config.checkpoint_skip_sigs);
    if (config.checkpoint_skip_sigs) {
        const q512::Checkpoint* last = chain.Checkpoints().Last();
        if (last != nullptr) {
            std::cout
                << "checkpoint-skip-sigs ON: signatures are not verified for blocks up to height "
                << last->height << " (proof of work and all other rules still checked)\n";
        } else {
            std::cout << "checkpoint-skip-sigs requested but this chain has no checkpoints; ignored\n";
        }
    }

    const q512::DatabaseSchema schema = db.GetSchema();
    if (schema == q512::DatabaseSchema::Malformed ||
        schema == q512::DatabaseSchema::Unsupported ||
        schema == q512::DatabaseSchema::Error) {
        std::cerr << "ERROR: database schema marker is malformed, unsupported, or unreadable\n";
        return 1;
    }

    q512::BlockHash stored_tip{};

    const q512::DbReadResult tip_result =
        db.GetTip(stored_tip);

    const q512::DbReadResult blocks_result =
        db.HasAnyBlocks();

    std::vector<std::pair<q512::BlockHash, q512::Bytes>> startup_undo;
    const q512::DbReadResult undo_result = db.GetAllUndo(startup_undo);

    const q512::DatabaseStartupAction startup_action =
        q512::ClassifyDatabaseStartup(
            tip_result,
            blocks_result);

    if (undo_result == q512::DbReadResult::Error ||
        (startup_action == q512::DatabaseStartupAction::InitializeGenesis &&
         undo_result != q512::DbReadResult::NotFound) ||
        (schema == q512::DatabaseSchema::StrictV1 &&
         startup_action == q512::DatabaseStartupAction::InitializeGenesis) ||
        startup_action ==
            q512::DatabaseStartupAction::FailClosed) {

        std::cerr
            << "ERROR: persistent database state is missing, "
               "malformed, or unreadable\n";
        std::cerr
            << "ERROR: refusing to initialize genesis without "
               "definitive empty-database proof\n";

        return 1;
    }

    if (startup_action ==
            q512::DatabaseStartupAction::InitializeGenesis) {

        std::cout
            << "database is empty; initializing genesis\n";

        const auto genesis =
            q512::BuildGenesisBlock(params);

        const auto actual_hash =
            q512::BlockHashOf(genesis);

        std::cout
            << "computed genesis=";

        PrintHash(actual_hash);

        std::cout << '\n';

        std::cout
            << "expected genesis=";

        PrintHash(
            params.genesis_hash);

        std::cout << '\n';

        if (actual_hash !=
            params.genesis_hash) {

            std::cerr
                << "ERROR: constructed genesis hash does not match mainnet genesis\n";

            return 1;
        }

        if (!chain.InitializeGenesis(
                genesis)) {

            std::cerr
                << "ERROR: genesis initialization failed\n";

            return 1;
        }

        const auto serialized =
            q512::SerializeBlock(genesis);

        q512::Bytes serialized_undo;

        if (!chain.GetUndoData(
                params.genesis_hash,
                serialized_undo) ||
            !db.InitializeStrictGenesis(
                params.genesis_hash,
                serialized,
                serialized_undo)) {

            std::cerr
                << "ERROR: failed to atomically persist genesis and tip\n";

            return 1;
        }

        stored_tip =
            params.genesis_hash;

        std::cout
            << "genesis persisted\n";
    }
    else {

        std::cout
            << "database contains persisted chain\n";

        std::cout
            << "stored tip=";

        PrintHash(stored_tip);

        std::cout << '\n';

        bool recovered = false;
        if (schema == q512::DatabaseSchema::Legacy) {
            std::cout << "migrating legacy database to strict schema v1\n";
            const q512::DbMigrationResult migration =
                q512::MigrateLegacyDatabase(
                    db, params, stored_tip, chain);
            recovered = migration == q512::DbMigrationResult::Success;
            if (migration == q512::DbMigrationResult::MapFull)
                std::cerr << "ERROR: LMDB map full during legacy migration\n";
        } else {
            recovered = q512::RecoverPersistedChain(
                db, params, stored_tip, chain);
        }

        if (!recovered) {

            std::cerr
                << "ERROR: persistent chain recovery failed\n";

            return 1;
        }

        std::cout
            << "persistent chain recovered\n";
    }

    std::cout
        << "chain height="
        << chain.Height()
        << '\n';

    std::cout
        << "chain tip=";

    PrintHash(chain.Tip());

    std::cout << '\n';

    std::mutex chain_mutex;
    q512::Mempool mempool;
    auto tip_notify = std::make_shared<std::function<void(const q512::BlockHash&, std::uint64_t)>>();

    auto p2p_for_log = std::make_shared<std::atomic<q512::P2PServer*>>(nullptr);

    q512::P2PServer p2p(
        db,
        chain,
        chain_mutex,
        [&, tip_notify](const q512::Block& block) {
            const auto result =
                q512::AcceptAndPersistBlock(
                    db,
                    chain,
                    mempool,
                    block,
                    static_cast<std::uint64_t>(
                        std::chrono::duration_cast<
                            std::chrono::seconds>(
                                std::chrono::system_clock::now()
                                    .time_since_epoch())
                            .count()));

            if (result ==
                q512::BlockProcessingResult::Accepted) {

                // Only log when the active tip moves. Storing a side-chain
                // block used to reprint the same height/tip on every accept
                // and looked like a relay loop.
                // While catching up (initial block download) the P2P layer
                // prints a throttled "sync: blocks ..." summary instead, so
                // the console is not flooded with one line per block.
                if (chain.Tip() == q512::BlockHashOf(block) &&
                    p2p_for_log->load()->ShouldLogAcceptedBlock(chain.Height())) {
                    std::cout
                        << "accepted P2P block height="
                        << chain.Height()
                        << " tip=";

                    PrintHash(chain.Tip());

                    std::cout << '\n';

                    if (*tip_notify) {
                        (*tip_notify)(chain.Tip(), chain.Height());
                    }
                }

            }

            return result;
        },
        &mempool,
        [&] {
            auto limits = q512::MakeTransportLimits(config.max_inbound, config.max_inbound_per_ip);
            limits.probe_back_enabled = config.probe_back;
            return limits;
        }());

    p2p_for_log->store(&p2p);

    if (!p2p.Start(
            config.p2p_port)) {

        std::cerr
            << "ERROR: failed to start P2P listener on port "
            << config.p2p_port
            << '\n';

        return 1;
    }

    std::cout
        << "P2P listening on "
        << config.p2p_port
        << " (maxinbound="
        << p2p.GetTransportLimits().max_inbound_peers
        << ", maxinboundperip="
        << p2p.GetTransportLimits().max_inbound_per_source
        << ")\n";

    q512::RPCServer rpc(
        db,
        chain,
        chain_mutex,
        p2p,
        mempool);
    q512::UPnPManager upnp(config.p2p_port);
    rpc.SetUPnPManager(&upnp);
    if (config.upnp) {
        upnp.SetEnabled(true);
    }

    *tip_notify = [&rpc](const q512::BlockHash& tip, std::uint64_t height) {
        rpc.NotifyTipChanged(tip, height);
    };

    if (!rpc.Start(
            config.rpc_port)) {

        std::cerr
            << "ERROR: failed to start RPC listener on port "
            << config.rpc_port
            << '\n';

        p2p.Stop();

        return 1;
    }

    std::cout
        << "RPC listening on "
        << config.rpc_port
        << '\n';

    // Configured peers plus the built-in seed(s) are persistent: the node
    // re-dials any of them that is not connected every 10 s, for as long as
    // it runs. (v1.0.0 forgot a peer once its first connection succeeded and
    // relied on an address book that could evict it.)
    std::vector<q512::NetworkEndpoint> persistent = config.connect_endpoints;
    if (config.use_seeds && !config.connect_required &&
        q512::IsFinalMainnetLaunchConfiguration(q512::MainnetParams())) {
        for (const auto& seed : q512::DefaultMainnetSeeds()) {
            if (std::find(persistent.begin(), persistent.end(), seed) == persistent.end()) {
                persistent.push_back(seed);
            }
        }
    }
    for (const auto& endpoint : persistent) {
        p2p.AddPersistentPeer(endpoint);
    }
    p2p.SetExpectPeers(!persistent.empty() && !config.mine_without_peers);

    if (!persistent.empty()) {

        std::size_t connected_count = 0;
        std::size_t unreachable = 0;

        for (const auto& endpoint : persistent) {

            bool connected = false;
            const int attempts = config.connect_required ? 10 : 3;

            for (int attempt = 1;
                 attempt <= attempts;
                 ++attempt) {

                if (p2p.Connect(endpoint)) {
                    // TCP is up; "connected to" is logged after the handshake.
                    connected = true;
                    std::cout
                        << "dialled "
                        << q512::RenderEndpoint(endpoint)
                        << "; waiting for the handshake\n";
                    break;
                }

                std::cerr
                    << "P2P connection attempt "
                    << attempt << '/' << attempts
                    << " to "
                    << q512::RenderEndpoint(endpoint)
                    << " failed; retrying...\n";

                std::this_thread::sleep_for(
                    std::chrono::seconds(1));
            }

            if (connected) {
                ++connected_count;
            }
            else {
                ++unreachable;
            }
        }

        if (connected_count == 0 && config.connect_required) {

            std::cerr
                << "ERROR: unable to connect to configured peer\n";

            rpc.Stop();
            p2p.Stop();

            return 1;
        }

        if (unreachable != 0) {
            std::cerr
                << unreachable
                << " peer(s) unreachable; will keep retrying in the background\n";
        }
    }

    while (true) {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        p2p.MaintainConnections();
        // Evaluates the mining gate so pause/resume is logged even when no
        // miner is asking.
        p2p.GetSyncStatus();
    }

    return 0;
}
