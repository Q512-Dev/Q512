// cargo.read over Agent-Safe IPC: decrypt cargo addressed to this wallet,
// report stable codes otherwise. Plaintext is returned as untrusted bytes.
#include "wallet/agent_safe_ipc.hpp"
#include "wallet/cargo_read.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/encryption.hpp"
#include "crypto/hash.hpp"
#include "test_require.hpp"
#include <filesystem>
#include <unistd.h>
using namespace q512;

namespace {
std::string ToHex(const Bytes& b) {
    static const char* d = "0123456789abcdef"; std::string s;
    for (Byte x : b) { s += d[x >> 4]; s += d[x & 15]; }
    return s;
}
Transaction CargoTx(const Bytes& plain, const Bytes& key) {
    Transaction tx; tx.version = 1;
    TxInput in; in.previous.txid.fill(3); in.previous.index = 0; tx.inputs.push_back(in);
    TxOutput out; out.value = 1000; out.script = Bytes(32, 9); tx.outputs.push_back(out);
    EncryptedData e; Q512_REQUIRE(EncryptPayload(plain, key, e));
    tx.payload.version = e.version; tx.payload.kem_algorithm = e.kem_algorithm;
    tx.payload.kem_ciphertext = e.kem_ciphertext; tx.payload.nonce = e.nonce;
    tx.payload.tag = e.tag; tx.payload.ciphertext = e.ciphertext;
    return tx;
}
bool Has(const std::string& s, const std::string& n) { return s.find(n) != std::string::npos; }
}

