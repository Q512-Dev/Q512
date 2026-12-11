#include "test_require.hpp"

#include "chain/block.hpp"
#include "chain/chain.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"
#include "node/block_template.hpp"
#include "node/db.hpp"
#include "node/mempool.hpp"
#include "node/p2p.hpp"
#include "node/sync.hpp"
#include "compat/net.hpp"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>

using namespace q512;

namespace {

void Mine(Block& block){for(std::uint64_t nonce=0;;++nonce){block.header.nonce=nonce;if(CheckProofOfWork(block.header))return;Q512_REQUIRE(nonce!=UINT64_MAX);}}
Bytes Owner(const KeyPair& key){const auto hash=OwnerCommitment(key.public_key);return Bytes(hash.begin(),hash.end());}

struct Fixture{
    std::string path{"test-p2p-transaction-gating-db"};NodeDB db;ChainState chain{RegtestParams()};std::mutex chain_mutex;Mempool mempool;KeyPair key{GenerateKeyPair()};Bytes owner{Owner(key)};std::vector<Transaction> funding;std::vector<Amount> values;
    Fixture(){std::filesystem::remove_all(path);Q512_REQUIRE(db.Open(path));const Block genesis=BuildGenesisBlock(chain.Params());Q512_REQUIRE(chain.InitializeGenesis(genesis));Block previous=genesis;for(std::uint64_t height=1;height<COINBASE_MATURITY+5;++height){NextBlockSnapshot snapshot;Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot));CoinbaseOnlyBlockTemplate candidate;Q512_REQUIRE(AssembleCoinbaseOnlyBlockTemplate(snapshot,owner,previous.header.timestamp+chain.Params().target_spacing,candidate));Block block=std::move(candidate.block);Mine(block);Q512_REQUIRE(chain.AddBlock(block));if(height<=5){funding.push_back(block.transactions.front());values.push_back(block.transactions.front().outputs.front().value);}previous=std::move(block);}}
    ~Fixture(){db.Close();std::filesystem::remove_all(path);}
    Transaction Spend(std::uint32_t index){Transaction tx;tx.version=TRANSACTION_VERSION;tx.inputs.push_back({{TransactionId(funding[index]),0}});tx.outputs.push_back({values[index]-100,owner});tx.fee=100;tx.public_key=key.public_key;Q512_REQUIRE(SignTransaction(tx,key.secret_key,chain.Params()));return tx;}
};

void WriteBE(Bytes& out,std::uint32_t value){out.push_back(value>>24);out.push_back(value>>16);out.push_back(value>>8);out.push_back(value);}
std::uint32_t ReadBE(const Byte* in){return(std::uint32_t(in[0])<<24)|(std::uint32_t(in[1])<<16)|(std::uint32_t(in[2])<<8)|in[3];}
bool SendAll(int fd,const Bytes& bytes){std::size_t offset=0;while(offset<bytes.size()){const auto sent=q512::net::Send(fd,bytes.data()+offset,bytes.size()-offset,MSG_NOSIGNAL);if(sent<=0)return false;offset+=static_cast<std::size_t>(sent);}return true;}
bool ReceiveAll(int fd,Byte* data,std::size_t size){while(size){const auto received=q512::net::Recv(fd,data,size,0);if(received<=0)return false;data+=received;size-=static_cast<std::size_t>(received);}return true;}
Bytes Frame(const ChainParams& params,const std::string& command,const Bytes& payload){Bytes out;WriteBE(out,params.network_magic);out.resize(16,0);std::copy(command.begin(),command.end(),out.begin()+4);WriteBE(out,static_cast<std::uint32_t>(payload.size()));out.insert(out.end(),payload.begin(),payload.end());return out;}
bool ReceiveFrame(int fd,std::string& command,Bytes& payload){Byte header[P2P_MESSAGE_HEADER_SIZE]{};if(!ReceiveAll(fd,header,sizeof(header)))return false;command.assign(reinterpret_cast<char*>(header+4),strnlen(reinterpret_cast<char*>(header+4),12));const auto size=ReadBE(header+16);if(size>P2P_MAX_MESSAGE_PAYLOAD_SIZE)return false;payload.resize(size);return size==0||ReceiveAll(fd,payload.data(),size);}

