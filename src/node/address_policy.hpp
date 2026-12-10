#pragma once

#include <cstdint>
#include <string_view>

#include "node/endpoint.hpp"

namespace q512 {

/*
 * Address hygiene for peer gossip (v1.0.3, item 2a).
 *
 * Only public IP literals are accepted from `addr` messages and only public
 * IP literals are ever advertised. Hostnames are rejected outright so a
 * hostile peer cannot make us run DNS lookups or dial arbitrary names.
 */
enum class AddressClass
{
    Public,        /* globally routable IP literal */
    Hostname,      /* not an IP literal */
    Unspecified,   /* 0.0.0.0/8, :: */
    Loopback,      /* 127/8, ::1 */
    Private,       /* 10/8, 172.16/12, 192.168/16, fc00::/7 */
    LinkLocal,     /* 169.254/16, fe80::/10 */
    Cgnat,         /* 100.64/10 */
    Multicast,     /* 224/4, ff00::/8 */
    Reserved,      /* 240/4, broadcast, documentation ranges, IPv4-mapped IPv6 */
    BadPort        /* port 0 */
};

AddressClass ClassifyAddress(const NetworkEndpoint& endpoint) noexcept;
bool IsPublicPeerAddress(const NetworkEndpoint& endpoint) noexcept;

} // namespace q512
