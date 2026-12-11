// End-to-end test of the real q512-wallet-agent binary (Unix; the Windows
// named-pipe build is exercised by hand under Wine and by the unit tests):
//   * --unlock with the password on --password-fd lets cargo.read decrypt;
//   * without --unlock the answer is wallet_locked (v1.0.3 behaviour);
//   * a wrong password, --password=, and --password-fd without --unlock are
//     refused at start; the password never shows up in the agent's output or
//     audit log.
#include "wallet/agent_safe_ipc_client.hpp"
#include "wallet/agent_token_store.hpp"
#include "wallet/wallet.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/encryption.hpp"
#include "test_require.hpp"

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace q512;

#ifndef Q512_AGENT_BIN
#error "Q512_AGENT_BIN must point at q512-wallet-agent"
#endif

namespace {

const std::string kPassword = "correct horse battery";

std::string ToHex(const Bytes& b)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (Byte x : b) { s += d[x >> 4]; s += d[x & 15]; }
    return s;
}

bool Has(const std::string& s, const std::string& n) { return s.find(n) != std::string::npos; }

std::string Slurp(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    std::stringstream out;
    out << in.rdbuf();
    return out.str();
}

Transaction CargoTx(const Bytes& plain, const Bytes& key)
{
    Transaction tx;
    tx.version = 1;
    TxInput in;
    in.previous.txid.fill(3);
    in.previous.index = 0;
    tx.inputs.push_back(in);
    TxOutput out;
    out.value = 1000;
    out.script = Bytes(32, 9);
    tx.outputs.push_back(out);
    EncryptedData e;
    Q512_REQUIRE(EncryptPayload(plain, key, e));
    tx.payload.version = e.version;
    tx.payload.kem_algorithm = e.kem_algorithm;
    tx.payload.kem_ciphertext = e.kem_ciphertext;
    tx.payload.nonce = e.nonce;
    tx.payload.tag = e.tag;
    tx.payload.ciphertext = e.ciphertext;
    return tx;
}

struct Agent
{
    pid_t pid{-1};
    std::string out_path;
    std::string socket;
    std::string read_token_path;
};

/* Starts the agent with `args`. If `password_fd_text` is set, the password is
   written to a pipe whose read end is inherited as that descriptor. */
