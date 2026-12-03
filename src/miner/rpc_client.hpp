#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace q512::miner {

enum class RpcCallResult : std::uint8_t
{
    Response,
    NotSent,
    Uncertain
};

class RpcClient
{
public:
    RpcClient(
        std::string host,
        std::uint16_t port,
        int timeout_milliseconds = 5000);
    void SetCancelFlag(const std::atomic<bool>* flag) { cancel_ = flag; }
    bool Call(const std::string& request, std::string& response) const;
    RpcCallResult CallDetailed(
        const std::string& request,
        std::string& response) const;

private:
    std::string host_;
    std::uint16_t port_;
    int timeout_milliseconds_;
    const std::atomic<bool>* cancel_ = nullptr;
};

} // namespace q512::miner
