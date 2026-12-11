#include "test_require.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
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

constexpr unsigned IPV4_CHURN_CYCLES = 8;
constexpr unsigned IPV6_CHURN_CYCLES = 3;
constexpr std::size_t IPV4_BLOCK_COUNT = 12;
constexpr std::size_t IPV6_BLOCK_COUNT = 8;
constexpr auto SOAK_WAIT_TIMEOUT = std::chrono::minutes(4);
constexpr auto STOP_TIMEOUT = std::chrono::seconds(15);

enum class NetworkFamily
{
    IPv4,
    IPv6
};

enum class IPv6LoopbackStatus
{
    Available,
    Unavailable,
    Error
};

std::string FamilyName(NetworkFamily family)
{
    return family == NetworkFamily::IPv4
        ? "IPv4"
        : "IPv6";
}

std::string LoopbackHost(NetworkFamily family)
{
    return family == NetworkFamily::IPv4
        ? "127.0.0.1"
        : "::1";
}

std::string ShortHash(const BlockHash& hash)
{
    std::ostringstream out;

    for (std::size_t i = 0; i < 6; ++i) {
        out
            << std::hex
            << std::setw(2)
            << std::setfill('0')
            << static_cast<unsigned>(hash[i]);
    }

    return out.str();
}

[[noreturn]] void Fail(const std::string& message)
{
    std::cerr << "SOAK FAILURE: " << message << '\n';
    std::abort();
}

void Require(bool condition, const std::string& message)
{
    if (!condition) {
        Fail(message);
    }
}

IPv6LoopbackStatus CheckIPv6Loopback()
{
    const int fd = q512::net::Socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);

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
            reinterpret_cast<const sockaddr*>(&address),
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

class TemporaryRoot
{
public:
    explicit TemporaryRoot(const std::string& family)
    {
#ifdef _WIN32
        // No mkdtemp on Windows: create a fresh directory with a random
        // suffix under the user's temp directory, failing if it exists.
        std::random_device random;
        bool created = false;
        for (unsigned attempt = 0; attempt < 16 && !created; ++attempt) {
            std::ostringstream name;
            name << "q512-soak-" << family << '-'
                 << q512::net::TestProcessId() << '-' << std::hex
                 << random();
            path_ = std::filesystem::temp_directory_path() / name.str();
            std::error_code error;
            created = std::filesystem::create_directory(path_, error);
        }
        Require(created, "unable to create temporary root");
#else
        std::string pattern =
            "/tmp/q512-soak-" + family + "-XXXXXX";
        std::vector<char> buffer(pattern.begin(), pattern.end());
        buffer.push_back('\0');

        char* created = mkdtemp(buffer.data());
        Require(created != nullptr, "unable to create temporary root");
        path_ = created;
#endif
    }

    ~TemporaryRoot()
    {
        std::error_code error;
        std::filesystem::remove_all(path_, error);

        if (error) {
            std::cerr
                << "SOAK WARNING: failed to remove "
                << path_ << ": " << error.message() << '\n';
        }
    }

    const std::filesystem::path& Path() const
    {
        return path_;
    }

private:
    std::filesystem::path path_;
};

Transaction MakeCoinbase(
    Amount value,
    std::uint64_t height,
    Byte branch)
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

    if (height == 0) {
        output.script = {0x51};
    }
    else {
        output.script = Bytes(32, 0x00);
        output.script[0] = static_cast<Byte>(height);
        output.script[1] = branch;
    }

    tx.outputs.push_back(output);
    return tx;
}

Block MakeGenesis()
{
    const Block genesis =
        BuildGenesisBlock(MainnetParams());

    Require(CheckProofOfWork(genesis.header), "genesis proof of work failed");
    Require(
        BlockHashOf(genesis) == MainnetParams().genesis_hash,
        "configured genesis hash changed");
    return genesis;
}

Block MineNext(
    const Block& previous,
    std::uint64_t height,
    Byte branch,
    std::uint64_t spacing = 120)
{
    const auto& params = MainnetParams();
    Block block;
    block.header.version = BLOCK_VERSION;
    block.header.previous_block = BlockHashOf(previous);
    block.header.timestamp = previous.header.timestamp + spacing;
    block.header.bits = params.genesis_bits;
    block.transactions.push_back(
        MakeCoinbase(BlockSubsidy(height, params), height, branch));
    block.header.merkle_root = ComputeMerkleRoot(block.transactions);

    for (std::uint64_t nonce = 0; nonce < 10000000; ++nonce) {
        block.header.nonce = nonce;

        if (CheckProofOfWork(block.header)) {
            std::cout
                << "fixture branch=" << static_cast<unsigned>(branch)
                << " height=" << height
                << " spacing=" << spacing
                << " nonce=" << nonce << '\n';
            return block;
        }
    }

    Fail("unable to mine deterministic soak fixture");
}

