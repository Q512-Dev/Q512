#include "test_require.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <vector>

#include "node/endpoint.hpp"

using namespace q512;

int main()
{
    NetworkEndpoint endpoint;

    Q512_REQUIRE(
        ParseEndpoint(
            "127.0.0.1:51212",
            endpoint));
    Q512_REQUIRE(endpoint.host == "127.0.0.1");
    Q512_REQUIRE(endpoint.port == 51212);
    Q512_REQUIRE(
        RenderEndpoint(endpoint) ==
        "127.0.0.1:51212");

    Q512_REQUIRE(
        ParseEndpoint(
            "node.example:51214",
            endpoint));
    Q512_REQUIRE(endpoint.host == "node.example");
    Q512_REQUIRE(endpoint.port == 51214);
    Q512_REQUIRE(
        RenderEndpoint(endpoint) ==
        "node.example:51214");

    Q512_REQUIRE(
        ParseEndpoint(
            "[2001:db8::1]:51212",
            endpoint));
    Q512_REQUIRE(endpoint.host == "2001:db8::1");
    Q512_REQUIRE(endpoint.port == 51212);
    Q512_REQUIRE(
        RenderEndpoint(endpoint) ==
        "[2001:db8::1]:51212");

    Q512_REQUIRE(
        ParseEndpoint(
            "[fe80::1%lo]:51212",
            endpoint));
    Q512_REQUIRE(
        RenderEndpoint(endpoint) ==
        "[fe80::1%lo]:51212");

    const std::array<const char*, 22> malformed{
        "",
        "localhost",
        ":51212",
        "localhost:",
        "localhost:0",
        "localhost:65536",
        "localhost:1844674407370955161618544",
        "localhost:-1",
        "localhost:1:2",
        "2001:db8::1:51212",
        "[2001:db8::1]",
        "[2001:db8::1]51212",
        "[2001:db8::1]:",
        "[2001:db8::1]:1:2",
        "[]:51212",
        "[localhost]:51212",
        "[not::ipv6]:51212",
        "[2001:db8::1%]:51212",
        " localhost:51212",
        "localhost :51212",
        "localhost: 51212",
        "localhost:51212 "
    };

    for (const char* value : malformed) {
        NetworkEndpoint rejected{"unchanged", 1};
        Q512_REQUIRE(
            !ParseEndpoint(value, rejected));
        Q512_REQUIRE(
            rejected ==
            NetworkEndpoint{"unchanged", 1});
    }

    std::vector<ResolvedEndpoint> resolved;

    Q512_REQUIRE(
        ResolveEndpoint(
            NetworkEndpoint{"localhost", 51212},
            resolved));
    Q512_REQUIRE(!resolved.empty());
    Q512_REQUIRE(
        resolved.size() <=
        MAX_RESOLVED_ENDPOINTS);

    for (const auto& candidate : resolved) {
        Q512_REQUIRE(
            candidate.family == AF_INET ||
            candidate.family == AF_INET6);
        Q512_REQUIRE(candidate.length > 0);
        Q512_REQUIRE(candidate.endpoint.port == 51212);
        Q512_REQUIRE(
            !RenderEndpoint(
                candidate.endpoint).empty());
    }

    sockaddr_in ipv4{};
    ipv4.sin_family = AF_INET;
    ipv4.sin_port = htons(51212);
    Q512_REQUIRE(
        inet_pton(
            AF_INET,
            "192.0.2.1",
            &ipv4.sin_addr) == 1);

    Q512_REQUIRE(
        EndpointFromSockaddr(
            reinterpret_cast<const sockaddr*>(
                &ipv4),
            sizeof(ipv4),
            endpoint));
    Q512_REQUIRE(
        RenderEndpoint(endpoint) ==
        "192.0.2.1:51212");

    sockaddr_in6 ipv6{};
    ipv6.sin6_family = AF_INET6;
    ipv6.sin6_port = htons(51214);
    Q512_REQUIRE(
        inet_pton(
            AF_INET6,
            "2001:db8::2",
            &ipv6.sin6_addr) == 1);

    Q512_REQUIRE(
        EndpointFromSockaddr(
            reinterpret_cast<const sockaddr*>(
                &ipv6),
            sizeof(ipv6),
            endpoint));
    Q512_REQUIRE(
        RenderEndpoint(endpoint) ==
        "[2001:db8::2]:51214");

    sockaddr_in6 mapped{};
    mapped.sin6_family = AF_INET6;
    mapped.sin6_port = htons(51212);
    Q512_REQUIRE(
        inet_pton(
            AF_INET6,
            "::ffff:192.0.2.1",
            &mapped.sin6_addr) == 1);

    Q512_REQUIRE(
        EndpointFromSockaddr(
            reinterpret_cast<const sockaddr*>(
                &mapped),
            sizeof(mapped),
            endpoint));
    Q512_REQUIRE(
        RenderEndpoint(endpoint) ==
        "192.0.2.1:51212");

    return 0;
}
