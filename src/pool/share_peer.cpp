#include "pool/share_peer.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <cstring>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

namespace q512::pool {
namespace {

constexpr int SOCKET_TIMEOUT_SECONDS = 2;

void CloseSocket(int descriptor)
{
    if (descriptor >= 0) {
        shutdown(descriptor, SHUT_RDWR);
        close(descriptor);
    }
}

bool ParsePort(const std::string& text, std::uint16_t& port)
{
    if (text.empty()) return false;
    std::uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<unsigned int>(c - '0');
        if (value > 65535) return false;
    }
    if (value == 0) return false;
    port = static_cast<std::uint16_t>(value);
    return true;
}

bool SetTimeouts(int descriptor)
{
    const timeval timeout{SOCKET_TIMEOUT_SECONDS, 0};
    return setsockopt(descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout,
               sizeof(timeout)) == 0;
}

bool ConnectWithTimeout(
    int descriptor, const sockaddr* address, socklen_t address_size)
{
    const int flags = fcntl(descriptor, F_GETFL, 0);
    if (flags < 0 || fcntl(descriptor, F_SETFL, flags | O_NONBLOCK) < 0)
        return false;
    int result = connect(descriptor, address, address_size);
    if (result < 0 && errno == EINPROGRESS) {
        pollfd pending{descriptor, POLLOUT, 0};
        do {
            result = poll(&pending, 1, SOCKET_TIMEOUT_SECONDS * 1000);
        } while (result < 0 && errno == EINTR);
        int error = 0;
        socklen_t error_size = sizeof(error);
        if (result <= 0 ||
            getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &error, &error_size) != 0 ||
            error != 0) return false;
    } else if (result < 0) {
        return false;
    }
    return fcntl(descriptor, F_SETFL, flags) == 0;
}

int Connect(const SharePeerEndpoint& endpoint)
{
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_NUMERICSERV;
    addrinfo* addresses = nullptr;
    const std::string service = std::to_string(endpoint.port);
    if (getaddrinfo(endpoint.host.c_str(), service.c_str(), &hints, &addresses) != 0)
        return -1;
    int descriptor = -1;
    for (const addrinfo* address = addresses; address; address = address->ai_next) {
        const int candidate = socket(address->ai_family, address->ai_socktype,
                                     address->ai_protocol);
        if (candidate < 0) continue;
        if (ConnectWithTimeout(candidate, address->ai_addr, address->ai_addrlen) &&
            SetTimeouts(candidate)) {
            descriptor = candidate;
            break;
        }
        CloseSocket(candidate);
    }
    freeaddrinfo(addresses);
    return descriptor;
}

int Listen(const std::string& host, std::uint16_t port)
{
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_NUMERICSERV;
    addrinfo* addresses = nullptr;
    const std::string service = std::to_string(port);
    if (getaddrinfo(host.c_str(), service.c_str(), &hints, &addresses) != 0) return -1;
    int listener = -1;
    for (const addrinfo* address = addresses; address; address = address->ai_next) {
        const int candidate = socket(address->ai_family, address->ai_socktype,
                                     address->ai_protocol);
        if (candidate < 0) continue;
        const int reuse = 1;
        setsockopt(candidate, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        if (bind(candidate, address->ai_addr, address->ai_addrlen) == 0 &&
            listen(candidate, static_cast<int>(peer::MAX_PEERS)) == 0) {
            listener = candidate;
            break;
        }
        CloseSocket(candidate);
    }
    freeaddrinfo(addresses);
    return listener;
}

bool SendAll(int descriptor, const Bytes& data)
{
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t sent = send(descriptor, data.data() + offset,
                                  data.size() - offset, MSG_NOSIGNAL);
        if (sent <= 0) return false;
        offset += static_cast<std::size_t>(sent);
    }
    return true;
}

bool ReceiveAll(int descriptor, Byte* output, std::size_t size)
{
    std::size_t offset = 0;
    while (offset < size) {
        const ssize_t received = recv(descriptor, output + offset, size - offset, 0);
        if (received <= 0) return false;
        offset += static_cast<std::size_t>(received);
    }
    return true;
}

