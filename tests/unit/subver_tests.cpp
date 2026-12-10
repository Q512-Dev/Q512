#include "test_require.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "chain/chain.hpp"
#include "compat/build_info.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/genesis.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"
#include "node/p2p.hpp"

using namespace q512;

namespace {

constexpr std::size_t kHeaderSize = 20;
constexpr std::size_t kCommandSize = 12;

struct Node
{
    std::string path;
    NodeDB db;
    ChainState chain{MainnetParams()};
    std::mutex chain_mutex;
    std::unique_ptr<P2PServer> p2p;

    explicit Node(const std::string& p) : path(p)
    {
        std::filesystem::remove_all(path);
        Q512_REQUIRE(db.Open(path));
        Q512_REQUIRE(chain.InitializeGenesis(BuildGenesisBlock(MainnetParams())));
        p2p = std::make_unique<P2PServer>(
            db, chain, chain_mutex,
            [](const Block&) { return BlockProcessingResult::Rejected; });
    }
    void Close()
    {
        p2p->Stop();
        db.Close();
        std::filesystem::remove_all(path);
    }
};

template <typename Predicate>
bool WaitUntil(Predicate predicate, std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return predicate();
}

void PutBE32(std::uint8_t* out, std::uint32_t value)
{
    out[0] = static_cast<std::uint8_t>(value >> 24);
    out[1] = static_cast<std::uint8_t>(value >> 16);
    out[2] = static_cast<std::uint8_t>(value >> 8);
    out[3] = static_cast<std::uint8_t>(value);
}

std::uint32_t GetBE32(const std::uint8_t* in)
{
    return (static_cast<std::uint32_t>(in[0]) << 24) |
           (static_cast<std::uint32_t>(in[1]) << 16) |
           (static_cast<std::uint32_t>(in[2]) << 8) |
           static_cast<std::uint32_t>(in[3]);
}

/* A minimal raw client that speaks the wire format like a v1.0.2 node:
   it sends/receives hello and can send arbitrary other messages. */
struct RawPeer
{
    int fd{-1};

    bool Connect(std::uint16_t port)
    {
        fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd < 0) return false;
        timeval timeout{5, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
        return connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    }