std::vector<Block> BuildLinearBlocks(
    const Block& genesis,
    std::size_t count)
{
    std::vector<Block> blocks;
    blocks.reserve(count);
    Block previous = genesis;

    for (std::size_t height = 1; height <= count; ++height) {
        Block block = MineNext(previous, height, 0x11);
        blocks.push_back(block);
        previous = std::move(block);
    }

    return blocks;
}

struct ChainSnapshot
{
    std::uint64_t height{0};
    BlockHash tip{};
};

class TestNode
{
public:
    TestNode(
        std::string name,
        std::filesystem::path path,
        const Block& genesis)
        : name_(std::move(name)),
          path_(std::move(path)),
          genesis_(genesis),
          chain_(MainnetParams())
    {
        Open();
    }

    ~TestNode()
    {
        Close();
    }

    TestNode(const TestNode&) = delete;
    TestNode& operator=(const TestNode&) = delete;

    void Open()
    {
        Require(!open_, name_ + " was already open");
        Require(db_.Open(path_.string()), name_ + " failed to open LMDB");
        chain_ = ChainState(MainnetParams());

        BlockHash stored_tip{};

        if (db_.GetTip(stored_tip) == q512::DbReadResult::Found) {
            Require(
                RecoverPersistedChain(
                    db_, MainnetParams(), stored_tip, chain_),
                name_ + " failed persistent recovery");
        }
        else {
            Require(
                db_.HasAnyBlocks() == q512::DbReadResult::NotFound,
                name_ + " found blocks without a valid tip");
            Require(
                chain_.InitializeGenesis(genesis_),
                name_ + " failed genesis initialization");
            Require(
                db_.PutBlockAndTip(
                    MainnetParams().genesis_hash,
                    SerializeBlock(genesis_)),
                name_ + " failed genesis persistence");
        }

        p2p_ = std::make_unique<P2PServer>(
            db_,
            chain_,
            chain_mutex_,
            [this](const Block& block) {
                const BlockProcessingResult result =
                    AcceptAndPersistBlock(db_, chain_, block);

                if (result == BlockProcessingResult::Accepted) {
                    network_accepted_.fetch_add(1);
                }
                else if (result == BlockProcessingResult::AlreadyKnown) {
                    network_known_.fetch_add(1);
                }
                else {
                    network_failed_.fetch_add(1);
                }

                return result;
            });

        open_ = true;
    }

    void Close()
    {
        if (!open_) {
            return;
        }

        if (p2p_) {
            p2p_->Stop();
            p2p_.reset();
        }

        db_.Close();
        open_ = false;
    }

    bool Start(std::uint16_t port)
    {
        return p2p_ && p2p_->Start(port);
    }

    void Stop()
    {
        if (p2p_) {
            p2p_->Stop();
        }
    }

    bool Connect(const std::string& host, std::uint16_t port)
    {
        return p2p_ && p2p_->Connect(host, port);
    }

    BlockProcessingResult AcceptLocal(const Block& block)
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        return AcceptAndPersistBlock(db_, chain_, block);
    }

    void Broadcast(const Block& block)
    {
        Require(p2p_ != nullptr, name_ + " has no P2P server");
        p2p_->BroadcastBlock(block);
    }

    ChainSnapshot Snapshot() const
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        return {chain_.Height(), chain_.Tip()};
    }

    bool HasBlock(const BlockHash& hash) const
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        return chain_.HasBlock(hash);
    }

    bool HasPersistedBlock(const BlockHash& hash) const
    {
        return db_.HasBlock(hash);
    }

    bool StoredTip(BlockHash& tip) const
    {
        return db_.GetTip(tip) == q512::DbReadResult::Found;
    }

    std::size_t PeerCount() const
    {
        return p2p_ ? p2p_->GetPeerAddresses().size() : 0;
    }

    std::size_t OwnedPeerWorkerCount() const
    {
        return p2p_
            ? p2p_->GetOwnedPeerWorkerCount()
            : 0;
    }

    bool HasIPv4Listener() const
    {
        return p2p_ && p2p_->HasIPv4Listener();
    }

    bool HasIPv6Listener() const
    {
        return p2p_ && p2p_->HasIPv6Listener();
    }

    std::size_t NetworkAccepted() const
    {
        return network_accepted_.load();
    }

    std::size_t NetworkKnown() const
    {
        return network_known_.load();
    }

    std::size_t NetworkFailed() const
    {
        return network_failed_.load();
    }

    const std::string& Name() const
    {
        return name_;
    }

