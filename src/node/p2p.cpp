#include "node/p2p.hpp"

#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "node/mempool.hpp"
#include "compat/build_info.hpp"

#include "compat/net.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstring>
#include <limits>
#include <random>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <utility>
#include <unordered_set>
#include <mutex>

namespace q512 {

namespace {

constexpr std::uint32_t PROTOCOL_VERSION = 3;
constexpr std::size_t COMMAND_SIZE = 12;
constexpr int LISTEN_BACKLOG = 32;
constexpr int CONNECT_TIMEOUT_MILLISECONDS = 3000;
constexpr std::size_t MAX_DIAL_CANDIDATES = 8;

bool RememberTxid(
    std::vector<TxId>& txids,
    const TxId& txid,
    std::size_t limit)
{
    if (std::find(txids.begin(), txids.end(), txid) != txids.end()) {
        return false;
    }
    if (txids.size() == limit) {
        txids.erase(txids.begin());
    }
    txids.push_back(txid);
    return true;
}

constexpr std::size_t MAX_ANNOUNCED_BLOCKS = 256;

bool RememberBlockHash(
    std::vector<BlockHash>& hashes,
    const BlockHash& hash)
{
    if (std::find(hashes.begin(), hashes.end(), hash) != hashes.end()) {
        return false;
    }
    if (hashes.size() == MAX_ANNOUNCED_BLOCKS) {
        hashes.erase(hashes.begin());
    }
    hashes.push_back(hash);
    return true;
}

#ifdef _WIN32
// Windows WSAPoll does not report a shutdown() made by this process on its
// own socket, so a peer thread blocked in poll would not notice Stop() or an
// eviction until its receive timeout ran out (seconds, or the whole idle
// interval). ShutdownSocket records the fd here and the receive loops poll in
// short slices and check it. POSIX poll() wakes at once, so this is a no-op
// there.
std::mutex g_local_shutdown_mutex;
std::unordered_set<int> g_local_shutdown_fds;
#endif
constexpr int LOCAL_SHUTDOWN_POLL_SLICE_MILLISECONDS = 100;

bool LocallyShutDown(int fd)
{
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(g_local_shutdown_mutex);
    return g_local_shutdown_fds.count(fd) != 0;
#else
    static_cast<void>(fd);
    return false;
#endif
}

int PollSliceMilliseconds(int timeout_milliseconds)
{
#ifdef _WIN32
    if (timeout_milliseconds < 0 ||
        timeout_milliseconds > LOCAL_SHUTDOWN_POLL_SLICE_MILLISECONDS) {
        return LOCAL_SHUTDOWN_POLL_SLICE_MILLISECONDS;
    }
#endif
    return timeout_milliseconds;
}

// Polls fd for the full timeout (-1 = forever), in slices on Windows so a
// local shutdown is seen promptly. Returns like poll(); a local shutdown
// returns -1 with errno ECONNABORTED.
int PollReadable(net::PollFd& descriptor, int timeout_milliseconds)
{
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        if (LocallyShutDown(static_cast<int>(descriptor.fd))) {
            errno = ECONNABORTED;
            return -1;
        }
        int slice = PollSliceMilliseconds(timeout_milliseconds);
        if (timeout_milliseconds >= 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();
            const auto left = static_cast<std::int64_t>(timeout_milliseconds) - elapsed;
            if (left <= 0) return 0;
            slice = static_cast<int>(std::min<std::int64_t>(slice, left));
        }
        descriptor.revents = 0;
        const int ready = net::Poll(&descriptor, 1, slice);
        if (ready != 0) return ready;
        if (slice == timeout_milliseconds) return 0;
    }
}

void ShutdownSocket(
    int fd)
{
    if (fd < 0) {
        return;
    }

#ifdef _WIN32
    {
        std::lock_guard<std::mutex> lock(g_local_shutdown_mutex);
        g_local_shutdown_fds.insert(fd);
    }
#endif

    while (net::Shutdown(fd, SHUT_RDWR) < 0 &&
           errno == EINTR) {
    }
}

void CloseSocketFd(int fd)
{
#ifdef _WIN32
    {
        std::lock_guard<std::mutex> lock(g_local_shutdown_mutex);
        g_local_shutdown_fds.erase(fd);
    }
#endif
    net::Close(fd);
}

void CloseSocket(
    int& fd)
{
    if (fd < 0) {
        return;
    }

    ShutdownSocket(fd);
    CloseSocketFd(fd);
    fd = -1;
}

int CreateStreamSocket(
    int family)
{
    int fd = -1;

    do {
        fd = net::Socket(
            family,
            SOCK_STREAM,
            IPPROTO_TCP);
    } while (fd < 0 && errno == EINTR);

    return fd;
}

bool SetSocketOption(
    int fd,
    int level,
    int option,
    const void* value,
    socklen_t length)
{
    while (net::SetSockOpt(
               fd,
               level,
               option,
               value,
               length) < 0) {
        if (errno != EINTR) {
            return false;
        }
    }

    return true;
}

int GetFileStatusFlags(
    int fd)
{
    int flags = -1;

    do {
        flags = net::GetStatusFlags(fd);
    } while (flags < 0 && errno == EINTR);

    return flags;
}

bool SetFileStatusFlags(
    int fd,
    int flags)
{
    int result = -1;

    do {
        result = net::SetStatusFlags(fd, flags);
    } while (result < 0 && errno == EINTR);

    return result == 0;
}

bool BindSocket(
    int fd,
    const sockaddr* address,
    socklen_t length)
{
    while (net::Bind(fd, address, length) < 0) {
        if (errno != EINTR) {
            return false;
        }
    }

    return true;
}

bool ListenSocket(
    int fd)
{
    while (net::Listen(fd, LISTEN_BACKLOG) < 0) {
        if (errno != EINTR) {
            return false;
        }
    }

    return true;
}

bool ConnectSocket(
    int fd,
    const sockaddr* address,
    socklen_t length)
{
    const int original_flags =
        GetFileStatusFlags(fd);

    if (original_flags < 0 ||
        !SetFileStatusFlags(
            fd,
            original_flags | net::NONBLOCK_FLAG)) {
        return false;
    }

    int result = net::Connect(fd, address, length);

    if (result < 0 &&
        errno != EINPROGRESS &&
        errno != EALREADY &&
        errno != EINTR) {
        return false;
    }

    if (result < 0) {
        const auto deadline =
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(
                CONNECT_TIMEOUT_MILLISECONDS);

        while (true) {
            const auto now =
                std::chrono::steady_clock::now();

            if (now >= deadline) {
                return false;
            }

            const auto remaining =
                std::chrono::duration_cast<
                    std::chrono::milliseconds>(
                        deadline - now);

            pollfd descriptor{};
            descriptor.fd = fd;
            descriptor.events = POLLOUT;

            const int timeout =
                static_cast<int>(
                    std::min<std::int64_t>(
                        remaining.count(),
                        std::numeric_limits<int>::max()));

            result = net::Poll(
                &descriptor,
                1,
                timeout);

            if (result < 0 && errno == EINTR) {
                continue;
            }

            if (result <= 0) {
                return false;
            }

            int socket_error = 0;
            socklen_t error_length =
                sizeof(socket_error);

            int option_result = -1;

            do {
                option_result = net::GetSockOpt(
                    fd,
                    SOL_SOCKET,
                    SO_ERROR,
                    &socket_error,
                    &error_length);
            } while (option_result < 0 &&
                     errno == EINTR);

            if (option_result < 0 ||
                socket_error != 0) {
                return false;
            }

            break;
        }
    }

    return SetFileStatusFlags(
        fd,
        original_flags);
}

void WriteU32BE(
    std::uint8_t* out,
    std::uint32_t value)
{
    out[0] = static_cast<std::uint8_t>(value >> 24);
    out[1] = static_cast<std::uint8_t>(value >> 16);
    out[2] = static_cast<std::uint8_t>(value >> 8);
    out[3] = static_cast<std::uint8_t>(value);
}

std::uint32_t ReadU32BE(
    const std::uint8_t* in)
{
    return
        (static_cast<std::uint32_t>(in[0]) << 24) |
        (static_cast<std::uint32_t>(in[1]) << 16) |
        (static_cast<std::uint32_t>(in[2]) << 8) |
        static_cast<std::uint32_t>(in[3]);
}

Bytes SerializeHello(
    const ChainState& chain)
{
    Bytes payload;

    WriteU32(payload, PROTOCOL_VERSION);
    WriteU32(payload, chain.Params().chain_id);
    WriteHash(payload, chain.Params().genesis_hash);
    WriteHash(payload, chain.Tip());
    WriteU64(payload, chain.Height());

    return payload;
}

bool DeserializeHello(
    const Bytes& payload,
    std::uint32_t& version,
    std::uint32_t& chain_id,
    BlockHash& genesis,
    BlockHash& tip,
    std::uint64_t& height)
{
    constexpr std::size_t HELLO_SIZE =
        4 + 4 + 32 + 32 + 8;

    if (payload.size() != HELLO_SIZE) {
        return false;
    }

    std::size_t offset = 0;

    version =
        static_cast<std::uint32_t>(payload[offset]) |
        (static_cast<std::uint32_t>(payload[offset + 1]) << 8) |
        (static_cast<std::uint32_t>(payload[offset + 2]) << 16) |
        (static_cast<std::uint32_t>(payload[offset + 3]) << 24);

    offset += 4;

    chain_id =
        static_cast<std::uint32_t>(payload[offset]) |
        (static_cast<std::uint32_t>(payload[offset + 1]) << 8) |
        (static_cast<std::uint32_t>(payload[offset + 2]) << 16) |
        (static_cast<std::uint32_t>(payload[offset + 3]) << 24);

    offset += 4;

    std::copy_n(
        payload.data() + offset,
        genesis.size(),
        genesis.data());

    offset += genesis.size();

    std::copy_n(
        payload.data() + offset,
        tip.size(),
        tip.data());

    offset += tip.size();

    height = 0;

    for (unsigned i = 0; i < 8; ++i) {
        height |=
            static_cast<std::uint64_t>(
                payload[offset + i])
            << (8 * i);
    }

    return true;
}


BlockHash HashOfHeader(const BlockHeader& header)
{
    return Hash256Bytes(SerializeBlockHeader(header));
}

bool SerializeAddressList(
    const std::vector<NetworkEndpoint>& addresses,
    Bytes& payload)
{
    if (addresses.size() > P2P_MAX_ADDR_PER_MESSAGE) {
        return false;
    }
    payload.clear();
    WriteU32(payload, static_cast<std::uint32_t>(addresses.size()));
    for (const auto& endpoint : addresses) {
        if (endpoint.host.empty() || endpoint.host.size() > 253 ||
            endpoint.port == 0) {
            return false;
        }
        payload.push_back(static_cast<Byte>(endpoint.host.size()));
        payload.insert(
            payload.end(),
            endpoint.host.begin(),
            endpoint.host.end());
        payload.push_back(static_cast<Byte>(endpoint.port & 0xff));
        payload.push_back(static_cast<Byte>((endpoint.port >> 8) & 0xff));
    }
    return true;
}

bool DeserializeAddressList(
    const Bytes& payload,
    std::vector<NetworkEndpoint>& addresses)
{
    addresses.clear();
    if (payload.size() < 4) {
        return false;
    }
    const std::uint32_t count =
        static_cast<std::uint32_t>(payload[0]) |
        (static_cast<std::uint32_t>(payload[1]) << 8) |
        (static_cast<std::uint32_t>(payload[2]) << 16) |
        (static_cast<std::uint32_t>(payload[3]) << 24);
    if (count > P2P_MAX_ADDR_PER_MESSAGE) {
        return false;
    }
    std::size_t offset = 4;
    addresses.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (offset >= payload.size()) {
            return false;
        }
        const std::size_t host_len = payload[offset++];
        if (host_len == 0 || host_len > 253 ||
            offset + host_len + 2 > payload.size()) {
            return false;
        }
        NetworkEndpoint endpoint;
        endpoint.host.assign(
            reinterpret_cast<const char*>(payload.data() + offset),
            host_len);
        offset += host_len;
        endpoint.port = static_cast<std::uint16_t>(
            payload[offset] | (static_cast<std::uint16_t>(payload[offset + 1]) << 8));
        offset += 2;
        if (endpoint.port == 0) {
            return false;
        }
        addresses.push_back(std::move(endpoint));
    }
    return offset == payload.size();
}

} // namespace

struct P2PServer::Peer
{
    std::atomic<int> fd{-1};

    std::timed_mutex send_mutex;
    int send_timeout_ms{0};

    std::string address;
    std::string local_address;   /* getsockname() of an outbound link */
    std::string source_address;
    bool inbound{false};

    std::atomic<bool> hello_received{false};
    std::atomic<bool> hello_sent{false};

    /* Inbound capacity bookkeeping (v1.0.2). */
    std::atomic<bool> evicting{false};         /* chosen for eviction; being shut down */
    std::atomic<bool> any_message{false};      /* the peer sent at least one message */
    std::atomic<bool> self_link{false};        /* outbound link that turned out to be us */
    std::int64_t connected_ms{0};              /* set before the worker starts */
    std::atomic<std::int64_t> last_request_ms{0};
    std::atomic<std::int64_t> last_block_ms{0};
    std::atomic<std::uint64_t> locator_height{0};  /* best of our blocks it says it has */

    bool inventory_requested{false};
    BlockLocatorRequest inventory_request{};

    std::vector<BlockHash> pending_inventory{};
    std::size_t pending_inventory_offset{0};
    bool pending_inventory_has_more{false};
    bool pending_inventory_made_progress{false};
    std::vector<BlockHash> expected_blocks{};

    BlockHash last_remote_cursor{};
    unsigned no_progress_rounds{0};
    bool headers_requested{false};
    bool headers_complete{false};

    std::vector<BlockHash> advertised_inventory{};

    std::mutex relay_mutex;
    std::vector<TxId> announced_transactions{};
    std::vector<TxId> requested_transactions{};
    std::vector<TxId> sent_transaction_inventory{};
    std::vector<BlockHash> announced_blocks{};

