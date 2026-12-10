#include "node/address_policy.hpp"

#include <array>

#include <cstring>
#include "compat/net.hpp"

namespace q512 {

namespace {

AddressClass ClassifyV4(const std::array<std::uint8_t, 4>& b) noexcept
{
    if (b[0] == 0) return AddressClass::Unspecified;
    if (b[0] == 10) return AddressClass::Private;
    if (b[0] == 127) return AddressClass::Loopback;
    if (b[0] == 100 && (b[1] & 0xc0) == 0x40) return AddressClass::Cgnat;
    if (b[0] == 169 && b[1] == 254) return AddressClass::LinkLocal;
    if (b[0] == 172 && (b[1] & 0xf0) == 16) return AddressClass::Private;
    if (b[0] == 192 && b[1] == 168) return AddressClass::Private;
    if (b[0] == 192 && b[1] == 0 && b[2] == 2) return AddressClass::Reserved;   /* TEST-NET-1 */
    if (b[0] == 198 && b[1] == 51 && b[2] == 100) return AddressClass::Reserved;
    if (b[0] == 203 && b[1] == 0 && b[2] == 113) return AddressClass::Reserved;
    if (b[0] == 198 && (b[1] == 18 || b[1] == 19)) return AddressClass::Reserved; /* benchmarking */
    if (b[0] >= 224 && b[0] <= 239) return AddressClass::Multicast;
    if (b[0] >= 240) return AddressClass::Reserved;   /* includes 255.255.255.255 */
    return AddressClass::Public;
}

AddressClass ClassifyV6(const std::array<std::uint8_t, 16>& b) noexcept
{
    bool first_ten_zero = true;
    for (int i = 0; i < 10; ++i) if (b[i] != 0) first_ten_zero = false;
    bool first_fifteen_zero = first_ten_zero;
    for (int i = 10; i < 15; ++i) if (b[i] != 0) first_fifteen_zero = false;
    if (first_fifteen_zero && b[15] == 0) return AddressClass::Unspecified;
    if (first_fifteen_zero && b[15] == 1) return AddressClass::Loopback;
    if (first_ten_zero && b[10] == 0xff && b[11] == 0xff) return AddressClass::Reserved; /* IPv4-mapped */
    if ((b[0] & 0xfe) == 0xfc) return AddressClass::Private;
    if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) return AddressClass::LinkLocal;
    if (b[0] == 0xff) return AddressClass::Multicast;
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0d && b[3] == 0xb8) return AddressClass::Reserved;
    return AddressClass::Public;
}

} // namespace

AddressClass ClassifyAddress(const NetworkEndpoint& endpoint) noexcept
{
    if (endpoint.port == 0) return AddressClass::BadPort;
    if (endpoint.host.empty() || endpoint.host.size() > 253) return AddressClass::Hostname;
    in_addr v4{};
    if (inet_pton(AF_INET, endpoint.host.c_str(), &v4) == 1) {
        std::array<std::uint8_t, 4> b{};
        std::memcpy(b.data(), &v4, 4);
        return ClassifyV4(b);
    }
    in6_addr v6{};
    if (inet_pton(AF_INET6, endpoint.host.c_str(), &v6) == 1) {
        std::array<std::uint8_t, 16> b{};
        std::memcpy(b.data(), &v6, 16);
        return ClassifyV6(b);
    }
    return AddressClass::Hostname;
}

bool IsPublicPeerAddress(const NetworkEndpoint& endpoint) noexcept
{
    return ClassifyAddress(endpoint) == AddressClass::Public;
}

} // namespace q512