int main() {
    const std::string root = "/tmp/q512-cargo-read-" + std::to_string((long long)getpid());
    std::filesystem::create_directory(root);
    Wallet w; Q512_REQUIRE(w.Create(root + "/w.q5w", "pw"));
    Wallet other; Q512_REQUIRE(other.Create(root + "/o.q5w", "pw"));
    AgentSafeWalletService service(w); std::uint64_t now = 100;
    AgentSafeWalletAdapter adapter(service, root + "/audit", [&] { return now; });
    std::string read, prepare;
    Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Read), 100, read));
    Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Prepare), 100, prepare));
    AgentSafeIpcServer s(adapter, Network::Regtest, RegtestParams(),
        [](std::vector<WalletOutput>& o) { o.clear(); return true; },
        [](const Transaction&) { return NodeSubmissionResult::Accepted; },
        [](const std::string&) { return false; });
    auto call = [&](const std::string& t, const std::string& p) {
        return s.HandlePayload("{\"version\":1,\"id\":\"x\",\"method\":\"cargo.read\",\"token\":\"" + t + "\",\"params\":" + p + "}");
    };

    const std::string text = "hello \"cargo\"\nline2";
    const Transaction mine = CargoTx(Bytes(text.begin(), text.end()), w.EncryptionPublicKey());
    const std::string mine_hex = ToHex(SerializeTransaction(mine));
    const TxId mine_id = TransactionId(mine);
    const std::string mine_id_hex = ToHex(Bytes(mine_id.begin(), mine_id.end()));

    // Ok via raw tx.
    std::string r = call(read, "{\"tx\":\"" + mine_hex + "\"}");
    Q512_REQUIRE(Has(r, "\"ok\":true"));
    Q512_REQUIRE(Has(r, "\"txid\":\"" + mine_id_hex + "\""));
    Q512_REQUIRE(Has(r, "\"plaintext_hex\":\"" + ToHex(Bytes(text.begin(), text.end())) + "\""));
    Q512_REQUIRE(Has(r, "\"utf8\":true"));
    Q512_REQUIRE(Has(r, "\"utf8_text\":\"hello \\\"cargo\\\"\\nline2\""));
    Q512_REQUIRE(Has(r, "\"untrusted\":true"));

    // Binary cargo: utf8 false, no text field.
    const Bytes bin = {0x00, 0xff, 0x80, 0x01};
    r = call(read, "{\"tx\":\"" + ToHex(SerializeTransaction(CargoTx(bin, w.EncryptionPublicKey()))) + "\"}");
    Q512_REQUIRE(Has(r, "\"utf8\":false") && !Has(r, "utf8_text"));

    // Someone else's cargo.
    r = call(read, "{\"tx\":\"" + ToHex(SerializeTransaction(CargoTx(bin, other.EncryptionPublicKey()))) + "\"}");
    Q512_REQUIRE(Has(r, "not_for_this_wallet"));

    // No cargo.
    Transaction plain = mine; plain.payload = EncryptedPayload{};
    r = call(read, "{\"tx\":\"" + ToHex(SerializeTransaction(plain)) + "\"}");
    Q512_REQUIRE(Has(r, "no_cargo"));

    // Malformed tx hex / truncated tx / trailing bytes.
    Q512_REQUIRE(Has(call(read, "{\"tx\":\"zz\"}"), "malformed_payload"));
    Q512_REQUIRE(Has(call(read, "{\"tx\":\"" + mine_hex.substr(0, mine_hex.size() - 2) + "\"}"), "malformed_payload"));
    Q512_REQUIRE(Has(call(read, "{\"tx\":\"" + mine_hex + "00\"}"), "malformed_payload"));

    // Schema: tx plus txid, txid without block, both block selectors, extra key.
    Q512_REQUIRE(Has(call(read, "{\"tx\":\"" + mine_hex + "\",\"txid\":\"" + mine_id_hex + "\"}"), "schema_error"));
    Q512_REQUIRE(Has(call(read, "{\"txid\":\"" + mine_id_hex + "\"}"), "schema_error"));
    Q512_REQUIRE(Has(call(read, "{\"txid\":\"" + mine_id_hex + "\",\"height\":1,\"blockhash\":\"" + std::string(64, '0') + "\"}"), "schema_error"));
    Q512_REQUIRE(Has(call(read, "{\"tx\":\"" + mine_hex + "\",\"x\":1}"), "schema_error"));

    // Capability: Prepare-only token is denied.
    Q512_REQUIRE(Has(call(prepare, "{\"tx\":\"" + mine_hex + "\"}"), "capability_denied"));

    // Node lookup: unavailable without fetcher, then via fetcher (id checked).
    Q512_REQUIRE(Has(call(read, "{\"txid\":\"" + mine_id_hex + "\",\"height\":5}"), "node_unavailable"));
    Transaction served = mine;
    s.SetCargoFetcher([&](const AgentSafeIpcServer::CargoLookup& l, Transaction& t, std::string&) {
        Q512_REQUIRE(l.have_height && l.height == 5 && l.txid == mine_id_hex);
        t = served; return true; });
    Q512_REQUIRE(Has(call(read, "{\"txid\":\"" + mine_id_hex + "\",\"height\":5}"), "\"ok\":true"));
    served = plain;  // node returns a different tx: rejected
    Q512_REQUIRE(Has(call(read, "{\"txid\":\"" + mine_id_hex + "\",\"height\":5}"), "not_found"));

    // Locked wallet.
    w.Lock();
    Q512_REQUIRE(Has(call(read, "{\"tx\":\"" + mine_hex + "\"}"), "wallet_locked"));

    // RPC helpers.
    std::uint64_t h = 0;
    Q512_REQUIRE(ParseCargoHeightResponse("{\"result\":{\"hash\":\"ab\",\"height\":42}}", h) && h == 42);
    Q512_REQUIRE(!ParseCargoHeightResponse("{\"error\":{\"code\":-5}}", h));
    Transaction parsed;
    Q512_REQUIRE(ParseCargoListResponse("{\"result\":{\"cargo\":[{\"txid\":\"" + mine_id_hex + "\",\"hex\":\"" + mine_hex + "\"}]}}", mine_id_hex, parsed));
    Q512_REQUIRE(TransactionId(parsed) == mine_id);
    Q512_REQUIRE(!ParseCargoListResponse("{\"result\":{\"cargo\":[]}}", mine_id_hex, parsed));
    Q512_REQUIRE(Has(BuildCargoListRequest(7), "\"startheight\":7"));

    std::filesystem::remove_all(root);
    return 0;
}
