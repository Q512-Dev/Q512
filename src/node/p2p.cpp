#include "node/p2p.hpp"

#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "node/mempool.hpp"

#include "compat/net.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstring>
#include <limits>
#include <iostream>
#include <utility>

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

void ShutdownSocket(
    int fd)
{
    if (fd < 0) {
        return;
    }

    while (net::Shutdown(fd, SHUT_RDWR) < 0 &&
           errno == EINTR) {
    }
}

void CloseSocket(
    int& fd)
{
    if (fd < 0) {
        return;
    }

    ShutdownSocket(fd);
    net::Close(fd);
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

    std::mutex send_mutex;

    std::string address;
    std::string source_address;
    bool inbound{false};

    std::atomic<bool> hello_received{false};
    std::atomic<bool> hello_sent{false};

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
};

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

    try {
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
                net::Shutdown(
                    peer->fd,
                    SHUT_RDWR);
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
                net::Close(peer->fd);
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

        if (AddPeer(
                fd,
                candidate.endpoint,
                false)) {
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

    if (peers_.size() >= transport_limits_.max_active_peers) {
        CloseSocket(fd);
        peer->fd = -1;
        return false;
    }

    if (inbound) {
        std::size_t inbound_count = 0;
        std::size_t source_count = 0;
        for (const auto& current : peers_) {
            if (!current || current->fd < 0 || !current->inbound) continue;
            ++inbound_count;
            if (current->source_address == peer->source_address) ++source_count;
        }
        if (inbound_count >= transport_limits_.max_inbound_peers ||
            source_count >= transport_limits_.max_inbound_per_source) {
            CloseSocket(fd);
            peer->fd = -1;
            return false;
        }
    }
    else {
        std::size_t outbound_count = 0;
        for (const auto& current : peers_) {
            if (current && current->fd >= 0 && !current->inbound) {
                ++outbound_count;
            }
        }
        if (transport_limits_.max_outbound_peers != 0 &&
            outbound_count >= transport_limits_.max_outbound_peers) {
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
    {
        std::lock_guard<std::mutex> lock(address_mutex_);
        RememberAddressLocked(endpoint);
    }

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
        net::Close(fd);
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
            ready = net::Poll(&descriptor,1,timeout);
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

bool P2PServer::SendMessage(
    const std::shared_ptr<Peer>& peer,
    const std::string& command,
    const Bytes& payload)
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

    std::lock_guard<std::mutex> lock(
        peer->send_mutex);

    if (!SendAll(
            peer->fd,
            header.data(),
            header.size())) {
        return false;
    }

    if (!payload.empty() &&
        !SendAll(
            peer->fd,
            payload.data(),
            payload.size())) {
        return false;
    }

    return true;
}

bool P2PServer::ReceiveMessage(
    const std::shared_ptr<Peer>& peer,
    std::string& command,
    Bytes& payload)
{
    if (!peer || peer->fd < 0) return false;
    const int fd = peer->fd;
    const bool awaiting_hello = !peer->hello_received;
    const auto handshake_deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(transport_limits_.handshake_timeout_milliseconds);
    const auto* absolute_deadline = awaiting_hello ? &handshake_deadline : nullptr;
    std::array<std::uint8_t, P2P_MESSAGE_HEADER_SIZE> header{};

    if (!ReceiveAll(
            fd,
            header.data(),
            header.size(),
            awaiting_hello ? transport_limits_.handshake_timeout_milliseconds : -1,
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
    if (std::find(
            peer->announced_blocks.begin(),
            peer->announced_blocks.end(),
            hash) != peer->announced_blocks.end()) {
        return true;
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
            payload)) {
        return false;
    }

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
        UpdateNoProgressCounter(
            true,
            peer->no_progress_rounds);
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
        !SendMessage(peer, "txinv", payload)) {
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

        peer->hello_received = true;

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
        BlockHash expected_prev{};
        {
            std::lock_guard<std::mutex> lock(chain_mutex_);
            if (!headers.empty()) {
                if (!chain_.HasBlock(headers.front().previous_block) &&
                    headers.front().previous_block != BlockHash{}) {
                    // Keep downloading from a locator if we cannot connect
                    // this first header yet.
                }
            }
        }
        std::vector<BlockHash> new_hashes;
        new_hashes.reserve(headers.size());
        for (std::size_t i = 0; i < headers.size(); ++i) {
            const auto& header = headers[i];
            if (i > 0 && header.previous_block != HashOfHeader(headers[i - 1])) {
                return false;
            }
            if (!CheckProofOfWork(header)) {
                return false;
            }
            new_hashes.push_back(HashOfHeader(header));
        }
        peer->pending_inventory.insert(
            peer->pending_inventory.end(), new_hashes.begin(), new_hashes.end());
        if (has_more && !new_hashes.empty()) {
            return RequestHeaders(peer, new_hashes.back());
        }
        peer->headers_complete = true;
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
        for (const auto& endpoint : advertised) {
            RememberAddress(endpoint);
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

            {
                std::lock_guard<std::mutex> lock(
                    chain_mutex_);

                if (!handler_) {
                    return false;
                }

                result = handler_(blocks[i]);
            }

            if (result ==
                BlockProcessingResult::Accepted) {
                peer->pending_inventory_made_progress = true;
                if (chain_.Tip() == BlockHashOf(blocks[i])) {
                    BroadcastBlockExcept(
                        blocks[i],
                        peer);
                }
                ProcessOrphans(BlockHashOf(blocks[i]));
            }
            else if (result ==
                     BlockProcessingResult::UnknownParent) {
                StoreOrphan(blocks[i]);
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

        {
            std::lock_guard<std::mutex> lock(
                chain_mutex_);

            if (!handler_) {
                return false;
            }

            result = handler_(block);
        }

        if (result ==
            BlockProcessingResult::Accepted) {
            if (chain_.Tip() == BlockHashOf(block)) {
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

    return true;
}

void P2PServer::PeerLoop(
    std::shared_ptr<Peer> peer)
{
    if (!SendHello(peer)) {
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

        if (!ReceiveMessage(
                peer,
                command,
                payload)) {
            break;
        }

        if (!HandleMessage(
                peer,
                command,
                payload)) {
            break;
        }
    }

    ClosePeer(peer);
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

    std::lock_guard<std::mutex> lock(peers_mutex_);
    for (const auto& peer : peers_) {
        if (!peer || peer == excluded_peer || peer->fd < 0 ||
            !peer->hello_received) {
            continue;
        }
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

void P2PServer::RememberAddressLocked(const NetworkEndpoint& endpoint)
{
    if (endpoint.host.empty() || endpoint.port == 0) {
        return;
    }
    for (const auto& known : known_addresses_) {
        if (known == endpoint) {
            return;
        }
    }
    if (known_addresses_.size() >= P2P_MAX_KNOWN_ADDRESSES) {
        known_addresses_.erase(known_addresses_.begin());
    }
    known_addresses_.push_back(endpoint);
}

void P2PServer::RememberAddress(const NetworkEndpoint& endpoint)
{
    std::lock_guard<std::mutex> lock(address_mutex_);
    RememberAddressLocked(endpoint);
}

std::vector<NetworkEndpoint> P2PServer::GetKnownAddresses() const
{
    std::lock_guard<std::mutex> lock(address_mutex_);
    return known_addresses_;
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
    std::vector<NetworkEndpoint> advertised;
    {
        std::lock_guard<std::mutex> lock(address_mutex_);
        advertised = known_addresses_;
    }
    if (advertised.size() > P2P_MAX_ADDR_PER_MESSAGE) {
        advertised.erase(
            advertised.begin(),
            advertised.begin() + static_cast<std::ptrdiff_t>(
                advertised.size() - P2P_MAX_ADDR_PER_MESSAGE));
    }
    Bytes payload;
    if (!SerializeAddressList(advertised, payload)) {
        return advertised.empty();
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
        {
            std::lock_guard<std::mutex> lock(chain_mutex_);
            if (!handler_) {
                return;
            }
            result = handler_(block);
        }
        if (result == BlockProcessingResult::Accepted) {
            if (chain_.Tip() == BlockHashOf(block)) {
                BroadcastBlock(block);
            }
            ProcessOrphans(BlockHashOf(block));
        }
        else if (result == BlockProcessingResult::UnknownParent) {
            StoreOrphan(block);
        }
    }
}

} // namespace q512
