#include "test_require.hpp"
#include "chain/block.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "crypto/hash.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"
#include "node/mempool.hpp"
#include "node/p2p.hpp"
#include "node/rpc.hpp"
#include "wallet/wallet.hpp"
#include "wallet_cli/wallet_cli.hpp"
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <unistd.h>
using namespace q512;
namespace {
std::string Hex(const Bytes& b) { static constexpr char d[]="0123456789abcdef"; std::string s; for (Byte x:b){s+=d[x>>4];s+=d[x&15];} return s; }
Block MineNext(const Block& previous, std::uint64_t height, const Bytes& owner, std::uint64_t spacing=120) { Block b; b.header.version=BLOCK_VERSION; b.header.previous_block=BlockHashOf(previous); b.header.timestamp=previous.header.timestamp+spacing; b.header.bits=MainnetParams().genesis_bits; Transaction tx; tx.version=TRANSACTION_VERSION; tx.fee=height; TxInput in; in.previous.index=0xffffffff; in.sequence=0xffffffff; tx.inputs.push_back(in); tx.outputs.push_back({BlockSubsidy(height, MainnetParams()),owner}); b.transactions.push_back(tx); b.header.merkle_root=ComputeMerkleRoot(b.transactions); for(std::uint64_t n=0;;++n){b.header.nonce=n;if(CheckProofOfWork(b.header))return b;} }
bool Scan(RPCServer& rpc, const Bytes& owner, std::vector<wallet_cli::ScannedTransaction>& out) { std::uint64_t tip=0,next=0; return wallet_cli::ParseScanWalletTransactionsResponse(rpc.HandleRequest(wallet_cli::BuildScanWalletTransactionsRequest(owner,0)),tip,next,out); }
void Reconcile(Wallet& wallet, const std::vector<wallet_cli::ScannedTransaction>& scan, const std::string& password) { auto history=wallet.History(); for(auto& r:history) if(r.state==WalletTransactionState::Confirmed) r.state=WalletTransactionState::Orphaned; for(const auto& tx:scan){auto it=std::find_if(history.begin(),history.end(),[&](const auto& r){return r.txid==tx.txid;}); WalletTransactionRecord r; if(it!=history.end())r=*it; r.txid=tx.txid;r.direction=WalletTransactionDirection::Incoming;r.state=WalletTransactionState::Confirmed;r.amount=tx.transaction.outputs[0].value;r.block_hash=tx.block_hash;r.block_height=tx.height;if(it==history.end())history.push_back(r);else *it=r;} Q512_REQUIRE(wallet.ReplaceHistory(history,password)); }
}
int main(){const std::string root="/tmp/q512-wallet-reorg-"+std::to_string((long long)getpid());std::filesystem::create_directories(root);Wallet wallet;Q512_REQUIRE(wallet.Create(root+"/w.q5w","pw"));const Hash256 h=OwnerCommitment(wallet.PublicKey());const Bytes owner(h.begin(),h.end());NodeDB db;Q512_REQUIRE(db.Open(root+"/db"));ChainState chain(MainnetParams());const Block genesis=BuildGenesisBlock(MainnetParams());Q512_REQUIRE(chain.InitializeGenesis(genesis));Q512_REQUIRE(db.PutBlockAndTip(chain.Tip(),SerializeBlock(genesis)));std::mutex m;Mempool pool;P2PServer p2p(db,chain,m,[&](const Block& b){return AcceptAndPersistBlock(db,chain,pool,b);},&pool);RPCServer rpc(db,chain,m,p2p,pool);const Block a1=MineNext(genesis,1,owner);Q512_REQUIRE(AcceptAndPersistBlock(db,chain,a1)==BlockProcessingResult::Accepted);std::vector<wallet_cli::ScannedTransaction> scan;Q512_REQUIRE(Scan(rpc,owner,scan)&&scan.size()==1);const TxId id=scan[0].txid;Reconcile(wallet,scan,"pw");Q512_REQUIRE(wallet.History().size()==1&&wallet.History()[0].state==WalletTransactionState::Confirmed);const Block b1=MineNext(genesis,1,Bytes(32,0x44),121),b2=MineNext(b1,2,Bytes(32,0x44));Q512_REQUIRE(AcceptAndPersistBlock(db,chain,b1)==BlockProcessingResult::Accepted);Q512_REQUIRE(AcceptAndPersistBlock(db,chain,b2)==BlockProcessingResult::Accepted);scan.clear();Q512_REQUIRE(Scan(rpc,owner,scan)&&scan.empty());Reconcile(wallet,scan,"pw");Q512_REQUIRE(wallet.History().size()==1&&wallet.History()[0].txid==id&&wallet.History()[0].state==WalletTransactionState::Orphaned);const Block a2=MineNext(a1,2,Bytes(32,0x55)),a3=MineNext(a2,3,Bytes(32,0x55));Q512_REQUIRE(AcceptAndPersistBlock(db,chain,a2)==BlockProcessingResult::Accepted);Q512_REQUIRE(AcceptAndPersistBlock(db,chain,a3)==BlockProcessingResult::Accepted);scan.clear();Q512_REQUIRE(Scan(rpc,owner,scan)&&scan.size()==1&&scan[0].txid==id);Reconcile(wallet,scan,"pw");Q512_REQUIRE(wallet.History().size()==1&&wallet.History()[0].state==WalletTransactionState::Confirmed);wallet.Close();Q512_REQUIRE(wallet.Open(root+"/w.q5w")&&wallet.Unlock("pw")&&wallet.History().size()==1);db.Close();std::error_code ec;std::filesystem::remove_all(root,ec);}
