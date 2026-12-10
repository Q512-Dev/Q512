#include "test_require.hpp"

#include <iostream>

#include "node/address_policy.hpp"
#include "node/endpoint.hpp"

using namespace q512;

static AddressClass C(const char* host, std::uint16_t port = 51212)
{
    return ClassifyAddress(NetworkEndpoint{host, port});
}

int main()
{
    Q512_REQUIRE(C("8.8.8.8") == AddressClass::Public);
    Q512_REQUIRE(C("167.99.161.89") == AddressClass::Public);
    Q512_REQUIRE(C("1.1.1.1") == AddressClass::Public);
    Q512_REQUIRE(C("127.0.0.1") == AddressClass::Loopback);
    Q512_REQUIRE(C("127.255.0.9") == AddressClass::Loopback);
    Q512_REQUIRE(C("0.0.0.0") == AddressClass::Unspecified);
    Q512_REQUIRE(C("10.1.2.3") == AddressClass::Private);
    Q512_REQUIRE(C("172.16.0.1") == AddressClass::Private);
    Q512_REQUIRE(C("172.31.255.255") == AddressClass::Private);
    Q512_REQUIRE(C("172.15.0.1") == AddressClass::Public);
    Q512_REQUIRE(C("172.32.0.1") == AddressClass::Public);
    Q512_REQUIRE(C("192.168.1.1") == AddressClass::Private);
    Q512_REQUIRE(C("100.64.0.1") == AddressClass::Cgnat);
    Q512_REQUIRE(C("100.127.0.1") == AddressClass::Cgnat);
    Q512_REQUIRE(C("100.63.0.1") == AddressClass::Public);
    Q512_REQUIRE(C("169.254.1.1") == AddressClass::LinkLocal);
    Q512_REQUIRE(C("224.0.0.1") == AddressClass::Multicast);
    Q512_REQUIRE(C("239.1.1.1") == AddressClass::Multicast);
    Q512_REQUIRE(C("255.255.255.255") == AddressClass::Reserved);
    Q512_REQUIRE(C("240.0.0.1") == AddressClass::Reserved);
    Q512_REQUIRE(C("192.0.2.1") == AddressClass::Reserved);
    Q512_REQUIRE(C("example.com") == AddressClass::Hostname);
    Q512_REQUIRE(C("localhost") == AddressClass::Hostname);
    Q512_REQUIRE(C("") == AddressClass::Hostname);
    Q512_REQUIRE(C("8.8.8.8", 0) == AddressClass::BadPort);
    Q512_REQUIRE(C("2606:4700:4700::1111") == AddressClass::Public);
    Q512_REQUIRE(C("::1") == AddressClass::Loopback);
    Q512_REQUIRE(C("::") == AddressClass::Unspecified);
    Q512_REQUIRE(C("fe80::1") == AddressClass::LinkLocal);
    Q512_REQUIRE(C("fd00::1") == AddressClass::Private);
    Q512_REQUIRE(C("ff02::1") == AddressClass::Multicast);
    Q512_REQUIRE(C("::ffff:8.8.8.8") == AddressClass::Reserved);
    Q512_REQUIRE(IsPublicPeerAddress(NetworkEndpoint{"8.8.8.8", 51212}));
    Q512_REQUIRE(!IsPublicPeerAddress(NetworkEndpoint{"127.0.0.1", 51212}));
    std::cout << "address_policy_tests: ok\n";
    return 0;
}
