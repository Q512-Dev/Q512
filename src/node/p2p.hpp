#pragma once

#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <map>
#include <deque>
#include <unordered_map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "chain/chain.hpp"
#include "node/block_processor.hpp"
#include "node/db.hpp"
#include "node/endpoint.hpp"
#include "node/sync.hpp"
#include "node/header_cache.hpp"
#include "node/address_policy.hpp"

namespace q512 {

class Mempool;

/* Inbound capacity (v1.0.2). maxinbound= / --maxinbound= and
   maxinboundperip= / --maxinboundperip= override these. When the inbound
   slots are full a newcomer is still admitted and the lowest-value inbound
   peer is evicted (see SelectInboundEvictionVictim), so new nodes can always
   get in. v1.0.0/v1.0.1 used a fixed 48 with no eviction. */
inline constexpr std::size_t P2P_MAX_INBOUND_PEERS = 125;
inline constexpr std::size_t P2P_MAX_OUTBOUND_PEERS = 12;
/* Gossip-learned outbound connections stop at this many (configured
   persistent peers / addnode are still dialled up to the maximum). */
inline constexpr std::size_t P2P_OUTBOUND_GOSSIP_TARGET = 4;
inline constexpr std::size_t P2P_MAX_INBOUND_PER_SOURCE = 8;
inline constexpr std::size_t P2P_MAX_ACTIVE_PEERS =
    P2P_MAX_INBOUND_PEERS + P2P_MAX_OUTBOUND_PEERS + 4;
/* Hard ceilings accepted from the command line / config file. */
inline constexpr std::size_t P2P_MAX_INBOUND_CEILING = 1000;
/* Eviction never touches this many of the longest-connected handshaken
   inbound peers, nor this many of the peers that most recently gave us a
   new block, nor anyone connected or (while still syncing) asking for data
   within the grace period. */
inline constexpr std::size_t P2P_EVICTION_PROTECT_LONGEST = 4;
inline constexpr std::size_t P2P_EVICTION_PROTECT_BEST = 4;
inline constexpr int P2P_EVICTION_ACTIVE_GRACE_MILLISECONDS = 60'000;
/* Inbound reject/eviction log lines are rate-limited to one per window. */
inline constexpr int P2P_LOG_RATE_LIMIT_MILLISECONDS = 30'000;
/* An outbound peer that closes before the handshake (e.g. a full v1.0.1
   seed) is re-dialled after a growing delay: 10 s, 20 s, 40 s, 60 s... */
inline constexpr int P2P_RECONNECT_BACKOFF_INITIAL_MILLISECONDS = 10'000;
inline constexpr int P2P_RECONNECT_BACKOFF_MAX_MILLISECONDS = 60'000;
inline constexpr std::size_t P2P_MAX_ORPHAN_BLOCKS = 128;
inline constexpr std::size_t P2P_MAX_ADDR_PER_MESSAGE = 32;
inline constexpr std::size_t P2P_MAX_KNOWN_ADDRESSES = 1024;
inline constexpr std::int64_t P2P_ADDR_MESSAGE_MIN_INTERVAL_MILLISECONDS = 10'000;
inline constexpr std::size_t P2P_MAX_ADVERTISED_ADDRESSES = 4;
inline constexpr std::int64_t P2P_PROBE_GLOBAL_INTERVAL_MILLISECONDS = 5'000;
inline constexpr std::int64_t P2P_PROBE_PER_IP_INTERVAL_MILLISECONDS = 6LL * 60 * 60 * 1000;
inline constexpr int P2P_PROBE_HANDSHAKE_TIMEOUT_MILLISECONDS = 5'000;
inline constexpr std::size_t P2P_PROBE_QUEUE_MAX = 64;
inline constexpr int P2P_HANDSHAKE_TIMEOUT_MILLISECONDS = 15'000;
inline constexpr int P2P_RECEIVE_PROGRESS_TIMEOUT_MILLISECONDS = 30'000;
/* Tip following / liveness. Every handshaken peer is asked for headers past
   our tip when the link has been quiet this long; v1.0.0 peers answer
   getheaders, so this doubles as a keepalive that old nodes understand. */
inline constexpr int P2P_TIP_POLL_INTERVAL_MILLISECONDS = 30'000;
/* No message at all from a peer for this long (despite our polls) means the
   path is dead (NAT mapping dropped, sleep/resume, half-open TCP). */
inline constexpr int P2P_PEER_SILENCE_TIMEOUT_MILLISECONDS = 95'000;
/* An outstanding getheaders/getblocks/getdata unanswered this long. */
inline constexpr int P2P_REQUEST_STALL_TIMEOUT_MILLISECONDS = 60'000;
/* A single send that cannot drain this long drops the peer. */
inline constexpr int P2P_SEND_TIMEOUT_MILLISECONDS = 20'000;
/* Relays never wait longer than this for a busy peer's send lock. */
inline constexpr int P2P_RELAY_LOCK_TIMEOUT_MILLISECONDS = 2'000;
/* A peer that keeps proving a higher verified height while we fail to
   advance is dropped after this long so another peer can serve us. */
inline constexpr int P2P_BEHIND_ROTATE_MILLISECONDS = 180'000;
/* Mining gate: zero peers for this long (when peers are configured). */
inline constexpr int P2P_NO_PEERS_MINING_PAUSE_MILLISECONDS = 60'000;
/* Mining gate: one block behind the best peer is tolerated this long
   (a relayed block is normally fetched within a second). */
inline constexpr int P2P_BEHIND_MINING_GRACE_MILLISECONDS = 15'000;

struct P2PTransportLimits
{
    std::size_t max_active_peers{P2P_MAX_ACTIVE_PEERS};
    std::size_t max_inbound_peers{P2P_MAX_INBOUND_PEERS};
    std::size_t max_outbound_peers{P2P_MAX_OUTBOUND_PEERS};
    std::size_t max_inbound_per_source{P2P_MAX_INBOUND_PER_SOURCE};
    int handshake_timeout_milliseconds{P2P_HANDSHAKE_TIMEOUT_MILLISECONDS};
    int receive_progress_timeout_milliseconds{P2P_RECEIVE_PROGRESS_TIMEOUT_MILLISECONDS};
    int tip_poll_interval_milliseconds{P2P_TIP_POLL_INTERVAL_MILLISECONDS};
    int peer_silence_timeout_milliseconds{P2P_PEER_SILENCE_TIMEOUT_MILLISECONDS};
    int request_stall_timeout_milliseconds{P2P_REQUEST_STALL_TIMEOUT_MILLISECONDS};
    int send_timeout_milliseconds{P2P_SEND_TIMEOUT_MILLISECONDS};
    int behind_rotate_milliseconds{P2P_BEHIND_ROTATE_MILLISECONDS};
    int no_peers_mining_pause_milliseconds{P2P_NO_PEERS_MINING_PAUSE_MILLISECONDS};
    int behind_mining_grace_milliseconds{P2P_BEHIND_MINING_GRACE_MILLISECONDS};
    std::size_t eviction_protect_longest{P2P_EVICTION_PROTECT_LONGEST};
    std::size_t eviction_protect_best{P2P_EVICTION_PROTECT_BEST};
    int eviction_active_grace_milliseconds{P2P_EVICTION_ACTIVE_GRACE_MILLISECONDS};
    int log_rate_limit_milliseconds{P2P_LOG_RATE_LIMIT_MILLISECONDS};
    int reconnect_backoff_initial_milliseconds{P2P_RECONNECT_BACKOFF_INITIAL_MILLISECONDS};
    int reconnect_backoff_max_milliseconds{P2P_RECONNECT_BACKOFF_MAX_MILLISECONDS};
    /* Test hook: accept loopback/private addresses from gossip and advertise
       them, so loopback integration tests can exercise peer discovery. */
    bool allow_private_peer_addresses{false};
    /* v1.0.3 (2b) probe-back: after an inbound peer completes the handshake,
       dial source-IP:<our listen port>, exchange hello, and record the address
       as "tried" if chain id and genesis match. Default ON. */
    bool probe_back_enabled{true};
    std::int64_t probe_global_interval_milliseconds{P2P_PROBE_GLOBAL_INTERVAL_MILLISECONDS};
    std::int64_t probe_per_ip_interval_milliseconds{P2P_PROBE_PER_IP_INTERVAL_MILLISECONDS};
    int probe_handshake_timeout_milliseconds{P2P_PROBE_HANDSHAKE_TIMEOUT_MILLISECONDS};
    /* Test hook: port to probe instead of our listen port (0 = listen port). */
    std::uint16_t probe_port_override{0};
};

/* Limits for a node accepting max_inbound inbound peers, at most
   max_per_source of them from one IP. Keeps the active total consistent. */
P2PTransportLimits MakeTransportLimits(
    std::size_t max_inbound,
    std::size_t max_per_source);

/* One inbound peer as seen by the eviction policy. */
struct InboundEvictionCandidate
{
    std::size_t id{0};
    std::string source{};               /* remote IP (no port) */
    bool handshaken{false};
    bool synced{false};                 /* at or near our tip */
    std::int64_t connected_ms{0};
    std::int64_t last_request_ms{0};    /* last getheaders/getblocks/getdata */
    std::int64_t last_block_ms{0};      /* last new block it gave us (0 = never) */
};

/* Picks the inbound peer to drop so a newcomer can take its slot, or -1 when
   every peer is protected. Protected: the longest-connected handshaken
   peers, the peers that most recently gave us a new block, and anyone
   connected within the grace period or still syncing from us. Among the
   rest, prefers an IP with several connections, then synced idle peers,
   then the idlest, then the youngest. Pure function, unit-tested. */
long SelectInboundEvictionVictim(
    const std::vector<InboundEvictionCandidate>& candidates,
    std::int64_t now_ms,
    const P2PTransportLimits& limits);

/* Network-side view of whether this node is following the best chain. */
struct P2PSyncStatus
{
    std::size_t peers{0};               /* handshaken, live connections */
    std::uint64_t local_height{0};
    std::uint64_t best_peer_height{0};  /* highest PoW-verified peer height */
    bool have_peer_height{false};
    std::uint64_t best_advertised_height{0}; /* highest height a connected peer's hello advertised */
    std::uint64_t behind{0};            /* best_peer_height - local_height */
    bool synced{false};                 /* peers > 0, not behind, confirmed recently */
    bool mining_ready{true};
    std::string reason{};               /* why not synced / not mining-ready */
};

struct P2PPeerInfo
{
    std::string address{};
    bool inbound{false};
    bool handshaken{false};
    std::uint64_t claimed_height{0};    /* from the peer's hello */
    std::uint64_t verified_height{0};   /* from PoW-checked headers/blocks */
    std::int64_t last_receive_seconds{0};
    /* v1.0.3 sync progress (additive): "headers", "blocks", "synced", "idle". */
    std::string sync_stage{};
    std::uint64_t headers_verified{0};   /* highest header height this peer verified */
    /* v1.0.3: software version the peer announced ("Q512:1.0.3"); empty when
       the peer never sent one (v1.0.0 - v1.0.2 do not). */
    std::string subver{};
};

/* Optional "subver" message (v1.0.3+): payload is the version string,
   1..64 bytes of printable ASCII (0x20..0x7e). */
inline constexpr std::size_t SUBVER_MAX_LENGTH = 64;
bool IsValidSubver(std::string_view text) noexcept;

/* v1.0.3 node-wide sync progress (additive RPC fields). */
struct P2PSyncProgress
{
    std::string stage{"idle"};           /* "headers", "blocks", "synced", "idle" */
    std::uint64_t headers_verified{0};   /* highest PoW-verified header height seen */
    std::uint64_t headers_total{0};      /* best known target height (peers, checkpoints) */
    bool estimated{false};               /* headers_total came from a checkpoint/time estimate */
    std::uint64_t local_height{0};
    std::uint64_t header_pow_checks{0};  /* RandomX checks run for headers since start */
    std::uint64_t best_known_height{0};  /* max(local, peers' advertised/verified heights, received headers) */
};

/* Blocks a node may trail the best known height and still count as caught up
   (per-block "accepted P2P block" lines instead of the sync summary). */
inline constexpr std::uint64_t SYNC_LOG_CATCHUP_THRESHOLD = 10;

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

