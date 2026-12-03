#include "miner/rpc_client.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <limits>

namespace q512::miner {
namespace {
constexpr std::size_t MAX_RESPONSE = 2 * 1024 * 1024 + 512 * 1024;
bool ContentLength(const std::string& response, std::size_t header_end, std::size_t& length)
{
    constexpr char key[] = "Content-Length: ";
    const std::size_t begin = response.find(key);
    if (begin == std::string::npos || begin >= header_end) return false;
    std::size_t position = begin + sizeof(key) - 1;
    if (position >= header_end || response[position] < '0' || response[position] > '9') return false;
    std::size_t parsed = 0;
    while (position < header_end && response[position] >= '0' && response[position] <= '9') {
        const std::size_t digit = static_cast<std::size_t>(response[position] - '0');
        if (parsed > (std::numeric_limits<std::size_t>::max() - digit) / 10) return false;
        parsed = parsed * 10 + digit;
        ++position;
    }
    if (position + 1 >= header_end || response[position] != '\r' || response[position + 1] != '\n') return false;
    length = parsed;
    return true;
}
bool SendAll(int fd, const std::string& value, std::size_t& transmitted) { transmitted = 0; while (transmitted < value.size()) { const ssize_t sent = send(fd, value.data() + transmitted, value.size() - transmitted, MSG_NOSIGNAL); if (sent < 0 && errno == EINTR) continue; if (sent <= 0) return false; transmitted += static_cast<std::size_t>(sent); } return true; }
bool ConnectWithTimeout(int fd, const sockaddr* address, socklen_t length, int timeout_milliseconds)
{
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return false;
    int result = connect(fd, address, length);
    if (result < 0 && errno == EINPROGRESS) {
        pollfd descriptor{}; descriptor.fd = fd; descriptor.events = POLLOUT;
        do { result = poll(&descriptor, 1, timeout_milliseconds); } while (result < 0 && errno == EINTR);
        int error = 0; socklen_t error_size = sizeof(error);
        if (result <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_size) < 0 || error != 0) return false;
    }
    else if (result < 0) return false;
    return fcntl(fd, F_SETFL, flags) == 0;
}
}
RpcClient::RpcClient(std::string host, std::uint16_t port, int timeout_milliseconds) : host_(std::move(host)), port_(port), timeout_milliseconds_(timeout_milliseconds > 0 ? timeout_milliseconds : 5000) {}
bool RpcClient::Call(const std::string& request, std::string& response) const
{
    return CallDetailed(request, response) == RpcCallResult::Response;
}
RpcCallResult RpcClient::CallDetailed(const std::string& request, std::string& response) const
{
    if (request.empty() || request.size() > 2 * 1024 * 1024) return RpcCallResult::NotSent;
    addrinfo hints{}; hints.ai_socktype = SOCK_STREAM; hints.ai_family = AF_UNSPEC;
    addrinfo* results = nullptr;
    if (getaddrinfo(host_.c_str(), std::to_string(port_).c_str(), &hints, &results) != 0) return RpcCallResult::NotSent;
    int fd = -1;
    for (addrinfo* item = results; item; item = item->ai_next) { fd = socket(item->ai_family, item->ai_socktype, item->ai_protocol); if (fd >= 0 && ConnectWithTimeout(fd, item->ai_addr, item->ai_addrlen, timeout_milliseconds_)) break; if (fd >= 0) { close(fd); fd = -1; } }
    freeaddrinfo(results); if (fd < 0) return RpcCallResult::NotSent;
    timeval timeout{}; timeout.tv_sec = timeout_milliseconds_ / 1000; timeout.tv_usec = (timeout_milliseconds_ % 1000) * 1000; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)); setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    const std::string wire = "POST / HTTP/1.1\r\nHost: " + host_ + "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(request.size()) + "\r\nConnection: close\r\n\r\n" + request;
    std::size_t transmitted = 0;
    if (!SendAll(fd, wire, transmitted)) { close(fd); return transmitted == 0 ? RpcCallResult::NotSent : RpcCallResult::Uncertain; }
    response.clear(); std::array<char, 4096> buffer{};
    while (response.size() <= MAX_RESPONSE) { const ssize_t received = recv(fd, buffer.data(), buffer.size(), 0); if (received == 0) break; if (received < 0 && errno == EINTR) continue; if (received < 0) { close(fd); return RpcCallResult::Uncertain; } response.append(buffer.data(), static_cast<std::size_t>(received)); }
    close(fd); const std::size_t body = response.find("\r\n\r\n");
    if (response.size() > MAX_RESPONSE || response.rfind("HTTP/1.1 200 ", 0) != 0 || body == std::string::npos) return RpcCallResult::Uncertain;
    std::size_t content_length = 0;
    if (!ContentLength(response, body, content_length) || response.size() - (body + 4) != content_length) return RpcCallResult::Uncertain;
    response.erase(0, body + 4); return response.empty() ? RpcCallResult::Uncertain : RpcCallResult::Response;
}
} // namespace q512::miner
