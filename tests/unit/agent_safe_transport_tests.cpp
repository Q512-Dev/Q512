// Cross-platform Agent-Safe transport + owner-only file checks (v1.0.3).
// Unix: AF_UNIX socket in a 0700 dir. Windows: \\.\pipe\NAME with SID checks.
#include "wallet/agent_safe_fs.hpp"
#include "wallet/agent_safe_ipc.hpp"
#include "wallet/agent_safe_ipc_client.hpp"
#include "wallet/agent_token_store.hpp"
#include "core/serialize.hpp"
#include "crypto/encryption.hpp"
#include "test_require.hpp"
#include <atomic>
#include <filesystem>
#include <fstream>
#include <thread>
#ifdef _WIN32
#include <windows.h>
static long long Pid() { return static_cast<long long>(GetCurrentProcessId()); }
#else
#include <unistd.h>
static long long Pid() { return static_cast<long long>(getpid()); }
#endif
using namespace q512;

namespace {
std::string U8(const std::filesystem::path& p) { const auto s = p.u8string(); return std::string(s.begin(), s.end()); }
bool Has(const std::string& s, const std::string& n) { return s.find(n) != std::string::npos; }
std::string ToHex(const Bytes& b) { static const char* d = "0123456789abcdef"; std::string s; for (Byte x : b) { s += d[x >> 4]; s += d[x & 15]; } return s; }
}