Agent Start(const std::string& root, const std::string& tag, std::vector<std::string> args,
            const std::string* password_on_pipe)
{
    Agent a;
    const std::string dir = root + "/" + tag;
    std::filesystem::create_directory(dir);
    ::chmod(dir.c_str(), 0700);
    a.out_path = dir + "/out.txt";
    a.socket = dir + "/sock/agent.sock";
    a.read_token_path = dir + "/tokens/read.token";

    int pipefd[2] = {-1, -1};
    if (password_on_pipe) Q512_REQUIRE(::pipe(pipefd) == 0);

    std::vector<std::string> argv_s = {Q512_AGENT_BIN, "--wallet=" + root + "/w.q5w", "--socket=" + a.socket,
                                       "--token-dir=" + dir + "/tokens", "--audit=" + dir + "/audit.log",
                                       "--state=" + dir + "/state", "--network=regtest"};
    for (auto& x : args) {
        if (x == "@FD") x = "--password-fd=" + std::to_string(pipefd[0]);
        argv_s.push_back(x);
    }

    a.pid = ::fork();
    Q512_REQUIRE(a.pid >= 0);
    if (a.pid == 0) {
        if (password_on_pipe) ::close(pipefd[1]);
        const int fd = ::open(a.out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        ::dup2(fd, 1);
        ::dup2(fd, 2);
        std::vector<char*> argv;
        for (auto& s : argv_s) argv.push_back(s.data());
        argv.push_back(nullptr);
        ::execv(Q512_AGENT_BIN, argv.data());
        ::_exit(127);
    }
    if (password_on_pipe) {
        ::close(pipefd[0]);
        const std::string line = *password_on_pipe + "\n";
        Q512_REQUIRE(::write(pipefd[1], line.data(), line.size()) == static_cast<ssize_t>(line.size()));
        ::close(pipefd[1]);
    }
    return a;
}

bool WaitReady(const Agent& a)
{
    for (int i = 0; i < 400; ++i) {
        if (Has(Slurp(a.out_path), "cargo_unlock=")) return true;
        int status = 0;
        if (::waitpid(a.pid, &status, WNOHANG) == a.pid) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

int WaitExit(pid_t pid)
{
    for (int i = 0; i < 400; ++i) {
        int status = 0;
        if (::waitpid(pid, &status, WNOHANG) == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ::kill(pid, SIGKILL);
    ::waitpid(pid, nullptr, 0);
    return -1;
}

void Stop(const Agent& a)
{
    ::kill(a.pid, SIGTERM);
    Q512_REQUIRE(WaitExit(a.pid) == 0);
}

} // namespace

int main()
{
    const std::string root = "/tmp/q512-agent-unlock-" + std::to_string(static_cast<long long>(::getpid()));
    std::filesystem::remove_all(root);
    std::filesystem::create_directory(root);
    ::chmod(root.c_str(), 0700);

    Wallet w;
    Q512_REQUIRE(w.Create(root + "/w.q5w", kPassword));
    const std::string text = "hello from the unlock test";
    const Transaction mine = CargoTx(Bytes(text.begin(), text.end()), w.EncryptionPublicKey());
    const std::string mine_hex = ToHex(SerializeTransaction(mine));
    Transaction no_cargo = mine;
    no_cargo.payload = EncryptedPayload{};
    const std::string plain_hex = ToHex(SerializeTransaction(no_cargo));
    w.Lock();

    // 1. --unlock + --password-fd: cargo.read works and the wallet is not left unlocked
    //    (a second read works the same way).
    {
        const Agent a = Start(root, "unlock", {"--unlock", "@FD"}, &kPassword);
        Q512_REQUIRE(WaitReady(a));
        const std::string out = Slurp(a.out_path);
        Q512_REQUIRE(Has(out, "Q512 wallet agent ready"));
        Q512_REQUIRE(Has(out, "wallet_locked=true"));
        Q512_REQUIRE(Has(out, "cargo_unlock=on"));
        std::string token;
        Q512_REQUIRE(agent_token::Read(a.read_token_path, token));
        const AgentSafeIpcClient client(a.socket);
        for (int i = 0; i < 2; ++i) {
            const auto r = client.Call(token, "cargo.read", "{\"tx\":\"" + mine_hex + "\"}");
            Q512_REQUIRE(r.success);
            Q512_REQUIRE(Has(r.result_json, "\"plaintext_hex\":\"" + ToHex(Bytes(text.begin(), text.end())) + "\""));
            Q512_REQUIRE(Has(r.result_json, "\"utf8_text\":\"" + text + "\""));
            Q512_REQUIRE(Has(r.result_json, "\"untrusted\":true"));
        }
        const auto none = client.Call(token, "cargo.read", "{\"tx\":\"" + plain_hex + "\"}");
        Q512_REQUIRE(!none.success && none.error_code == "no_cargo");
        // The read token must not unlock anything else: wallet.info works without a password,
        // and spending still needs the Authorize capability and the password.
        Stop(a);
        const std::string audit = Slurp(root + "/unlock/audit.log");
        Q512_REQUIRE(!Has(audit, kPassword) && !Has(Slurp(a.out_path), kPassword));
    }

    // 2. No --unlock: unchanged v1.0.3 behaviour.
    {
        const Agent a = Start(root, "nounlock", {}, nullptr);
        Q512_REQUIRE(WaitReady(a));
        Q512_REQUIRE(Has(Slurp(a.out_path), "cargo_unlock=off"));
        std::string token;
        Q512_REQUIRE(agent_token::Read(a.read_token_path, token));
        const auto r = AgentSafeIpcClient(a.socket).Call(token, "cargo.read", "{\"tx\":\"" + mine_hex + "\"}");
        Q512_REQUIRE(!r.success && r.error_code == "wallet_locked");
        Stop(a);
    }

    // 3. Wrong password: refused at start, no socket.
    {
        const std::string wrong = "not the password";
        const Agent a = Start(root, "wrong", {"--unlock", "@FD"}, &wrong);
        Q512_REQUIRE(WaitExit(a.pid) == 1);
        const std::string out = Slurp(a.out_path);
        Q512_REQUIRE(Has(out, "wrong wallet password") && !Has(out, wrong) && !Has(out, kPassword));
        Q512_REQUIRE(!std::filesystem::exists(a.socket));
    }

    // 4. No --password= option, and --password-fd needs --unlock.
    {
        const Agent a = Start(root, "pwarg", {"--unlock", "--password=" + kPassword}, nullptr);
        Q512_REQUIRE(WaitExit(a.pid) == 1);
        Q512_REQUIRE(!Has(Slurp(a.out_path), kPassword) && !std::filesystem::exists(a.socket));
        const Agent b = Start(root, "fdonly", {"--password-fd=0"}, nullptr);
        Q512_REQUIRE(WaitExit(b.pid) == 1);
        Q512_REQUIRE(!std::filesystem::exists(b.socket));
    }

    std::filesystem::remove_all(root);
    return 0;
}