bool ReceiveMessage(int descriptor, peer::Message& message)
{
    Bytes header(9);
    if (!ReceiveAll(descriptor, header.data(), header.size())) return false;
    const std::uint32_t size = static_cast<std::uint32_t>(header[5]) |
        (static_cast<std::uint32_t>(header[6]) << 8) |
        (static_cast<std::uint32_t>(header[7]) << 16) |
        (static_cast<std::uint32_t>(header[8]) << 24);
    if (size > peer::MAX_FRAME_SIZE - header.size()) return false;
    Bytes frame = header;
    frame.resize(header.size() + size);
    if (size != 0 && !ReceiveAll(descriptor, frame.data() + header.size(), size))
        return false;
    return peer::DeserializeFrame(frame, message);
}

} // namespace

struct SharePeerManager::Connection {
    explicit Connection(int value) : descriptor(value) {}
    int descriptor{-1};
    std::mutex send_mutex;
};

struct SharePeerManager::IncomingThread {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;
};

bool ParseSharePeerEndpoint(const std::string& text, SharePeerEndpoint& endpoint)
{
    if (text.empty() || text.size() > 261) return false;
    const std::size_t colon = text.find(':');
    if (colon == std::string::npos || colon == 0 || colon != text.rfind(':') ||
        colon + 1 == text.size() || colon > 255) return false;
    SharePeerEndpoint parsed;
    parsed.host = text.substr(0, colon);
    if (!ParsePort(text.substr(colon + 1), parsed.port)) return false;
    endpoint = std::move(parsed);
    return true;
}

SharePeerManager::SharePeerManager(
    ShareChain& chain, Hash256 identity, BestChanged best_changed)
    : chain_(chain), identity_(identity), best_changed_(std::move(best_changed))
{
}

SharePeerManager::~SharePeerManager()
{
    Stop();
}

bool SharePeerManager::Start(
    const std::string& listen_host, std::uint16_t listen_port,
    const std::vector<SharePeerEndpoint>& peers)
{
    if (started_.exchange(true) || peers.size() > peer::MAX_PEERS ||
        listen_host.empty() || listen_host.size() > 255) return false;
    stopping_.store(false);
    if (listen_port != 0)
        listener_thread_ = std::thread(
            [this, listen_host, listen_port] { ListenerLoop(listen_host, listen_port); });
    for (const SharePeerEndpoint& endpoint : peers)
        connector_threads_.emplace_back(
            [this, endpoint] { ConnectorLoop(endpoint); });
    return true;
}

void SharePeerManager::Stop()
{
    if (!started_.exchange(false)) return;
    stopping_.store(true);
    {
        std::lock_guard<std::mutex> lock(connections_mutex_);
        for (const auto& connection : connections_)
            shutdown(connection->descriptor, SHUT_RDWR);
    }
    if (listener_thread_.joinable()) listener_thread_.join();
    for (std::thread& thread : connector_threads_) if (thread.joinable()) thread.join();
    connector_threads_.clear();
    for (IncomingThread& worker : incoming_threads_)
        if (worker.thread.joinable()) worker.thread.join();
    incoming_threads_.clear();
}

bool SharePeerManager::Send(
    const std::shared_ptr<Connection>& connection, const peer::Message& message)
{
    Bytes frame;
    if (!peer::SerializeFrame(message, frame)) return false;
    std::lock_guard<std::mutex> lock(connection->send_mutex);
    return SendAll(connection->descriptor, frame);
}

void SharePeerManager::Broadcast(const peer::Message& message)
{
    std::vector<std::shared_ptr<Connection>> connections;
    {
        std::lock_guard<std::mutex> lock(connections_mutex_);
        connections = connections_;
    }
    for (const auto& connection : connections) Send(connection, message);
}

void SharePeerManager::BroadcastShare(const Share& share)
{
    peer::Message announcement;
    announcement.type = peer::MessageType::Share;
    announcement.share = share;
    Broadcast(announcement);
    peer::Message tip;
    tip.type = peer::MessageType::Tip;
    tip.tip = chain_.BestTip();
    Broadcast(tip);
}

void SharePeerManager::ProcessShare(const Share& share)
{
    const ShareAddOutcome outcome = chain_.Add(share);
    if (outcome.result == ShareAddResult::Accepted) {
        if (outcome.best_changed && best_changed_) best_changed_();
        BroadcastShare(share);
    }
}