int main() {
    const auto base = std::filesystem::temp_directory_path() / ("q512-transport-" + std::to_string(Pid()));
    std::filesystem::remove_all(base);
    const std::string root = U8(base);
    Q512_REQUIRE(agent_fs::EnsurePrivateDirectory(root));
    Q512_REQUIRE(agent_fs::CheckPrivateDirectory(root) == agent_fs::Status::Private);

    // Owner-only files.
    const std::string f = U8(base / "secret");
    Q512_REQUIRE(agent_fs::CheckPrivateFile(f) == agent_fs::Status::Missing);
    Q512_REQUIRE(agent_fs::CreatePrivateFile(f, "abc"));
    Q512_REQUIRE(!agent_fs::CreatePrivateFile(f, "again"));            // exclusive
    std::string data; bool missing = true;
    Q512_REQUIRE(agent_fs::ReadPrivateFile(f, data, 16, missing) && !missing && data == "abc");
    Q512_REQUIRE(!agent_fs::ReadPrivateFile(f, data, 2, missing));      // size cap
    const std::string loose = U8(base / "loose");
    { std::ofstream o(loose); o << "x"; }                                // default (shared) permissions
#ifndef _WIN32
    std::filesystem::permissions(loose, std::filesystem::perms::others_read, std::filesystem::perm_options::add);
#endif
    Q512_REQUIRE(agent_fs::CheckPrivateFile(loose) == agent_fs::Status::Unsafe);
    Q512_REQUIRE(!agent_fs::ReadPrivateFile(loose, data, 16, missing));
    Q512_REQUIRE(agent_fs::CheckPrivateFile(root) == agent_fs::Status::Unsafe);       // dir is not a file
    Q512_REQUIRE(agent_fs::CheckPrivateDirectory(f) == agent_fs::Status::Unsafe);     // file is not a dir
    const std::string moved = U8(base / "moved");
    Q512_REQUIRE(agent_fs::Replace(f, moved) && agent_fs::CheckPrivateFile(moved) == agent_fs::Status::Private);
    Q512_REQUIRE(agent_fs::Remove(moved) && agent_fs::CheckPrivateFile(moved) == agent_fs::Status::Missing);

    // Wallet, adapter with audit + state, token files.
    Wallet w; Q512_REQUIRE(w.Create(U8(base / "w.q5w"), "pw"));
    AgentSafeWalletService service(w); std::uint64_t now = 100;
    AgentSafeWalletAdapter adapter(service, U8(base / "audit"), [&] { return now; }, U8(base / "state"), Network::Regtest);
    Q512_REQUIRE(adapter.IsStateReady());
    const std::string read_path = U8(base / "read.token"), admin_path = U8(base / "admin.token");
    Q512_REQUIRE(agent_token::Bootstrap(adapter, Capability(WalletCapability::Read), read_path));
    Q512_REQUIRE(agent_token::Bootstrap(adapter, Capability(WalletCapability::Admin) | Capability(WalletCapability::Read), admin_path));
    Q512_REQUIRE(agent_fs::CheckPrivateFile(read_path) == agent_fs::Status::Private);
    std::string read_token, admin_token;
    Q512_REQUIRE(agent_token::Read(read_path, read_token) && agent_token::Read(admin_path, admin_token));
    Q512_REQUIRE(agent_fs::CheckPrivateFile(U8(base / "audit")) == agent_fs::Status::Private);

    AgentSafeIpcServer server(adapter, Network::Regtest, RegtestParams(),
        [](std::vector<WalletOutput>& o) { o.clear(); return true; },
        [](const Transaction&) { return NodeSubmissionResult::Accepted; },
        [&](const std::string& name) { return name == "read" && agent_token::Rotate(adapter, Capability(WalletCapability::Read), read_path, admin_path); });
#ifdef _WIN32
    const std::string endpoint = "\\\\.\\pipe\\q512-transport-test-" + std::to_string(Pid());
    Q512_REQUIRE(!AgentSafeIpcServer::ValidEndpoint(U8(base / "agent.sock")));
    Q512_REQUIRE(!AgentSafeIpcServer::ValidEndpoint("\\\\remote\\pipe\\x"));
    Q512_REQUIRE(!AgentSafeIpcServer::ValidEndpoint("\\\\.\\pipe\\bad/name"));
#else
    const std::string endpoint = U8(base / "agent.sock");
#endif
    Q512_REQUIRE(AgentSafeIpcServer::ValidEndpoint(endpoint));
    std::string error;
    Q512_REQUIRE(server.Start(endpoint, error));

    std::atomic<bool> stop{false};
    std::thread loop([&] { std::string e; while (!stop.load()) if (!server.ServeOne(e)) break; });
    AgentSafeIpcClient client(endpoint);

    auto r = client.Call(read_token, "wallet.info", "{}");
    Q512_REQUIRE(r.success && r.transport_error.empty());
    r = client.Call(std::string(64, 'a'), "wallet.info", "{}");
    Q512_REQUIRE(!r.success && r.error_code == "unauthorized");
    r = client.Call(read_token, "policy.update", "{}");
    Q512_REQUIRE(!r.success && r.error_code == "capability_denied");

    // cargo.read over the real transport.
    const std::string text = "cargo over the wire";
    Transaction tx; tx.version = 1; tx.inputs.resize(1); tx.inputs[0].previous.txid.fill(4);
    tx.outputs.resize(1); tx.outputs[0].value = 1; tx.outputs[0].script = Bytes(32, 1);
    EncryptedData e; Q512_REQUIRE(EncryptPayload(Bytes(text.begin(), text.end()), w.EncryptionPublicKey(), e));
    tx.payload.version = e.version; tx.payload.kem_algorithm = e.kem_algorithm; tx.payload.kem_ciphertext = e.kem_ciphertext;
    tx.payload.nonce = e.nonce; tx.payload.tag = e.tag; tx.payload.ciphertext = e.ciphertext;
    r = client.Call(read_token, "cargo.read", "{\"tx\":\"" + ToHex(SerializeTransaction(tx)) + "\"}");
    Q512_REQUIRE(r.success && Has(r.result_json, "\"utf8_text\":\"cargo over the wire\"") && Has(r.result_json, "\"untrusted\":true"));

    // Token rotation through the admin method replaces the private file.
    r = client.Call(admin_token, "session.rotate", "{\"name\":\"read\"}");
    Q512_REQUIRE(r.success);
    std::string rotated; Q512_REQUIRE(agent_token::Read(read_path, rotated) && rotated != read_token);
    Q512_REQUIRE(agent_fs::CheckPrivateFile(read_path) == agent_fs::Status::Private);
    Q512_REQUIRE(client.Call(read_token, "wallet.info", "{}").error_code == "unauthorized");
    Q512_REQUIRE(client.Call(rotated, "wallet.info", "{}").success);

    // A second server cannot claim the same endpoint while the first runs (Windows: first-instance pipe).
#ifdef _WIN32
    {
        AgentSafeIpcServer other(adapter, Network::Regtest, RegtestParams(),
            [](std::vector<WalletOutput>& o) { o.clear(); return true; },
            [](const Transaction&) { return NodeSubmissionResult::Accepted; });
        std::string other_error;
        Q512_REQUIRE(!other.Start(endpoint, other_error));
    }
#endif

    stop = true; server.Stop(); loop.join();
    Q512_REQUIRE(!AgentSafeIpcClient(endpoint).Call(rotated, "wallet.info", "{}").transport_error.empty());
    // Restart on the same endpoint works after Stop.
    Q512_REQUIRE(server.Start(endpoint, error));
    stop = false;
    std::thread loop2([&] { std::string e2; while (!stop.load()) if (!server.ServeOne(e2)) break; });
    Q512_REQUIRE(AgentSafeIpcClient(endpoint).Call(rotated, "wallet.info", "{}").success);
    stop = true; server.Stop(); loop2.join();

    std::filesystem::remove_all(base);
    return 0;
}
