#include "test_require.hpp"

#include "chain/chain.hpp"
#include "consensus/genesis.hpp"
#include "core/serialize.hpp"
#include "node/db.hpp"
#include "node/p2p.hpp"
#include "compat/net.hpp"

#include <chrono>
#include <filesystem>
#include <thread>
#include <vector>

using namespace q512;

namespace {
#ifdef _WIN32
unsigned long TestProcessId() { return static_cast<unsigned long>(GetCurrentProcessId()); }
#else
unsigned long TestProcessId() { return static_cast<unsigned long>(getpid()); }
#endif
} // namespace

namespace {

int Connect(std::uint16_t port)
{
    const int fd=net::Socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if(fd<0)return -1;
    sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(port);inet_pton(AF_INET,"127.0.0.1",&address.sin_addr);
    if(net::Connect(fd,reinterpret_cast<const sockaddr*>(&address),sizeof(address))!=0){net::Close(fd);return -1;}
    return fd;
}

bool WaitForPeers(P2PServer& server,std::size_t expected,std::chrono::milliseconds timeout=std::chrono::seconds(2))
{
    const auto deadline=std::chrono::steady_clock::now()+timeout;
    while(std::chrono::steady_clock::now()<deadline){if(server.GetPeerAddresses().size()==expected)return true;std::this_thread::sleep_for(std::chrono::milliseconds(10));}
    return server.GetPeerAddresses().size()==expected;
}

bool WaitForWorkers(P2PServer& server,std::size_t expected,std::chrono::milliseconds timeout=std::chrono::seconds(1))
{
    const auto deadline=std::chrono::steady_clock::now()+timeout;
    while(std::chrono::steady_clock::now()<deadline){if(server.GetActivePeerWorkerCount()==expected)return true;std::this_thread::sleep_for(std::chrono::milliseconds(10));}
    return server.GetActivePeerWorkerCount()==expected;
}

void WriteU32BE(Bytes& out,std::uint32_t value){out.push_back(value>>24);out.push_back(value>>16);out.push_back(value>>8);out.push_back(value);}

Bytes HelloFrame(const ChainState& chain)
{
    Bytes payload;WriteU32(payload,2);WriteU32(payload,chain.Params().chain_id);WriteHash(payload,chain.Params().genesis_hash);WriteHash(payload,chain.Tip());WriteU64(payload,chain.Height());
    Bytes frame;WriteU32BE(frame,chain.Params().network_magic);frame.resize(16,0);const std::string command="hello";std::copy(command.begin(),command.end(),frame.begin()+4);WriteU32BE(frame,static_cast<std::uint32_t>(payload.size()));frame.insert(frame.end(),payload.begin(),payload.end());return frame;
}

void CloseAll(std::vector<int>& sockets){for(int fd:sockets)if(fd>=0)net::Close(fd);sockets.clear();}

}

int main()
{
    const std::string path="test-p2p-limits-db";std::filesystem::remove_all(path);
    NodeDB db;Q512_REQUIRE(db.Open(path));ChainState chain(MainnetParams());Q512_REQUIRE(chain.InitializeGenesis(BuildGenesisBlock(MainnetParams())));std::mutex chain_mutex;
    const auto handler=[](const Block&){return BlockProcessingResult::Rejected;};
    const std::uint16_t base=static_cast<std::uint16_t>(39000+(TestProcessId()%1000)*4);

    P2PTransportLimits capacity_limits;capacity_limits.max_active_peers=4;capacity_limits.max_inbound_peers=3;capacity_limits.max_inbound_per_source=3;capacity_limits.handshake_timeout_milliseconds=2000;capacity_limits.receive_progress_timeout_milliseconds=100;
    P2PServer capacity(db,chain,chain_mutex,handler,nullptr,capacity_limits);Q512_REQUIRE(capacity.Start(base));
    std::vector<int> sockets;for(int i=0;i<3;++i){sockets.push_back(Connect(base));Q512_REQUIRE(sockets.back()>=0);}Q512_REQUIRE(WaitForPeers(capacity,3));
    const int excess=Connect(base);Q512_REQUIRE(excess>=0);std::this_thread::sleep_for(std::chrono::milliseconds(100));Q512_REQUIRE(capacity.GetPeerAddresses().size()==3);Q512_REQUIRE(capacity.GetOwnedPeerWorkerCount()<=3);net::Close(excess);
    net::Close(sockets.back());sockets.pop_back();Q512_REQUIRE(WaitForPeers(capacity,2));sockets.push_back(Connect(base));Q512_REQUIRE(sockets.back()>=0);Q512_REQUIRE(WaitForPeers(capacity,3));CloseAll(sockets);capacity.Stop();

    P2PTransportLimits fast;fast.max_active_peers=4;fast.max_inbound_peers=4;fast.max_inbound_per_source=4;fast.handshake_timeout_milliseconds=150;fast.receive_progress_timeout_milliseconds=100;
    P2PServer handshake(db,chain,chain_mutex,handler,nullptr,fast);Q512_REQUIRE(handshake.Start(base+1));int silent=Connect(base+1);Q512_REQUIRE(silent>=0);Q512_REQUIRE(WaitForPeers(handshake,1));Q512_REQUIRE(WaitForPeers(handshake,0,std::chrono::seconds(1)));Q512_REQUIRE(WaitForWorkers(handshake,0));net::Close(silent);handshake.Stop();

    P2PServer partial(db,chain,chain_mutex,handler,nullptr,fast);Q512_REQUIRE(partial.Start(base+2));int partial_fd=Connect(base+2);Q512_REQUIRE(partial_fd>=0);const Bytes hello=HelloFrame(chain);Q512_REQUIRE(net::Send(partial_fd,hello.data(),hello.size(),0)==static_cast<ssize_t>(hello.size()));std::this_thread::sleep_for(std::chrono::milliseconds(50));const Byte fragment[5]={0,1,2,3,4};Q512_REQUIRE(net::Send(partial_fd,fragment,sizeof(fragment),0)==static_cast<ssize_t>(sizeof(fragment)));Q512_REQUIRE(WaitForPeers(partial,0,std::chrono::seconds(1)));Q512_REQUIRE(WaitForWorkers(partial,0));net::Close(partial_fd);partial.Stop();

    P2PTransportLimits slow=fast;slow.handshake_timeout_milliseconds=5000;slow.receive_progress_timeout_milliseconds=5000;P2PServer stopper(db,chain,chain_mutex,handler,nullptr,slow);Q512_REQUIRE(stopper.Start(base+3));int stalled=Connect(base+3);Q512_REQUIRE(stalled>=0);Q512_REQUIRE(net::Send(stalled,fragment,sizeof(fragment),0)==static_cast<ssize_t>(sizeof(fragment)));Q512_REQUIRE(WaitForPeers(stopper,1));const auto before=std::chrono::steady_clock::now();stopper.Stop();Q512_REQUIRE(std::chrono::steady_clock::now()-before<std::chrono::seconds(1));net::Close(stalled);

    db.Close();std::filesystem::remove_all(path);return 0;
}