    /* Liveness and tip following (peer-thread owned unless atomic). */
    using Clock = std::chrono::steady_clock;
    std::atomic<std::int64_t> last_receive_ms{0};
    Clock::time_point last_poll{};
    Clock::time_point request_started{};
    Clock::time_point behind_since{};
    bool behind_tracking{false};
    std::uint64_t behind_progress_height{0};
    std::atomic<std::uint64_t> claimed_height{0};
    std::atomic<std::uint64_t> verified_height{0};
    std::atomic<bool> height_verified{false};
    std::atomic<std::int64_t> confirmed_ms{0};   /* last "nothing past your tip" */
    BlockHash last_header_hash{};                 /* end of the last headers page */
    std::uint64_t last_header_height{0};
    /* v1.0.3 progress reporting (written by the peer thread, read by RPC). */
    std::atomic<bool> sync_headers{false};
    std::atomic<bool> sync_blocks{false};
    std::atomic<std::uint64_t> last_header_height_atomic{0};
    /* v1.0.3 optional "subver": sent once after the handshake, accepted once. */
    std::atomic<bool> subver_sent{false};
    std::mutex subver_mutex;
    std::string subver{};
    std::int64_t last_addr_message_ms{0};   /* peer-thread owned; 0 = none yet */
    std::atomic<bool> getaddr_sent{false};
};

namespace {

std::int64_t SteadyMilliseconds()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool RequestOutstanding(
    bool headers_requested,
    bool inventory_requested,
    bool expecting_blocks)
{
    return headers_requested || inventory_requested || expecting_blocks;
}

} // namespace

P2PServer::P2PServer(
    NodeDB& db,
    ChainState& chain,
    std::mutex& chain_mutex,
    BlockHandler handler,
    Mempool* mempool,
    P2PTransportLimits transport_limits)
    : db_(db),
      chain_(chain),
      chain_mutex_(chain_mutex),
      handler_(std::move(handler)),
      mempool_(mempool),
      transport_limits_(transport_limits)
{
    if (transport_limits_.handshake_timeout_milliseconds <= 0) {
        transport_limits_.handshake_timeout_milliseconds =
            P2P_HANDSHAKE_TIMEOUT_MILLISECONDS;
    }
    if (transport_limits_.receive_progress_timeout_milliseconds <= 0) {
        transport_limits_.receive_progress_timeout_milliseconds =
            P2P_RECEIVE_PROGRESS_TIMEOUT_MILLISECONDS;
    }
    auto fix = [](int& value, int fallback) { if (value <= 0) value = fallback; };
    fix(transport_limits_.tip_poll_interval_milliseconds, P2P_TIP_POLL_INTERVAL_MILLISECONDS);
    fix(transport_limits_.peer_silence_timeout_milliseconds, P2P_PEER_SILENCE_TIMEOUT_MILLISECONDS);
    fix(transport_limits_.request_stall_timeout_milliseconds, P2P_REQUEST_STALL_TIMEOUT_MILLISECONDS);
    fix(transport_limits_.send_timeout_milliseconds, P2P_SEND_TIMEOUT_MILLISECONDS);
    fix(transport_limits_.behind_rotate_milliseconds, P2P_BEHIND_ROTATE_MILLISECONDS);
    fix(transport_limits_.no_peers_mining_pause_milliseconds, P2P_NO_PEERS_MINING_PAUSE_MILLISECONDS);
    fix(transport_limits_.behind_mining_grace_milliseconds, P2P_BEHIND_MINING_GRACE_MILLISECONDS);
    last_peer_seen_ = std::chrono::steady_clock::now();
}

P2PServer::~P2PServer()
{
    Stop();
}

bool P2PServer::Start(
    std::uint16_t port)
{
    std::lock_guard<std::mutex> operation_lock(
        operation_mutex_);

    std::unique_lock<std::mutex> lock(
        lifecycle_mutex_);

    if (running_) {
        return false;
    }

    ipv4_listen_fd_ =
        CreateListener(AF_INET, port);

    if (ipv4_listen_fd_ < 0) {
        return false;
    }

    ipv6_listen_fd_ =
        CreateListener(AF_INET6, port);

    running_ = true;
    listen_port_ = port;

    try {
        if (transport_limits_.probe_back_enabled) {
            probe_thread_ = std::thread(&P2PServer::ProbeLoop, this);
        }

        ipv4_accept_thread_ =
            std::thread(
                &P2PServer::AcceptLoop,
                this,
                ipv4_listen_fd_);

        if (ipv6_listen_fd_ >= 0) {
            ipv6_accept_thread_ =
                std::thread(
                    &P2PServer::AcceptLoop,
                    this,
                    ipv6_listen_fd_);
        }
    }
    catch (...) {
        running_ = false;
        ShutdownSocket(ipv4_listen_fd_);
        ShutdownSocket(ipv6_listen_fd_);
        if constexpr (!net::SHUTDOWN_WAKES_ACCEPT) {
            CloseSocket(ipv4_listen_fd_);
            CloseSocket(ipv6_listen_fd_);
        }

        lock.unlock();
        probe_cv_.notify_all();
        if (probe_thread_.joinable()) {
            probe_thread_.join();
        }

        if (ipv4_accept_thread_.joinable()) {
            ipv4_accept_thread_.join();
        }

        if (ipv6_accept_thread_.joinable()) {
            ipv6_accept_thread_.join();
        }

        lock.lock();
        CloseSocket(ipv4_listen_fd_);
        CloseSocket(ipv6_listen_fd_);

        return false;
    }

    return true;
}

int P2PServer::CreateListener(
    int family,
    std::uint16_t port) const
{
    if (family != AF_INET &&
        family != AF_INET6) {
        return -1;
    }

    int fd = CreateStreamSocket(family);

    if (fd < 0) {
        return -1;
    }

    int enabled = 1;

    if (!SetSocketOption(
            fd,
            SOL_SOCKET,
            net::REUSE_ADDRESS_OPTION,
            &enabled,
            sizeof(enabled))) {
        CloseSocket(fd);
        return -1;
    }

    if (family == AF_INET6 &&
        !SetSocketOption(
            fd,
            IPPROTO_IPV6,
            IPV6_V6ONLY,
            &enabled,
            sizeof(enabled))) {
        CloseSocket(fd);
        return -1;
    }

    sockaddr_storage storage{};
    socklen_t length = 0;

    if (family == AF_INET) {
        auto* address =
            reinterpret_cast<sockaddr_in*>(
                &storage);

        address->sin_family = AF_INET;
        address->sin_addr.s_addr =
            htonl(INADDR_ANY);
        address->sin_port = htons(port);
        length = sizeof(*address);
    }
    else {
        auto* address =
            reinterpret_cast<sockaddr_in6*>(
                &storage);

        address->sin6_family = AF_INET6;
        address->sin6_addr = in6addr_any;
        address->sin6_port = htons(port);
        length = sizeof(*address);
    }

    if (!BindSocket(
            fd,
            reinterpret_cast<const sockaddr*>(
                &storage),
            length) ||
        !ListenSocket(fd)) {
        CloseSocket(fd);
        return -1;
    }

    return fd;
}