private:
    std::string name_;
    std::filesystem::path path_;
    Block genesis_;
    NodeDB db_;
    mutable std::mutex chain_mutex_;
    ChainState chain_;
    std::unique_ptr<P2PServer> p2p_;
    std::atomic<std::size_t> network_accepted_{0};
    std::atomic<std::size_t> network_known_{0};
    std::atomic<std::size_t> network_failed_{0};
    bool open_{false};
};

void PrintNodeState(const TestNode& node)
{
    const ChainSnapshot state = node.Snapshot();
    BlockHash stored{};
    const bool has_stored = node.StoredTip(stored);

    std::cerr
        << "  " << node.Name()
        << ": peers=" << node.PeerCount()
        << " height=" << state.height
        << " tip=" << ShortHash(state.tip)
        << " stored="
        << (has_stored ? ShortHash(stored) : "missing")
        << " net-accepted=" << node.NetworkAccepted()
        << " net-known=" << node.NetworkKnown()
        << " net-failed=" << node.NetworkFailed()
        << '\n';
}

template <typename Predicate>
void WaitUntil(
    const std::string& stage,
    NetworkFamily family,
    const TestNode& node1,
    const TestNode& node2,
    Predicate predicate,
    std::chrono::steady_clock::duration timeout = SOAK_WAIT_TIMEOUT)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;

    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    std::cerr
        << "SOAK TIMEOUT: family=" << FamilyName(family)
        << " stage=" << stage << '\n';
    PrintNodeState(node1);
    PrintNodeState(node2);
    std::abort();
}

void StopWithDeadline(TestNode& node, const std::string& stage)
{
    std::promise<void> stopped;
    std::future<void> result = stopped.get_future();

    std::thread worker([&]() {
        node.Stop();
        stopped.set_value();
    });

    if (result.wait_for(STOP_TIMEOUT) != std::future_status::ready) {
        std::cerr
            << "SOAK TIMEOUT: shutdown stage=" << stage
            << " node=" << node.Name() << '\n';
        std::abort();
    }

    worker.join();
}

void StopBoth(TestNode& node1, TestNode& node2, const std::string& stage)
{
    StopWithDeadline(node2, stage + " node2");
    StopWithDeadline(node1, stage + " node1");
}

std::optional<std::size_t> CountDirectory(
    const std::filesystem::path& path)
{
    std::error_code error;
    std::size_t count = 0;
    std::filesystem::directory_iterator iterator(path, error);

    if (error) {
        return std::nullopt;
    }

    for (const auto& entry : iterator) {
        static_cast<void>(entry);
        ++count;
    }

    return count;
}

struct ResourceSnapshot
{
    std::optional<std::size_t> fds;
    std::optional<std::size_t> threads;
};

ResourceSnapshot ReadResources()
{
    return {
        CountDirectory("/proc/self/fd"),
        CountDirectory("/proc/self/task")
    };
}

void CheckResources(
    const ResourceSnapshot& baseline,
    const std::string& stage,
    std::size_t fd_tolerance = 2,
    std::size_t thread_tolerance = 1)
{
    const ResourceSnapshot current = ReadResources();

    std::cout << "resources stage=" << stage << " fds=";
    current.fds ? std::cout << *current.fds : std::cout << "unavailable";
    std::cout << " threads=";
    current.threads
        ? std::cout << *current.threads
        : std::cout << "unavailable";
    std::cout << '\n';

    if (baseline.fds && current.fds) {
        Require(
            *current.fds <= *baseline.fds + fd_tolerance,
            stage + " showed file-descriptor growth");
    }

    if (baseline.threads && current.threads) {
        Require(
            *current.threads <= *baseline.threads + thread_tolerance,
            stage + " showed thread growth");
    }
}