    std::vector<P2PPeerInfo> GetPeerInfo() const;

    /* Current sync / mining-gate state. Takes peer then chain locks in turn,
       never both at once. Logs transitions of the mining gate. */
    P2PSyncStatus GetSyncStatus();

    /* Peers that are always re-dialled when not connected (addnode, seeds,
       RPC addnode). */
    void AddPersistentPeer(const NetworkEndpoint& endpoint);
    std::vector<NetworkEndpoint> GetPersistentPeers() const;

    /* When true (peers configured), losing every peer pauses mining. */
    void SetExpectPeers(bool expect);

    /* One reconnection round: re-dial persistent peers that are not
       connected, then fill free outbound slots from gossip with back-off.
       Returns the number of new connections. Logs only real new links. */
    std::size_t MaintainConnections();

    /* Connect, reporting whether a new link was made (false when the peer
       was already connected). */
    bool Connect(
        const NetworkEndpoint& endpoint,
        bool& newly_connected);

    /* Addr-gossip book: remember a peer so outbound slots can be filled. */
    void RememberAddress(const NetworkEndpoint& endpoint);
    std::vector<NetworkEndpoint> GetKnownAddresses() const;
    /* Probe-back statistics (v1.0.3, 2b), for tests and diagnostics. */
    std::uint64_t GetProbeAttemptCount() const noexcept { return probe_attempts_.load(); }
    std::uint64_t GetProbeSuccessCount() const noexcept { return probe_successes_.load(); }