void P2PServer::Stop()
{
    std::lock_guard<std::mutex> operation_lock(
        operation_mutex_);

    {
        std::lock_guard<std::mutex> lock(
            lifecycle_mutex_);

        if (!running_) {
            return;
        }

        running_ = false;

        ShutdownSocket(ipv4_listen_fd_);
        ShutdownSocket(ipv6_listen_fd_);
        if constexpr (!net::SHUTDOWN_WAKES_ACCEPT) {
            CloseSocket(ipv4_listen_fd_);
            CloseSocket(ipv6_listen_fd_);
        }
    }

    probe_cv_.notify_all();
    if (probe_thread_.joinable()) {
        probe_thread_.join();
    }

    if (ipv4_accept_thread_.joinable()) {
        ipv4_accept_thread_.join();
    }

    if (ipv6_accept_thread_.joinable()) {
        ipv6_accept_thread_.join();
    }

    {
        std::lock_guard<std::mutex> lock(
            peers_mutex_);

        for (const auto& peer : peers_) {

            if (!peer) {
                continue;
            }

            if (peer->fd >= 0) {
                ShutdownSocket(peer->fd);
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(
            workers_mutex_);

        for (auto& worker : peer_workers_) {
            if (worker.thread.joinable()) {
                worker.thread.join();
            }
        }

        peer_workers_.clear();
    }

    {
        std::lock_guard<std::mutex> lock(
            peers_mutex_);

        for (const auto& peer : peers_) {
            if (peer && peer->fd >= 0) {
                CloseSocketFd(peer->fd);
                peer->fd = -1;
            }
        }

        peers_.clear();
    }

    std::lock_guard<std::mutex> lock(
        lifecycle_mutex_);

    CloseSocket(ipv4_listen_fd_);
    CloseSocket(ipv6_listen_fd_);
}

bool P2PServer::HasIPv4Listener() const
{
    std::lock_guard<std::mutex> lock(
        lifecycle_mutex_);

    return running_ &&
        ipv4_listen_fd_ >= 0;
}

bool P2PServer::HasIPv6Listener() const
{
    std::lock_guard<std::mutex> lock(
        lifecycle_mutex_);

    return running_ &&
        ipv6_listen_fd_ >= 0;
}

void P2PServer::AcceptLoop(
    int listen_fd)
{
    while (true) {

        {
            std::lock_guard<std::mutex> lock(
                lifecycle_mutex_);

            if (!running_) {
                break;
            }
        }

        sockaddr_storage address{};
        socklen_t length =
            sizeof(address);

        const int fd =
            net::Accept(
                listen_fd,
                reinterpret_cast<sockaddr*>(&address),
                &length);

        if (fd < 0) {

            if (errno == EINTR) {
                continue;
            }

            std::lock_guard<std::mutex> lock(
                lifecycle_mutex_);

            if (!running_) {
                break;
            }

            continue;
        }

        NetworkEndpoint endpoint;

        if (!EndpointFromSockaddr(
                reinterpret_cast<const sockaddr*>(
                    &address),
                length,
                endpoint)) {
            int accepted_fd = fd;
            CloseSocket(accepted_fd);
            continue;
        }

        AddPeer(fd, endpoint, true);
    }
}

bool P2PServer::Connect(
    const std::string& host,
    std::uint16_t port)
{
    return Connect(
        NetworkEndpoint{host, port});
}

bool P2PServer::Connect(
    const NetworkEndpoint& endpoint)
{
    bool newly_connected = false;
    return Connect(endpoint, newly_connected);
}

bool P2PServer::Connect(
    const NetworkEndpoint& endpoint,
    bool& newly_connected)
{
    newly_connected = false;
    {
        std::lock_guard<std::mutex> lock(
            lifecycle_mutex_);

        if (!running_) {
            return false;
        }
    }

    std::vector<ResolvedEndpoint> candidates;

    if (!ResolveEndpoint(
            endpoint,
            candidates)) {
        return false;
    }

    const std::size_t candidate_count =
        std::min(
            candidates.size(),
            MAX_DIAL_CANDIDATES);

    for (std::size_t i = 0;
         i < candidate_count;
         ++i) {
        if (HasPeerEndpoint(
                RenderEndpoint(
                    candidates[i].endpoint))) {
            return true;
        }
    }

    for (std::size_t i = 0;
         i < candidate_count;
         ++i) {
        const auto& candidate = candidates[i];

        int fd =
            CreateStreamSocket(
                candidate.family);

        if (fd < 0) {
            continue;
        }

        if (!ConnectSocket(
                fd,
                reinterpret_cast<const sockaddr*>(
                    &candidate.address),
                candidate.length)) {
            CloseSocket(fd);
            continue;
        }

        if (HasPeerEndpoint(
                RenderEndpoint(candidate.endpoint))) {
            CloseSocket(fd);
            return true;
        }

        if (AddPeer(
                fd,
                candidate.endpoint,
                false)) {
            newly_connected = true;
            return true;
        }
    }

    return false;
}

bool P2PServer::AddPeer(
    int fd,
    const NetworkEndpoint& endpoint,
    bool inbound)
{
    if (fd < 0) {
        return false;
    }

    auto peer = std::make_shared<Peer>();
    peer->fd = fd;
    peer->address = RenderEndpoint(endpoint);
    peer->source_address = endpoint.host;
    peer->inbound = inbound;
    peer->send_timeout_ms = transport_limits_.send_timeout_milliseconds;
    peer->last_receive_ms = SteadyMilliseconds();
    peer->connected_ms = peer->last_receive_ms;
    peer->last_request_ms = peer->connected_ms;

    /* Read before taking the peer locks (chain and peer locks are never
       held together). Only the eviction policy uses it. */
    std::uint64_t local_height = 0;
    if (inbound) {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        local_height = chain_.Height();
    }
    peer->last_poll = std::chrono::steady_clock::now();
    net::SetSendTimeout(fd, peer->send_timeout_ms);
    net::EnableKeepAlive(fd);

    if (!inbound) {
        sockaddr_storage local{};
        socklen_t local_length = sizeof(local);
        NetworkEndpoint local_endpoint;
        if (net::GetSockName(
                fd,
                reinterpret_cast<sockaddr*>(&local),
                &local_length) == 0 &&
            EndpointFromSockaddr(
                reinterpret_cast<const sockaddr*>(&local),
                local_length,
                local_endpoint)) {
            peer->local_address = RenderEndpoint(local_endpoint);
        }
        bool self = false;
        if (!peer->local_address.empty()) {
            std::lock_guard<std::mutex> lock(peers_mutex_);
            for (const auto& current : peers_) {
                if (current && current->inbound && current->fd >= 0 &&
                    current->address == peer->local_address) {
                    ShutdownSocket(current->fd);
                    self = true;
                }
            }
        }
        if (self) {
            {
                std::lock_guard<std::mutex> lock(persistent_mutex_);
                self_addresses_.push_back(peer->address);
            }
            std::cout << "P2P: " << peer->address
                      << " is this node itself; not dialling it again\n";
            int self_fd = fd;
            CloseSocket(self_fd);
            peer->fd = -1;
            return false;
        }
    }
    else if (IsSelfConnection(peer->address)) {
        int self_fd = fd;
        CloseSocket(self_fd);
        peer->fd = -1;
        return false;
    }

    std::lock_guard<std::mutex> lifecycle_lock(
        lifecycle_mutex_);

    if (!running_) {
        CloseSocket(fd);
        peer->fd = -1;
        return false;
    }

    std::lock_guard<std::mutex> peers_lock(
        peers_mutex_);

    std::lock_guard<std::mutex> workers_lock(
        workers_mutex_);

    ReapCompletedPeerWorkersLocked();

    std::size_t active_count = 0;
    std::size_t inbound_count = 0;
    std::size_t source_count = 0;
    std::size_t outbound_count = 0;
    for (const auto& current : peers_) {
        if (!current || current->fd < 0 || current->evicting) continue;
        ++active_count;
        if (current->inbound) {
            ++inbound_count;
            if (current->source_address == peer->source_address) ++source_count;
        }
        else {
            ++outbound_count;
        }
    }

    if (inbound) {
        if (source_count >= transport_limits_.max_inbound_per_source) {
            ++inbound_rejects_;
            LogRateLimited(
                reject_log_,
                "P2P inbound: refused " + peer->address + ": " +
                    std::to_string(source_count) +
                    " connections from that IP already (maxinboundperip=" +
                    std::to_string(transport_limits_.max_inbound_per_source) + ")");
            CloseSocket(fd);
            peer->fd = -1;
            return false;
        }
        if (inbound_count >= transport_limits_.max_inbound_peers ||
            active_count >= transport_limits_.max_active_peers) {
            const std::int64_t now_ms = SteadyMilliseconds();
            std::vector<InboundEvictionCandidate> candidates;
            std::vector<std::shared_ptr<Peer>> candidate_peers;
            for (const auto& current : peers_) {
                if (!current || current->fd < 0 || current->evicting ||
                    !current->inbound) {
                    continue;
                }
                InboundEvictionCandidate candidate;
                candidate.id = candidate_peers.size();
                candidate.source = current->source_address;
                candidate.handshaken = current->hello_received;
                const std::uint64_t height = std::max<std::uint64_t>(
                    std::max<std::uint64_t>(current->claimed_height, current->verified_height),
                    current->locator_height);
                candidate.synced = candidate.handshaken && height + 1 >= local_height;
                candidate.connected_ms = current->connected_ms;
                candidate.last_request_ms = current->last_request_ms;
                candidate.last_block_ms = current->last_block_ms;
                candidates.push_back(candidate);
                candidate_peers.push_back(current);
            }
            const long victim_index =
                SelectInboundEvictionVictim(candidates, now_ms, transport_limits_);
            if (victim_index < 0) {
                ++inbound_rejects_;
                LogRateLimited(
                    reject_log_,
                    "P2P inbound: refused " + peer->address + ": all " +
                        std::to_string(inbound_count) +
                        " inbound slots are busy with protected peers (maxinbound=" +
                        std::to_string(transport_limits_.max_inbound_peers) + ")");
                CloseSocket(fd);
                peer->fd = -1;
                return false;
            }
            const auto& chosen = candidates[static_cast<std::size_t>(victim_index)];
            const auto& victim = candidate_peers[static_cast<std::size_t>(victim_index)];
            std::size_t group = 0;
            for (const auto& other : candidates) {
                if (other.source == chosen.source) ++group;
            }
            const std::int64_t idle_seconds =
                std::max<std::int64_t>(0, now_ms - chosen.last_request_ms) / 1000;
            std::string why;
            if (group > 1) {
                why = "one of " + std::to_string(group) + " connections from its IP";
            }
            else if (chosen.synced) {
                why = "synced, idle " + std::to_string(idle_seconds) + " s";
            }
            else {
                why = "idle " + std::to_string(idle_seconds) + " s";
            }
            victim->evicting = true;
            ShutdownSocket(victim->fd);
            ++inbound_evictions_;
            LogRateLimited(
                evict_log_,
                "P2P inbound: slots full (" + std::to_string(inbound_count) + "/" +
                    std::to_string(transport_limits_.max_inbound_peers) +
                    "); evicted " + victim->address + " (" + why + ") to admit " +
                    peer->address);
        }
    }
    else {
        if (active_count >= transport_limits_.max_active_peers ||
            (transport_limits_.max_outbound_peers != 0 &&
             outbound_count >= transport_limits_.max_outbound_peers)) {
            CloseSocket(fd);
            peer->fd = -1;
            return false;
        }
    }

    for (const auto& current : peers_) {
        if (current &&
            current->fd >= 0 &&
            current->address == peer->address) {
            CloseSocket(fd);
            peer->fd = -1;
            return true;
        }
    }

    peers_.push_back(peer);
    /* Addresses we dialled become "tried" only once the handshake completes
       (NoteOutboundHandshake). An inbound peer's source port is ephemeral
       (often NAT-mapped), so it is never recorded here. */

    bool worker_added = false;

    try {
        peer_workers_.reserve(
            peer_workers_.size() + 1);
        peer_workers_.emplace_back();
        worker_added = true;

        auto completed =
            std::make_shared<std::atomic<bool>>(
                false);

        peer_workers_.back().completed =
            completed;
        peer_workers_.back().thread =
            std::thread(
                [this, peer, completed]() {
                    try {
                        PeerLoop(peer);
                    }
                    catch (const HashFailure& error) {
                        std::cerr << "P2P peer disconnected after hash failure: "
                                  << error.what() << '\n';
                        ClosePeer(peer);
                    }
                    catch (const std::exception& error) {
                        std::cerr << "P2P peer disconnected after worker failure: "
                                  << error.what() << '\n';
                        ClosePeer(peer);
                    }
                    catch (...) {
                        std::cerr << "P2P peer disconnected after unknown worker failure\n";
                        ClosePeer(peer);
                    }
                    completed->store(
                        true,
                        std::memory_order_release);
                });
    }
    catch (...) {
        if (worker_added) {
            peer_workers_.pop_back();
        }

        peers_.pop_back();
        CloseSocket(fd);
        peer->fd = -1;
        return false;
    }

    return true;
}

void P2PServer::ReapCompletedPeerWorkersLocked()
{
    for (auto it = peer_workers_.begin();
         it != peer_workers_.end();) {
        if (!it->completed ||
            !it->completed->load(
                std::memory_order_acquire)) {
            ++it;
            continue;
        }

        if (it->thread.joinable()) {
            it->thread.join();
        }

        it = peer_workers_.erase(it);
    }
}

void P2PServer::ClosePeer(
    const std::shared_ptr<Peer>& peer) noexcept
{
    if (!peer) return;
    const int fd = peer->fd.exchange(-1);
    if (fd >= 0) {
        ShutdownSocket(fd);
        CloseSocketFd(fd);
    }
    std::lock_guard<std::mutex> lock(peers_mutex_);
    peers_.erase(
        std::remove(peers_.begin(), peers_.end(), peer),
        peers_.end());
}

bool P2PServer::HasPeerEndpoint(
    const std::string& endpoint) const
{
    std::lock_guard<std::mutex> lock(
        peers_mutex_);

    return std::any_of(
        peers_.begin(),
        peers_.end(),
        [&](const std::shared_ptr<Peer>& peer) {
            return peer &&
                peer->fd >= 0 &&
                peer->address == endpoint;
        });
}

bool P2PServer::SendAll(
    int fd,
    const void* data,
    std::size_t size)
{
#ifdef __APPLE__
    const int no_sigpipe = 1;
    if (net::SetSockOpt(
            fd,
            SOL_SOCKET,
            SO_NOSIGPIPE,
            &no_sigpipe,
            sizeof(no_sigpipe)) != 0) {
        return false;
    }
    constexpr int send_flags = 0;
#else
    constexpr int send_flags = MSG_NOSIGNAL;
#endif

    const auto* bytes =
        static_cast<const std::uint8_t*>(data);

    while (size > 0) {

        const ssize_t sent =
            net::Send(
                fd,
                bytes,
                size,
                send_flags);

        if (sent < 0 && errno == EINTR) {
            continue;
        }

        if (sent <= 0) {
            return false;
        }

        bytes += sent;
        size -=
            static_cast<std::size_t>(sent);
    }

    return true;
}

bool P2PServer::ReceiveAll(
    int fd,
    void* data,
    std::size_t size,
    int initial_timeout_milliseconds,
    int progress_timeout_milliseconds,
    const std::chrono::steady_clock::time_point* absolute_deadline)
{
    auto* bytes =
        static_cast<std::uint8_t*>(data);

    bool made_progress = false;
    std::optional<std::chrono::steady_clock::time_point> progress_deadline;

    while (size > 0) {

        int timeout = -1;
        const auto now = std::chrono::steady_clock::now();
        const std::chrono::steady_clock::time_point* deadline = absolute_deadline;
        if (deadline == nullptr && progress_deadline.has_value()) {
            deadline = &*progress_deadline;
        }
        if (deadline != nullptr) {
            if (now >= *deadline) return false;
            timeout = static_cast<int>(std::min<std::int64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(*deadline-now).count(),
                std::numeric_limits<int>::max()));
            if (timeout == 0) timeout = 1;
        }
        else if (!made_progress) {
            timeout = initial_timeout_milliseconds;
        }

        pollfd descriptor{};
        descriptor.fd = fd;
        descriptor.events = POLLIN;
        int ready = -1;
        do {
            ready = PollReadable(descriptor,timeout);
        } while (ready < 0 && errno == EINTR);
        if (ready <= 0 || (descriptor.revents & (POLLERR|POLLHUP|POLLNVAL)) != 0) return false;

        const ssize_t received =
            net::Recv(
                fd,
                bytes,
                size,
                0);

        if (received < 0 && errno == EINTR) {
            continue;
        }

        if (received <= 0) {
            return false;
        }

        bytes += received;
        size -=
            static_cast<std::size_t>(received);
        if (!made_progress) {
            made_progress = true;
            if (absolute_deadline == nullptr) {
                progress_deadline = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(progress_timeout_milliseconds);
            }
        }
    }

    return true;
}

bool P2PServer::IsSelfConnection(
    const std::string& inbound_endpoint)
{
    std::string self_address;
    {
        std::lock_guard<std::mutex> lock(peers_mutex_);
        for (const auto& current : peers_) {
            if (current && !current->inbound && current->fd >= 0 &&
                !current->local_address.empty() &&
                current->local_address == inbound_endpoint) {
                self_address = current->address;
                current->self_link = true;
                ShutdownSocket(current->fd);
                break;
            }
        }
    }
    if (self_address.empty()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(persistent_mutex_);
        self_addresses_.push_back(self_address);
    }
    std::cout << "P2P: " << self_address
              << " is this node itself; not dialling it again\n";
    return true;
}

bool P2PServer::SendMessage(
    const std::shared_ptr<Peer>& peer,
    const std::string& command,
    const Bytes& payload,
    bool relay)
{
    if (!peer ||
        peer->fd < 0 ||
        command.size() > COMMAND_SIZE ||
        !IsP2PPayloadSizeAllowed(command, payload.size())) {
        return false;
    }

    std::array<std::uint8_t, P2P_MESSAGE_HEADER_SIZE> header{};

    WriteU32BE(
        header.data(),
        chain_.Params().network_magic);

    std::copy(
        command.begin(),
        command.end(),
        header.begin() + 4);

    WriteU32BE(
        header.data() + 16,
        static_cast<std::uint32_t>(
            payload.size()));

    std::unique_lock<std::timed_mutex> lock(
        peer->send_mutex,
        std::defer_lock);

    if (relay) {
        /* Never let one busy or dead peer hold up a relay to everyone
           else. A skipped peer catches up through its next tip poll. */
        if (!lock.try_lock_for(std::chrono::milliseconds(
                P2P_RELAY_LOCK_TIMEOUT_MILLISECONDS))) {
            return false;
        }
    }
    else {
        lock.lock();
    }

    const int fd = peer->fd;
    if (fd < 0) {
        return false;
    }

    /* SO_SNDTIMEO bounds every send(). A failed or partial frame leaves the
       stream unusable, so shut the link down; the peer thread then exits
       and the connection is re-dialled. */
    if (!SendAll(
            fd,
            header.data(),
            header.size()) ||
        (!payload.empty() &&
         !SendAll(
             fd,
             payload.data(),
             payload.size()))) {
        bool running = false;
        {
            std::lock_guard<std::mutex> lifecycle(lifecycle_mutex_);
            running = running_;
        }
        if (running && peer->hello_received) {
            std::cerr << "P2P peer " << peer->address
                      << ": send of '" << command
                      << "' failed or timed out; disconnecting\n";
        }
        ShutdownSocket(fd);
        return false;
    }

    return true;
}

bool P2PServer::ReceiveMessage(
    const std::shared_ptr<Peer>& peer,
    std::string& command,
    Bytes& payload,
    int idle_timeout_milliseconds,
    bool& idle)
{
    idle = false;
    if (!peer || peer->fd < 0) return false;
    const int fd = peer->fd;
    const bool awaiting_hello = !peer->hello_received;

    if (!awaiting_hello && idle_timeout_milliseconds > 0) {
        /* Wait for the next message in slices so the peer thread can run
           its tip poll and notice a dead link. The old code blocked here
           forever, so a silently dropped connection was never detected. */
        pollfd descriptor{};
        descriptor.fd = fd;
        descriptor.events = POLLIN;
        int ready = -1;
        do {
            ready = PollReadable(descriptor, idle_timeout_milliseconds);
        } while (ready < 0 && errno == EINTR);
        if (ready < 0) return false;
        if (ready == 0) {
            idle = true;
            return false;
        }
        if ((descriptor.revents & (POLLERR | POLLNVAL)) != 0) return false;
    }
    const auto handshake_deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(transport_limits_.handshake_timeout_milliseconds);
    const auto* absolute_deadline = awaiting_hello ? &handshake_deadline : nullptr;
    std::array<std::uint8_t, P2P_MESSAGE_HEADER_SIZE> header{};

    if (!ReceiveAll(
            fd,
            header.data(),
            header.size(),
            awaiting_hello ? transport_limits_.handshake_timeout_milliseconds
                           : (idle_timeout_milliseconds > 0
                                  ? transport_limits_.receive_progress_timeout_milliseconds
                                  : -1),
            transport_limits_.receive_progress_timeout_milliseconds,
            absolute_deadline)) {
        return false;
    }

    if (ReadU32BE(header.data()) !=
        chain_.Params().network_magic) {
        return false;
    }

    command.assign(
        reinterpret_cast<const char*>(
            header.data() + 4),
        strnlen(
            reinterpret_cast<const char*>(
                header.data() + 4),
            COMMAND_SIZE));

    const std::uint32_t size =
        ReadU32BE(
            header.data() + 16);

    if (size > P2P_MAX_MESSAGE_PAYLOAD_SIZE ||
        !IsP2PPayloadSizeAllowed(command, size)) {
        return false;
    }

    payload.resize(size);

    if (size != 0 &&
        !ReceiveAll(
            fd,
            payload.data(),
            size,
            transport_limits_.receive_progress_timeout_milliseconds,
            transport_limits_.receive_progress_timeout_milliseconds,
            absolute_deadline)) {
        return false;
    }

    peer->last_receive_ms = SteadyMilliseconds();
    return true;
}

bool P2PServer::SendHello(
    const std::shared_ptr<Peer>& peer)
{
    Bytes payload;

    {
        std::lock_guard<std::mutex> lock(
            chain_mutex_);

        payload = SerializeHello(chain_);
    }

    if (!SendMessage(
            peer,
            "hello",
            payload)) {
        return false;
    }

    peer->hello_sent = true;

    return true;
}

bool P2PServer::SendBlock(
    const std::shared_ptr<Peer>& peer,
    const Block& block)
{
    if (!peer) {
        return false;
    }

    const BlockHash hash = BlockHashOf(block);
    {
        std::lock_guard<std::mutex> lock(peer->relay_mutex);
        if (std::find(
                peer->announced_blocks.begin(),
                peer->announced_blocks.end(),
                hash) != peer->announced_blocks.end()) {
            return true;
        }
    }

    const Bytes payload =
        SerializeBlock(block);

    if (payload.size() >
        MAX_SERIALIZED_BLOCK_SIZE) {
        return false;
    }

    if (!SendMessage(
            peer,
            "block",
            payload,
            true)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(peer->relay_mutex);
    RememberBlockHash(peer->announced_blocks, hash);
    return true;
}

bool P2PServer::RequestInventory(
    const std::shared_ptr<Peer>& peer,
    const BlockHash& start_after)
{
    if (!peer ||
        peer->inventory_requested ||
        !peer->expected_blocks.empty()) {
        return false;
    }

    BlockLocatorRequest request;
    request.start_after = start_after;

    {
        std::lock_guard<std::mutex> lock(
            chain_mutex_);

        if (!BuildBlockLocator(
                chain_,
                request.locator)) {
            return false;
        }
    }

    Bytes payload;

    if (!SerializeBlockLocatorRequest(
            request,
            payload)) {
        return false;
    }

    peer->inventory_requested = true;
    peer->inventory_request = request;
    peer->request_started = std::chrono::steady_clock::now();
    peer->last_poll = peer->request_started;

    if (!SendMessage(
            peer,
            "getblocks",
            payload)) {
        peer->inventory_requested = false;
        peer->inventory_request = {};
        return false;
    }

    return true;
}

bool P2PServer::RequestNextBlockBatch(
    const std::shared_ptr<Peer>& peer)
{
    if (!peer ||
        !peer->expected_blocks.empty()) {
        return false;
    }

    std::vector<BlockHash> requested;

    {
        std::lock_guard<std::mutex> lock(
            chain_mutex_);

        while (peer->pending_inventory_offset <
                   peer->pending_inventory.size() &&
               requested.size() <
                   MAX_BLOCKS_PER_BATCH) {
            const BlockHash& hash =
                peer->pending_inventory[
                    peer->pending_inventory_offset++];

            if (!chain_.HasBlock(hash)) {
                requested.push_back(hash);
            }
        }
    }

    if (!requested.empty()) {
        Bytes payload;

        if (!SerializeHashRequest(
                requested,
                payload)) {
            return false;
        }

        peer->expected_blocks = requested;
        peer->sync_blocks = true;
        peer->request_started = std::chrono::steady_clock::now();

        if (!SendMessage(
                peer,
                "getdata",
                payload)) {
            peer->expected_blocks.clear();
            return false;
        }

        return true;
    }

    if (peer->pending_inventory_offset <
        peer->pending_inventory.size()) {
        return false;
    }

    const bool has_more =
        peer->pending_inventory_has_more;

    const bool made_progress =
        peer->pending_inventory_made_progress;

    BlockHash continuation{};

    if (!peer->pending_inventory.empty()) {
        continuation =
            peer->pending_inventory.back();
    }

    peer->pending_inventory.clear();
    peer->pending_inventory_offset = 0;
    peer->pending_inventory_has_more = false;
    peer->pending_inventory_made_progress = false;
    if (!has_more) {
        peer->sync_blocks = false;
        UpdateNoProgressCounter(
            true,
            peer->no_progress_rounds);
        /* Download finished: poll again right away so the peer can confirm
           there is nothing newer (that is what flips us to synced). */
        peer->last_poll = std::chrono::steady_clock::time_point{};
        return true;
    }

    if (!UpdateNoProgressCounter(
            made_progress,
            peer->no_progress_rounds)) {
        return false;
    }

    if (continuation == BlockHash{}) {
        return false;
    }

    return RequestInventory(
        peer,
        continuation);
}

bool P2PServer::SendInventory(
    const std::shared_ptr<Peer>& peer,
    const BlockLocatorRequest& request)
{
    BlockInventory inventory;

    {
        std::lock_guard<std::mutex> lock(
            chain_mutex_);

        if (!ValidateBlockLocatorRequest(
                request,
                chain_.Params().genesis_hash) ||
            !BuildBlockInventory(
                chain_,
                request,
                inventory)) {
            return false;
        }
    }

    Bytes payload;

    if (!SerializeBlockInventory(
            inventory,
            payload)) {
        return false;
    }

    peer->advertised_inventory =
        inventory.hashes;

    return SendMessage(
        peer,
        "inv",
        payload);
}

bool P2PServer::SendRequestedBlocks(
    const std::shared_ptr<Peer>& peer,
    const std::vector<BlockHash>& hashes)
{
    if (!peer || hashes.empty() ||
        hashes.size() > MAX_BLOCKS_PER_BATCH) {
        return false;
    }

    /* Headers-first and unsolicited tip announcements request blocks
       that were never placed in a compact inv. Serve any block we have. */
    std::vector<Block> batch;
    batch.reserve(hashes.size());

    std::size_t batch_size = 4;

    const auto send_batch = [&]() {
        Bytes payload;

        return !batch.empty() &&
            SerializeBlockBatch(
                batch,
                payload) &&
            SendMessage(
                peer,
                "blocks",
                payload);
    };

    for (const auto& hash : hashes) {
        Bytes serialized;

        if (!db_.GetBlock(
                hash,
                serialized) ||
            serialized.size() >
                MAX_SERIALIZED_BLOCK_SIZE) {
            return false;
        }

        if (!batch.empty() &&
            batch_size >
                P2P_MAX_BLOCK_BATCH_PAYLOAD_SIZE - 4 -
                    serialized.size()) {
            if (!send_batch()) {
                return false;
            }

            batch.clear();
            batch_size = 4;
        }

        Block block;

        if (!DeserializeBlock(
                serialized,
                block) ||
            BlockHashOf(block) != hash) {
            return false;
        }

        batch.push_back(
            std::move(block));

        batch_size += 4 + serialized.size();
    }

    if (!send_batch()) {
        return false;
    }

    for (const auto& hash : hashes) {
        const auto found =
            std::find(
                peer->advertised_inventory.begin(),
                peer->advertised_inventory.end(),
                hash);

        if (found !=
            peer->advertised_inventory.end()) {
            peer->advertised_inventory.erase(found);
        }
    }

    return true;
}

bool P2PServer::SendTransactionInventory(
    const std::shared_ptr<Peer>& peer,
    const TxId& txid)
{
    if (!peer) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(peer->relay_mutex);
        if (!RememberTxid(
                peer->sent_transaction_inventory,
                txid,
                MAX_OUTSTANDING_TRANSACTION_REQUESTS)) {
            return true;
        }
    }

    Bytes payload;
    if (!SerializeTransactionInventory({txid}, payload) ||
        !SendMessage(peer, "txinv", payload, true)) {
        return false;
    }
    return true;
}

bool P2PServer::SendRequestedTransactions(
    const std::shared_ptr<Peer>& peer,
    const std::vector<TxId>& txids)
{
    if (!peer || !mempool_) {
        return false;
    }

    for (const TxId& txid : txids) {
        MempoolEntry entry;
        if (!mempool_->Get(txid, entry)) {
            continue;
        }

        const Bytes serialized = SerializeTransaction(entry.transaction);
        if (serialized.empty() ||
            serialized.size() > MAX_RELAY_TRANSACTION_SIZE ||
            TransactionId(entry.transaction) != txid) {
            continue;
        }
        if (!SendMessage(peer, "tx", serialized)) {
            return false;
        }
    }
    return true;
}

bool P2PServer::HandleMessage(
    const std::shared_ptr<Peer>& peer,
    const std::string& command,
    const Bytes& payload)
{
    peer->any_message = true;
    /* Block transfer requests mark a peer as busy for eviction purposes; the
       30 s getheaders tip poll every synced peer sends does not. */
    if (command == "getblocks" || command == "getdata") {
        peer->last_request_ms = SteadyMilliseconds();
    }

    if (command == "hello") {

        std::uint32_t version = 0;
        std::uint32_t chain_id = 0;
        BlockHash genesis{};
        BlockHash tip{};
        std::uint64_t height = 0;

        if (!DeserializeHello(
                payload,
                version,
                chain_id,
                genesis,
                tip,
                height)) {
            return false;
        }

        if (version != PROTOCOL_VERSION) {
            return false;
        }

        BlockHash local_tip{};

        {
            std::lock_guard<std::mutex> lock(
                chain_mutex_);

            if (chain_id !=
                    chain_.Params().chain_id ||
                genesis !=
                chain_.Params().genesis_hash) {
                return false;
            }

            local_tip = chain_.Tip();
        }

        const bool first_hello = !peer->hello_received.exchange(true);
        peer->claimed_height = height;
        {
            std::uint64_t previous = best_advertised_height_.load();
            while (height > previous &&
                   !best_advertised_height_.compare_exchange_weak(previous, height)) {
            }
        }
        if (first_hello && !peer->inbound) {
            NoteOutboundHandshake(peer);
        }
        if (first_hello && peer->inbound) {
            QueueProbeBack(peer);
        }
        if (tip == local_tip) {
            peer->verified_height = height;
            peer->height_verified = true;
            peer->confirmed_ms = SteadyMilliseconds();
        }

        if (!peer->hello_sent) {

            if (!SendHello(peer)) {
                return false;
            }
        }

        if (tip != local_tip &&
            !peer->inventory_requested &&
            !peer->headers_requested &&
            peer->expected_blocks.empty() &&
            peer->pending_inventory.empty()) {
            if (!RequestHeaders(peer, BlockHash{})) {
                RequestInventory(peer, BlockHash{});
            }
        }

        SendAddresses(peer);

        /* Ask once for the peer's address book (v1.0.0+ answers `getaddr`). */
        if (!peer->getaddr_sent.exchange(true)) {
            if (!SendMessage(peer, "getaddr", Bytes{})) {
                return false;
            }
        }

        /* v1.0.3+: announce our software version once, right after the
           handshake. Older peers ignore the unknown message type. */
        if (!peer->subver_sent.exchange(true)) {
            const std::string subver = std::string("Q512:") + kVersion;
            const Bytes payload(subver.begin(), subver.end());
            if (!SendMessage(peer, "subver", payload)) {
                return false;
            }
        }

        return true;
    }

    if (command == "getheaders") {
        if (!peer->hello_received) {
            return false;
        }
        BlockLocatorRequest request;
        if (!DeserializeBlockLocatorRequest(payload, request)) {
            return false;
        }
        NoteLocatorHeight(peer, request);
        NoteBehindRequester(peer);
        return SendHeaders(peer, request);
    }

    if (command == "headers") {
        if (!peer->hello_received || !peer->headers_requested) {
            return false;
        }
        std::vector<BlockHeader> headers;
        bool has_more = false;
        if (!DeserializeHeaders(payload, headers, has_more)) {
            return false;
        }
        peer->headers_requested = false;
        std::uint64_t base_height = 0;
        bool base_known = false;
        std::uint64_t local_height = 0;
        {
            std::lock_guard<std::mutex> lock(chain_mutex_);
            local_height = chain_.Height();
            if (!headers.empty()) {
                if (chain_.GetIndexedBlockHeight(
                        headers.front().previous_block, base_height)) {
                    base_known = true;
                }
                else if (peer->last_header_hash != BlockHash{} &&
                         headers.front().previous_block ==
                             peer->last_header_hash) {
                    base_height = peer->last_header_height;
                    base_known = true;
                }
            }
        }
        if (base_known) {
            /* Checkpoints: headers must match any checkpoint they cover, and
               may not rewrite the active chain at or below the last
               checkpoint it has reached. Same penalty as other invalid
               headers: drop the peer. Cheap hashes only, before any PoW. */
            std::vector<BlockHash> header_hashes;
            header_hashes.reserve(headers.size());
            for (const auto& header : headers) {
                header_hashes.push_back(HashOfHeader(header));
            }
            std::lock_guard<std::mutex> lock(chain_mutex_);
            if (chain_.HeadersViolateCheckpoints(base_height, header_hashes)) {
                return false;
            }
        }
        std::vector<BlockHash> new_hashes;
        new_hashes.reserve(headers.size());
        for (std::size_t i = 0; i < headers.size(); ++i) {
            const auto& header = headers[i];
            if (i > 0 && header.previous_block != HashOfHeader(headers[i - 1])) {
                return false;
            }
            /* Node-wide cache: a header that already passed the RandomX check
               (from any peer, including before a disconnect) is not hashed
               again. Same accept/reject result as calling CheckProofOfWork. */
            const BlockHash header_hash = HashOfHeader(header);
            bool pow_known = false;
            if (base_known) {
                /* A header that is exactly a checkpoint block, or a block we
                   already validated and stored, has valid proof of work. */
                std::lock_guard<std::mutex> lock(chain_mutex_);
                const std::uint64_t height = base_height + i + 1;
                const Checkpoint* point = chain_.Checkpoints().At(height);
                pow_known = (point != nullptr && point->hash == header_hash) ||
                            chain_.HasBlock(header_hash);
            }
            if (pow_known) {
                verified_headers_.Remember(header_hash);
            }
            else if (!verified_headers_.Check(header_hash, header, &CheckProofOfWork)) {
                return false;
            }
            new_hashes.push_back(header_hash);
        }
        if (headers.empty() && !has_more) {
            /* The peer has nothing past our locator: it is at or below our
               tip. That is the "we are synced with this peer" signal. */
            const std::uint64_t claimed = peer->verified_height.load();
            if (!peer->height_verified || claimed > local_height) {
                peer->verified_height = local_height;
            }
            peer->height_verified = true;
            peer->confirmed_ms = SteadyMilliseconds();
            peer->sync_headers = false;
        }
        else if (base_known) {
            peer->sync_headers = true;
            /* Every header passed PoW and links to a block we know. */
            const std::uint64_t tip_height = base_height + headers.size();
            NoteVerifiedHeaderHeight(tip_height);
            peer->last_header_hash = new_hashes.back();
            peer->last_header_height = tip_height;
            peer->last_header_height_atomic = tip_height;
            if (!peer->height_verified ||
                tip_height > peer->verified_height.load()) {
                peer->verified_height = tip_height;
            }
            peer->height_verified = true;
        }
        peer->pending_inventory.insert(
            peer->pending_inventory.end(), new_hashes.begin(), new_hashes.end());
        if (has_more && !new_hashes.empty()) {
            return RequestHeaders(peer, new_hashes.back());
        }
        peer->headers_complete = true;
        if (!has_more) peer->sync_headers = false;
        if (peer->expected_blocks.empty()) {
            RequestNextBlockBatch(peer);
        }
        return true;
    }

    if (command == "getaddr") {
        if (!peer->hello_received) {
            return false;
        }
        return SendAddresses(peer);
    }

    if (command == "addr") {
        if (!peer->hello_received) {
            return false;
        }
        std::vector<NetworkEndpoint> advertised;
        if (!DeserializeAddressList(payload, advertised)) {
            return false;
        }
        if (!AcceptAddrMessage(peer)) {
            return true;   /* rate limited: ignore this message, keep the peer */
        }
        for (const auto& endpoint : advertised) {
            RememberGossipAddress(endpoint);
        }
        return true;
    }

    if (command == "getblocks") {

        if (!peer->hello_received) {
            return false;
        }

        BlockLocatorRequest request;

        if (!DeserializeBlockLocatorRequest(
                payload,
                request)) {
            return false;
        }

        NoteLocatorHeight(peer, request);
        return SendInventory(
            peer,
            request);
    }

    if (command == "inv") {

        if (!peer->hello_received ||
            !peer->inventory_requested) {
            return false;
        }

        BlockInventory inventory;

        if (!DeserializeBlockInventory(
                payload,
                inventory)) {
            return false;
        }

        const InventoryProgress progress =
            EvaluateInventoryProgress(
                peer->inventory_request,
                inventory,
                peer->last_remote_cursor);

        if (progress == InventoryProgress::Invalid) {
            return false;
        }

        peer->inventory_requested = false;

        if (progress == InventoryProgress::NoProgress) {
            if (!UpdateNoProgressCounter(
                    false,
                    peer->no_progress_rounds)) {
                return false;
            }
        }
        else if (progress == InventoryProgress::Progress) {
            peer->last_remote_cursor =
                inventory.hashes.back();
        }

        peer->inventory_request = {};
        peer->pending_inventory =
            std::move(inventory.hashes);
        peer->pending_inventory_offset = 0;
        peer->pending_inventory_has_more =
            inventory.has_more;
        peer->pending_inventory_made_progress = false;

        if (peer->pending_inventory.empty()) {
            return !peer->pending_inventory_has_more;
        }

        return RequestNextBlockBatch(peer);
    }

    if (command == "getdata") {

        if (!peer->hello_received) {
            return false;
        }

        std::vector<BlockHash> hashes;

        if (!DeserializeHashRequest(
                payload,
                hashes)) {
            return false;
        }

        return SendRequestedBlocks(
            peer,
            hashes);
    }

    if (command == "txinv") {
        if (!peer->hello_received || !mempool_) {
            return false;
        }

        std::vector<TxId> announced;
        if (!DeserializeTransactionInventory(payload, announced)) {
            return false;
        }

        std::vector<TxId> requests;
        for (const TxId& txid : announced) {
            bool new_announcement = false;
            {
                std::lock_guard<std::mutex> lock(peer->relay_mutex);
                new_announcement = RememberTxid(
                    peer->announced_transactions,
                    txid,
                    MAX_OUTSTANDING_TRANSACTION_REQUESTS);
            }
            if (!new_announcement || mempool_->Contains(txid)) {
                continue;
            }

            std::lock_guard<std::mutex> lock(peer->relay_mutex);
            if (peer->requested_transactions.size() >=
                    MAX_OUTSTANDING_TRANSACTION_REQUESTS ||
                !RememberTxid(
                    peer->requested_transactions,
                    txid,
                    MAX_OUTSTANDING_TRANSACTION_REQUESTS)) {
                continue;
            }
            requests.push_back(txid);
            if (requests.size() == MAX_TRANSACTION_REQUEST_ENTRIES) {
                break;
            }
        }

        if (requests.empty()) {
            return true;
        }

        Bytes request_payload;
        return SerializeTransactionRequest(requests, request_payload) &&
            SendMessage(peer, "gettx", request_payload);
    }

    if (command == "gettx") {
        if (!peer->hello_received || !mempool_) {
            return false;
        }

        std::vector<TxId> requested;
        if (!DeserializeTransactionRequest(payload, requested)) {
            return false;
        }
        return SendRequestedTransactions(peer, requested);
    }

    if (command == "tx") {
        if (!peer->hello_received || !mempool_ ||
            payload.empty() ||
            payload.size() > MAX_RELAY_TRANSACTION_SIZE) {
            return false;
        }

        Transaction transaction;
        std::size_t offset = 0;
        if (!DeserializeTransaction(payload, offset, transaction) ||
            offset != payload.size() ||
            SerializeTransaction(transaction) != payload) {
            return false;
        }

        const TxId txid = TransactionId(transaction);
        bool requested = false;
        {
            std::lock_guard<std::mutex> lock(peer->relay_mutex);
            const auto found = std::find(
                peer->requested_transactions.begin(),
                peer->requested_transactions.end(),
                txid);
            if (found != peer->requested_transactions.end()) {
                peer->requested_transactions.erase(found);
                requested = true;
            }
        }

        if (!requested) {
            return false;
        }

        transaction_admission_attempts_.fetch_add(1, std::memory_order_relaxed);
        const MempoolAdmissionResult result = mempool_->Admit(
            transaction, chain_, chain_mutex_);
        if (result == MempoolAdmissionResult::Accepted) {
            BroadcastTransactionExcept(transaction, peer);
        }
        return result == MempoolAdmissionResult::Accepted ||
            result == MempoolAdmissionResult::Duplicate;
    }

    if (command == "blocks") {

        if (!peer->hello_received ||
            peer->expected_blocks.empty()) {
            return false;
        }

        std::vector<Block> blocks;

        if (!DeserializeBlockBatch(
                payload,
                blocks) ||
            blocks.size() >
                peer->expected_blocks.size()) {
            return false;
        }

        for (std::size_t i = 0;
             i < blocks.size();
             ++i) {
            if (BlockHashOf(blocks[i]) !=
                peer->expected_blocks[i]) {
                return false;
            }

            BlockProcessingResult result;
            bool became_tip = false;
            std::uint64_t progress_height = 0;

            {
                std::lock_guard<std::mutex> lock(
                    chain_mutex_);

                if (!handler_) {
                    return false;
                }

                result = handler_(blocks[i]);
                became_tip = chain_.Tip() == BlockHashOf(blocks[i]);
                progress_height = chain_.Height();
            }

            if (result ==
                BlockProcessingResult::Accepted) {
                LogBlockProgress(progress_height);
                peer->last_block_ms = SteadyMilliseconds();
                peer->pending_inventory_made_progress = true;
                peer->request_started = std::chrono::steady_clock::now();
                NotePeerHeight(peer, BlockHashOf(blocks[i]));
                if (became_tip) {
                    BroadcastBlockExcept(
                        blocks[i],
                        peer);
                }
                ProcessOrphans(BlockHashOf(blocks[i]));
            }
            else if (result ==
                     BlockProcessingResult::UnknownParent) {
                StoreOrphan(blocks[i]);
                /* This batch cannot connect. The old code returned with
                   expected_blocks still set, which made every later
                   RequestHeaders/RequestInventory/RequestNextBlockBatch
                   refuse: the peer stayed connected but never synced
                   again. Drop the batch and restart from a fresh locator. */
                peer->expected_blocks.clear();
                peer->pending_inventory.clear();
                peer->pending_inventory_offset = 0;
                peer->pending_inventory_has_more = false;
                peer->pending_inventory_made_progress = false;
                peer->last_header_hash = BlockHash{};
                if (!peer->headers_requested &&
                    !peer->inventory_requested) {
                    if (!RequestHeaders(peer, BlockHash{})) {
                        RequestInventory(peer, BlockHash{});
                    }
                }
                return true;
            }
            else if (result !=
                     BlockProcessingResult::AlreadyKnown) {
                return false;
            }
        }

        peer->expected_blocks.erase(
            peer->expected_blocks.begin(),
            peer->expected_blocks.begin() +
                static_cast<std::ptrdiff_t>(
                    blocks.size()));

        if (!peer->expected_blocks.empty()) {
            return true;
        }

        return RequestNextBlockBatch(peer);
    }

    if (command == "block") {

        if (!peer->hello_received) {
            return false;
        }

        Block block;

        if (payload.empty() ||
            payload.size() >
                MAX_SERIALIZED_BLOCK_SIZE ||
            !DeserializeBlock(
                payload,
                block)) {
            return false;
        }

        BlockProcessingResult result;
        bool became_tip = false;
        std::uint64_t progress_height = 0;

        {
            std::lock_guard<std::mutex> lock(
                chain_mutex_);

            if (!handler_) {
                return false;
            }

            result = handler_(block);
            became_tip = chain_.Tip() == BlockHashOf(block);
            progress_height = chain_.Height();
        }

        if (result ==
            BlockProcessingResult::Accepted ||
            result ==
            BlockProcessingResult::AlreadyKnown) {
            NotePeerHeight(peer, BlockHashOf(block));
        }

        if (result ==
            BlockProcessingResult::Accepted) {
            LogBlockProgress(progress_height);
            peer->last_block_ms = SteadyMilliseconds();
            if (became_tip) {
                BroadcastBlockExcept(
                    block,
                    peer);
            }
            ProcessOrphans(BlockHashOf(block));
            return true;
        }

        if (result ==
            BlockProcessingResult::UnknownParent) {
            StoreOrphan(block);
            if (!peer->headers_requested &&
                !peer->inventory_requested) {
                if (!RequestHeaders(peer, BlockHash{})) {
                    RequestInventory(peer, BlockHash{});
                }
            }
            return true;
        }

        return result ==
            BlockProcessingResult::AlreadyKnown;
    }

    if (command == "subver") {
        /* Optional (v1.0.3+). Only after the handshake, only once, and only
           a well-formed printable string is stored. Anything else is ignored
           and the peer stays connected. */
        if (!peer->hello_received) {
            return true;
        }
        const std::string text(payload.begin(), payload.end());
        if (!IsValidSubver(text)) {
            return true;
        }
        std::lock_guard<std::mutex> lock(peer->subver_mutex);
        if (peer->subver.empty()) {
            peer->subver = text;
        }
        return true;
    }

    return true;
}

bool IsValidSubver(std::string_view text) noexcept
{
    if (text.empty() || text.size() > SUBVER_MAX_LENGTH) {
        return false;
    }
    for (const unsigned char c : text) {
        if (c < 0x20 || c > 0x7e) {
            return false;
        }
    }
    return true;
}

void P2PServer::PeerLoop(
    std::shared_ptr<Peer> peer)
{
    if (!SendHello(peer)) {
        NoteOutboundEarlyDrop(peer);
        ClosePeer(peer);
        return;
    }

    while (true) {

        {
            std::lock_guard<std::mutex> lock(
                lifecycle_mutex_);

            if (!running_) {
                break;
            }
        }

        std::string command;
        Bytes payload;
        bool idle = false;

        if (!ReceiveMessage(
                peer,
                command,
                payload,
                1000,
                idle)) {
            if (idle && PeerHousekeeping(peer)) {
                continue;
            }
            if (!idle && !peer->inbound && peer->hello_received) {
                bool running = false;
                {
                    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
                    running = running_;
                }
                if (running) {
                    std::cout << "P2P peer " << peer->address
                              << ": connection lost; it will be re-dialled\n";
                }
            }
            break;
        }

        if (!HandleMessage(
                peer,
                command,
                payload)) {
            break;
        }

        /* A busy link (e.g. a chatty peer) still needs the checks. */
        if (!PeerHousekeeping(peer)) {
            break;
        }
    }

    NoteOutboundEarlyDrop(peer);
    ClosePeer(peer);
}

void P2PServer::NoteOutboundEarlyDrop(
    const std::shared_ptr<Peer>& peer)
{
    if (!peer || peer->inbound || peer->hello_received || peer->any_message ||
        peer->self_link) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (!running_) {
            return;
        }
    }
    unsigned failures = 0;
    std::int64_t delay = 0;
    {
        std::lock_guard<std::mutex> lock(reconnect_mutex_);
        auto& state = reconnect_[peer->address];
        failures = ++state.failures;
        delay = transport_limits_.reconnect_backoff_initial_milliseconds;
        for (unsigned i = 1; i < failures && delay < transport_limits_.reconnect_backoff_max_milliseconds; ++i) {
            delay *= 2;
        }
        delay = std::min<std::int64_t>(delay, transport_limits_.reconnect_backoff_max_milliseconds);
        state.next_ms = SteadyMilliseconds() + delay;
    }
    std::cout << "P2P: " << peer->address
              << " dropped us before the handshake (it may be full); retrying in "
              << (delay + 999) / 1000 << " s";
    if (failures > 1) {
        std::cout << " (attempt " << failures << ")";
    }
    std::cout << '\n';
}