bool SharePeerManager::RunSession(int descriptor)
{
    struct CountGuard {
        std::atomic<std::size_t>& count;
        ~CountGuard() { count.fetch_sub(1); }
    } count_guard{session_count_};
    auto connection = std::make_shared<Connection>(descriptor);
    {
        std::lock_guard<std::mutex> lock(connections_mutex_);
        if (connections_.size() >= peer::MAX_PEERS) return false;
        connections_.push_back(connection);
    }
    const auto unregister = [&] {
        std::lock_guard<std::mutex> lock(connections_mutex_);
        connections_.erase(std::remove(connections_.begin(), connections_.end(), connection),
                           connections_.end());
    };

    peer::Message handshake;
    handshake.type = peer::MessageType::Handshake;
    handshake.identity = identity_;
    peer::Message received;
    if (!Send(connection, handshake) || !ReceiveMessage(descriptor, received) ||
        received.type != peer::MessageType::Handshake ||
        received.version != peer::PROTOCOL_VERSION || received.identity != identity_) {
        unregister();
        return false;
    }
    peer::Message tip;
    tip.type = peer::MessageType::Tip;
    tip.tip = chain_.BestTip();
    peer::Message locator;
    locator.type = peer::MessageType::Locator;
    locator.locator = chain_.Locator(peer::MAX_LOCATOR_HASHES);
    if (!Send(connection, tip) || !Send(connection, locator)) {
        unregister();
        return false;
    }

    while (!stopping_.load()) {
        if (!ReceiveMessage(descriptor, received)) break;
        if (received.type == peer::MessageType::Tip) {
            if (!chain_.Contains(received.tip)) {
                locator.locator = chain_.Locator(peer::MAX_LOCATOR_HASHES);
                if (!Send(connection, locator)) break;
            }
        } else if (received.type == peer::MessageType::Locator) {
            peer::Message batch;
            batch.type = peer::MessageType::Batch;
            batch.shares = chain_.SharesAfterLocator(
                received.locator, peer::MAX_SHARES_PER_BATCH);
            if (!Send(connection, batch)) break;
        } else if (received.type == peer::MessageType::Share) {
            ProcessShare(received.share);
        } else if (received.type == peer::MessageType::Batch) {
            for (const Share& share : received.shares) ProcessShare(share);
            if (received.shares.size() == peer::MAX_SHARES_PER_BATCH) {
                locator.locator = chain_.Locator(peer::MAX_LOCATOR_HASHES);
                if (!Send(connection, locator)) break;
            }
        } else {
            break;
        }
    }
    unregister();
    return true;
}

bool SharePeerManager::TryReserveSession()
{
    std::size_t count = session_count_.load();
    while (count < peer::MAX_PEERS) {
        if (session_count_.compare_exchange_weak(count, count + 1)) return true;
    }
    return false;
}

void SharePeerManager::ListenerLoop(std::string host, std::uint16_t port)
{
    const int listener = Listen(host, port);
    if (listener < 0) {
        stopping_.store(true);
        return;
    }
    while (!stopping_.load()) {
        for (auto it = incoming_threads_.begin(); it != incoming_threads_.end();) {
            if (it->done->load()) {
                it->thread.join();
                it = incoming_threads_.erase(it);
            } else {
                ++it;
            }
        }
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener, &readable);
        timeval timeout{0, 250000};
        const int selected = select(listener + 1, &readable, nullptr, nullptr, &timeout);
        if (selected <= 0) continue;
        const int descriptor = accept(listener, nullptr, nullptr);
        if (descriptor < 0) continue;
        if (!SetTimeouts(descriptor)) {
            CloseSocket(descriptor);
            continue;
        }
        if (!TryReserveSession()) {
            CloseSocket(descriptor);
            continue;
        }
        try {
            auto done = std::make_shared<std::atomic<bool>>(false);
            incoming_threads_.push_back({std::thread([this, descriptor, done] {
                RunSession(descriptor);
                CloseSocket(descriptor);
                done->store(true);
            }), done});
        } catch (...) {
            session_count_.fetch_sub(1);
            CloseSocket(descriptor);
        }
    }
    CloseSocket(listener);
}

void SharePeerManager::ConnectorLoop(SharePeerEndpoint endpoint)
{
    while (!stopping_.load()) {
        const int descriptor = Connect(endpoint);
        if (descriptor >= 0) {
            if (TryReserveSession()) RunSession(descriptor);
            CloseSocket(descriptor);
        }
        for (int i = 0; i < 10 && !stopping_.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

} // namespace q512::pool