    /* Address book halves (v1.0.3), for tests and diagnostics. */
    std::vector<NetworkEndpoint> GetTriedAddresses() const;
    std::vector<NetworkEndpoint> GetNewAddresses() const;
    std::size_t GetOutboundPeerCount() const;


    std::size_t GetOwnedPeerWorkerCount() const;

    std::size_t GetActivePeerWorkerCount() const;

    std::size_t GetTransactionAdmissionAttemptCount() const noexcept;

    /* Inbound connections refused (per-IP cap or all peers protected) and
       inbound peers evicted to admit a newcomer, since start. */
    std::uint64_t GetInboundRejectCount() const noexcept;
    std::uint64_t GetInboundEvictionCount() const noexcept;

    /* Milliseconds until an outbound endpoint that dropped us before the
       handshake may be re-dialled (0 = now). */
    std::int64_t GetReconnectDelayMilliseconds(
        const NetworkEndpoint& endpoint) const;

    const P2PTransportLimits& GetTransportLimits() const noexcept
    {
        return transport_limits_;
    }

    /* v1.0.3 sync progress (read-only). */
    P2PSyncProgress GetSyncProgress();
    /* True while the local tip trails the best known height by more than
       SYNC_LOG_CATCHUP_THRESHOLD blocks (initial block download). */
    bool IsInitialBlockDownload();
    /* Called by the node for every accepted P2P block that became the tip.
       While in initial block download it prints nothing (LogBlockProgress
       prints the throttled summary); once caught up it returns true and the
       caller prints the per-block line. */
    bool ShouldLogAcceptedBlock(std::uint64_t local_height);
    std::uint64_t GetHeaderPowCheckCount() const { return verified_headers_.PowChecks(); }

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
    void RememberGossipAddress(const NetworkEndpoint& endpoint);
    bool AddressAllowedForGossip(const NetworkEndpoint& endpoint) const;
    bool AcceptAddrMessage(const std::shared_ptr<Peer>& peer);
    bool HasInboundPeerFromHost(const std::string& host) const;
    void QueueProbeBack(const std::shared_ptr<Peer>& peer);
    void ProbeLoop();
    bool ProbeEndpoint(const std::string& host, std::uint16_t port);

