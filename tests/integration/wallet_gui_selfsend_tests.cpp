// Live two-node check of the GUI wallet backend: one wallet file shared by two
// nodes, a self-send that carries encrypted cargo, History/balance/unload on
// both nodes. Usage: q512_wallet_gui_selfsend_tests <q512d> <q512-miner>
#include "../unit/test_require.hpp"

#include "consensus/consensus.hpp"
#include "core/address.hpp"
#include "core/serialize.hpp"
#include "crypto/hash.hpp"
#include "core/transaction_crypto.hpp"
#include "miner/rpc_client.hpp"
#include "wallet/wallet.hpp"
#include "wallet_gui/backend.hpp"
#include "wallet_gui/cargo.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <fcntl.h>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using namespace q512;
using namespace q512::gui;

class Child {
public:
    ~Child() { Stop(); }
    bool Start(const std::string& executable, const std::vector<std::string>& arguments, const std::string& log_path)
    {
        if (pid_ > 0) return false;
        pid_ = fork();
        if (pid_ < 0) return false;
        if (pid_ == 0) {
            if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 || getppid() == 1) _exit(126);
            const int log = open(log_path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
            if (log >= 0) { dup2(log, STDOUT_FILENO); dup2(log, STDERR_FILENO); close(log); }
            std::vector<std::string> storage = arguments;
            std::vector<char*> argv{const_cast<char*>(executable.c_str())};
            for (auto& argument : storage) argv.push_back(argument.data());
            argv.push_back(nullptr);
            execv(executable.c_str(), argv.data());
            _exit(127);
        }
        return true;
    }
    void Stop()
    {
        if (pid_ <= 0) return;
        kill(pid_, SIGTERM);
        int status = 0;
        while (waitpid(pid_, &status, 0) < 0) if (errno != EINTR) break;
        pid_ = -1;
    }
private:
    pid_t pid_{-1};
};

std::uint16_t UnusedPort()
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    Q512_REQUIRE(fd >= 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Q512_REQUIRE(bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    socklen_t n = sizeof a;
    Q512_REQUIRE(getsockname(fd, reinterpret_cast<sockaddr*>(&a), &n) == 0);
    const std::uint16_t port = ntohs(a.sin_port);
    close(fd);
    return port;
}

std::uint64_t Height(std::uint16_t port)
{
    miner::RpcClient rpc("127.0.0.1", port, 3000);
    std::string r;
    if (!rpc.Call("{\"method\":\"getblockchaininfo\"}", r)) return 0;
    const std::string v = JsonField(r, "height");
    return v.empty() ? 0 : std::stoull(v);
}

bool WaitHeight(std::uint16_t port, std::uint64_t want, int seconds)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end) {
        if (Height(port) >= want) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    return false;
}

std::uint64_t Mempool(std::uint16_t port)
{
    miner::RpcClient rpc("127.0.0.1", port, 3000);
    std::string r;
    if (!rpc.Call("{\"method\":\"getmininginfo\"}", r)) return 999;
    const std::string v = JsonField(r, "mempooltransactions");
    return v.empty() ? 999 : std::stoull(v);
}

NodeStatus WaitStatus(StatusPoller& poller, const std::function<bool(const NodeStatus&)>& ok, int seconds)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    NodeStatus s;
    while (std::chrono::steady_clock::now() < end) {
        poller.Poke();
        s = poller.Snapshot();
        if (ok(s)) return s;
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    return s;
}
} // namespace