void P2PServer::NoteOutboundHandshake(
    const std::shared_ptr<Peer>& peer)
{
    {
        std::lock_guard<std::mutex> lock(reconnect_mutex_);
        reconnect_.erase(peer->address);
    }
    std::cout << "connected to " << peer->address
              << " (handshake done, peer height " << peer->claimed_height.load() << ")\n";
    /* Outbound link that completed the handshake: a "tried" address. */
    NetworkEndpoint dialled{};
    if (ParseEndpoint(peer->address, dialled) && AddressAllowedForGossip(dialled)) {
        RememberAddress(dialled);
    }
}

bool P2PServer::ReconnectAllowed(
    const std::string& endpoint) const
{
    std::lock_guard<std::mutex> lock(reconnect_mutex_);
    const auto found = reconnect_.find(endpoint);
    return found == reconnect_.end() || SteadyMilliseconds() >= found->second.next_ms;
}

std::int64_t P2PServer::GetReconnectDelayMilliseconds(
    const NetworkEndpoint& endpoint) const
{
    std::lock_guard<std::mutex> lock(reconnect_mutex_);
    const auto found = reconnect_.find(RenderEndpoint(endpoint));
    if (found == reconnect_.end()) return 0;
    return std::max<std::int64_t>(0, found->second.next_ms - SteadyMilliseconds());
}