std::uint16_t FindFreePort(
    NetworkFamily family,
    const std::vector<std::uint16_t>& excluded = {})
{
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        const int address_family =
            family == NetworkFamily::IPv4 ? AF_INET : AF_INET6;
        const int fd = q512::net::Socket(address_family, SOCK_STREAM, IPPROTO_TCP);

        if (fd < 0) {
            break;
        }

        int enabled = 1;

        if (address_family == AF_INET6 &&
            q512::net::SetSockOpt(
                fd,
                IPPROTO_IPV6,
                IPV6_V6ONLY,
                &enabled,
                sizeof(enabled)) < 0) {
            q512::net::Close(fd);
            break;
        }

        sockaddr_storage storage{};
        socklen_t length = 0;

        if (address_family == AF_INET) {
            auto* address = reinterpret_cast<sockaddr_in*>(&storage);
            address->sin_family = AF_INET;
            address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            length = sizeof(*address);
        }
        else {
            auto* address = reinterpret_cast<sockaddr_in6*>(&storage);
            address->sin6_family = AF_INET6;
            address->sin6_addr = in6addr_loopback;
            length = sizeof(*address);
        }

        if (q512::net::Bind(
                fd,
                reinterpret_cast<const sockaddr*>(&storage),
                length) == 0) {
            socklen_t actual_length = length;

            if (q512::net::GetSockName(
                    fd,
                    reinterpret_cast<sockaddr*>(&storage),
                    &actual_length) == 0) {
                std::uint16_t port = 0;

                if (address_family == AF_INET) {
                    port = ntohs(
                        reinterpret_cast<sockaddr_in*>(&storage)->sin_port);
                }
                else {
                    port = ntohs(
                        reinterpret_cast<sockaddr_in6*>(&storage)->sin6_port);
                }

                q512::net::Close(fd);

                bool duplicate = false;

                for (const std::uint16_t used : excluded) {
                    if (port == used) {
                        duplicate = true;
                        break;
                    }
                }

                if (port != 0 &&
                    port != 8333 &&
                    !duplicate) {
                    return port;
                }

                continue;
            }
        }

        q512::net::Close(fd);
    }

    Fail("unable to select a free " + FamilyName(family) + " port");
}

int OpenRawConnection(NetworkFamily family, std::uint16_t port)
{
    const int address_family =
        family == NetworkFamily::IPv4 ? AF_INET : AF_INET6;
    const int fd = q512::net::Socket(address_family, SOCK_STREAM, IPPROTO_TCP);

    if (fd < 0) {
        return -1;
    }

    sockaddr_storage storage{};
    socklen_t length = 0;

    if (address_family == AF_INET) {
        auto* address = reinterpret_cast<sockaddr_in*>(&storage);
        address->sin_family = AF_INET;
        address->sin_port = htons(port);
        address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        length = sizeof(*address);
    }
    else {
        auto* address = reinterpret_cast<sockaddr_in6*>(&storage);
        address->sin6_family = AF_INET6;
        address->sin6_port = htons(port);
        address->sin6_addr = in6addr_loopback;
        length = sizeof(*address);
    }

    if (q512::net::Connect(
            fd,
            reinterpret_cast<const sockaddr*>(&storage),
            length) < 0) {
        q512::net::Close(fd);
        return -1;
    }

    return fd;
}

void StartBoth(
    TestNode& node1,
    TestNode& node2,
    std::uint16_t port1,
    std::uint16_t port2,
    NetworkFamily family,
    const std::string& stage)
{
    Require(node1.Start(port1), stage + " failed to start node1");
    Require(node2.Start(port2), stage + " failed to start node2");
    Require(
        node1.HasIPv4Listener() && node2.HasIPv4Listener(),
        stage + " lost required IPv4 listener");

    if (family == NetworkFamily::IPv6) {
        Require(
            node1.HasIPv6Listener() && node2.HasIPv6Listener(),
            stage + " failed IPv6 listener startup");
    }
}

void ConnectAndWait(
    TestNode& client,
    TestNode& server,
    std::uint16_t server_port,
    NetworkFamily family,
    const std::string& stage)
{
    Require(
        client.Connect(LoopbackHost(family), server_port),
        stage + " outbound connect failed");

    WaitUntil(
        stage + " peer establishment",
        family,
        server,
        client,
        [&]() {
            return client.PeerCount() >= 1 && server.PeerCount() >= 1;
        });
}

