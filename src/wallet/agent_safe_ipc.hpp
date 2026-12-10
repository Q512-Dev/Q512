#pragma once
#include <memory>
#include "wallet/cargo_read.hpp"
#include "wallet/agent_safe_adapter.hpp"
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace q512 {

struct AgentSafeIpcTransportLimits
{
    std::uint64_t request_timeout_milliseconds{15000};
    std::uint64_t response_timeout_milliseconds{15000};
    int response_socket_buffer_bytes{0};
};

class AgentSafeIpcServer {
public:
    static constexpr std::size_t MAX_REQUEST = 64 * 1024;
    static constexpr std::size_t MAX_RESPONSE = 2 * 1024 * 1024;
    using OutputProvider = std::function<bool(std::vector<WalletOutput>&)>;
    using Submitter = AgentSafeWalletService::Submitter;
    using Rotator = std::function<bool(const std::string&)>;
    /* v1.0.3 cargo.read: fetch a confirmed transaction. `blockhash` (64 hex)
       or `height` locates the block; `tx_hex`, when non-empty, is a raw
       transaction supplied by the caller. Returns false with `error` set. */
    struct CargoLookup
    {
        std::string txid;
        std::string blockhash;
        bool have_height{false};
        std::uint64_t height{0};
        std::string tx_hex;
    };
    using CargoFetcher = std::function<bool(const CargoLookup&, Transaction&, std::string& error)>;
    void SetCargoFetcher(CargoFetcher fetcher) { cargo_fetcher_ = std::move(fetcher); }
    AgentSafeIpcServer(AgentSafeWalletAdapter&, Network, const ChainParams&, OutputProvider, Submitter, Rotator = {}, AgentSafeIpcTransportLimits = {});
    ~AgentSafeIpcServer();
    bool Start(const std::string& path, std::string& error);
    void Stop();
    bool ServeOne(std::string& error);
    std::string HandlePayload(const std::string& request);
    static bool Frame(const std::string&, std::string&);
    static bool Unframe(const std::string&, std::string&);
    static bool PeerAllowedForTest(std::uint32_t peer_uid, std::uint32_t effective_uid);
    // Unix: a filesystem socket path. Windows: a local pipe name \\.\pipe\NAME.
    static bool ValidEndpoint(const std::string& endpoint);
    std::size_t GetActiveClientCount() const;
private:
    CargoFetcher cargo_fetcher_;
    AgentSafeWalletAdapter& adapter_; Network network_; const ChainParams& params_; OutputProvider outputs_; Submitter submitter_; Rotator rotator_; AgentSafeIpcTransportLimits transport_limits_; int listen_fd_{-1}; int active_client_fd_{-1}; bool stopping_{false}; std::string path_; mutable std::mutex transport_mutex_;
#ifdef _WIN32
    /* Named-pipe transport: one reusable pipe instance (never a gap in which
       another process could claim the name), an event to stop waits, and a
       connect that may stay pending across ServeOne calls. */
    void* pipe_{nullptr}; void* stop_event_{nullptr}; void* connect_event_{nullptr};
    std::shared_ptr<void> connect_overlapped_; bool connect_pending_{false}; bool serving_{false};
#endif
    std::string Dispatch(const std::string& request);
};
}
