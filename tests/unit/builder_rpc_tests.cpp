#include "test_require.hpp"
#include "core/transaction_crypto.hpp"

#include "chain/block.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "crypto/hash.hpp"
#include "node/block_processor.hpp"
#include "node/block_template.hpp"
#include "node/db.hpp"
#include "node/mempool.hpp"
#include "node/p2p.hpp"
#include "node/rpc.hpp"
#include "wallet/wallet.hpp"

#include <filesystem>
#include <iomanip>
#include <limits>
#include <mutex>
#include <sstream>
#include <unistd.h>
#include "core/address.hpp"
#include "crypto/crypto_constants.hpp"

using namespace q512;

namespace {
std::string Hex(const Bytes& bytes) { std::ostringstream out; out << std::hex << std::setfill('0'); for (Byte byte : bytes) out << std::setw(2) << static_cast<unsigned>(byte); return out.str(); }
Bytes Owner(const Wallet& wallet) { const Hash256 hash = OwnerCommitment(wallet.PublicKey()); return Bytes(hash.begin(), hash.end()); }
void Mine(Block& block) { for (std::uint64_t nonce = 0; nonce != std::numeric_limits<std::uint64_t>::max(); ++nonce) { block.header.nonce = nonce; if (CheckProofOfWork(block.header)) return; } Q512_REQUIRE(false); }
void Initialize(NodeDB& db, ChainState& chain, const std::string& path) { std::filesystem::remove_all(path); Q512_REQUIRE(db.Open(path)); const Block genesis = BuildGenesisBlock(chain.Params()); Q512_REQUIRE(chain.InitializeGenesis(genesis)); Bytes undo; Q512_REQUIRE(chain.GetUndoData(chain.Tip(), undo)); Q512_REQUIRE(db.PutBlockUndoAndTip(chain.Tip(), SerializeBlock(genesis), undo)); }
Block NextBlock(ChainState& chain, const Bytes& owner) { NextBlockSnapshot snapshot; Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot)); CoinbaseOnlyBlockTemplate result; Q512_REQUIRE(AssembleCoinbaseOnlyBlockTemplate(snapshot, owner, snapshot.minimum_timestamp, result)); Mine(result.block); return result.block; }
std::string Submit(const Block& block) { return "{\"method\":\"submitblock\",\"block\":\"" + Hex(SerializeBlock(block)) + "\"}"; }
std::string Send(const Transaction& tx) { return "{\"method\":\"sendrawtransaction\",\"tx\":\"" + Hex(SerializeTransaction(tx)) + "\"}"; }
Block MineTemplate(ChainState& chain, Mempool& mempool, std::mutex& mutex, const Bytes& payout) { NextBlockSnapshot snapshot; std::vector<MempoolEntry> entries; { std::lock_guard<std::mutex> lock(mutex); Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot)); Q512_REQUIRE(mempool.GetTemplateSnapshot(chain, entries)); } CoinbaseOnlyBlockTemplate result; Q512_REQUIRE(BuildMempoolAwareBlockTemplate(snapshot, payout, snapshot.minimum_timestamp, entries, result)); Mine(result.block); return result.block; }
std::string Scan(RPCServer& rpc, const Bytes& owner, std::uint64_t start, std::uint64_t maximum = 16) { return rpc.HandleRequest("{\"method\":\"scanwallettransactions\",\"ownershipcommitment\":\"" + Hex(owner) + "\",\"startheight\":" + std::to_string(start) + ",\"maxblocks\":" + std::to_string(maximum) + "}"); }

}

bool Has(const std::string& haystack, const std::string& needle) { return haystack.find(needle) != std::string::npos; }