void WaitForTip(
    TestNode& target,
    TestNode& other,
    const BlockHash& tip,
    std::uint64_t height,
    NetworkFamily family,
    const std::string& stage)
{
    WaitUntil(
        stage,
        family,
        target,
        other,
        [&]() {
            const ChainSnapshot state = target.Snapshot();
            return state.height == height && state.tip == tip;
        });

    Require(target.HasPersistedBlock(tip), stage + " reached unpersisted tip");
    BlockHash stored{};
    Require(
        target.StoredTip(stored) && stored == tip,
        stage + " persistent tip diverged");
}

void VerifyRecovered(
    const std::filesystem::path& path,
    const BlockHash& expected_tip,
    std::uint64_t expected_height,
    const std::vector<BlockHash>& expected_blocks,
    const std::string& stage)
{
    NodeDB db;
    Require(db.Open(path.string()), stage + " failed to open database");

    BlockHash stored_tip{};
    Require(
        db.GetTip(stored_tip) == q512::DbReadResult::Found,
        stage + " has no persisted tip");
    Require(stored_tip == expected_tip, stage + " persisted tip mismatch");

    ChainState recovered(MainnetParams());
    Require(
        RecoverPersistedChain(
            db, MainnetParams(), stored_tip, recovered),
        stage + " recovery failed");
    Require(recovered.Height() == expected_height, stage + " height mismatch");
    Require(recovered.Tip() == expected_tip, stage + " active tip mismatch");

    for (const auto& hash : expected_blocks) {
        Require(db.HasBlock(hash), stage + " missing durable block");
        Require(recovered.HasBlock(hash), stage + " missing recovered block");
    }

    db.Close();
}

std::vector<BlockHash> HashesThrough(
    const Block& genesis,
    const std::vector<Block>& blocks,
    std::size_t count)
{
    std::vector<BlockHash> hashes;
    hashes.reserve(count + 1);
    hashes.push_back(BlockHashOf(genesis));

    for (std::size_t i = 0; i < count; ++i) {
        hashes.push_back(BlockHashOf(blocks[i]));
    }

    return hashes;
}

void RecreateNode(
    std::unique_ptr<TestNode>& node,
    const std::string& name,
    const std::filesystem::path& path,
    const Block& genesis,
    const BlockHash& expected_tip,
    std::uint64_t expected_height,
    const std::vector<BlockHash>& expected_blocks,
    const std::string& stage)
{
    node->Close();
    node.reset();
    node = std::make_unique<TestNode>(name, path, genesis);

    const ChainSnapshot state = node->Snapshot();
    Require(
        state.height == expected_height && state.tip == expected_tip,
        stage + " reopened state mismatch");

    BlockHash stored{};
    Require(
        node->StoredTip(stored) && stored == expected_tip,
        stage + " reopened durable tip mismatch");

    for (const auto& hash : expected_blocks) {
        Require(node->HasBlock(hash), stage + " missing recovered block");
        Require(
            node->HasPersistedBlock(hash),
            stage + " missing durable block");
    }
}

