#include "compat/net.hpp"
#include "test_require.hpp"
#include <chrono>
#include <cerrno>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "chain/chain.hpp"
#include "chain/block.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"
#include "node/p2p.hpp"

using namespace q512;

static Transaction MakeCoinbase(
    Amount value,
    std::uint64_t height)
{
    Transaction tx;
    tx.version = TRANSACTION_VERSION;
    tx.fee = height;

    TxInput input;
    input.previous.index = 0xffffffff;
    input.sequence = 0xffffffff;
    tx.inputs.push_back(input);

    TxOutput output;
    output.value = value;
    output.script = {0x51};
    tx.outputs.push_back(output);

    return tx;
}

static Block MakeGenesis()
{
    const Block block =
        BuildGenesisBlock(MainnetParams());

    Q512_REQUIRE(CheckProofOfWork(block.header));
    Q512_REQUIRE(
        BlockHashOf(block) ==
        MainnetParams().genesis_hash);

    return block;
}

static Block MineNext(
    const Block& previous,
    std::uint64_t height)
{
    const auto& params = MainnetParams();

    Block block;

    block.header.version = BLOCK_VERSION;
    block.header.previous_block =
        BlockHashOf(previous);

    block.header.timestamp =
        previous.header.timestamp + 120;

    block.header.bits =
        params.genesis_bits;

    block.transactions.push_back(
        MakeCoinbase(
            BlockSubsidy(height, params),
            height));

    block.transactions.front().outputs.front().script =
        Bytes(32, 0x00);

    block.transactions.front().outputs.front().script[0] =
        static_cast<Byte>(height);

    block.header.merkle_root =
        ComputeMerkleRoot(block.transactions);

    for (std::uint64_t nonce = 0;
         nonce < 10000000;
         ++nonce) {

        block.header.nonce = nonce;

        if (CheckProofOfWork(block.header)) {
            return block;
        }
    }

    Q512_REQUIRE(false);
    return block;
}

static int HoldIPv6Port(
    std::uint16_t port)
{
    int fd =
        q512::net::Socket(
            AF_INET6,
            SOCK_STREAM,
            IPPROTO_TCP);

    if (fd < 0) {
        return -1;
    }

    int enabled = 1;

    if (q512::net::SetSockOpt(
            fd,
            IPPROTO_IPV6,
            IPV6_V6ONLY,
            &enabled,
            sizeof(enabled)) < 0) {
        q512::net::Close(fd);
        return -1;
    }

    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_addr = in6addr_any;
    address.sin6_port = htons(port);

    if (q512::net::Bind(
            fd,
            reinterpret_cast<const sockaddr*>(
                &address),
            sizeof(address)) < 0 ||
        q512::net::Listen(fd, 1) < 0) {
        q512::net::Close(fd);
        return -1;
    }

    return fd;
}