    bool SendAll(const std::uint8_t* data, std::size_t size)
    {
        std::size_t sent = 0;
        while (sent < size) {
            const ssize_t n = send(fd, data + sent, size - sent, MSG_NOSIGNAL);
            if (n <= 0) return false;
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }

    bool RecvAll(std::uint8_t* data, std::size_t size)
    {
        std::size_t got = 0;
        while (got < size) {
            const ssize_t n = recv(fd, data + got, size - got, 0);
            if (n <= 0) return false;
            got += static_cast<std::size_t>(n);
        }
        return true;
    }

    bool SendMessage(const std::string& command, const Bytes& payload)
    {
        std::uint8_t header[kHeaderSize]{};
        PutBE32(header, MainnetParams().network_magic);
        std::memcpy(header + 4, command.data(), std::min(command.size(), kCommandSize));
        PutBE32(header + 16, static_cast<std::uint32_t>(payload.size()));
        return SendAll(header, sizeof(header)) &&
               (payload.empty() || SendAll(payload.data(), payload.size()));
    }

    bool ReceiveMessage(std::string& command, Bytes& payload)
    {
        std::uint8_t header[kHeaderSize]{};
        if (!RecvAll(header, sizeof(header))) return false;
        command.assign(reinterpret_cast<const char*>(header + 4),
                       strnlen(reinterpret_cast<const char*>(header + 4), kCommandSize));
        const std::uint32_t size = GetBE32(header + 16);
        if (size > 4 * 1024 * 1024) return false;
        payload.assign(size, 0);
        return size == 0 || RecvAll(payload.data(), size);
    }

    Bytes HelloPayload()
    {
        Bytes payload;
        WriteU32(payload, 3); /* PROTOCOL_VERSION, same in v1.0.0 - v1.0.3 */
        WriteU32(payload, MainnetParams().chain_id);
        WriteHash(payload, MainnetParams().genesis_hash);
        WriteHash(payload, MainnetParams().genesis_hash);
        WriteU64(payload, 0);
        return payload;
    }

    void Close()
    {
        if (fd >= 0) {
            shutdown(fd, SHUT_RDWR);
            close(fd);
            fd = -1;
        }
    }
};

std::string ExpectedSubver()
{
    return std::string("Q512:") + kVersion;
}

} // namespace

int main()
{
    Q512_REQUIRE(IsValidSubver("Q512:1.0.3"));
    Q512_REQUIRE(!IsValidSubver(""));
    Q512_REQUIRE(!IsValidSubver(std::string(65, 'a')));
    Q512_REQUIRE(IsValidSubver(std::string(64, 'a')));
    Q512_REQUIRE(!IsValidSubver(std::string("bad\nversion")));
    Q512_REQUIRE(!IsValidSubver(std::string("bad\x01")));
    Q512_REQUIRE(!IsValidSubver(std::string("caf\xc3\xa9")));

    const std::uint16_t base =
        static_cast<std::uint16_t>(44000 + (getpid() % 7000) * 3);
    const std::uint16_t port_a = base;
    const std::uint16_t port_b = static_cast<std::uint16_t>(base + 1);

    Node a("test-subver-a");
    Node b("test-subver-b");
    Q512_REQUIRE(a.p2p->Start(port_a));
    Q512_REQUIRE(b.p2p->Start(port_b));

    /* 1. Two v1.0.3 nodes see each other's version. */
    Q512_REQUIRE(a.p2p->Connect("127.0.0.1", port_b));
    auto both_known = [&]() {
        const auto pa = a.p2p->GetPeerInfo();
        const auto pb = b.p2p->GetPeerInfo();
        return !pa.empty() && !pb.empty() &&
               pa.front().subver == ExpectedSubver() &&
               pb.front().subver == ExpectedSubver();
    };
    Q512_REQUIRE(WaitUntil(both_known, std::chrono::seconds(20)));
    std::cout << "two v1.0.3 peers: subver=" << a.p2p->GetPeerInfo().front().subver << '\n';

    /* 2. A raw peer that behaves like an old node: hello only, no subver. */
    RawPeer old_peer;
    Q512_REQUIRE(old_peer.Connect(port_a));
    std::string command;
    Bytes payload;
    Q512_REQUIRE(old_peer.ReceiveMessage(command, payload));
    Q512_REQUIRE(command == "hello");
    Q512_REQUIRE(old_peer.SendMessage("hello", old_peer.HelloPayload()));

    /* It must receive our subver right after the handshake. */
    bool got_subver = false;
    for (int i = 0; i < 6 && !got_subver; ++i) {
        if (!old_peer.ReceiveMessage(command, payload)) break;
        if (command == "subver") {
            got_subver = true;
            Q512_REQUIRE(std::string(payload.begin(), payload.end()) == ExpectedSubver());
        }
    }
    Q512_REQUIRE(got_subver);

    /* Unknown message types must not drop the peer; invalid subver ignored. */
    Q512_REQUIRE(old_peer.SendMessage("nosuchcmd", Bytes{'x', 'y'}));
    Q512_REQUIRE(old_peer.SendMessage("subver", Bytes{'b', 'a', 'd', '\n'}));
    Q512_REQUIRE(old_peer.SendMessage("subver", Bytes(65, 'a')));
    std::this_thread::sleep_for(std::chrono::seconds(2));

    auto raw_connected = [&]() {
        std::size_t inbound = 0;
        for (const auto& info : a.p2p->GetPeerInfo()) {
            if (info.inbound && info.handshaken) ++inbound;
        }
        return inbound >= 1;
    };
    Q512_REQUIRE(raw_connected());
    for (const auto& info : a.p2p->GetPeerInfo()) {
        std::cout << "peer inbound=" << info.inbound << " subver='" << info.subver << "'\n";
        if (info.inbound) Q512_REQUIRE(info.subver.empty());
    }

    /* Now the old peer sends a valid subver, then a second different one:
       only the first is kept. */
    const std::string first = "Q512:1.0.9-test";
    Q512_REQUIRE(old_peer.SendMessage("subver", Bytes(first.begin(), first.end())));
    auto raw_has = [&](const std::string& want) {
        for (const auto& info : a.p2p->GetPeerInfo()) {
            if (info.inbound && info.subver == want) return true;
        }
        return false;
    };
    Q512_REQUIRE(WaitUntil([&]() { return raw_has(first); }, std::chrono::seconds(10)));
    const std::string second = "Q512:9.9.9";
    Q512_REQUIRE(old_peer.SendMessage("subver", Bytes(second.begin(), second.end())));
    std::this_thread::sleep_for(std::chrono::seconds(2));
    Q512_REQUIRE(raw_has(first));
    Q512_REQUIRE(!raw_has(second));

    old_peer.Close();
    a.Close();
    b.Close();
    std::cout << "subver_tests: ok\n";
    return 0;
}