void RunLinearSoak(NetworkFamily family)
{
    const std::string family_name = FamilyName(family);
    TemporaryRoot root(
        family == NetworkFamily::IPv4 ? "ipv4" : "ipv6");
    const auto node1_path = root.Path() / "node1-test-data";
    const auto node2_path = root.Path() / "node2-test-data";

    const Block genesis = MakeGenesis();
    const std::size_t block_count =
        family == NetworkFamily::IPv4
            ? IPV4_BLOCK_COUNT
            : IPV6_BLOCK_COUNT;
    const std::vector<Block> blocks =
        BuildLinearBlocks(genesis, block_count);
    const std::size_t first_boundary =
        family == NetworkFamily::IPv4 ? 4 : 3;
    const std::size_t second_boundary =
        family == NetworkFamily::IPv4 ? 8 : 5;
    const unsigned churn_cycles =
        family == NetworkFamily::IPv4
            ? IPV4_CHURN_CYCLES
            : IPV6_CHURN_CYCLES;

    const std::uint16_t port1 = FindFreePort(family);
    const std::uint16_t port2 =
        FindFreePort(family, {port1});
    const std::uint16_t unused_port =
        FindFreePort(family, {port1, port2});

    auto node1 = std::make_unique<TestNode>(
        "node1", node1_path, genesis);
    auto node2 = std::make_unique<TestNode>(
        "node2", node2_path, genesis);
    const ResourceSnapshot stopped_baseline = ReadResources();

    std::cout
        << "SOAK " << family_name
        << " phase=1 initial-connect-and-propagation blocks="
        << first_boundary << '\n';

    StartBoth(*node1, *node2, port1, port2, family, "phase1");

    if (family == NetworkFamily::IPv4) {
        Require(
            !node2->Connect(LoopbackHost(family), unused_port),
            "failed connection attempt unexpectedly succeeded");
        Require(
            node2->HasIPv4Listener(),
            "failed connection disabled IPv4 listener");
    }

    const int raw_fd = OpenRawConnection(family, port1);
    Require(raw_fd >= 0, "unable to create raw disconnect peer");
    WaitUntil(
        "raw peer accepted",
        family,
        *node1,
        *node2,
        [&]() { return node1->PeerCount() >= 1; },
        std::chrono::seconds(10));
    q512::net::Close(raw_fd);
    WaitUntil(
        "raw peer removed",
        family,
        *node1,
        *node2,
        [&]() { return node1->PeerCount() == 0; },
        std::chrono::seconds(10));

    const std::size_t accepted_before = node2->NetworkAccepted();

    Require(
        node1->AcceptLocal(blocks.front()) ==
            BlockProcessingResult::Accepted,
        "phase1 initial sync block acceptance failed");

    ConnectAndWait(*node2, *node1, port1, family, "phase1");
    WaitForTip(
        *node2,
        *node1,
        BlockHashOf(blocks.front()),
        1,
        family,
        "phase1 initial protocol-v2 sync");

    for (std::size_t i = 1; i < first_boundary; ++i) {
        Require(
            node1->AcceptLocal(blocks[i]) == BlockProcessingResult::Accepted,
            "phase1 local canonical acceptance failed");
        node1->Broadcast(blocks[i]);
        WaitForTip(
            *node2,
            *node1,
            BlockHashOf(blocks[i]),
            i + 1,
            family,
            "phase1 block propagation");
    }

    Require(
        node2->NetworkAccepted() - accepted_before == first_boundary,
        "phase1 canonical callback count mismatch");
    Require(node2->NetworkFailed() == 0, "phase1 network processing failed");
    StopBoth(*node1, *node2, "phase1");
    CheckResources(stopped_baseline, family_name + " phase1 stopped");

    std::cout
        << "SOAK " << family_name
        << " phase=2 peer-churn cycles=" << churn_cycles << '\n';

    Require(node1->Start(port1), "peer churn failed to start node1");
    Require(node1->HasIPv4Listener(), "peer churn lost IPv4 listener");

    if (family == NetworkFamily::IPv6) {
        Require(node1->HasIPv6Listener(), "peer churn lost IPv6 listener");
    }

    const ResourceSnapshot active_baseline = ReadResources();

    for (unsigned cycle = 0; cycle < churn_cycles; ++cycle) {
        Require(node2->Start(port2), "peer churn failed node2 restart");
        ConnectAndWait(
            *node2, *node1, port1, family, "peer churn connect");

        const ChainSnapshot state = node2->Snapshot();
        Require(
            state.height == first_boundary &&
                state.tip == BlockHashOf(blocks[first_boundary - 1]),
            "peer churn changed synchronized chain");

        StopWithDeadline(*node2, "peer churn node2");
        WaitUntil(
            "peer churn remote cleanup",
            family,
            *node1,
            *node2,
            [&]() { return node1->PeerCount() == 0; },
            std::chrono::seconds(10));
        CheckResources(
            active_baseline,
            family_name + " churn " + std::to_string(cycle + 1),
            2,
            1);

        std::cout
            << "workers stage="
            << family_name
            << " churn "
            << cycle + 1
            << " owned="
            << node1->OwnedPeerWorkerCount()
            << '\n';

        Require(
            node1->OwnedPeerWorkerCount() <= 2,
            "completed peer workers accumulated during churn");
    }

    StopWithDeadline(*node1, "peer churn node1");
    CheckResources(stopped_baseline, family_name + " peer-churn stopped");

    const BlockHash first_tip = BlockHashOf(blocks[first_boundary - 1]);
    const auto first_hashes = HashesThrough(genesis, blocks, first_boundary);
    RecreateNode(
        node1,
        "node1",
        node1_path,
        genesis,
        first_tip,
        first_boundary,
        first_hashes,
        family_name + " restart1 node1");
    RecreateNode(
        node2,
        "node2",
        node2_path,
        genesis,
        first_tip,
        first_boundary,
        first_hashes,
        family_name + " restart1 node2");

    for (std::size_t i = first_boundary; i < second_boundary; ++i) {
        Require(
            node1->AcceptLocal(blocks[i]) == BlockProcessingResult::Accepted,
            "offline leader advance failed");
    }

    std::cout
        << "SOAK " << family_name
        << " phase=3 restart-while-behind catchup="
        << second_boundary - first_boundary << '\n';

    StartBoth(*node1, *node2, port1, port2, family, "phase3");
    const std::size_t catchup_before = node2->NetworkAccepted();
    ConnectAndWait(*node2, *node1, port1, family, "phase3");
    WaitForTip(
        *node2,
        *node1,
        BlockHashOf(blocks[second_boundary - 1]),
        second_boundary,
        family,
        "phase3 protocol-v2 catchup");
    Require(
        node2->NetworkAccepted() - catchup_before ==
            second_boundary - first_boundary,
        "phase3 canonical callback count mismatch");
    StopBoth(*node1, *node2, "phase3");
    CheckResources(stopped_baseline, family_name + " phase3 stopped");

    const BlockHash second_tip = BlockHashOf(blocks[second_boundary - 1]);
    const auto second_hashes = HashesThrough(genesis, blocks, second_boundary);
    RecreateNode(
        node1,
        "node1",
        node1_path,
        genesis,
        second_tip,
        second_boundary,
        second_hashes,
        family_name + " restart2 node1");
    RecreateNode(
        node2,
        "node2",
        node2_path,
        genesis,
        second_tip,
        second_boundary,
        second_hashes,
        family_name + " restart2 node2");

    std::cout
        << "SOAK " << family_name
        << " phase=4 disconnect-persistent-restart-reconnect catchup="
        << block_count - second_boundary << '\n';

    StartBoth(*node1, *node2, port1, port2, family, "phase4");
    ConnectAndWait(*node2, *node1, port1, family, "phase4 initial");
    StopWithDeadline(*node2, "phase4 behind-node stop");
    WaitUntil(
        "phase4 disconnect cleanup",
        family,
        *node1,
        *node2,
        [&]() { return node1->PeerCount() == 0; },
        std::chrono::seconds(10));

    node2->Close();
    node2.reset();

    for (std::size_t i = second_boundary; i < block_count; ++i) {
        Require(
            node1->AcceptLocal(blocks[i]) == BlockProcessingResult::Accepted,
            "phase4 leader advance failed");
    }

    node2 = std::make_unique<TestNode>("node2", node2_path, genesis);

    const ChainSnapshot behind_state = node2->Snapshot();
    Require(
        behind_state.height == second_boundary &&
            behind_state.tip == second_tip,
        "phase4 behind node did not recover its persisted state");

    for (const auto& hash : second_hashes) {
        Require(
            node2->HasBlock(hash) &&
                node2->HasPersistedBlock(hash),
            "phase4 behind node recovery omitted a block");
    }

    const std::size_t reconnect_before = node2->NetworkAccepted();
    Require(node2->Start(port2), "phase4 behind node failed restart");
    Require(node2->HasIPv4Listener(), "phase4 lost IPv4 listener");

    if (family == NetworkFamily::IPv6) {
        Require(node2->HasIPv6Listener(), "phase4 lost IPv6 listener");
    }

    ConnectAndWait(*node2, *node1, port1, family, "phase4 reconnect");
    const BlockHash final_tip = BlockHashOf(blocks.back());
    WaitForTip(
        *node2,
        *node1,
        final_tip,
        block_count,
        family,
        "phase4 reconnect catchup");
    Require(
        node2->NetworkAccepted() - reconnect_before ==
            block_count - second_boundary,
        "phase4 canonical callback count mismatch");
    Require(node2->NetworkFailed() == 0, "phase4 network processing failed");

    StopBoth(*node1, *node2, "phase4");
    CheckResources(stopped_baseline, family_name + " phase4 stopped");
    node1->Close();
    node2->Close();
    node1.reset();
    node2.reset();

    const auto final_hashes = HashesThrough(genesis, blocks, block_count);
    VerifyRecovered(
        node1_path,
        final_tip,
        block_count,
        final_hashes,
        family_name + " final node1 recovery");
    VerifyRecovered(
        node2_path,
        final_tip,
        block_count,
        final_hashes,
        family_name + " final node2 recovery");

    std::cout
        << "SOAK " << family_name
        << " linear PASS lifecycle-phases=4 churn-cycles=" << churn_cycles
        << " blocks=" << block_count << '\n';
}

