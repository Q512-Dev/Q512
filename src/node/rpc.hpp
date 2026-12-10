#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "chain/chain.hpp"
#include "node/db.hpp"
#include "node/mempool.hpp"
#include "node/p2p.hpp"

#include "node/upnp.hpp"

namespace q512 {

struct RPCTransportLimits
{
    std::size_t max_active_clients{32};
    std::uint64_t request_timeout_milliseconds{15000};
};

class RPCServer
{
public:
    using BlockBroadcaster =
        std::function<void(const Block&)>;

    RPCServer(
        NodeDB& db,
        ChainState& chain,
        std::mutex& chain_mutex,
        P2PServer& p2p,
        Mempool& mempool,
        BlockBroadcaster block_broadcaster = {},
        RPCTransportLimits transport_limits = {});

    ~RPCServer();

    RPCServer(const RPCServer&) = delete;
    RPCServer& operator=(const RPCServer&) = delete;

    bool Start(
        std::uint16_t port);

    void Stop();

    /* Wake miners waiting in waitfornewblock; call after the active tip moves.
       The two-argument form does not lock chain_mutex_, so it is safe from a
       P2P accept callback that already holds that mutex. */
    /* Optional UPnP manager behind the setupnp RPC (may stay null). */
    void SetUPnPManager(UPnPManager* upnp) { upnp_ = upnp; }

    void NotifyTipChanged();
    void NotifyTipChanged(
        const BlockHash& tip,
        std::uint64_t height);

    /* Socket-independent request dispatch for embedding and focused tests. */
    std::string HandleRequest(
        const std::string& request);

    std::size_t GetActiveClientCount() const;
    std::size_t GetOwnedWorkerCount() const;

private:
    struct ClientWorker
    {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> completed;
    };

    void AcceptLoop();

    void ReapCompletedWorkers();

    void ClientLoop(
        int fd,
        const std::shared_ptr<std::atomic<bool>>& completed);

    bool ReceiveRequest(
        int fd,
        std::string& request);

    bool SendResponse(
        int fd,
        const std::string& response);

    std::string GetBlockchainInfo();

    std::string GetVersion();

    std::string GetBlock(
        const std::string& request);

    std::string GetPeerInfo();

    std::string GetMiningInfo();

    std::string WaitForNewBlock(
        const std::string& request);

    std::string GetBlockTemplate(
        const std::string& request);

    std::string SubmitBlock(
        const std::string& request);

    std::string SendRawTransaction(
        const std::string& request);

    std::string ListWalletUnspent(
        const std::string& request);

    std::string ScanWalletTransactions(
        const std::string& request);

    /* v1.0.3 builder RPC (read-only, loopback). */
    std::string GetBlockVerbose(const std::string& request);
    std::string GetTransactionRpc(const std::string& request);
    std::string GetAddressBalance(const std::string& request);
    std::string GetRichList(const std::string& request);
    std::string ListCargo(const std::string& request);
    std::string TransactionJson(const Transaction& transaction, std::size_t index, bool include_hex) const;
    bool LoadActiveBlock(const BlockHash& hash, Block& block, Bytes& serialized, std::uint64_t& height) const;

    std::string AddNode(
        const std::string& request);

    std::string SetUPnP(
        const std::string& request);

    UPnPManager* upnp_{nullptr};

    NodeDB& db_;
    ChainState& chain_;
    std::mutex& chain_mutex_;
    P2PServer& p2p_;
    Mempool& mempool_;
    BlockBroadcaster block_broadcaster_;
    RPCTransportLimits transport_limits_;

    int listen_fd_{-1};

    std::mutex lifecycle_mutex_;
    bool running_{false};

    std::thread accept_thread_;

    mutable std::mutex clients_mutex_;
    std::set<int> client_fds_;

    mutable std::mutex workers_mutex_;
    std::vector<ClientWorker> client_workers_;

    std::mutex tip_wait_mutex_;
    std::condition_variable tip_cv_;
    std::atomic<bool> tip_wait_stop_{false};
    BlockHash notified_tip_{};
    std::uint64_t notified_height_{0};
    std::uint64_t tip_notify_seq_{0};
};

} // namespace q512
