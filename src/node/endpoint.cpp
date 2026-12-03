#include "node/endpoint.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <set>
#include <utility>

namespace q512 {

namespace {

constexpr std::size_t MAX_ENDPOINT_HOST_LENGTH = 255;

bool ValidHostText(
    const std::string& host)
{
    if (host.empty() ||
        host.size() > MAX_ENDPOINT_HOST_LENGTH) {
        return false;
    }

    return std::none_of(
        host.begin(),
        host.end(),
        [](unsigned char c) {
            return std::isspace(c) != 0 ||
                c == '[' || c == ']';
        });
}

bool ValidIPv6Literal(
    const std::string& host)
{
    const std::size_t scope = host.find('%');

    if (scope == 0 ||
        (scope != std::string::npos &&
         (scope + 1 >= host.size() ||
          host.find('%', scope + 1) !=
              std::string::npos))) {
        return false;
    }

    const std::string address =
        host.substr(0, scope);
    in6_addr parsed{};

    return inet_pton(
        AF_INET6,
        address.c_str(),
        &parsed) == 1;
}

} // namespace

bool ParseNetworkPort(
    const std::string& value,
    std::uint16_t& port)
{
    if (value.empty()) {
        return false;
    }

    std::uint32_t parsed = 0;

    for (const char c : value) {
        if (c < '0' || c > '9') {
            return false;
        }

        const std::uint32_t digit =
            static_cast<std::uint32_t>(c - '0');

        if (parsed >
            (65535 - digit) / 10) {
            return false;
        }

        parsed =
            parsed * 10 +
            digit;
    }

    if (parsed == 0) {
        return false;
    }

    port = static_cast<std::uint16_t>(parsed);
    return true;
}

bool ParseEndpoint(
    const std::string& value,
    NetworkEndpoint& endpoint)
{
    if (value.empty()) {
        return false;
    }

    std::string host;
    std::string port_text;

    if (value.front() == '[') {
        const std::size_t closing =
            value.find(']');

        if (closing == std::string::npos ||
            closing <= 1 ||
            closing + 1 >= value.size() ||
            value[closing + 1] != ':' ||
            value.find('[', 1) != std::string::npos ||
            value.find(']', closing + 1) !=
                std::string::npos) {
            return false;
        }

        host = value.substr(1, closing - 1);
        port_text = value.substr(closing + 2);

        if (!ValidIPv6Literal(host)) {
            return false;
        }
    }
    else {
        const std::size_t separator =
            value.find(':');

        if (separator == std::string::npos ||
            separator == 0 ||
            separator + 1 >= value.size() ||
            separator != value.rfind(':')) {
            return false;
        }

        host = value.substr(0, separator);
        port_text = value.substr(separator + 1);
    }

    std::uint16_t port = 0;

    if (!ValidHostText(host) ||
        !ParseNetworkPort(port_text, port)) {
        return false;
    }

    endpoint.host = std::move(host);
    endpoint.port = port;
    return true;
}

std::string RenderEndpoint(
    const NetworkEndpoint& endpoint)
{
    if (endpoint.host.find(':') !=
        std::string::npos) {
        return "[" + endpoint.host + "]:" +
            std::to_string(endpoint.port);
    }

    return endpoint.host + ":" +
        std::to_string(endpoint.port);
}

bool EndpointFromSockaddr(
    const sockaddr* address,
    socklen_t length,
    NetworkEndpoint& endpoint)
{
    if (address == nullptr) {
        return false;
    }

    char host[INET6_ADDRSTRLEN]{};
    std::uint16_t port = 0;
    std::string host_text;

    if (address->sa_family == AF_INET) {
        if (length < sizeof(sockaddr_in)) {
            return false;
        }

        const auto* ipv4 =
            reinterpret_cast<const sockaddr_in*>(
                address);

        if (inet_ntop(
                AF_INET,
                &ipv4->sin_addr,
                host,
                sizeof(host)) == nullptr) {
            return false;
        }

        host_text = host;
        port = ntohs(ipv4->sin_port);
    }
    else if (address->sa_family == AF_INET6) {
        if (length < sizeof(sockaddr_in6)) {
            return false;
        }

        const auto* ipv6 =
            reinterpret_cast<const sockaddr_in6*>(
                address);

        if (IN6_IS_ADDR_V4MAPPED(
                &ipv6->sin6_addr)) {
            in_addr mapped{};

            std::memcpy(
                &mapped,
                &ipv6->sin6_addr.s6_addr[12],
                sizeof(mapped));

            if (inet_ntop(
                    AF_INET,
                    &mapped,
                    host,
                    sizeof(host)) == nullptr) {
                return false;
            }

            host_text = host;
        }
        else {
            if (inet_ntop(
                    AF_INET6,
                    &ipv6->sin6_addr,
                    host,
                    sizeof(host)) == nullptr) {
                return false;
            }

            host_text = host;

            if (ipv6->sin6_scope_id != 0) {
                host_text += "%" +
                    std::to_string(
                        ipv6->sin6_scope_id);
            }
        }

        port = ntohs(ipv6->sin6_port);
    }
    else {
        return false;
    }

    endpoint.host = std::move(host_text);
    endpoint.port = port;
    return true;
}

bool ResolveEndpoint(
    const NetworkEndpoint& endpoint,
    std::vector<ResolvedEndpoint>& resolved)
{
    resolved.clear();

    if (!ValidHostText(endpoint.host) ||
        endpoint.port == 0) {
        return false;
    }

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_NUMERICSERV;

    addrinfo* results = nullptr;

    const std::string port =
        std::to_string(endpoint.port);

    if (getaddrinfo(
            endpoint.host.c_str(),
            port.c_str(),
            &hints,
            &results) != 0) {
        return false;
    }

    const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)>
        results_owner(results, freeaddrinfo);

    std::set<std::string> unique;

    for (const addrinfo* current = results;
         current != nullptr &&
         resolved.size() < MAX_RESOLVED_ENDPOINTS;
         current = current->ai_next) {
        if ((current->ai_family != AF_INET &&
             current->ai_family != AF_INET6) ||
            current->ai_addr == nullptr ||
            current->ai_addrlen <= 0 ||
            static_cast<std::size_t>(
                current->ai_addrlen) >
                sizeof(sockaddr_storage)) {
            continue;
        }

        NetworkEndpoint numeric;

        if (!EndpointFromSockaddr(
                current->ai_addr,
                static_cast<socklen_t>(
                    current->ai_addrlen),
                numeric)) {
            continue;
        }

        const std::string key =
            RenderEndpoint(numeric);

        if (!unique.insert(key).second) {
            continue;
        }

        ResolvedEndpoint candidate;
        candidate.family = current->ai_family;
        candidate.length =
            static_cast<socklen_t>(
                current->ai_addrlen);
        candidate.endpoint =
            std::move(numeric);

        std::memcpy(
            &candidate.address,
            current->ai_addr,
            current->ai_addrlen);

        resolved.push_back(
            std::move(candidate));
    }

    return !resolved.empty();
}

} // namespace q512
