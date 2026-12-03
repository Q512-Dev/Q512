#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "compat/net.hpp"

namespace q512 {

inline constexpr std::size_t MAX_RESOLVED_ENDPOINTS = 32;

struct NetworkEndpoint
{
    std::string host{};
    std::uint16_t port{0};

    bool operator==(const NetworkEndpoint&) const = default;
};

struct ResolvedEndpoint
{
    sockaddr_storage address{};
    socklen_t length{0};
    int family{AF_UNSPEC};
    NetworkEndpoint endpoint{};
};

bool ParseNetworkPort(
    const std::string& value,
    std::uint16_t& port);

bool ParseEndpoint(
    const std::string& value,
    NetworkEndpoint& endpoint);

std::string RenderEndpoint(
    const NetworkEndpoint& endpoint);

bool EndpointFromSockaddr(
    const sockaddr* address,
    socklen_t length,
    NetworkEndpoint& endpoint);

bool ResolveEndpoint(
    const NetworkEndpoint& endpoint,
    std::vector<ResolvedEndpoint>& resolved);

} // namespace q512
