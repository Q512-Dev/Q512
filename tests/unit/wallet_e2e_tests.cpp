#include "test_require.hpp"

#include "chain/block.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "node/block_processor.hpp"
#include "node/block_template.hpp"
#include "node/db.hpp"
#include "node/mempool.hpp"
#include "node/p2p.hpp"
#include "node/rpc.hpp"
#include "wallet/wallet.hpp"
#include "wallet/agent_safe_service.hpp"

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
std::string SubmitRequest(const Block& block) { return "{\"method\":\"submitblock\",\"block\":\"" + Hex(SerializeBlock(block)) + "\"}"; }
std::string SendRequest(const Transaction& tx) { return "{\"method\":\"sendrawtransaction\",\"tx\":\"" + Hex(SerializeTransaction(tx)) + "\"}"; }
}

int main()
{
    const std::string root = "/tmp/q512-wallet-e2e-" + std::to_string(static_cast<long long>(getpid()));
    std::filesystem::create_directories(root);
    Wallet sender, recipient;
    Q512_REQUIRE(sender.Create(root + "/sender.q5w", "sender password"));
    Q512_REQUIRE(recipient.Create(root + "/recipient.q5w", "recipient password"));
    const Bytes sender_owner = Owner(sender), recipient_owner = Owner(recipient);
    Q512_REQUIRE(sender_owner.size() == LEGACY_OWNER_COMMITMENT_SIZE);

    NodeDB db; ChainState chain(RegtestParams()); Initialize(db, chain, root + "/node");
    std::mutex chain_mutex; Mempool mempool;
    P2PServer p2p(db, chain, chain_mutex, [&](const Block& block) { return AcceptAndPersistBlock(db, chain, mempool, block); }, &mempool);
    RPCServer rpc(db, chain, chain_mutex, p2p, mempool);

    Block funding = NextBlock(chain, sender_owner);
    Q512_REQUIRE(AcceptAndPersistBlock(db, chain, mempool, funding) == BlockProcessingResult::Accepted);
    std::vector<OwnedUtxo> owned;
    Q512_REQUIRE(chain.GetOwnedUtxos(sender_owner, 1000, owned));
    Q512_REQUIRE(owned.size() == 1 && !owned.front().spendable);
    WalletOutput immature{owned.front().outpoint, owned.front().entry.output, true, owned.front().spendable};
    Transaction spend;
    Q512_REQUIRE(!sender.CreateSpend({immature}, recipient_owner, 1000, 10, spend, chain.Params()));

    while (chain.Height() < COINBASE_MATURITY) {
        Block maturity = NextBlock(chain, Bytes(LEGACY_OWNER_COMMITMENT_SIZE, 0x71));
        Q512_REQUIRE(AcceptAndPersistBlock(db, chain, mempool, maturity) == BlockProcessingResult::Accepted);
    }
    owned.clear(); Q512_REQUIRE(chain.GetOwnedUtxos(sender_owner, 1000, owned));
    Q512_REQUIRE(owned.size() == 1 && owned.front().spendable);
    WalletOutput funding_output{owned.front().outpoint, owned.front().entry.output, true, true};
    const Amount amount = funding_output.output.value / 2;
    AgentSafeWalletService safe_service(sender);
    TransactionProposal proposal;
    Q512_REQUIRE(safe_service.Prepare({funding_output}, recipient_owner, amount, 100, proposal));
    Q512_REQUIRE(safe_service.Authorize(proposal.id, "sender password", spend, chain.Params()));
    Q512_REQUIRE(sender.Unlock("sender password"));
    Q512_REQUIRE(VerifyTransactionSignature(spend, chain.Params()));
    Q512_REQUIRE(ValidateTransactionDetailed(spend, chain.Params()));
    Transaction decoded; std::size_t offset = 0; const Bytes canonical = SerializeTransaction(spend);
    Q512_REQUIRE(DeserializeTransaction(canonical, offset, decoded) && offset == canonical.size());
    Q512_REQUIRE(SerializeTransaction(decoded) == canonical);
    Q512_REQUIRE(!recipient.CreateSpend({funding_output}, sender_owner, amount, 100, decoded, chain.Params()));
    Q512_REQUIRE(!sender.CreateSpend({funding_output}, recipient_owner, funding_output.output.value, 100, decoded, chain.Params()));

    const TxId txid = TransactionId(spend);
    Q512_REQUIRE(safe_service.Submit(proposal.id, [&](const Transaction& transaction) { return rpc.HandleRequest(SendRequest(transaction)).find("\"status\":\"accepted\"") != std::string::npos ? NodeSubmissionResult::Accepted : NodeSubmissionResult::Rejected; }));
    Q512_REQUIRE(sender.Open(root + "/sender.q5w") && sender.Unlock("sender password") && sender.History().size() == 1);
    Q512_REQUIRE(mempool.Contains(txid));
    const std::string template_response = rpc.HandleRequest("{\"method\":\"getblocktemplate\",\"payoutcommitment\":\"" + Hex(sender_owner) + "\"}");
    Q512_REQUIRE(template_response.find("\"fees\":100") != std::string::npos);
    NextBlockSnapshot snapshot; std::vector<MempoolEntry> entries;
    { std::lock_guard<std::mutex> lock(chain_mutex); Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot)); Q512_REQUIRE(mempool.GetTemplateSnapshot(chain, entries)); }
    CoinbaseOnlyBlockTemplate selected; Q512_REQUIRE(BuildMempoolAwareBlockTemplate(snapshot, sender_owner, snapshot.minimum_timestamp, entries, selected));
    Q512_REQUIRE(selected.block.transactions.size() == 2 && TransactionId(selected.block.transactions[1]) == txid);
    Mine(selected.block);
    Q512_REQUIRE(rpc.HandleRequest(SubmitRequest(selected.block)).find("\"status\":\"accepted\"") != std::string::npos);
    Q512_REQUIRE(!mempool.Contains(txid));
    std::vector<OwnedUtxo> recipient_outputs; Q512_REQUIRE(chain.GetOwnedUtxos(recipient_owner, 1000, recipient_outputs));
    Q512_REQUIRE(recipient_outputs.size() == 1 && recipient_outputs.front().spendable && !recipient_outputs.front().entry.coinbase);
    const std::string listed = rpc.HandleRequest("{\"method\":\"listwalletunspent\",\"ownershipcommitment\":\"" + Hex(recipient_owner) + "\"}");
    Q512_REQUIRE(listed.find("\"spendable\":true") != std::string::npos);
    WalletOutput confirmed{recipient_outputs.front().outpoint, recipient_outputs.front().entry.output, true, true};
    Q512_REQUIRE(recipient.Balance({confirmed}).spendable == amount);

    db.Close(); std::error_code ec; std::filesystem::remove_all(root, ec);
    return 0;
}
