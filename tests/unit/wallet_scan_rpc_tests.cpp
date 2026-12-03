#include "test_require.hpp"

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

int main()
{
    const std::string root = "/tmp/q512-wallet-scan-" + std::to_string(static_cast<long long>(getpid()));
    std::filesystem::create_directories(root);
    Wallet sender, recipient, unrelated;
    Q512_REQUIRE(sender.Create(root + "/sender.q5w", "sender password"));
    Q512_REQUIRE(recipient.Create(root + "/recipient.q5w", "recipient password"));
    Q512_REQUIRE(unrelated.Create(root + "/unrelated.q5w", "unrelated password"));
    const Bytes sender_owner = Owner(sender), recipient_owner = Owner(recipient), unrelated_owner = Owner(unrelated);
    NodeDB db; ChainState chain(RegtestParams()); Initialize(db, chain, root + "/node");
    std::mutex mutex; Mempool mempool;
    P2PServer p2p(db, chain, mutex, [&](const Block& block) { return AcceptAndPersistBlock(db, chain, mempool, block); }, &mempool);
    RPCServer rpc(db, chain, mutex, p2p, mempool);

    Q512_REQUIRE(rpc.HandleRequest("{\"method\":\"scanwallettransactions\",\"ownershipcommitment\":\"00\"}") == "{\"error\":\"invalid-ownershipcommitment\"}");
    const std::string empty = Scan(rpc, recipient_owner, 0);
    Q512_REQUIRE(empty.find("\"transactions\":[]") != std::string::npos);

    Block funding = NextBlock(chain, sender_owner);
    Q512_REQUIRE(AcceptAndPersistBlock(db, chain, mempool, funding) == BlockProcessingResult::Accepted);
    const std::string coinbase_scan = Scan(rpc, sender_owner, 0);
    Q512_REQUIRE(coinbase_scan.find("\"coinbase\":true") != std::string::npos);
    Q512_REQUIRE(coinbase_scan.find(Hex(SerializeTransaction(funding.transactions.front()))) != std::string::npos);
    while (chain.Height() < COINBASE_MATURITY) Q512_REQUIRE(AcceptAndPersistBlock(db, chain, mempool, NextBlock(chain, unrelated_owner)) == BlockProcessingResult::Accepted);
    std::vector<OwnedUtxo> outputs; Q512_REQUIRE(chain.GetOwnedUtxos(sender_owner, 1000, outputs));
    WalletOutput available{outputs.front().outpoint, outputs.front().entry.output, true, true};
    Transaction incoming; const Amount amount = available.output.value / 2;
    Q512_REQUIRE(sender.CreateSpend({available}, recipient_owner, amount, 100, incoming, chain.Params()));
    Q512_REQUIRE(rpc.HandleRequest(Send(incoming)).find("accepted") != std::string::npos);
    const std::uint64_t start = chain.Height();
    Block incoming_block = MineTemplate(chain, mempool, mutex, unrelated_owner);
    Q512_REQUIRE(rpc.HandleRequest(Submit(incoming_block)).find("accepted") != std::string::npos);
    std::vector<OwnedUtxo> received; Q512_REQUIRE(chain.GetOwnedUtxos(recipient_owner, 1000, received));
    WalletOutput received_output{received.front().outpoint, received.front().entry.output, true, true};
    Transaction spend; Q512_REQUIRE(recipient.CreateSpend({received_output}, unrelated_owner, received_output.output.value - 10, 10, spend, chain.Params()));
    Q512_REQUIRE(rpc.HandleRequest(Send(spend)).find("accepted") != std::string::npos);
    Block spending_block = MineTemplate(chain, mempool, mutex, unrelated_owner);
    Q512_REQUIRE(rpc.HandleRequest(Submit(spending_block)).find("accepted") != std::string::npos);

    const std::string scan = Scan(rpc, recipient_owner, start);
    Q512_REQUIRE(scan.find(Hex(SerializeTransaction(incoming))) != std::string::npos);
    Q512_REQUIRE(scan.find(Hex(SerializeTransaction(spend))) != std::string::npos);
    Q512_REQUIRE(scan.find("\"coinbase\":false") != std::string::npos);
    Q512_REQUIRE(scan.find(Hex(SerializeTransaction(funding.transactions.front()))) == std::string::npos);
    Q512_REQUIRE(scan == Scan(rpc, recipient_owner, start));
    /* A later page still finds an outgoing wallet transaction by its
     * authenticated owner commitment, without exposing other transactions. */
    Q512_REQUIRE(Scan(rpc, recipient_owner, start + 1).find(Hex(SerializeTransaction(spend))) != std::string::npos);
    Q512_REQUIRE(Scan(rpc, recipient_owner, chain.Height() + 1).find("\"transactions\":[]") != std::string::npos);
    Q512_REQUIRE(rpc.HandleRequest("{\"method\":\"scanwallettransactions\",\"ownershipcommitment\":\"" + Hex(recipient_owner) + "\",\"maxblocks\":17}") == "{\"error\":\"invalid-maxblocks\"}");

    db.Close(); std::error_code ec; std::filesystem::remove_all(root, ec);
    return 0;
}