int main()
{
    const std::string root = "/tmp/q512-builder-rpc-" + std::to_string(static_cast<long long>(getpid()));
    std::filesystem::create_directories(root);
    Wallet sender, recipient;
    Q512_REQUIRE(sender.Create(root + "/sender.q5w", "sender password"));
    Q512_REQUIRE(recipient.Create(root + "/recipient.q5w", "recipient password"));
    const Bytes sender_owner = Owner(sender), recipient_owner = Owner(recipient);
    NodeDB db; ChainState chain(RegtestParams()); Initialize(db, chain, root + "/node");
    std::mutex mutex; Mempool mempool;
    P2PServer p2p(db, chain, mutex, [&](const Block& block) { return AcceptAndPersistBlock(db, chain, mempool, block); }, &mempool);
    RPCServer rpc(db, chain, mutex, p2p, mempool);

    Block funding = NextBlock(chain, sender_owner);
    Q512_REQUIRE(AcceptAndPersistBlock(db, chain, mempool, funding) == BlockProcessingResult::Accepted);
    while (chain.Height() <= COINBASE_MATURITY) Q512_REQUIRE(AcceptAndPersistBlock(db, chain, mempool, NextBlock(chain, sender_owner)) == BlockProcessingResult::Accepted);

    std::vector<OwnedUtxo> outputs; Q512_REQUIRE(chain.GetOwnedUtxos(sender_owner, 1000, outputs)); std::cout << "height=" << chain.Height() << " owned=" << outputs.size() << " orig=" << outputs.front().entry.originating_height << "\n";
    std::size_t pick = 0;
    for (std::size_t i = 0; i < outputs.size(); ++i) if (outputs[i].entry.originating_height == 1) pick = i;
    WalletOutput available{outputs[pick].outpoint, outputs[pick].entry.output, true, true};
    EncryptedPayload cargo;
    cargo.version = ENCRYPTED_PAYLOAD_VERSION;
    cargo.kem_ciphertext = Bytes(ML_KEM_1024_CIPHERTEXT_SIZE, 0x11);
    cargo.nonce = Bytes(AES_GCM_NONCE_SIZE, 0x22);
    cargo.tag = Bytes(AES_GCM_TAG_SIZE, 0x33);
    cargo.ciphertext = Bytes(40, 0x44);
    {
        Transaction plain;
        const bool made = sender.CreateSpend({available}, recipient_owner, available.output.value / 4, 100, plain, chain.Params());
        std::cout << "plain made=" << made << "\n";
    }
    Transaction cargo_tx;
    Q512_REQUIRE(sender.CreateSpend({available}, recipient_owner, available.output.value / 4, 100, cargo, cargo_tx, chain.Params()));
    { const std::string r = rpc.HandleRequest(Send(cargo_tx)); std::cout << "send: " << r << "\n"; Q512_REQUIRE(r.find("accepted") != std::string::npos); }
    Block cargo_block = MineTemplate(chain, mempool, mutex, sender_owner);
    Q512_REQUIRE(rpc.HandleRequest(Submit(cargo_block)).find("accepted") != std::string::npos);
    const std::uint64_t cargo_height = chain.Height();
    const BlockHash cbh = BlockHashOf(cargo_block);
    const TxId cti = TransactionId(cargo_tx);
    const std::string cargo_block_hash = Hex(Bytes(cbh.begin(), cbh.end()));
    const std::string cargo_txid = Hex(Bytes(cti.begin(), cti.end()));

    /* getblock: old form unchanged */
    std::cout << "blockhash=" << cargo_block_hash << " len=" << cargo_block_hash.size() << "\n";
    const std::string old_form = rpc.HandleRequest("{\"method\":\"getblock\",\"hash\":\"" + cargo_block_hash + "\"}");
    std::cout << "old getblock: " << old_form << '\n';
    Q512_REQUIRE(!Has(old_form, "\"txs\""));
    Q512_REQUIRE(Has(old_form, "\"size\""));

    const std::string by_height = rpc.HandleRequest("{\"method\":\"getblock\",\"height\":" + std::to_string(cargo_height) + "}");
    std::cout << "getblock height: " << by_height.substr(0, 600) << '\n';
    Q512_REQUIRE(Has(by_height, "\"hash\":\"" + cargo_block_hash + "\""));
    Q512_REQUIRE(Has(by_height, "\"txcount\":2"));
    Q512_REQUIRE(Has(by_height, "\"cargo\":{\"present\":true"));
    Q512_REQUIRE(Has(by_height, "\"ciphertextsize\":40"));
    Q512_REQUIRE(!Has(by_height, "\"hex\""));

    const std::string v0 = rpc.HandleRequest("{\"method\":\"getblock\",\"hash\":\"" + cargo_block_hash + "\",\"verbosity\":0}");
    Q512_REQUIRE(v0 == old_form);
    const std::string v2 = rpc.HandleRequest("{\"method\":\"getblock\",\"height\":" + std::to_string(cargo_height) + ",\"verbosity\":2}");
    Q512_REQUIRE(Has(v2, "\"hex\""));
    Q512_REQUIRE(Has(rpc.HandleRequest("{\"method\":\"getblock\",\"height\":1,\"verbosity\":3}"), "invalid-verbosity"));
    Q512_REQUIRE(Has(rpc.HandleRequest("{\"method\":\"getblock\",\"height\":999999}"), "block-not-found"));
    Q512_REQUIRE(Has(rpc.HandleRequest("{\"method\":\"getblock\",\"hash\":\"" + cargo_block_hash + "\",\"height\":1}"), "hash-and-height"));

    /* gettransaction */
    const std::string tx = rpc.HandleRequest("{\"method\":\"gettransaction\",\"txid\":\"" + cargo_txid + "\",\"height\":" + std::to_string(cargo_height) + "}");
    std::cout << "gettransaction: " << tx << '\n';
    Q512_REQUIRE(Has(tx, "\"confirmations\":1"));
    Q512_REQUIRE(Has(tx, "\"blockhash\":\"" + cargo_block_hash + "\""));
    Q512_REQUIRE(Has(rpc.HandleRequest("{\"method\":\"gettransaction\",\"txid\":\"" + std::string(64, 'a') + "\",\"height\":" + std::to_string(cargo_height) + "}"), "transaction-not-found"));

    /* addresses */
    Hash256 rc{}; std::copy(recipient_owner.begin(), recipient_owner.end(), rc.begin());
    const std::string recipient_address = EncodeAddress(chain.Params().network, rc);
    const std::string bal = rpc.HandleRequest("{\"method\":\"getaddressbalance\",\"address\":\"" + recipient_address + "\",\"listutxos\":true}");
    std::cout << "balance: " << bal << '\n';
    Q512_REQUIRE(Has(bal, "\"utxocount\":1"));
    Q512_REQUIRE(Has(bal, "\"utxos\":[{"));
    Q512_REQUIRE(Has(rpc.HandleRequest("{\"method\":\"getaddressbalance\",\"address\":\"q51nope\"}"), "invalid-address"));

    const std::string rich = rpc.HandleRequest("{\"method\":\"getrichlist\",\"count\":5}");
    std::cout << "rich: " << rich << '\n';
    Q512_REQUIRE(Has(rich, "\"rank\":1"));
    Q512_REQUIRE(Has(rpc.HandleRequest("{\"method\":\"getrichlist\",\"count\":251}"), "invalid-count"));

    /* listcargo */
    std::string cargos = rpc.HandleRequest("{\"method\":\"listcargo\",\"startheight\":64,\"maxblocks\":64}");
    std::cout << "listcargo: " << cargos << '\n';
    Q512_REQUIRE(Has(cargos, cargo_txid));
    Q512_REQUIRE(!Has(cargos, "\"hex\""));
    const std::string filtered = rpc.HandleRequest("{\"method\":\"listcargo\",\"startheight\":64,\"maxblocks\":64,\"address\":\"" + recipient_address + "\"}");
    Q512_REQUIRE(Has(filtered, cargo_txid));
    const std::string none = rpc.HandleRequest("{\"method\":\"listcargo\",\"startheight\":0,\"maxblocks\":1}");
    Q512_REQUIRE(Has(none, "\"cargos\":[]"));

    /* waitfornewblock counts: no tip -> 0; with a different tip -> counts */
    const std::string w1 = rpc.HandleRequest("{\"method\":\"waitfornewblock\"}");
    Q512_REQUIRE(Has(w1, "\"cargocount\":0"));
    const std::string genesis_hash = Hex(Bytes(chain.Params().genesis_hash.begin(), chain.Params().genesis_hash.end()));
    const std::string w2 = rpc.HandleRequest("{\"method\":\"waitfornewblock\",\"tip\":\"" + cargo_block_hash + "\",\"timeout\":10}");
    std::cout << "wait same tip: " << w2 << '\n';
    Q512_REQUIRE(Has(w2, "\"cargocount\":0"));
    const std::string w3 = rpc.HandleRequest("{\"method\":\"waitfornewblock\",\"tip\":\"" + genesis_hash + "\"}");
    std::cout << "wait other tip: " << w3 << '\n';
    Q512_REQUIRE(Has(w3, "\"cargocount\":1"));

    std::cout << "builder_rpc_tests: ok\n";
    return 0;
}