void P2PServer::LogRateLimited(
    RateLimitedLog& log,
    const std::string& message)
{
    std::lock_guard<std::mutex> lock(log_mutex_);
    const std::int64_t now = SteadyMilliseconds();
    if (log.last_ms != 0 && now - log.last_ms < transport_limits_.log_rate_limit_milliseconds) {
        ++log.suppressed;
        return;
    }
    std::cout << message;
    if (log.suppressed != 0) {
        std::cout << " [" << log.suppressed << " similar in the last "
                  << (now - log.last_ms) / 1000 << " s]";
    }
    std::cout << '\n';
    log.last_ms = now;
    log.suppressed = 0;
}

std::uint64_t P2PServer::GetInboundRejectCount() const noexcept
{
    return inbound_rejects_.load();
}

std::uint64_t P2PServer::GetInboundEvictionCount() const noexcept
{
    return inbound_evictions_.load();
}

P2PTransportLimits MakeTransportLimits(
    std::size_t max_inbound,
    std::size_t max_per_source)
{
    P2PTransportLimits limits;
    limits.max_inbound_peers = std::max<std::size_t>(1, max_inbound);
    limits.max_inbound_per_source =
        std::max<std::size_t>(1, std::min(max_per_source, limits.max_inbound_peers));
    limits.max_active_peers = limits.max_inbound_peers + limits.max_outbound_peers + 4;
    return limits;
}