void RunIPv4ForkSoak()
{
    TemporaryRoot root("ipv4-fork");
    const auto node1_path = root.Path() / "fork-node1-test-data";
    const auto node2_path = root.Path() / "fork-node2-test-data";
    const Block genesis = MakeGenesis();
    const Block a1 = MineNext(genesis, 1, 0xa1);
    const Block a2 = MineNext(a1, 2, 0xa1);
    const Block b1 = MineNext(genesis, 1, 0xb2, 121);
    const Block b2 = MineNext(b1, 2, 0xb2);
    const Block b3 = MineNext(b2, 3, 0xb2);
    const BlockHash winner = BlockHashOf(b3);
    const std::vector<BlockHash> all_hashes{
        BlockHashOf(genesis),
        BlockHashOf(a1),
        BlockHashOf(a2),
        BlockHashOf(b1),
        BlockHashOf(b2),
        winner
    };

    auto node1 = std::make_unique<TestNode>(
        "fork-loser", node1_path, genesis);
    auto node2 = std::make_unique<TestNode>(
        "fork-winner", node2_path, genesis);

    Require(
        node1->AcceptLocal(a1) == BlockProcessingResult::Accepted &&
            node1->AcceptLocal(a2) == BlockProcessingResult::Accepted,
        "fork loser branch construction failed");
    Require(
        node2->AcceptLocal(b1) == BlockProcessingResult::Accepted &&
            node2->AcceptLocal(b2) == BlockProcessingResult::Accepted &&
            node2->AcceptLocal(b3) == BlockProcessingResult::Accepted,
        "fork winner branch construction failed");

    const ResourceSnapshot baseline = ReadResources();
    const std::uint16_t port1 = FindFreePort(NetworkFamily::IPv4);
    const std::uint16_t port2 =
        FindFreePort(NetworkFamily::IPv4, {port1});
    std::cout << "SOAK IPv4 fork phase=competing-branches loser=2 winner=3\n";

    StartBoth(
        *node1,
        *node2,
        port1,
        port2,
        NetworkFamily::IPv4,
        "fork");
    ConnectAndWait(
        *node1,
        *node2,
        port2,
        NetworkFamily::IPv4,
        "fork");

    WaitUntil(
        "fork convergence",
        NetworkFamily::IPv4,
        *node1,
        *node2,
        [&]() {
            const ChainSnapshot first = node1->Snapshot();
            const ChainSnapshot second = node2->Snapshot();

            if (first.height != 3 || second.height != 3 ||
                first.tip != winner || second.tip != winner) {
                return false;
            }

            for (const auto& hash : all_hashes) {
                if (!node1->HasBlock(hash) || !node2->HasBlock(hash)) {
                    return false;
                }
            }

            return true;
        });

    Require(
        node1->NetworkAccepted() >= 3,
        "losing peer did not canonically accept winner branch");
    Require(
        node1->NetworkFailed() == 0 && node2->NetworkFailed() == 0,
        "fork synchronization rejected a valid block");
    StopBoth(*node1, *node2, "fork");
    CheckResources(baseline, "IPv4 fork stopped");
    node1->Close();
    node2->Close();
    node1.reset();
    node2.reset();

    VerifyRecovered(
        node1_path, winner, 3, all_hashes, "fork loser recovery");
    VerifyRecovered(
        node2_path, winner, 3, all_hashes, "fork winner recovery");
    std::cout << "SOAK IPv4 fork PASS active-height=3 persisted-branches=2\n";
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "usage: q512_p2p_soak_tests ipv4|ipv6\n";
        return 2;
    }

    const std::string mode = argv[1];

    if (mode == "ipv4") {
        RunLinearSoak(NetworkFamily::IPv4);
        RunIPv4ForkSoak();
        std::cout << "SOAK IPv4 ALL PASS\n";
        return 0;
    }

    if (mode == "ipv6") {
        const IPv6LoopbackStatus status = CheckIPv6Loopback();

        if (status == IPv6LoopbackStatus::Unavailable) {
            std::cout
                << "SOAK IPv6 SKIP: usable ::1 loopback is unavailable\n";
            return 77;
        }

        Require(
            status == IPv6LoopbackStatus::Available,
            "IPv6 probe failed for a reason other than genuine unavailability");
        RunLinearSoak(NetworkFamily::IPv6);
        std::cout << "SOAK IPv6 ALL PASS\n";
        return 0;
    }

    std::cerr << "unknown soak family: " << mode << '\n';
    return 2;
}
