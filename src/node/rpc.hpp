#pragma once

#include <atomic>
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

    std::string GetBlock(
        const std::string& request);

    std::string GetPeerInfo();

    std::string GetMiningInfo();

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
};

} // namespace q512