    void BroadcastTransactionExcept(
        const Transaction& transaction,
        const std::shared_ptr<Peer>& excluded_peer);

    bool SendMessage(
        const std::shared_ptr<Peer>& peer,
        const std::string& command,
        const Bytes& payload,
        bool relay = false);

    /* Returns false on error/close. idle is set when no message started
       within idle_timeout_milliseconds (only after the handshake). */
    bool ReceiveMessage(
        const std::shared_ptr<Peer>& peer,
        std::string& command,
        Bytes& payload,
        int idle_timeout_milliseconds,
        bool& idle);

    /* Periodic tip poll, stall and dead-link detection. false = drop peer. */
    bool PeerHousekeeping(
        const std::shared_ptr<Peer>& peer);

    void NoteLocatorHeight(
        const std::shared_ptr<Peer>& peer,
        const BlockLocatorRequest& request);

    void NotePeerHeight(
        const std::shared_ptr<Peer>& peer,
        const BlockHash& hash);

    bool IsSelfConnection(
        const std::string& inbound_endpoint);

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

    /* v1.0.3: node-wide cache of headers that passed proof of work. */
    VerifiedHeaderCache verified_headers_{};
    std::atomic<std::uint64_t> headers_verified_height_{0};
    std::atomic<std::uint64_t> header_phase_base_{0};
    std::atomic<bool> header_phase_active_{false};
    std::atomic<std::int64_t> last_header_progress_log_ms_{0};
    std::atomic<std::int64_t> last_block_progress_log_ms_{0};
    std::atomic<std::uint64_t> block_progress_log_height_{0};
    /* Highest height any peer advertised in its hello (never lowered). */
    std::atomic<std::uint64_t> best_advertised_height_{0};
    void NoteVerifiedHeaderHeight(std::uint64_t height);
    /* v1.0.3 (1b): patience / eviction accounting for peers behind us. */
    void NoteBehindRequester(const std::shared_ptr<Peer>& peer);
    bool PeerIsBehindUs(const std::shared_ptr<Peer>& peer) const;
    void BeginHeaderPhase();
    void LogBlockProgress(std::uint64_t local_height);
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
    /* Split address book (v1.0.3): "tried" holds addresses we reached with a
       completed handshake (the only ones advertised); "new" holds dial
       candidates learned from `addr` messages (never re-advertised). */
    std::vector<NetworkEndpoint> known_addresses_{};   /* tried */
    std::vector<NetworkEndpoint> new_addresses_{};     /* new */