int ConnectAndHello(std::uint16_t port,const ChainState& chain){const int fd=q512::net::Socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);Q512_REQUIRE(fd>=0);q512::net::SetIoTimeouts(fd,2000);sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(port);address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);Q512_REQUIRE(q512::net::Connect(fd,reinterpret_cast<const sockaddr*>(&address),sizeof(address))==0);std::string command;Bytes payload;Q512_REQUIRE(ReceiveFrame(fd,command,payload)&&command=="hello");Bytes hello;WriteU32(hello,3);WriteU32(hello,chain.Params().chain_id);WriteHash(hello,chain.Params().genesis_hash);WriteHash(hello,chain.Tip());WriteU64(hello,chain.Height());Q512_REQUIRE(SendAll(fd,Frame(chain.Params(),"hello",hello)));return fd;}
bool WaitPeers(P2PServer& server,std::size_t count){const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);while(std::chrono::steady_clock::now()<deadline){if(server.GetPeerAddresses().size()==count)return true;std::this_thread::sleep_for(std::chrono::milliseconds(10));}return server.GetPeerAddresses().size()==count;}
void AdvertiseAndExpectRequest(int fd,const ChainParams& params,const std::vector<TxId>& ids){Bytes inventory;Q512_REQUIRE(SerializeTransactionInventory(ids,inventory));Q512_REQUIRE(SendAll(fd,Frame(params,"txinv",inventory)));std::string command;Bytes payload;/* Nodes also send tip/address gossip after hello; skip it. */for(int skipped=0;;++skipped){Q512_REQUIRE(skipped<16&&ReceiveFrame(fd,command,payload));if(command=="gettx")break;}std::vector<TxId> requested;Q512_REQUIRE(DeserializeTransactionRequest(payload,requested));Q512_REQUIRE(requested==ids);}
void SendTransaction(int fd,const ChainParams& params,const Transaction& tx){Q512_REQUIRE(SendAll(fd,Frame(params,"tx",SerializeTransaction(tx))));}

}

int main(){Fixture fixture;const auto handler=[](const Block&){return BlockProcessingResult::Rejected;};P2PTransportLimits limits;limits.handshake_timeout_milliseconds=1000;limits.receive_progress_timeout_milliseconds=1000;P2PServer server(fixture.db,fixture.chain,fixture.chain_mutex,handler,&fixture.mempool,limits);const std::uint16_t port=static_cast<std::uint16_t>(44000+q512::net::TestProcessId()%1000);Q512_REQUIRE(server.Start(port));
const Transaction a=fixture.Spend(0),b=fixture.Spend(1),c=fixture.Spend(2),d=fixture.Spend(3),e=fixture.Spend(4);
int fd=ConnectAndHello(port,fixture.chain);Q512_REQUIRE(WaitPeers(server,1));SendTransaction(fd,fixture.chain.Params(),a);Q512_REQUIRE(WaitPeers(server,0));Q512_REQUIRE(fixture.mempool.Count()==0);Q512_REQUIRE(server.GetTransactionAdmissionAttemptCount()==0);q512::net::Close(fd);
fd=ConnectAndHello(port,fixture.chain);AdvertiseAndExpectRequest(fd,fixture.chain.Params(),{TransactionId(a)});SendTransaction(fd,fixture.chain.Params(),a);for(int i=0;i<100&&!fixture.mempool.Contains(TransactionId(a));++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));Q512_REQUIRE(fixture.mempool.Contains(TransactionId(a)));Q512_REQUIRE(server.GetTransactionAdmissionAttemptCount()==1);SendTransaction(fd,fixture.chain.Params(),a);Q512_REQUIRE(WaitPeers(server,0));Q512_REQUIRE(server.GetTransactionAdmissionAttemptCount()==1);q512::net::Close(fd);
fd=ConnectAndHello(port,fixture.chain);AdvertiseAndExpectRequest(fd,fixture.chain.Params(),{TransactionId(b)});SendTransaction(fd,fixture.chain.Params(),c);Q512_REQUIRE(WaitPeers(server,0));Q512_REQUIRE(!fixture.mempool.Contains(TransactionId(c)));Q512_REQUIRE(server.GetTransactionAdmissionAttemptCount()==1);q512::net::Close(fd);
fd=ConnectAndHello(port,fixture.chain);AdvertiseAndExpectRequest(fd,fixture.chain.Params(),{TransactionId(d),TransactionId(e)});SendTransaction(fd,fixture.chain.Params(),d);for(int i=0;i<100&&!fixture.mempool.Contains(TransactionId(d));++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));Q512_REQUIRE(fixture.mempool.Contains(TransactionId(d)));SendTransaction(fd,fixture.chain.Params(),e);for(int i=0;i<100&&!fixture.mempool.Contains(TransactionId(e));++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));Q512_REQUIRE(fixture.mempool.Contains(TransactionId(e)));Q512_REQUIRE(server.GetTransactionAdmissionAttemptCount()==3);q512::net::Close(fd);server.Stop();return 0;}
