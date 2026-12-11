#include "test_require.hpp"

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "chain/block.hpp"
#include "chain/chain.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"
#include "node/p2p.hpp"
#include "compat/net.hpp"

using namespace q512;

namespace {

enum class IPv6LoopbackStatus
{
    Available,
    Unavailable,
    Error
};

IPv6LoopbackStatus CheckIPv6Loopback()
{
    const int fd =
        q512::net::Socket(
            AF_INET6,
            SOCK_STREAM,
            IPPROTO_TCP);

    if (fd < 0) {
        return
            errno == EAFNOSUPPORT ||
            errno == EPROTONOSUPPORT ||
#ifdef EPFNOSUPPORT
            errno == EPFNOSUPPORT ||
#endif
#ifdef ESOCKTNOSUPPORT
            errno == ESOCKTNOSUPPORT ||
#endif
            false
            ? IPv6LoopbackStatus::Unavailable
            : IPv6LoopbackStatus::Error;
    }

    int enabled = 1;

    if (q512::net::SetSockOpt(
            fd,
            IPPROTO_IPV6,
            IPV6_V6ONLY,
            &enabled,
            sizeof(enabled)) < 0) {
        const int error = errno;
        q512::net::Close(fd);

        return error == ENOPROTOOPT
            ? IPv6LoopbackStatus::Unavailable
            : IPv6LoopbackStatus::Error;
    }

    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_addr = in6addr_loopback;

    if (q512::net::Bind(
            fd,
            reinterpret_cast<const sockaddr*>(
                &address),
            sizeof(address)) < 0) {
        const int error = errno;
        q512::net::Close(fd);

        return
            error == EADDRNOTAVAIL ||
            error == EAFNOSUPPORT
            ? IPv6LoopbackStatus::Unavailable
            : IPv6LoopbackStatus::Error;
    }

    q512::net::Close(fd);
    return IPv6LoopbackStatus::Available;
}

Transaction MakeCoinbase(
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

Block MakeGenesis()
{
    const Block block =
        BuildGenesisBlock(MainnetParams());

    Q512_REQUIRE(
        CheckProofOfWork(block.header));
    Q512_REQUIRE(
        BlockHashOf(block) ==
        MainnetParams().genesis_hash);

    return block;
}

Block MineNext(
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
    block.header.bits = params.genesis_bits;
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

bool WaitForTip(
    ChainState& chain,
    std::mutex& chain_mutex,
    const BlockHash& expected,
    std::uint64_t height)
{
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::minutes(2);

    while (std::chrono::steady_clock::now() <
           deadline) {
        {
            std::lock_guard<std::mutex> lock(
                chain_mutex);

            if (chain.Height() == height &&
                chain.Tip() == expected) {
                return true;
            }
        }

        std::this_thread::sleep_for(
            std::chrono::milliseconds(100));
    }

    return false;
}

} // namespace

int main()
{
    const IPv6LoopbackStatus ipv6 =
        CheckIPv6Loopback();

    if (ipv6 ==
        IPv6LoopbackStatus::Unavailable) {
        std::cout
            << "IPv6 loopback is unavailable; skipping IPv6 integration coverage\n";
        return 77;
    }

    Q512_REQUIRE(
        ipv6 ==
        IPv6LoopbackStatus::Available);

    const std::uint16_t port1 =
        static_cast<std::uint16_t>(
            52000 + (q512::net::TestProcessId() % 6000) * 2);
    const std::uint16_t port2 = port1 + 1;

    const std::string path1 =
        "test-p2p-ipv6-node1-" +
        std::to_string(q512::net::TestProcessId());
    const std::string path2 =
        "test-p2p-ipv6-node2-" +
        std::to_string(q512::net::TestProcessId());

    std::filesystem::remove_all(path1);
    std::filesystem::remove_all(path2);

    const Block genesis = MakeGenesis();
    const Block block1 = MineNext(genesis, 1);
    const Block block2 = MineNext(block1, 2);

    NodeDB db1;
    NodeDB db2;
    Q512_REQUIRE(db1.Open(path1));
    Q512_REQUIRE(db2.Open(path2));

    ChainState chain1(MainnetParams());
    ChainState chain2(MainnetParams());
    Q512_REQUIRE(
        chain1.InitializeGenesis(genesis));
    Q512_REQUIRE(
        chain2.InitializeGenesis(genesis));
    Q512_REQUIRE(
        db1.PutBlockAndTip(
            BlockHashOf(genesis),
            SerializeBlock(genesis)));
    Q512_REQUIRE(
        db2.PutBlockAndTip(
            BlockHashOf(genesis),
            SerializeBlock(genesis)));
    Q512_REQUIRE(
        AcceptAndPersistBlock(
            db1,
            chain1,
            block1) ==
        BlockProcessingResult::Accepted);

    std::mutex chain1_mutex;
    std::mutex chain2_mutex;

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

    Q512_REQUIRE(p2p1.Start(port1));
    Q512_REQUIRE(p2p2.Start(port2));
    Q512_REQUIRE(p2p1.HasIPv4Listener());
    Q512_REQUIRE(p2p1.HasIPv6Listener());
    Q512_REQUIRE(p2p2.HasIPv4Listener());
    Q512_REQUIRE(p2p2.HasIPv6Listener());

    Q512_REQUIRE(
        p2p2.Connect("::1", port1));
    Q512_REQUIRE(
        p2p2.GetPeerAddresses() ==
        std::vector<std::string>{
            "[::1]:" +
            std::to_string(port1)});

    Q512_REQUIRE(
        WaitForTip(
            chain2,
            chain2_mutex,
            BlockHashOf(block1),
            1));

    {
        std::lock_guard<std::mutex> lock(
            chain1_mutex);

        Q512_REQUIRE(
            AcceptAndPersistBlock(
                db1,
                chain1,
                block2) ==
            BlockProcessingResult::Accepted);
    }

    p2p1.BroadcastBlock(block2);

    Q512_REQUIRE(
        WaitForTip(
            chain2,
            chain2_mutex,
            BlockHashOf(block2),
            2));
    Q512_REQUIRE(
        db2.HasBlock(
            BlockHashOf(block2)));

    p2p1.Stop();
    p2p2.Stop();

    Q512_REQUIRE(p2p1.Start(port1));
    Q512_REQUIRE(p2p2.Start(port2));
    Q512_REQUIRE(p2p1.HasIPv4Listener());
    Q512_REQUIRE(p2p1.HasIPv6Listener());
    Q512_REQUIRE(p2p2.HasIPv4Listener());
    Q512_REQUIRE(p2p2.HasIPv6Listener());
    p2p1.Stop();
    p2p2.Stop();

    db1.Close();
    db2.Close();
    std::filesystem::remove_all(path1);
    std::filesystem::remove_all(path2);

    return 0;
}