long SelectInboundEvictionVictim(
    const std::vector<InboundEvictionCandidate>& candidates,
    std::int64_t now_ms,
    const P2PTransportLimits& limits)
{
    const std::size_t n = candidates.size();
    std::vector<bool> protect(n, false);

    /* Recently connected, or still syncing from us: keep. */
    for (std::size_t i = 0; i < n; ++i) {
        const auto& c = candidates[i];
        if (now_ms - c.connected_ms < limits.eviction_active_grace_milliseconds) protect[i] = true;
        if (!c.synced && now_ms - c.last_request_ms < limits.eviction_active_grace_milliseconds) protect[i] = true;
    }

    /* The longest-connected handshaken peers. */
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < n; ++i) if (candidates[i].handshaken) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return candidates[a].connected_ms < candidates[b].connected_ms;
    });
    for (std::size_t k = 0; k < order.size() && k < limits.eviction_protect_longest; ++k) protect[order[k]] = true;

    /* The peers that most recently gave us a new block. */
    order.clear();
    for (std::size_t i = 0; i < n; ++i) if (candidates[i].last_block_ms > 0) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return candidates[a].last_block_ms > candidates[b].last_block_ms;
    });
    for (std::size_t k = 0; k < order.size() && k < limits.eviction_protect_best; ++k) protect[order[k]] = true;

    std::map<std::string, std::size_t> group;
    for (const auto& c : candidates) ++group[c.source];

    long best = -1;
    auto worse = [&](std::size_t a, std::size_t b) {   /* true if a should go before b */
        const auto& x = candidates[a];
        const auto& y = candidates[b];
        const std::size_t gx = group[x.source], gy = group[y.source];
        if ((gx > 1) != (gy > 1)) return gx > 1;
        if (gx != gy) return gx > gy;
        const bool ix = x.synced;
        const bool iy = y.synced;
        if (ix != iy) return ix;
        if (x.last_request_ms != y.last_request_ms) return x.last_request_ms < y.last_request_ms;
        return x.connected_ms > y.connected_ms;
    };
    for (std::size_t i = 0; i < n; ++i) {
        if (protect[i]) continue;
        if (best < 0 || worse(i, static_cast<std::size_t>(best))) best = static_cast<long>(i);
    }
    return best < 0 ? -1 : static_cast<long>(candidates[static_cast<std::size_t>(best)].id);
}

void P2PServer::BroadcastBlock(
    const Block& block)
{
    BroadcastBlockExcept(
        block,
        nullptr);
}

void P2PServer::BroadcastBlockExcept(
    const Block& block,
    const std::shared_ptr<Peer>& excluded_peer)
{
    std::vector<std::shared_ptr<Peer>> targets;
    {
        std::lock_guard<std::mutex> lock(peers_mutex_);
        targets.reserve(peers_.size());
        for (const auto& peer : peers_) {
            if (!peer ||
                peer == excluded_peer ||
                peer->fd < 0 ||
                !peer->hello_received) {
                continue;
            }
            targets.push_back(peer);
        }
    }
    for (const auto& peer : targets) {
        SendBlock(peer, block);
    }
}

void P2PServer::BroadcastTransaction(
    const Transaction& transaction)
{
    BroadcastTransactionExcept(transaction, nullptr);
}

void P2PServer::BroadcastTransactionExcept(
    const Transaction& transaction,
    const std::shared_ptr<Peer>& excluded_peer)
{
    const Bytes serialized = SerializeTransaction(transaction);
    if (serialized.empty() ||
        serialized.size() > MAX_RELAY_TRANSACTION_SIZE) {
        return;
    }
    const TxId txid = TransactionId(transaction);

    std::vector<std::shared_ptr<Peer>> targets;
    {
        std::lock_guard<std::mutex> lock(peers_mutex_);
        for (const auto& peer : peers_) {
            if (!peer || peer == excluded_peer || peer->fd < 0 ||
                !peer->hello_received) {
                continue;
            }
            targets.push_back(peer);
        }
    }
    /* Send outside peers_mutex_: a blocked send must never freeze the peer
       table (RPC getpeerinfo, accept, broadcast all need it). */
    for (const auto& peer : targets) {
        SendTransactionInventory(peer, txid);
    }
}

std::vector<std::string>
P2PServer::GetPeerAddresses() const
{
    std::lock_guard<std::mutex> lock(
        peers_mutex_);

    std::vector<std::string> result;

    for (const auto& peer : peers_) {

        if (peer &&
            peer->fd >= 0) {

            result.push_back(
                peer->address);
        }
    }

    return result;
}

std::size_t
P2PServer::GetOwnedPeerWorkerCount() const
{
    std::lock_guard<std::mutex> lock(
        workers_mutex_);

    return peer_workers_.size();
}

std::size_t
P2PServer::GetActivePeerWorkerCount() const
{
    std::lock_guard<std::mutex> lock(workers_mutex_);
    return static_cast<std::size_t>(std::count_if(
        peer_workers_.begin(),peer_workers_.end(),[](const PeerWorker& worker){
            return worker.completed && !worker.completed->load(std::memory_order_acquire);
        }));
}

std::size_t P2PServer::GetTransactionAdmissionAttemptCount() const noexcept
{
    return transaction_admission_attempts_.load(std::memory_order_relaxed);
}

namespace {

bool ContainsEndpoint(const std::vector<NetworkEndpoint>& list, const NetworkEndpoint& e)
{
    return std::find(list.begin(), list.end(), e) != list.end();
}

void PushBounded(std::vector<NetworkEndpoint>& list, const NetworkEndpoint& e)
{
    if (ContainsEndpoint(list, e)) return;
    if (list.size() >= P2P_MAX_KNOWN_ADDRESSES) {
        list.erase(list.begin());
    }
    list.push_back(e);
}

} // namespace

bool P2PServer::AddressAllowedForGossip(const NetworkEndpoint& endpoint) const
{
    if (endpoint.port == 0) return false;
    if (transport_limits_.allow_private_peer_addresses) {
        /* Test hook: any IP literal (loopback included), never a hostname. */
        const AddressClass c = ClassifyAddress(endpoint);
        return c != AddressClass::Hostname && c != AddressClass::BadPort;
    }
    return IsPublicPeerAddress(endpoint);
}

/* "tried": addresses we reached with a completed handshake, or that the
   operator configured (persistent peers / seeds). Caller holds address_mutex_. */
void P2PServer::RememberAddressLocked(const NetworkEndpoint& endpoint)
{
    if (endpoint.host.empty() || endpoint.port == 0) {
        return;
    }
    PushBounded(known_addresses_, endpoint);
    const auto it = std::find(new_addresses_.begin(), new_addresses_.end(), endpoint);
    if (it != new_addresses_.end()) new_addresses_.erase(it);
}

void P2PServer::RememberAddress(const NetworkEndpoint& endpoint)
{
    std::lock_guard<std::mutex> lock(address_mutex_);
    RememberAddressLocked(endpoint);
}

bool P2PServer::HasInboundPeerFromHost(const std::string& host) const
{
    std::lock_guard<std::mutex> lock(peers_mutex_);
    for (const auto& peer : peers_) {
        if (peer && peer->fd >= 0 && peer->inbound && peer->source_address == host) {
            return true;
        }
    }
    return false;
}

bool P2PServer::AcceptAddrMessage(const std::shared_ptr<Peer>& peer)
{
    /* At most one `addr` message per peer per 10 s. Extra ones are ignored
       (the peer is kept: a burst can be a harmless duplicate). */
    const std::int64_t now = SteadyMilliseconds();
    if (peer->last_addr_message_ms != 0 &&
        now - peer->last_addr_message_ms < P2P_ADDR_MESSAGE_MIN_INTERVAL_MILLISECONDS) {
        return false;
    }
    peer->last_addr_message_ms = now;
    return true;
}

/* "new": gossip candidates from `addr`. Never re-advertised. */
void P2PServer::RememberGossipAddress(const NetworkEndpoint& endpoint)
{
    if (!AddressAllowedForGossip(endpoint)) return;
    std::lock_guard<std::mutex> lock(address_mutex_);
    if (ContainsEndpoint(known_addresses_, endpoint)) return;
    PushBounded(new_addresses_, endpoint);
}

std::vector<NetworkEndpoint> P2PServer::GetKnownAddresses() const
{
    std::lock_guard<std::mutex> lock(address_mutex_);
    /* Dial candidates: tried first, then gossip "new". */
    std::vector<NetworkEndpoint> all = known_addresses_;
    all.insert(all.end(), new_addresses_.begin(), new_addresses_.end());
    return all;
}

std::vector<NetworkEndpoint> P2PServer::GetTriedAddresses() const
{
    std::lock_guard<std::mutex> lock(address_mutex_);
    return known_addresses_;
}

std::vector<NetworkEndpoint> P2PServer::GetNewAddresses() const
{
    std::lock_guard<std::mutex> lock(address_mutex_);
    return new_addresses_;
}

std::size_t P2PServer::GetOutboundPeerCount() const
{
    std::lock_guard<std::mutex> lock(peers_mutex_);
    std::size_t count = 0;
    for (const auto& peer : peers_) {
        if (peer && peer->fd >= 0 && !peer->inbound) {
            ++count;
        }
    }
    return count;
}

bool P2PServer::RequestHeaders(
    const std::shared_ptr<Peer>& peer,
    const BlockHash& start_after)
{
    if (!peer ||
        peer->headers_requested ||
        !peer->expected_blocks.empty()) {
        return false;
    }
    BlockLocatorRequest request;
    request.start_after = start_after;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        if (!BuildBlockLocator(chain_, request.locator)) {
            return false;
        }
    }
    Bytes payload;
    if (!SerializeBlockLocatorRequest(request, payload)) {
        return false;
    }
    peer->headers_requested = true;
    if (start_after == BlockHash{}) {
        BeginHeaderPhase();
    }
    peer->request_started = std::chrono::steady_clock::now();
    peer->last_poll = peer->request_started;
    if (!SendMessage(peer, "getheaders", payload)) {
        peer->headers_requested = false;
        return false;
    }
    return true;
}

bool P2PServer::SendHeaders(
    const std::shared_ptr<Peer>& peer,
    const BlockLocatorRequest& request)
{
    BlockInventory inventory;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        if (!ValidateBlockLocatorRequest(
                request, chain_.Params().genesis_hash) ||
            !BuildBlockInventory(chain_, request, inventory)) {
            return false;
        }
    }
    std::vector<BlockHeader> headers;
    headers.reserve(inventory.hashes.size());
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        for (const auto& hash : inventory.hashes) {
            BlockHeader header{};
            if (!chain_.GetBlockHeader(hash, header)) {
                return false;
            }
            headers.push_back(header);
            if (headers.size() >= MAX_HEADERS_PER_MESSAGE) {
                inventory.has_more = true;
                break;
            }
        }
    }
    Bytes payload;
    if (!SerializeHeaders(headers, inventory.has_more, payload)) {
        return false;
    }
    peer->advertised_inventory.clear();
    peer->advertised_inventory.reserve(headers.size());
    for (const auto& header : headers) {
        peer->advertised_inventory.push_back(HashOfHeader(header));
    }
    return SendMessage(peer, "headers", payload);
}

bool P2PServer::SendAddresses(const std::shared_ptr<Peer>& peer)
{
    if (!peer) {
        return false;
    }
    /* Only "tried" addresses (handshake completed with them, or configured),
       only public IP literals, at most 4 chosen at random. "new" gossip
       candidates are never re-advertised. */
    std::vector<NetworkEndpoint> pool;
    {
        std::lock_guard<std::mutex> lock(address_mutex_);
        for (const auto& endpoint : known_addresses_) {
            if (AddressAllowedForGossip(endpoint)) pool.push_back(endpoint);
        }
    }
    static thread_local std::mt19937 rng{std::random_device{}()};
    std::shuffle(pool.begin(), pool.end(), rng);
    if (pool.size() > P2P_MAX_ADVERTISED_ADDRESSES) {
        pool.resize(P2P_MAX_ADVERTISED_ADDRESSES);
    }
    Bytes payload;
    if (!SerializeAddressList(pool, payload)) {
        return pool.empty();
    }
    return SendMessage(peer, "addr", payload);
}