int main()
{
    const std::uint16_t port1 =
        static_cast<std::uint16_t>(
            20000 + (q512::net::TestProcessId() % 9000) * 2);

    const std::uint16_t port2 = port1 + 1;

    const std::string path1 =
        "test-p2p-node1-db";

    const std::string path2 =
        "test-p2p-node2-db";

    std::filesystem::remove_all(path1);
    std::filesystem::remove_all(path2);

    const Block genesis =
        MakeGenesis();

    const Block block1 =
        MineNext(genesis, 1);

    const Block block2 =
        MineNext(block1, 2);

    NodeDB db1;
    NodeDB db2;

    Q512_REQUIRE(db1.Open(path1));
    Q512_REQUIRE(db2.Open(path2));

    ChainState chain1(MainnetParams());
    ChainState chain2(MainnetParams());

    Q512_REQUIRE(chain1.InitializeGenesis(genesis));
    Q512_REQUIRE(chain2.InitializeGenesis(genesis));

    std::mutex chain1_mutex;
    std::mutex chain2_mutex;

    /*
     * Node 2 receives blocks through its P2P callback.
     */
    P2PServer* p2p1_ptr = nullptr;
    P2PServer* p2p2_ptr = nullptr;

    P2PServer p2p1(
        db1,
        chain1,
        chain1_mutex,
        [&](const Block& block) {

            return AcceptAndPersistBlock(
                db1,
                chain1,
                block);
        });

    P2PServer p2p2(
        db2,
        chain2,
        chain2_mutex,
        [&](const Block& block) {

            return AcceptAndPersistBlock(
                db2,
                chain2,
                block);
        });

    p2p1_ptr = &p2p1;
    p2p2_ptr = &p2p2;

    Q512_REQUIRE(p2p1.Start(port1));
    Q512_REQUIRE(p2p2.Start(port2));
    Q512_REQUIRE(p2p1.HasIPv4Listener());
    Q512_REQUIRE(p2p2.HasIPv4Listener());

    const bool initially_has_ipv6 =
        p2p1.HasIPv6Listener();

    /*
     * Node 2 connects to Node 1.
     */
    Q512_REQUIRE(
        p2p2.Connect(
            "127.0.0.1",
            port1));

    Q512_REQUIRE(
        p2p2.GetPeerAddresses() ==
        std::vector<std::string>{
            "127.0.0.1:" +
            std::to_string(port1)});

    /* A second dial to the same normalized endpoint is benign. */
    Q512_REQUIRE(
        p2p2.Connect(
            "127.0.0.1",
            port1));
    Q512_REQUIRE(
        p2p2.GetPeerAddresses().size() == 1);

    /*
     * Allow hello exchange to complete.
     */
    std::this_thread::sleep_for(
        std::chrono::milliseconds(200));

    /*
     * Accept block locally on Node 1.
     */
    Q512_REQUIRE(
            AcceptAndPersistBlock(
                db1,
                chain1,
                block1) ==
            BlockProcessingResult::Accepted);

    Q512_REQUIRE(
        chain1.Tip() ==
        BlockHashOf(block1));

    /*
     * Broadcast the accepted block.
     */
    p2p1.BroadcastBlock(block1);

    /*
     * Allow Node 2 to receive, validate,
     * and persist the block.
     */
    bool synchronized = false;

    const auto first_sync_deadline =
        std::chrono::steady_clock::now() +
        std::chrono::minutes(2);

    while (std::chrono::steady_clock::now() <
           first_sync_deadline) {

        if (chain2.Tip() ==
            BlockHashOf(block1)) {

            synchronized = true;
            break;
        }

        std::this_thread::sleep_for(
            std::chrono::milliseconds(100));
    }

    Q512_REQUIRE(synchronized);

    Q512_REQUIRE(
        chain2.Height() == 1);

    Q512_REQUIRE(
        chain2.Tip() ==
        chain1.Tip());

    /*
     * Verify Node 2 persisted the block.
     */
    Bytes serialized;

    Q512_REQUIRE(
        db2.GetBlock(
            BlockHashOf(block1),
            serialized));

    Q512_REQUIRE(!serialized.empty());

    /*
     * Receiving an already-known valid block is benign and must
     * leave the connection usable for later propagation.
     */
    p2p1.BroadcastBlock(block1);

    std::this_thread::sleep_for(
        std::chrono::milliseconds(100));

    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            block2) ==
        BlockProcessingResult::Accepted);

    p2p1.BroadcastBlock(block2);

    synchronized = false;

    const auto second_sync_deadline =
        std::chrono::steady_clock::now() +
        std::chrono::minutes(2);

    while (std::chrono::steady_clock::now() <
           second_sync_deadline) {
        if (chain2.Tip() == BlockHashOf(block2)) {
            synchronized = true;
            break;
        }

        std::this_thread::sleep_for(
            std::chrono::milliseconds(100));
    }

    Q512_REQUIRE(synchronized);

    p2p1.Stop();
    p2p2.Stop();

    /* Clean shutdown releases listeners and joins peer workers. */
    Q512_REQUIRE(p2p1.Start(port1));
    Q512_REQUIRE(p2p2.Start(port2));
    Q512_REQUIRE(p2p1.HasIPv4Listener());
    Q512_REQUIRE(p2p2.HasIPv4Listener());

    if (initially_has_ipv6) {
        Q512_REQUIRE(p2p1.HasIPv6Listener());
    }

    p2p1.Stop();
    p2p2.Stop();

    /*
     * Occupying only the IPv6 port must not prevent the required
     * IPv4 listener from starting and accepting an IPv4 peer.
     */
    const int ipv6_blocker =
        HoldIPv6Port(port1);

    if (ipv6_blocker >= 0) {
        Q512_REQUIRE(p2p1.Start(port1));
        Q512_REQUIRE(p2p1.HasIPv4Listener());
        Q512_REQUIRE(!p2p1.HasIPv6Listener());
        Q512_REQUIRE(p2p2.Start(port2));
        Q512_REQUIRE(
            p2p2.Connect(
                "127.0.0.1",
                port1));

        const auto peer_deadline =
            std::chrono::steady_clock::now() +
            std::chrono::seconds(5);

        while (std::chrono::steady_clock::now() <
                   peer_deadline &&
               p2p1.GetPeerAddresses().empty()) {
            std::this_thread::sleep_for(
                std::chrono::milliseconds(10));
        }

        Q512_REQUIRE(
            !p2p1.GetPeerAddresses().empty());
        p2p1.Stop();
        p2p2.Stop();
        q512::net::Close(ipv6_blocker);
    }
    else if (!initially_has_ipv6) {
        Q512_REQUIRE(p2p1.Start(port1));
        Q512_REQUIRE(p2p1.HasIPv4Listener());
        Q512_REQUIRE(!p2p1.HasIPv6Listener());
        p2p1.Stop();
    }
    else {
        Q512_REQUIRE(false);
    }

    db1.Close();
    db2.Close();

    std::filesystem::remove_all(path1);
    std::filesystem::remove_all(path2);

    return 0;
}