    mutable std::mutex persistent_mutex_;
    std::vector<NetworkEndpoint> persistent_peers_{};
    std::map<std::string, std::chrono::steady_clock::time_point> dial_backoff_{};
    std::vector<std::string> self_addresses_{};

    mutable std::mutex sync_mutex_;
    bool expect_peers_{false};
    bool ever_had_peer_{false};
    bool ever_confirmed_{false};
    std::chrono::steady_clock::time_point last_peer_seen_{};
    std::chrono::steady_clock::time_point behind_since_{};
    bool behind_tracking_{false};
    bool last_mining_ready_{true};
    bool mining_gate_logged_{false};
    std::string last_gate_reason_{};
    std::int64_t last_confirm_ms_{0};

    struct RateLimitedLog
    {
        std::int64_t last_ms{0};
        std::uint64_t suppressed{0};
    };
    void LogRateLimited(RateLimitedLog& log, const std::string& message);
    void NoteOutboundEarlyDrop(const std::shared_ptr<Peer>& peer);
    void NoteOutboundHandshake(const std::shared_ptr<Peer>& peer);
    bool ReconnectAllowed(const std::string& endpoint) const;

    std::mutex log_mutex_;
    RateLimitedLog reject_log_{};
    RateLimitedLog evict_log_{};
    std::atomic<std::uint64_t> inbound_rejects_{0};
    std::atomic<std::uint64_t> inbound_evictions_{0};

    struct ReconnectState
    {
        unsigned failures{0};
        std::int64_t next_ms{0};
    };
    mutable std::mutex reconnect_mutex_;
    std::map<std::string, ReconnectState> reconnect_{};

    mutable std::mutex orphan_mutex_;
    std::map<BlockHash, Block> orphans_{};

    std::thread ipv4_accept_thread_;
    std::thread probe_thread_;
    std::mutex probe_mutex_;
    std::condition_variable probe_cv_;
    std::deque<std::string> probe_queue_;
    std::unordered_map<std::string, std::int64_t> probe_history_;   /* ip -> last probe ms */
    std::int64_t last_probe_ms_{0};
    std::uint16_t listen_port_{0};
    std::atomic<std::uint64_t> probe_attempts_{0};
    std::atomic<std::uint64_t> probe_successes_{0};
    std::thread ipv6_accept_thread_;
};

} // namespace q512