void P2PServer::StoreOrphan(const Block& block)
{
    const BlockHash hash = BlockHashOf(block);
    std::lock_guard<std::mutex> lock(orphan_mutex_);
    if (orphans_.count(hash) != 0) {
        return;
    }
    if (orphans_.size() >= P2P_MAX_ORPHAN_BLOCKS) {
        orphans_.erase(orphans_.begin());
    }
    orphans_.emplace(hash, block);
}

void P2PServer::ProcessOrphans(const BlockHash& parent)
{
    std::vector<Block> retry;
    {
        std::lock_guard<std::mutex> lock(orphan_mutex_);
        for (auto it = orphans_.begin(); it != orphans_.end();) {
            if (it->second.header.previous_block == parent) {
                retry.push_back(it->second);
                it = orphans_.erase(it);
            }
            else {
                ++it;
            }
        }
    }
    for (const auto& block : retry) {
        BlockProcessingResult result;
        bool became_tip = false;
        {
            std::lock_guard<std::mutex> lock(chain_mutex_);
            if (!handler_) {
                return;
            }
            result = handler_(block);
            became_tip = chain_.Tip() == BlockHashOf(block);
        }
        if (result == BlockProcessingResult::Accepted) {
            if (became_tip) {
                BroadcastBlock(block);
            }
            ProcessOrphans(BlockHashOf(block));
        }
        else if (result == BlockProcessingResult::UnknownParent) {
            StoreOrphan(block);
        }
    }
}

void P2PServer::NoteLocatorHeight(
    const std::shared_ptr<Peer>& peer,
    const BlockLocatorRequest& request)
{
    /* Only feeds the inbound eviction policy ("is this peer synced?");
       never the mining gate or tip following. */
    std::uint64_t best = 0;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        std::uint64_t height = 0;
        if (chain_.GetIndexedBlockHeight(request.start_after, height)) best = height;
        if (!request.locator.empty() &&
            chain_.GetIndexedBlockHeight(request.locator.front(), height)) {
            best = std::max(best, height);
        }
    }
    if (best > peer->locator_height.load()) peer->locator_height = best;
}

void P2PServer::NoteBehindRequester(const std::shared_ptr<Peer>& peer)
{
    /* Eviction accounting: a peer that asks us for headers/blocks past a point
       more than one block below our tip is still syncing from us, so its
       request refreshes the "still syncing" grace. A synced peer's 30 s tip
       poll does not (locator at our tip). */
    std::uint64_t local_height = 0;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        local_height = chain_.Height();
    }
    if (peer->locator_height.load() + 1 < local_height) {
        peer->last_request_ms = SteadyMilliseconds();
    }
}

bool P2PServer::PeerIsBehindUs(const std::shared_ptr<Peer>& peer) const
{
    std::uint64_t local_height = 0;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        local_height = chain_.Height();
    }
    const std::uint64_t known = std::max<std::uint64_t>(
        peer->locator_height.load(),
        peer->hello_received ? peer->claimed_height.load() : 0);
    return known + 1 < local_height;
}

void P2PServer::NotePeerHeight(
    const std::shared_ptr<Peer>& peer,
    const BlockHash& hash)
{
    std::uint64_t height = 0;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        if (!chain_.GetIndexedBlockHeight(hash, height)) {
            return;
        }
    }
    if (!peer->height_verified || height > peer->verified_height.load()) {
        peer->verified_height = height;
    }
    peer->height_verified = true;
}

bool P2PServer::PeerHousekeeping(
    const std::shared_ptr<Peer>& peer)
{
    if (!peer || peer->fd < 0) {
        return false;
    }
    if (!peer->hello_received) {
        return true;
    }

    const auto now = std::chrono::steady_clock::now();
    const auto since = [&](std::chrono::steady_clock::time_point then) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            now - then).count();
    };

    const std::int64_t silent_ms =
        SteadyMilliseconds() - peer->last_receive_ms.load();
    if (silent_ms > transport_limits_.peer_silence_timeout_milliseconds) {
        std::cout << "P2P peer " << peer->address << ": nothing received for "
                  << silent_ms / 1000
                  << " s despite tip polls; link is dead, disconnecting\n";
        return false;
    }

    const bool outstanding = RequestOutstanding(
        peer->headers_requested,
        peer->inventory_requested,
        !peer->expected_blocks.empty());

    /* A tip poll (getheaders) is tiny and answered at once; block
       downloads may legitimately take longer on a slow link. */
    const bool only_headers = peer->headers_requested &&
        !peer->inventory_requested && peer->expected_blocks.empty();
    std::int64_t stall_limit = only_headers
        ? std::min<std::int64_t>(
              transport_limits_.request_stall_timeout_milliseconds,
              std::max<std::int64_t>(
                  1000, transport_limits_.tip_poll_interval_milliseconds * 2 / 3))
        : transport_limits_.request_stall_timeout_milliseconds;
    if (only_headers && PeerIsBehindUs(peer)) {
        /* A peer that is still catching up (more than one block behind us) may
           be busy verifying; give it the full request timeout. */
        stall_limit = transport_limits_.request_stall_timeout_milliseconds;
    }

    if (outstanding &&
        since(peer->request_started) > stall_limit) {
        std::cout << "P2P peer " << peer->address
                  << ": sync request unanswered for "
                  << since(peer->request_started) / 1000
                  << " s; disconnecting (stalled peer)\n";
        return false;
    }

    if (peer->height_verified) {
        std::uint64_t local_height = 0;
        {
            std::lock_guard<std::mutex> lock(chain_mutex_);
            local_height = chain_.Height();
        }
        const std::uint64_t peer_height = peer->verified_height.load();
        if (peer_height > local_height) {
            if (!peer->behind_tracking ||
                local_height > peer->behind_progress_height) {
                peer->behind_tracking = true;
                peer->behind_since = now;
                peer->behind_progress_height = local_height;
            }
            else if (since(peer->behind_since) >
                     transport_limits_.behind_rotate_milliseconds) {
                std::cout << "P2P peer " << peer->address
                          << ": has height " << peer_height
                          << " but we stayed at " << local_height << " for "
                          << since(peer->behind_since) / 1000
                          << " s; dropping it so the link is rebuilt\n";
                return false;
            }
        }
        else {
            peer->behind_tracking = false;
        }
    }

    if (!outstanding &&
        !peer->pending_inventory.empty() &&
        peer->pending_inventory_offset < peer->pending_inventory.size()) {
        /* Leftover inventory with nothing in flight: keep downloading. */
        return RequestNextBlockBatch(peer) || peer->fd >= 0;
    }

    if (!outstanding &&
        since(peer->last_poll) >=
            transport_limits_.tip_poll_interval_milliseconds) {
        /* Tip poll: "anything past my tip?" v1.0.0 peers answer this, so it
           both follows the tip when a relay was missed and proves the link
           is alive. */
        peer->pending_inventory.clear();
        peer->pending_inventory_offset = 0;
        peer->pending_inventory_has_more = false;
        peer->last_header_hash = BlockHash{};
        if (!RequestHeaders(peer, BlockHash{})) {
            return false;
        }
    }

    return true;
}

std::vector<P2PPeerInfo> P2PServer::GetPeerInfo() const
{
    std::vector<P2PPeerInfo> result;
    const std::int64_t now_ms = SteadyMilliseconds();
    std::lock_guard<std::mutex> lock(peers_mutex_);
    for (const auto& peer : peers_) {
        if (!peer || peer->fd < 0) {
            continue;
        }
        P2PPeerInfo info;
        info.address = peer->address;
        info.inbound = peer->inbound;
        info.handshaken = peer->hello_received;
        info.claimed_height = peer->claimed_height;
        info.verified_height = peer->height_verified ? peer->verified_height.load() : 0;
        info.last_receive_seconds = (now_ms - peer->last_receive_ms.load()) / 1000;
        info.headers_verified = peer->last_header_height_atomic.load();
        info.sync_stage = peer->sync_blocks.load() ? "blocks"
            : peer->sync_headers.load() ? "headers" : "idle";
        {
            std::lock_guard<std::mutex> lock(peer->subver_mutex);
            info.subver = peer->subver;
        }
        result.push_back(std::move(info));
    }
    return result;
}

P2PSyncStatus P2PServer::GetSyncStatus()
{
    P2PSyncStatus status;
    bool recent_confirm = false;
    const std::int64_t now_ms = SteadyMilliseconds();
    /* A live link re-confirms every tip-poll interval plus a round trip. */
    const std::int64_t poll_ms = transport_limits_.tip_poll_interval_milliseconds;
    const std::int64_t confirm_window =
        poll_ms + std::min<std::int64_t>(10'000, poll_ms / 2);
    std::int64_t newest_confirm = 0;
    {
        std::lock_guard<std::mutex> lock(peers_mutex_);
        for (const auto& peer : peers_) {
            if (!peer || peer->fd < 0 || !peer->hello_received) {
                continue;
            }
            ++status.peers;
            if (peer->height_verified) {
                const std::uint64_t height = peer->verified_height.load();
                if (!status.have_peer_height || height > status.best_peer_height) {
                    status.best_peer_height = height;
                }
                status.have_peer_height = true;
            }
            if (peer->hello_received) {
                status.best_advertised_height = std::max<std::uint64_t>(
                    status.best_advertised_height, peer->claimed_height.load());
            }
            const std::int64_t confirmed = peer->confirmed_ms.load();
            if (confirmed != 0 && now_ms - confirmed <= confirm_window) {
                recent_confirm = true;
            }
            newest_confirm = std::max(newest_confirm, confirmed);
        }
    }
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        status.local_height = chain_.Height();
    }
    if (status.have_peer_height && status.best_peer_height > status.local_height) {
        status.behind = status.best_peer_height - status.local_height;
    }

    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(sync_mutex_);
    if (newest_confirm != 0) {
        last_confirm_ms_ = std::max(last_confirm_ms_, newest_confirm);
    }
    if (status.peers > 0) {
        ever_had_peer_ = true;
        last_peer_seen_ = now;
    }
    if (status.behind > 0) {
        if (!behind_tracking_) {
            behind_tracking_ = true;
            behind_since_ = now;
        }
    }
    else {
        behind_tracking_ = false;
    }
    const auto behind_ms = behind_tracking_
        ? std::chrono::duration_cast<std::chrono::milliseconds>(now - behind_since_).count()
        : 0;
    const auto no_peer_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - last_peer_seen_).count();

    status.synced = status.peers > 0 && status.behind == 0 &&
        status.have_peer_height && recent_confirm;

    std::string reason;
    bool ready = true;
    if (status.behind >= 2 ||
        (status.behind == 1 &&
         behind_ms > transport_limits_.behind_mining_grace_milliseconds)) {
        ready = false;
        reason = "node is " + std::to_string(status.behind) +
            " block(s) behind the network (local " +
            std::to_string(status.local_height) + ", best peer " +
            std::to_string(status.best_peer_height) + ")";
    }
    else if (expect_peers_ && status.peers == 0) {
        if (!ever_had_peer_) {
            ready = false;
            reason = "waiting for a first peer connection";
        }
        else if (no_peer_ms > transport_limits_.no_peers_mining_pause_milliseconds ||
                 last_confirm_ms_ == 0 ||
                 now_ms - last_confirm_ms_ > confirm_window) {
            /* Brief gaps (a peer reconnecting right after confirming our tip)
               are tolerated; anything longer, or losing the last peer after
               it went quiet, pauses mining. */
            ready = false;
            reason = "no peers connected (last tip confirmation " +
                (last_confirm_ms_ == 0 ? std::string("never")
                                       : std::to_string((now_ms - last_confirm_ms_) / 1000) + " s ago") +
                ")";
        }
    }
    else if (expect_peers_ && !status.have_peer_height) {
        ready = false;
        reason = "checking peers for a newer tip";
    }
    else if (expect_peers_ && newest_confirm != 0 && !recent_confirm) {
        /* Peers look connected but none has answered a tip poll lately:
           the link is probably dead. Do not mine blind. */
        ready = false;
        reason = "no peer has confirmed our tip for " +
            std::to_string((now_ms - newest_confirm) / 1000) + " s";
    }
    status.mining_ready = ready;

    if (!status.synced && reason.empty()) {
        if (status.peers == 0) reason = "no peers connected";
        else if (status.behind > 0) reason = "downloading " + std::to_string(status.behind) + " block(s)";
        else reason = "confirming tip with peers";
    }
    status.reason = reason;

    if (ready != last_mining_ready_) {
        if (ready) {
            std::cout << "mining gate: OPEN, node synced at height "
                      << status.local_height << " with " << status.peers
                      << " peer(s); mining may resume\n";
        }
        else {
            std::cout << "mining gate: CLOSED, " << reason
                      << "; getblocktemplate refuses until caught up\n";
        }
        last_mining_ready_ = ready;
    }
    last_gate_reason_ = reason;
    return status;
}

void P2PServer::SetExpectPeers(bool expect)
{
    std::lock_guard<std::mutex> lock(sync_mutex_);
    expect_peers_ = expect;
}

void P2PServer::AddPersistentPeer(const NetworkEndpoint& endpoint)
{
    if (endpoint.host.empty() || endpoint.port == 0) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(persistent_mutex_);
        for (const auto& known : persistent_peers_) {
            if (known == endpoint) {
                return;
            }
        }
        persistent_peers_.push_back(endpoint);
    }
    RememberAddress(endpoint);
}

std::vector<NetworkEndpoint> P2PServer::GetPersistentPeers() const
{
    std::lock_guard<std::mutex> lock(persistent_mutex_);
    return persistent_peers_;
}

