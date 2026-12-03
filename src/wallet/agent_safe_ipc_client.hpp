#pragma once

#include <cstddef>
#include <string>

namespace q512 {

struct AgentSafeIpcClientResult
{
    bool success{false};

    std::string request_id;
    std::string result_json;

    std::string error_code;
    std::string error_message;

    std::string transport_error;

    bool ApplicationError() const noexcept
    {
        return !success &&
               transport_error.empty() &&
               !error_code.empty();
    }
};

class AgentSafeIpcClient
{
public:
    static constexpr std::size_t MAX_REQUEST =
        64 * 1024;

    static constexpr std::size_t MAX_RESPONSE =
        2 * 1024 * 1024;

    explicit AgentSafeIpcClient(
        std::string socket_path);

    AgentSafeIpcClientResult Call(
        const std::string& token,
        const std::string& method,
        const std::string& params_json,
        const std::string& request_id = {}) const;

private:
    std::string socket_path_;
};

}
