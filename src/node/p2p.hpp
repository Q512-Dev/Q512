#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "chain/chain.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"
#include "node/endpoint.hpp"
#include "node/sync.hpp"

namespace q512 {

class Mempool;

inline constexpr std::size_t P2P_MAX_ACTIVE_PEERS = 64;
inline constexpr std::size_t P2P_MAX_INBOUND_PEERS = 48;
inline constexpr std::size_t P2P_MAX_OUTBOUND_PEERS = 12;
inline constexpr std::size_t P2P_MAX_INBOUND_PER_SOURCE = 8;
inline constexpr std::size_t P2P_MAX_ORPHAN_BLOCKS = 128;
inline constexpr std::size_t P2P_MAX_ADDR_PER_MESSAGE = 32;
inline constexpr std::size_t P2P_MAX_KNOWN_ADDRESSES = 1024;
inline constexpr int P2P_HANDSHAKE_TIMEOUT_MILLISECONDS = 15'000;
inline constexpr int P2P_RECEIVE_PROGRESS_TIMEOUT_MILLISECONDS = 30'000;

struct P2PTransportLimits
{
    std::size_t max_active_peers{P2P_MAX_ACTIVE_PEERS};
    std::size_t max_inbound_peers{P2P_MAX_INBOUND_PEERS};
    std::size_t max_outbound_peers{P2P_MAX_OUTBOUND_PEERS};
    std::size_t max_inbound_per_source{P2P_MAX_INBOUND_PER_SOURCE};
    int handshake_timeout_milliseconds{P2P_HANDSHAKE_TIMEOUT_MILLISECONDS};
    int receive_progress_timeout_milliseconds{P2P_RECEIVE_PROGRESS_TIMEOUT_MILLISECONDS};
};

class P2PServer
{
public:
    using BlockHandler =
        std::function<BlockProcessingResult(const Block&)>;

    P2PServer(
        NodeDB& db,
        ChainState& chain,
        std::mutex& chain_mutex,
        BlockHandler handler,
        Mempool* mempool = nullptr,
        P2PTransportLimits transport_limits = {});

    ~P2PServer();

    P2PServer(const P2PServer&) = delete;
    P2PServer& operator=(const P2PServer&) = delete;

    bool Start(
        std::uint16_t port);

    void Stop();

    bool Connect(
        const std::string& host,
        std::uint16_t port);

    bool Connect(
        const NetworkEndpoint& endpoint);

    bool HasIPv4Listener() const;

    bool HasIPv6Listener() const;

    void BroadcastBlock(
        const Block& block);

    /* Announces an already-admitted transaction without holding chain locks. */
    void BroadcastTransaction(
        const Transaction& transaction);

    std::vector<std::string> GetPeerAddresses() const;

    /* Addr-gossip book: remember a peer so outbound slots can be filled. */
    void RememberAddress(const NetworkEndpoint& endpoint);
    std::vector<NetworkEndpoint> GetKnownAddresses() const;
    std::size_t GetOutboundPeerCount() const;


    std::size_t GetOwnedPeerWorkerCount() const;

    std::size_t GetActivePeerWorkerCount() const;

    std::size_t GetTransactionAdmissionAttemptCount() const noexcept;

private:
    struct Peer;

    struct PeerWorker
    {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> completed;
    };

    void AcceptLoop(
        int listen_fd);

    int CreateListener(
        int family,
        std::uint16_t port) const;

    bool AddPeer(
        int fd,
        const NetworkEndpoint& endpoint,
        bool inbound);

    bool HasPeerEndpoint(
        const std::string& endpoint) const;

    void ReapCompletedPeerWorkersLocked();

    void ClosePeer(
        const std::shared_ptr<Peer>& peer) noexcept;

    void PeerLoop(
        std::shared_ptr<Peer> peer);

    bool SendHello(
        const std::shared_ptr<Peer>& peer);

    bool SendBlock(
        const std::shared_ptr<Peer>& peer,
        const Block& block);

    bool RequestInventory(
        const std::shared_ptr<Peer>& peer,
        const BlockHash& start_after);

    bool RequestNextBlockBatch(
        const std::shared_ptr<Peer>& peer);

    bool SendInventory(
        const std::shared_ptr<Peer>& peer,
        const BlockLocatorRequest& request);

    bool SendRequestedBlocks(
        const std::shared_ptr<Peer>& peer,
        const std::vector<BlockHash>& hashes);

    bool SendTransactionInventory(
        const std::shared_ptr<Peer>& peer,
        const TxId& txid);

    bool SendRequestedTransactions(
        const std::shared_ptr<Peer>& peer,
        const std::vector<TxId>& txids);

    void BroadcastBlockExcept(
        const Block& block,
        const std::shared_ptr<Peer>& excluded_peer);

    bool RequestHeaders(
        const std::shared_ptr<Peer>& peer,
        const BlockHash& start_after);

    bool SendHeaders(
        const std::shared_ptr<Peer>& peer,
        const BlockLocatorRequest& request);

    bool SendAddresses(
        const std::shared_ptr<Peer>& peer);

    void StoreOrphan(const Block& block);
    void ProcessOrphans(const BlockHash& parent);
    void RememberAddressLocked(const NetworkEndpoint& endpoint);

    void BroadcastTransactionExcept(
        const Transaction& transaction,
        const std::shared_ptr<Peer>& excluded_peer);

    bool SendMessage(
        const std::shared_ptr<Peer>& peer,
        const std::string& command,
        const Bytes& payload);

    bool ReceiveMessage(
        const std::shared_ptr<Peer>& peer,
        std::string& command,
        Bytes& payload);

    bool SendAll(
        int fd,
        const void* data,
        std::size_t size);

    bool ReceiveAll(
        int fd,
        void* data,
        std::size_t size,
        int initial_timeout_milliseconds,
        int progress_timeout_milliseconds,
        const std::chrono::steady_clock::time_point* absolute_deadline = nullptr);

    bool HandleMessage(
        const std::shared_ptr<Peer>& peer,
        const std::string& command,
        const Bytes& payload);

    NodeDB& db_;
    ChainState& chain_;
    std::mutex& chain_mutex_;
    BlockHandler handler_;
    Mempool* mempool_{nullptr};
    P2PTransportLimits transport_limits_{};
    std::atomic<std::size_t> transaction_admission_attempts_{0};

    int ipv4_listen_fd_{-1};
    int ipv6_listen_fd_{-1};

    mutable std::mutex peers_mutex_;
    std::vector<std::shared_ptr<Peer>> peers_;

    mutable std::mutex workers_mutex_;
    std::vector<PeerWorker> peer_workers_;

    mutable std::mutex lifecycle_mutex_;
    std::mutex operation_mutex_;
    bool running_{false};

    mutable std::mutex address_mutex_;
    std::vector<NetworkEndpoint> known_addresses_{};

    mutable std::mutex orphan_mutex_;
    std::map<BlockHash, Block> orphans_{};

    std::thread ipv4_accept_thread_;
    std::thread ipv6_accept_thread_;
};

} // namespace q512
