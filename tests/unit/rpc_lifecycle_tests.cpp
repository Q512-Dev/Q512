#include "compat/net.hpp"
#include "test_require.hpp"

#include "chain/chain.hpp"
#include "consensus/genesis.hpp"
#include "node/db.hpp"
#include "node/mempool.hpp"
#include "node/p2p.hpp"
#include "node/rpc.hpp"

#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

namespace {

using namespace q512;

class Fixture
{
public:
    explicit Fixture(const std::string& suffix)
        : path_("/tmp/q512-rpc-lifecycle-" +
                std::to_string(static_cast<long long>(q512::net::TestProcessId())) + "-" + suffix),
          chain_(RegtestParams()),
          p2p_(db_, chain_, chain_mutex_,
               [](const Block&) { return BlockProcessingResult::Rejected; },
               &mempool_)
    {
        std::filesystem::remove_all(path_);
        Q512_REQUIRE(db_.Open(path_));
        Q512_REQUIRE(chain_.InitializeGenesis(BuildGenesisBlock(chain_.Params())));
    }

    ~Fixture()
    {
        db_.Close();
        std::filesystem::remove_all(path_);
    }

    NodeDB db_;
    ChainState chain_;
    std::mutex chain_mutex_;
    Mempool mempool_;
    P2PServer p2p_;

private:
    std::string path_;
};

std::uint16_t Port(unsigned offset)
{
    return static_cast<std::uint16_t>(
        47000 + (static_cast<unsigned>(q512::net::TestProcessId()) % 1000) * 4 + offset);
}

int Connect(std::uint16_t port)
{
    const int fd = q512::net::Socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Q512_REQUIRE(fd >= 0);

    // SO_RCVTIMEO is a timeval on POSIX but a DWORD of milliseconds on Winsock.
    Q512_REQUIRE(q512::net::SetReceiveTimeout(fd, 2000));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    Q512_REQUIRE(inet_pton(AF_INET, "127.0.0.1", &address.sin_addr) == 1);
    Q512_REQUIRE(q512::net::Connect(
        fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0);
    return fd;
}

void Close(int fd)
{
    q512::net::Shutdown(fd, SHUT_RDWR);
    q512::net::Close(fd);
}

bool WaitForCount(
    const std::function<std::size_t()>& current,
    std::size_t expected,
    std::chrono::milliseconds timeout = std::chrono::seconds(2))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (current() == expected) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return current() == expected;
}

void SendValidRequest(std::uint16_t port)
{
    const int fd = Connect(port);
    const std::string request = "{\"method\":\"getblockchaininfo\"}";
    Q512_REQUIRE(q512::net::Send(
        fd, request.data(), request.size(), MSG_NOSIGNAL) ==
        static_cast<ssize_t>(request.size()));

    std::string response;
    char buffer[1024];
    while (true) {
        const ssize_t received = q512::net::Recv(fd, buffer, sizeof(buffer), 0);
        if (received == 0) {
            break;
        }
        // Winsock may report a reset instead of FIN after the server closes.
        if (received < 0 && !response.empty()) {
            break;
        }
        Q512_REQUIRE(received > 0);
        response.append(buffer, static_cast<std::size_t>(received));
    }
    Q512_REQUIRE(response.find("HTTP/1.1 200 OK") != std::string::npos);
    Q512_REQUIRE(response.find("\"result\"") != std::string::npos);
    q512::net::Close(fd);
}

void TestCompletedWorkerReaping()
{
    Fixture fixture("reaping");
    RPCTransportLimits limits;
    limits.max_active_clients = 4;
    limits.request_timeout_milliseconds = 1000;
    RPCServer rpc(
        fixture.db_, fixture.chain_, fixture.chain_mutex_, fixture.p2p_,
        fixture.mempool_, {}, limits);
    const std::uint16_t port = Port(0);
    Q512_REQUIRE(rpc.Start(port));

    for (unsigned i = 0; i < 64; ++i) {
        SendValidRequest(port);
        Q512_REQUIRE(rpc.GetOwnedWorkerCount() <= limits.max_active_clients);
    }

    Q512_REQUIRE(WaitForCount(
        [&]() { return rpc.GetActiveClientCount(); }, 0));
    Q512_REQUIRE(WaitForCount(
        [&]() { return rpc.GetOwnedWorkerCount(); }, 0));
    rpc.Stop();
}

void TestActiveClientLimit()
{
    Fixture fixture("limit");
    RPCTransportLimits limits;
    limits.max_active_clients = 2;
    limits.request_timeout_milliseconds = 2000;
    RPCServer rpc(
        fixture.db_, fixture.chain_, fixture.chain_mutex_, fixture.p2p_,
        fixture.mempool_, {}, limits);
    const std::uint16_t port = Port(1);
    Q512_REQUIRE(rpc.Start(port));

    const int first = Connect(port);
    const int second = Connect(port);
    Q512_REQUIRE(WaitForCount(
        [&]() { return rpc.GetActiveClientCount(); }, 2));

    const int excess = Connect(port);
    char byte{};
    Q512_REQUIRE(q512::net::Recv(excess, &byte, 1, 0) == 0);
    Q512_REQUIRE(rpc.GetActiveClientCount() == 2);
    Q512_REQUIRE(rpc.GetOwnedWorkerCount() == 2);
    q512::net::Close(excess);

    Close(first);
    Q512_REQUIRE(WaitForCount(
        [&]() { return rpc.GetActiveClientCount(); }, 1));
    const int replacement = Connect(port);
    Q512_REQUIRE(WaitForCount(
        [&]() { return rpc.GetActiveClientCount(); }, 2));

    Close(second);
    Close(replacement);
    rpc.Stop();
}

void TestReceiveTimeouts()
{
    Fixture fixture("timeouts");
    RPCTransportLimits limits;
    limits.max_active_clients = 4;
    limits.request_timeout_milliseconds = 150;
    RPCServer rpc(
        fixture.db_, fixture.chain_, fixture.chain_mutex_, fixture.p2p_,
        fixture.mempool_, {}, limits);
    const std::uint16_t port = Port(2);
    Q512_REQUIRE(rpc.Start(port));

    const int silent = Connect(port);
    const int partial = Connect(port);
    const std::string incomplete = "{\"method\":";
    Q512_REQUIRE(q512::net::Send(
        partial, incomplete.data(), incomplete.size(), MSG_NOSIGNAL) ==
        static_cast<ssize_t>(incomplete.size()));
    Q512_REQUIRE(WaitForCount(
        [&]() { return rpc.GetActiveClientCount(); }, 2));
    Q512_REQUIRE(WaitForCount(
        [&]() { return rpc.GetActiveClientCount(); }, 0,
        std::chrono::seconds(1)));

    q512::net::Close(silent);
    q512::net::Close(partial);
    rpc.Stop();
}

void TestBoundedShutdown()
{
    Fixture fixture("shutdown");
    RPCTransportLimits limits;
    limits.max_active_clients = 4;
    limits.request_timeout_milliseconds = 15000;
    RPCServer rpc(
        fixture.db_, fixture.chain_, fixture.chain_mutex_, fixture.p2p_,
        fixture.mempool_, {}, limits);
    const std::uint16_t port = Port(3);
    Q512_REQUIRE(rpc.Start(port));

    const int silent = Connect(port);
    const int partial = Connect(port);
    const char brace = '{';
    Q512_REQUIRE(q512::net::Send(partial, &brace, 1, MSG_NOSIGNAL) == 1);
    Q512_REQUIRE(WaitForCount(
        [&]() { return rpc.GetActiveClientCount(); }, 2));

    const auto begin = std::chrono::steady_clock::now();
    rpc.Stop();
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    Q512_REQUIRE(elapsed < std::chrono::seconds(1));

    q512::net::Close(silent);
    q512::net::Close(partial);
}

} // namespace

int main()
{
    TestCompletedWorkerReaping();
    TestActiveClientLimit();
    TestReceiveTimeouts();
    TestBoundedShutdown();
    return 0;
}
