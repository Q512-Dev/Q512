#include "test_require.hpp"

#include "chain/chain.hpp"
#include "consensus/genesis.hpp"
#include "core/serialize.hpp"
#include "node/db.hpp"
#include "node/p2p.hpp"

#include <arpa/inet.h>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {

std::uint16_t FreePort()
{
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Q512_REQUIRE(fd >= 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    Q512_REQUIRE(bind(fd,
        reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0);
    socklen_t length = sizeof(address);
    Q512_REQUIRE(getsockname(fd,
        reinterpret_cast<sockaddr*>(&address), &length) == 0);
    const std::uint16_t port = ntohs(address.sin_port);
    close(fd);
    Q512_REQUIRE(port != 8333);
    return port;
}

class Node
{
public:
    Node(const q512::ChainParams& params,
         const std::filesystem::path& path)
        : chain_(params)
    {
        Q512_REQUIRE(db_.Open(path.string()));
        const q512::Block genesis = q512::BuildGenesisBlock(params);
        Q512_REQUIRE(chain_.InitializeGenesis(genesis));
        Q512_REQUIRE(db_.PutBlockAndTip(
            params.genesis_hash, q512::SerializeBlock(genesis)));
        p2p_ = std::make_unique<q512::P2PServer>(
            db_, chain_, mutex_,
            [](const q512::Block&) {
                return q512::BlockProcessingResult::Rejected;
            });
    }

    ~Node()
    {
        p2p_->Stop();
        db_.Close();
    }

    bool Start(std::uint16_t port) { return p2p_->Start(port); }
    bool Connect(std::uint16_t port)
    {
        return p2p_->Connect("127.0.0.1", port);
    }
    std::size_t Peers() const { return p2p_->GetPeerAddresses().size(); }
    void Stop() { p2p_->Stop(); }

private:
    q512::NodeDB db_;
    q512::ChainState chain_;
    std::mutex mutex_;
    std::unique_ptr<q512::P2PServer> p2p_;
};

void WaitFor(const std::function<bool()>& predicate)
{
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::seconds(5);
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    Q512_REQUIRE(predicate());
}

void RunPair(
    const q512::ChainParams& first_params,
    const q512::ChainParams& second_params,
    bool compatible,
    const std::filesystem::path& root,
    const std::string& label)
{
    const std::uint16_t first_port = FreePort();
    const std::uint16_t second_port = FreePort();
    Node first(first_params, root / (label + "-first"));
    Node second(second_params, root / (label + "-second"));
    Q512_REQUIRE(first.Start(first_port));
    Q512_REQUIRE(second.Start(second_port));
    Q512_REQUIRE(second.Connect(first_port));

    if (compatible) {
        WaitFor([&]() { return first.Peers() == 1 && second.Peers() == 1; });
    }
    else {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        WaitFor([&]() { return first.Peers() == 0 && second.Peers() == 0; });
    }

    first.Stop();
    second.Stop();
}

} // namespace

int main()
{
    const auto& mainnet = q512::MainnetParams();
    const auto& testnet = q512::TestnetParams();
    const auto& regtest = q512::RegtestParams();

    Q512_REQUIRE(mainnet.network_magic != testnet.network_magic);
    Q512_REQUIRE(mainnet.network_magic != regtest.network_magic);
    Q512_REQUIRE(testnet.network_magic != regtest.network_magic);
    Q512_REQUIRE(mainnet.chain_id != testnet.chain_id);
    Q512_REQUIRE(mainnet.genesis_hash != testnet.genesis_hash);
    Q512_REQUIRE(mainnet.default_p2p_port == 51212);
    Q512_REQUIRE(mainnet.default_rpc_port == 51213);
    Q512_REQUIRE(mainnet.default_p2p_port != 8333);

    const auto root = std::filesystem::temp_directory_path() /
        ("q512-network-identity-" + std::to_string(getpid()));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    Q512_REQUIRE(!ec);

    RunPair(mainnet, mainnet, true, root, "main-main");
    RunPair(testnet, testnet, true, root, "test-test");
    RunPair(regtest, regtest, true, root, "reg-reg");
    RunPair(mainnet, testnet, false, root, "main-test");
    RunPair(mainnet, regtest, false, root, "main-reg");

    std::filesystem::remove_all(root, ec);
    return 0;
}
