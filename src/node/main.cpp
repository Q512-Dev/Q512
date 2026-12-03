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

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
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
    q512::NetworkEndpoint connect_endpoint{};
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
#if Q512_ENABLE_PROVISIONAL_MAINNET
                << "  --development-allow-provisional-mainnet\n"
#endif
                << "  --help\n";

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

            continue;
        }

        if (argument.rfind(
                CONNECT_PREFIX,
                0) == 0) {

            if (!q512::ParseEndpoint(
                    argument.substr(
                        std::string(CONNECT_PREFIX).size()),
                    config.connect_endpoint)) {

                std::cerr
                    << "ERROR: invalid --connect value; expected HOST:PORT or [IPv6]:PORT\n";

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

} // namespace

int main(
    int argc,
    char** argv)
{
    Config config;

    if (!ParseArguments(
            argc,
            argv,
            config)) {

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
        std::cerr
            << "ERROR: mainnet genesis and launch difficulty are provisional; "
            << "refusing production-style startup\n"
#if Q512_ENABLE_PROVISIONAL_MAINNET
            << "ERROR: use --development-allow-provisional-mainnet only for disposable development chains\n";
#else
            << "ERROR: this production build cannot enable provisional mainnet\n";
#endif
        return 1;
    }

    std::cout
        << "Q512 node v1.0.0\n"
        << "data directory="
        << config.data_dir
        << '\n'
        << "P2P port="
        << config.p2p_port
        << '\n'
        << "RPC port="
        << config.rpc_port
        << '\n';

    if (!config.connect_endpoint.host.empty()) {

        std::cout
            << "connect="
            << q512::RenderEndpoint(
                config.connect_endpoint)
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

    q512::P2PServer p2p(
        db,
        chain,
        chain_mutex,
        [&](const q512::Block& block) {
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

                std::cout
                    << "accepted P2P block height="
                    << chain.Height()
                    << " tip=";

                PrintHash(chain.Tip());

                std::cout << '\n';

            }

            return result;
        },
        &mempool);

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
        << '\n';

    q512::RPCServer rpc(
        db,
        chain,
        chain_mutex,
        p2p,
        mempool);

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

    if (!config.connect_endpoint.host.empty()) {

        bool connected = false;

        for (int attempt = 1;
             attempt <= 10;
             ++attempt) {

            if (p2p.Connect(
                    config.connect_endpoint)) {

                connected = true;

                std::cout
                    << "connected to "
                    << q512::RenderEndpoint(
                        config.connect_endpoint)
                    << '\n';

                break;
            }

            std::cerr
                << "P2P connection attempt "
                << attempt
                << "/10 failed; retrying...\n";

            std::this_thread::sleep_for(
                std::chrono::seconds(1));
        }

        if (!connected) {

            std::cerr
                << "ERROR: unable to connect to configured peer\n";

            rpc.Stop();
            p2p.Stop();

            return 1;
        }
    }

    while (true) {

        std::this_thread::sleep_for(
            std::chrono::seconds(60));
    }

    return 0;
}
