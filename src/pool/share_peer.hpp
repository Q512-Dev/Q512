#pragma once

#include "pool/sharechain_protocol.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace q512::pool {

struct SharePeerEndpoint {
    std::string host;
    std::uint16_t port{0};
};

bool ParseSharePeerEndpoint(const std::string& text, SharePeerEndpoint& endpoint);

class SharePeerManager {
public:
    using BestChanged = std::function<void()>;

    SharePeerManager(ShareChain& chain, Hash256 identity, BestChanged best_changed);
    ~SharePeerManager();
    SharePeerManager(const SharePeerManager&) = delete;
    SharePeerManager& operator=(const SharePeerManager&) = delete;

    bool Start(const std::string& listen_host, std::uint16_t listen_port,
               const std::vector<SharePeerEndpoint>& peers);
    void Stop();
    void BroadcastShare(const Share& share);

private:
    struct Connection;
    struct IncomingThread;

    bool RunSession(int descriptor);
    bool TryReserveSession();
    bool Send(const std::shared_ptr<Connection>& connection,
              const peer::Message& message);
    void Broadcast(const peer::Message& message);
    void ProcessShare(const Share& share);
    void ListenerLoop(std::string host, std::uint16_t port);
    void ConnectorLoop(SharePeerEndpoint endpoint);

    ShareChain& chain_;
    Hash256 identity_{};
    BestChanged best_changed_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> started_{false};
    std::atomic<std::size_t> session_count_{0};
    std::mutex connections_mutex_;
    std::vector<std::shared_ptr<Connection>> connections_;
    std::thread listener_thread_;
    std::vector<std::thread> connector_threads_;
    std::vector<IncomingThread> incoming_threads_;
};

} // namespace q512::pool