int main(int argc, char** argv)
{
    Q512_REQUIRE(argc == 3);
    char temporary[] = "/tmp/q512-gui-selfsend-XXXXXX";
    Q512_REQUIRE(mkdtemp(temporary) != nullptr);
    const std::string dir = temporary;
    const std::uint16_t p2p_a = UnusedPort(), rpc_a = UnusedPort();
    const std::uint16_t p2p_b = UnusedPort(), rpc_b = UnusedPort();
    Child node_a, node_b, miner;
    std::filesystem::create_directories(dir + "/a");
    std::filesystem::create_directories(dir + "/b");
    Q512_REQUIRE(node_a.Start(argv[1], {"--development-allow-provisional-mainnet", "--data-dir=" + dir + "/a",
        "--p2p-port=" + std::to_string(p2p_a), "--rpc-port=" + std::to_string(rpc_a)}, dir + "/a.log"));
    Q512_REQUIRE(node_b.Start(argv[1], {"--development-allow-provisional-mainnet", "--data-dir=" + dir + "/b",
        "--p2p-port=" + std::to_string(p2p_b), "--rpc-port=" + std::to_string(rpc_b),
        "--addnode=127.0.0.1:" + std::to_string(p2p_a)}, dir + "/b.log"));
    Q512_REQUIRE(WaitHeight(rpc_a, 0, 30) && Height(rpc_b) == 0);

    // One wallet file, copied to a second "machine".
    const std::string file1 = dir + "/my.q5w", file2 = dir + "/copy.q5w";
    Wallet wallet1;
    Q512_REQUIRE(wallet1.Create(file1, "pw"));
    std::filesystem::copy_file(file1, file2);
    Wallet wallet2;
    Q512_REQUIRE(wallet2.Open(file2));
    const Hash256 owner = OwnerCommitment(wallet1.PublicKey());
    const Bytes commitment(owner.begin(), owner.end());
    Q512_REQUIRE(OwnerCommitment(wallet2.PublicKey()) == owner);

    StatusPoller poll_a, poll_b;
    poll_a.Start(rpc_a); poll_b.Start(rpc_b);
    poll_a.SetWalletCommitment(commitment); poll_b.SetWalletCommitment(commitment);

    // Mine to the shared wallet on node A.
    const std::uint64_t target = COINBASE_MATURITY + 6;
    Q512_REQUIRE(miner.Start(argv[2], {"--rpc-host=127.0.0.1", "--rpc-port=" + std::to_string(rpc_a), "--threads=4",
        "--light", "--no-large-pages", "--payout-commitment=" + HexOf(commitment)}, dir + "/miner.log"));
    const bool mined = WaitHeight(rpc_a, target, 900);
    std::cout << "height A=" << Height(rpc_a) << " B=" << Height(rpc_b) << '\n';
    Q512_REQUIRE(mined);
    miner.Stop();                                  // freeze the chain so both nodes can be compared
    Q512_REQUIRE(WaitHeight(rpc_b, Height(rpc_a), 60));

    // Balance / maturity on both nodes.
    const std::uint64_t frozen = Height(rpc_a);
    NodeStatus sa = WaitStatus(poll_a, [&](const NodeStatus& s) { return s.wallet_ok && s.history_ready && s.height == frozen && s.history.size() == frozen; }, 30);
    NodeStatus sb = WaitStatus(poll_b, [&](const NodeStatus& s) { return s.wallet_ok && s.history_ready && s.height == frozen && s.history.size() == frozen; }, 30);
    std::cout << "A confirmed=" << sa.confirmed << " spendable=" << sa.spendable << " rows=" << sa.history.size() << '\n';
    std::cout << "B confirmed=" << sb.confirmed << " spendable=" << sb.spendable << " rows=" << sb.history.size() << '\n';
    Q512_REQUIRE(sa.confirmed > sa.spendable);        // young coinbases are not spendable yet
    Q512_REQUIRE(sa.spendable > 0);
    Q512_REQUIRE(sb.confirmed == sa.confirmed && sb.spendable == sa.spendable);
    Q512_REQUIRE(sb.history.size() == sa.history.size() && sb.history.size() > 0);

    // Self-send with cargo, built and broadcast through the GUI backend on node B.
    Bytes packed; std::string error;
    Q512_REQUIRE(PackCargo({{"note.txt", Bytes{'h', 'e', 'l', 'l', 'o'}}, {"b.bin", Bytes(20, 7)}}, packed, error));
    PreparedPayment payment;
    const std::string own_address = wallet2.Address(Network::Mainnet);
    Q512_REQUIRE(PreparePayment(wallet2, rpc_b, "pw", own_address, 1 * COIN, WalletFeePolicy::Standard(),
        packed, wallet2.EncryptionPublicKey(), payment, error));
    std::cout << "prepared fee=" << payment.fee << " size=" << payment.size << " cargo=" << payment.cargo_bytes << '\n';
    std::string txid;
    Q512_REQUIRE(BroadcastPayment(wallet2, rpc_b, "pw", payment, txid, error));
    std::cout << "txid=" << txid << " mempool A=" << Mempool(rpc_a) << " B=" << Mempool(rpc_b) << '\n';

    // The other node must hear about it, and a later block must carry it.
    for (int i = 0; i < 50 && Mempool(rpc_a) == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Q512_REQUIRE(Mempool(rpc_a) == 1);            // relayed from B to A
    Q512_REQUIRE(miner.Start(argv[2], {"--rpc-host=127.0.0.1", "--rpc-port=" + std::to_string(rpc_a), "--threads=4",
        "--light", "--no-large-pages", "--payout-commitment=" + HexOf(commitment)}, dir + "/miner2.log"));
    const std::uint64_t before = Height(rpc_a);
    Q512_REQUIRE(WaitHeight(rpc_a, before + 3, 300));
    Q512_REQUIRE(WaitHeight(rpc_b, Height(rpc_a), 60));
    miner.Stop();
    Q512_REQUIRE(WaitHeight(rpc_b, Height(rpc_a), 60));
    std::cout << "after height A=" << Height(rpc_a) << " mempool A=" << Mempool(rpc_a) << " B=" << Mempool(rpc_b) << '\n';
    Q512_REQUIRE(Mempool(rpc_a) == 0 && Mempool(rpc_b) == 0);   // mined, not stuck

    std::uint64_t self_height = 0;
    for (int i = 0; i < 2; ++i) {
        StatusPoller& poller = i == 0 ? poll_a : poll_b;
        const char* name = i == 0 ? "A" : "B";
        const NodeStatus s = WaitStatus(poller, [&](const NodeStatus& n) {
            for (const auto& row : n.history) if (HexOf(row.txid) == txid) return true;
            return false; }, 60);
        bool found = false;
        for (const auto& row : s.history) {
            if (HexOf(row.txid) != txid) continue;
            found = true;
            std::cout << name << " row dir=" << static_cast<int>(row.direction) << " amount=" << row.amount
                      << " fee=" << row.fee << " cargo=" << row.cargo << " height=" << row.height << '\n';
        }
        Q512_REQUIRE(found);
        // The self-send shows as paid-to-self for the payment amount, with the fee separate.
        for (const auto& row : s.history) {
            if (HexOf(row.txid) != txid) continue;
            Q512_REQUIRE(row.direction == WalletTransactionDirection::Self);
            Q512_REQUIRE(row.amount == 1 * COIN);
            Q512_REQUIRE(row.fee == payment.fee);
            Q512_REQUIRE(row.cargo && !row.coinbase);
            self_height = row.height;
        }
    }
    // Balance after the self-send: only the fee is gone.
    {
        const NodeStatus s = WaitStatus(poll_a, [&](const NodeStatus& n) { return n.wallet_ok; }, 30);
        std::cout << "after A confirmed=" << s.confirmed << " spendable=" << s.spendable << '\n';
    }

    // Unload on both nodes (the shared wallet file opened on each).
    for (int i = 0; i < 2; ++i) {
        Wallet& w = i == 0 ? wallet1 : wallet2;
        const std::uint16_t port = i == 0 ? rpc_a : rpc_b;
        UnloadResult result;
        const std::string out = dir + "/unload" + std::to_string(i);
        Q512_REQUIRE(UnloadCargo(w, port, "pw", out, result, error));
        std::cout << "unload " << i << " scanned=" << result.transactions_scanned << " found=" << result.cargos_found
                  << " opened=" << result.cargos_opened << " files=" << result.files_written << '\n';
        Q512_REQUIRE(result.cargos_found == 1 && result.cargos_opened == 1 && result.files_written == 2);
    }

    // Unload just that one transaction from the Receive page path.
    for (int i = 0; i < 2; ++i) {
        Wallet& w = i == 0 ? wallet1 : wallet2;
        const std::uint16_t port = i == 0 ? rpc_a : rpc_b;
        UnloadResult result;
        TxId id{};
        for (std::size_t k = 0; k < id.size(); ++k) id[k] = static_cast<Byte>(std::stoul(txid.substr(2 * k, 2), nullptr, 16));
        Q512_REQUIRE(UnloadCargoOf(w, port, "pw", dir + "/one" + std::to_string(i), self_height, id, result, error));
        Q512_REQUIRE(result.cargos_opened == 1 && result.files_written == 2);
        TxId wrong = id; wrong[0] ^= 1;
        UnloadResult none;
        Q512_REQUIRE(!UnloadCargoOf(w, port, "pw", dir + "/none", self_height, wrong, none, error));
    }

    miner.Stop(); node_b.Stop(); node_a.Stop();
    poll_a.Stop(); poll_b.Stop();
    std::filesystem::remove_all(dir);
    std::puts("wallet gui self-send tests passed");
    return 0;
}