std::size_t P2PServer::MaintainConnections()
{
    constexpr std::size_t MAX_GOSSIP_DIALS_PER_ROUND = 4;
    constexpr auto GOSSIP_BACKOFF = std::chrono::minutes(15);

    std::vector<NetworkEndpoint> persistent;
    std::vector<std::string> self;
    {
        std::lock_guard<std::mutex> lock(persistent_mutex_);
        persistent = persistent_peers_;
        self = self_addresses_;
    }
    const auto is_self = [&](const NetworkEndpoint& endpoint) {
        return std::find(self.begin(), self.end(), RenderEndpoint(endpoint)) != self.end();
    };

    std::size_t made = 0;
    for (const auto& endpoint : persistent) {
        if (is_self(endpoint)) {
            continue;
        }
        if (!ReconnectAllowed(RenderEndpoint(endpoint))) {
            continue;
        }
        bool newly = false;
        /* "connected to" is logged once the handshake completes. */
        if (Connect(endpoint, newly) && newly) {
            ++made;
        }
    }

    const std::size_t gossip_target = std::min<std::size_t>(
        P2P_OUTBOUND_GOSSIP_TARGET, transport_limits_.max_outbound_peers);
    if (GetOutboundPeerCount() >= gossip_target) {
        return made;
    }

    const auto now = std::chrono::steady_clock::now();
    std::size_t dials = 0;
    for (const auto& endpoint : GetKnownAddresses()) {
        if (dials >= MAX_GOSSIP_DIALS_PER_ROUND ||
            GetOutboundPeerCount() >= gossip_target) {
            break;
        }
        if (is_self(endpoint) ||
            std::find(persistent.begin(), persistent.end(), endpoint) != persistent.end() ||
            HasPeerEndpoint(RenderEndpoint(endpoint)) ||
            HasInboundPeerFromHost(endpoint.host)) {
            continue;
        }
        const std::string key = RenderEndpoint(endpoint);
        {
            std::lock_guard<std::mutex> lock(persistent_mutex_);
            const auto found = dial_backoff_.find(key);
            if (found != dial_backoff_.end() && now < found->second) {
                continue;
            }
        }
        if (!ReconnectAllowed(key)) {
            continue;
        }
        ++dials;
        bool newly = false;
        if (Connect(endpoint, newly)) {
            if (newly) {
                ++made;
            }
        }
        else {
            std::lock_guard<std::mutex> lock(persistent_mutex_);
            if (dial_backoff_.size() > 4 * P2P_MAX_KNOWN_ADDRESSES) {
                dial_backoff_.clear();
            }
            dial_backoff_[key] = now + GOSSIP_BACKOFF;
        }
    }
    return made;
}


namespace {

constexpr std::int64_t SYNC_PROGRESS_LOG_INTERVAL_MS = 10'000;

/* Best height we can compare progress against: the best PoW-verified peer
   height, or, when no peer height is known yet, an estimate from the last
   built-in checkpoint (its height plus the blocks expected since its time
   at the target spacing). Returns 0 when nothing is known. */
std::uint64_t ProgressTargetHeight(
    const ChainState& chain,
    const P2PSyncStatus& sync,
    bool& estimated)
{
    estimated = false;
    std::uint64_t target = sync.have_peer_height ? sync.best_peer_height : 0;
    /* A peer's verified height grows as its headers arrive, so it follows
       the received count. The height it advertised in its hello is the
       real target; without it the total collapsed to the received count. */
    target = std::max(target, sync.best_advertised_height);
    /* Kept after that peer disconnects, so the total does not drop mid-sync. */
    if (target > sync.local_height) return target;
    const Checkpoint* last = chain.Checkpoints().Last();
    if (last != nullptr && last->height > sync.local_height && last->timestamp != 0) {
        const auto now = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        const std::uint64_t spacing =
            std::max<std::uint64_t>(1, chain.Params().target_spacing);
        if (now > last->timestamp) {
            const std::uint64_t guess = last->height + (now - last->timestamp) / spacing;
            if (guess > target) {
                target = guess;
                estimated = true;
            }
        }
    }
    return target;
}

} // namespace

void P2PServer::NoteVerifiedHeaderHeight(std::uint64_t height)
{
    std::uint64_t previous = headers_verified_height_.load();
    while (height > previous &&
           !headers_verified_height_.compare_exchange_weak(previous, height)) {
    }
    if (height <= previous) return;

    const std::int64_t now_ms = SteadyMilliseconds();
    std::int64_t last = last_header_progress_log_ms_.load();
    if (now_ms - last < SYNC_PROGRESS_LOG_INTERVAL_MS) return;
    if (!last_header_progress_log_ms_.compare_exchange_strong(last, now_ms)) return;

    const P2PSyncProgress progress = GetSyncProgress();
    if (progress.headers_total <= progress.local_height) return;
    std::cout << "sync: headers " << progress.headers_verified << " verified of "
              << progress.headers_total << (progress.estimated ? " (estimated)" : "")
              << '\n';
}

bool P2PServer::IsInitialBlockDownload()
{
    const P2PSyncProgress progress = GetSyncProgress();
    return progress.best_known_height >
        progress.local_height + SYNC_LOG_CATCHUP_THRESHOLD;
}

bool P2PServer::ShouldLogAcceptedBlock(std::uint64_t local_height)
{
    /* Called from the block handler, which P2P runs with chain_mutex_ held,
       so this must not take that lock: use atomics only. */
    const std::uint64_t best = std::max({
        local_height,
        best_advertised_height_.load(),
        headers_verified_height_.load()});
    return best <= local_height + SYNC_LOG_CATCHUP_THRESHOLD;
}

void P2PServer::LogBlockProgress(std::uint64_t local_height)
{
    const P2PSyncProgress progress = GetSyncProgress();
    const std::uint64_t total = progress.best_known_height;
    if (total <= local_height + SYNC_LOG_CATCHUP_THRESHOLD) return;

    const std::int64_t now_ms = SteadyMilliseconds();
    std::int64_t last = last_block_progress_log_ms_.load();
    if (now_ms - last < SYNC_PROGRESS_LOG_INTERVAL_MS) return;
    if (!last_block_progress_log_ms_.compare_exchange_strong(last, now_ms)) return;

    const std::uint64_t previous_height = block_progress_log_height_.exchange(local_height);
    std::ostringstream line;
    line << "sync: blocks " << local_height << " of " << total
         << " (" << (total > 0 ? local_height * 100 / total : 0) << "%)";
    if (progress.estimated && progress.headers_total > progress.headers_verified) {
        line << " (estimated)";
    }
    if (last > 0 && now_ms > last && local_height >= previous_height) {
        const double rate = static_cast<double>(local_height - previous_height) * 1000.0 /
            static_cast<double>(now_ms - last);
        line << ", " << std::fixed << std::setprecision(1) << rate << " blk/s";
    }
    std::cout << line.str() << '\n';
}

void P2PServer::BeginHeaderPhase()
{
    std::uint64_t local = 0;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        local = chain_.Height();
    }
    header_phase_base_ = local;
    header_phase_active_ = true;
}

P2PSyncProgress P2PServer::GetSyncProgress()
{
    P2PSyncProgress progress;
    P2PSyncStatus sync = GetSyncStatus();
    /* Include heights advertised by peers that have since disconnected. */
    sync.best_advertised_height = std::max(
        sync.best_advertised_height, best_advertised_height_.load());
    progress.local_height = sync.local_height;
    progress.headers_verified = headers_verified_height_.load();
    progress.header_pow_checks = verified_headers_.PowChecks();
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        progress.headers_total =
            ProgressTargetHeight(chain_, sync, progress.estimated);
    }
    progress.headers_verified = std::max(progress.headers_verified, progress.local_height);
    progress.headers_total = std::max(progress.headers_total, progress.headers_verified);
    progress.best_known_height = std::max({progress.headers_total, progress.headers_verified,
        progress.local_height, sync.best_advertised_height});

    const bool header_phase =
        header_phase_active_.load() && progress.local_height <= header_phase_base_.load();
    if (sync.synced) {
        progress.stage = "synced";
    }
    else if (header_phase && sync.peers > 0) {
        progress.stage = "headers";
    }
    else if (progress.local_height < progress.headers_total ||
             progress.headers_verified > progress.local_height) {
        progress.stage = "blocks";
    }
    else {
        progress.stage = "idle";
    }
    return progress;
}


/* ---- v1.0.3 (2b) probe-back ------------------------------------------
   When an inbound peer completes the handshake we do not know its listen
   port (the source port is ephemeral), so we dial source-IP on OUR listen
   port (51212 on mainnet) and exchange hello. If the chain id and genesis
   match, the address is "tried" and may be advertised. One worker thread,
   at most one probe per 5 s globally and one per IP per 6 h, public IPs
   only (loopback allowed with the test hook). */

void P2PServer::QueueProbeBack(const std::shared_ptr<Peer>& peer)
{
    if (!transport_limits_.probe_back_enabled || !peer) {
        return;
    }
    const std::string host = peer->source_address;
    const std::uint16_t probe_port = transport_limits_.probe_port_override != 0
        ? transport_limits_.probe_port_override : listen_port_;
    NetworkEndpoint endpoint{host, probe_port};
    if (endpoint.port == 0 || !AddressAllowedForGossip(endpoint)) {
        return;
    }
    /* The probe dials source-IP on our own listen port. If the source is a
       loopback address and the port is ours, that is this node itself. */
    if (endpoint.port == listen_port_ &&
        ClassifyAddress(endpoint) == AddressClass::Loopback) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(persistent_mutex_);
        if (std::find(self_addresses_.begin(), self_addresses_.end(),
                      RenderEndpoint(endpoint)) != self_addresses_.end()) {
            return;
        }
    }
    const std::int64_t now = SteadyMilliseconds();
    std::lock_guard<std::mutex> lock(probe_mutex_);
    const auto seen = probe_history_.find(host);
    if (seen != probe_history_.end() &&
        now - seen->second < transport_limits_.probe_per_ip_interval_milliseconds) {
        return;
    }
    if (std::find(probe_queue_.begin(), probe_queue_.end(), host) != probe_queue_.end()) {
        return;
    }
    if (probe_queue_.size() >= P2P_PROBE_QUEUE_MAX) {
        return;
    }
    probe_queue_.push_back(host);
    probe_cv_.notify_one();
}

void P2PServer::ProbeLoop()
{
    std::unique_lock<std::mutex> lock(probe_mutex_);
    const auto still_running = [this] {
        std::lock_guard<std::mutex> lifecycle(lifecycle_mutex_);
        return running_;
    };
    while (still_running()) {
        if (probe_queue_.empty()) {
            probe_cv_.wait_for(lock, std::chrono::milliseconds(1000));
            continue;
        }
        const std::int64_t now = SteadyMilliseconds();
        const std::int64_t wait = last_probe_ms_ == 0
            ? 0
            : transport_limits_.probe_global_interval_milliseconds - (now - last_probe_ms_);
        if (wait > 0) {
            probe_cv_.wait_for(lock, std::chrono::milliseconds(std::min<std::int64_t>(wait, 1000)));
            continue;
        }
        const std::string host = probe_queue_.front();
        probe_queue_.pop_front();
        last_probe_ms_ = now;
        probe_history_[host] = now;
        if (probe_history_.size() > 4096) {
            for (auto it = probe_history_.begin(); it != probe_history_.end();) {
                if (now - it->second >= transport_limits_.probe_per_ip_interval_milliseconds) {
                    it = probe_history_.erase(it);
                }
                else {
                    ++it;
                }
            }
        }
        const std::uint16_t port = transport_limits_.probe_port_override != 0
            ? transport_limits_.probe_port_override : listen_port_;
        lock.unlock();

        probe_attempts_.fetch_add(1);
        const bool ok = ProbeEndpoint(host, port);
        if (ok) {
            probe_successes_.fetch_add(1);
            RememberAddress(NetworkEndpoint{host, port});
            std::cout << "probe-back: " << host << ":" << port
                      << " answers on our chain; added to tried addresses\n";
        }

        lock.lock();
    }
}

bool P2PServer::ProbeEndpoint(const std::string& host, std::uint16_t port)
{
    std::vector<ResolvedEndpoint> candidates;
    if (!ResolveEndpoint(NetworkEndpoint{host, port}, candidates) || candidates.empty()) {
        return false;
    }
    int fd = -1;
    for (const auto& candidate : candidates) {
        fd = CreateStreamSocket(candidate.family);
        if (fd < 0) {
            continue;
        }
        if (ConnectSocket(fd, reinterpret_cast<const sockaddr*>(&candidate.address),
                          candidate.length)) {
            break;
        }
        CloseSocket(fd);
        fd = -1;
    }
    if (fd < 0) {
        return false;
    }

    bool ok = false;
    std::uint32_t magic = 0;
    Bytes our_hello;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        magic = chain_.Params().network_magic;
        our_hello = SerializeHello(chain_);
    }

    /* Send hello (same header layout as SendMessage). */
    std::array<std::uint8_t, P2P_MESSAGE_HEADER_SIZE> header{};
    WriteU32BE(header.data(), magic);
    std::memcpy(header.data() + 4, "hello", 5);
    WriteU32BE(header.data() + 16, static_cast<std::uint32_t>(our_hello.size()));
    const int timeout = transport_limits_.probe_handshake_timeout_milliseconds;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);

    if (SendAll(fd, header.data(), header.size()) &&
        SendAll(fd, our_hello.data(), our_hello.size())) {
        /* Read messages until hello (or deadline). */
        for (int i = 0; i < 8 && std::chrono::steady_clock::now() < deadline; ++i) {
            std::array<std::uint8_t, P2P_MESSAGE_HEADER_SIZE> in{};
            if (!ReceiveAll(fd, in.data(), in.size(), timeout, timeout, &deadline)) {
                break;
            }
            if (ReadU32BE(in.data()) != magic) {
                break;
            }
            const std::string command(
                reinterpret_cast<const char*>(in.data() + 4),
                strnlen(reinterpret_cast<const char*>(in.data() + 4), COMMAND_SIZE));
            const std::uint32_t size = ReadU32BE(in.data() + 16);
            if (size > P2P_MAX_MESSAGE_PAYLOAD_SIZE || !IsP2PPayloadSizeAllowed(command, size)) {
                break;
            }
            Bytes payload(size);
            if (size != 0 && !ReceiveAll(fd, payload.data(), size, timeout, timeout, &deadline)) {
                break;
            }
            if (command != "hello") {
                continue;   /* e.g. a subver from a v1.0.3 node */
            }
            std::uint32_t version = 0;
            std::uint32_t chain_id = 0;
            BlockHash genesis{};
            BlockHash tip{};
            std::uint64_t height = 0;
            if (DeserializeHello(payload, version, chain_id, genesis, tip, height) &&
                version == PROTOCOL_VERSION) {
                std::lock_guard<std::mutex> lock(chain_mutex_);
                ok = chain_id == chain_.Params().chain_id &&
                     genesis == chain_.Params().genesis_hash;
            }
            break;
        }
    }

    net::Shutdown(fd, SHUT_RDWR);
    CloseSocket(fd);
    return ok;
}

} // namespace q512
