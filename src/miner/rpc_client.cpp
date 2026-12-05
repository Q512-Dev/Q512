#include "miner/rpc_client.hpp"

#include "compat/net.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <limits>

namespace q512::miner {
namespace {
constexpr std::size_t MAX_RESPONSE = 2 * 1024 * 1024 + 512 * 1024;
constexpr int POLL_SLICE_MS = 100;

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

bool Cancelled(const std::atomic<bool>* cancel)
{
    return cancel != nullptr && cancel->load(std::memory_order_acquire);
}

// Poll in short slices so a SIGINT / cancel flag is observed promptly even
// when the platform restarts interrupted syscalls (SA_RESTART).
bool WaitReady(int fd, short events, int timeout_milliseconds, const std::atomic<bool>* cancel)
{
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeout_milliseconds);
    for (;;) {
        if (Cancelled(cancel)) {
            errno = EINTR;
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            errno = ETIMEDOUT;
            return false;
        }
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        if (left < 1) {
            errno = ETIMEDOUT;
            return false;
        }
        const int slice = left > POLL_SLICE_MS ? POLL_SLICE_MS : static_cast<int>(left);
        pollfd descriptor{};
        descriptor.fd = fd;
        descriptor.events = events;
        const int result = net::Poll(&descriptor, 1, slice);
        if (result > 0) return true;
        if (result < 0 && errno == EINTR) continue;
        if (result < 0) return false;
    }
}

bool SendAll(
    int fd,
    const std::string& value,
    std::size_t& transmitted,
    int timeout_milliseconds,
    const std::atomic<bool>* cancel)
{
    transmitted = 0;
    while (transmitted < value.size()) {
        if (!WaitReady(fd, POLLOUT, timeout_milliseconds, cancel)) return false;
        const ssize_t sent = net::Send(
            fd,
            value.data() + transmitted,
            value.size() - transmitted,
            MSG_NOSIGNAL);
        if (sent < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (sent <= 0) return false;
        transmitted += static_cast<std::size_t>(sent);
    }
    return true;
}

bool ConnectWithTimeout(
    int fd,
    const sockaddr* address,
    socklen_t length,
    int timeout_milliseconds,
    const std::atomic<bool>* cancel)
{
    const int flags = net::GetStatusFlags(fd);
    if (flags < 0 || net::SetStatusFlags(fd, flags | net::NONBLOCK_FLAG) < 0) return false;
    int result = net::Connect(fd, address, length);
    if (result < 0 && errno == EINPROGRESS) {
        if (!WaitReady(fd, POLLOUT, timeout_milliseconds, cancel)) return false;
        int error = 0;
        socklen_t error_size = sizeof(error);
        if (net::GetSockOpt(fd, SOL_SOCKET, SO_ERROR, &error, &error_size) < 0 || error != 0) {
            return false;
        }
    } else if (result < 0) {
        return false;
    }
    return net::SetStatusFlags(fd, flags) == 0;
}
} // namespace

RpcClient::RpcClient(std::string host, std::uint16_t port, int timeout_milliseconds)
    : host_(std::move(host))
    , port_(port)
    , timeout_milliseconds_(timeout_milliseconds > 0 ? timeout_milliseconds : 5000)
{
}

bool RpcClient::Call(const std::string& request, std::string& response) const
{
    return CallDetailed(request, response) == RpcCallResult::Response;
}

RpcCallResult RpcClient::CallDetailed(const std::string& request, std::string& response) const
{
    if (Cancelled(cancel_)) return RpcCallResult::NotSent;
    if (request.empty() || request.size() > 2 * 1024 * 1024) return RpcCallResult::NotSent;
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    addrinfo* results = nullptr;
    if (getaddrinfo(host_.c_str(), std::to_string(port_).c_str(), &hints, &results) != 0) {
        return RpcCallResult::NotSent;
    }
    int fd = -1;
    for (addrinfo* item = results; item; item = item->ai_next) {
        if (Cancelled(cancel_)) break;
        fd = net::Socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (fd >= 0 &&
            ConnectWithTimeout(fd, item->ai_addr, item->ai_addrlen, timeout_milliseconds_, cancel_)) {
            break;
        }
        if (fd >= 0) {
            net::Close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(results);
    if (fd < 0) return RpcCallResult::NotSent;
    net::SetIoTimeouts(fd, timeout_milliseconds_);
    const std::string wire = "POST / HTTP/1.1\r\nHost: " + host_ +
        "\r\nContent-Type: application/json\r\nContent-Length: " +
        std::to_string(request.size()) + "\r\nConnection: close\r\n\r\n" + request;
    std::size_t transmitted = 0;
    if (!SendAll(fd, wire, transmitted, timeout_milliseconds_, cancel_)) {
        net::Close(fd);
        return transmitted == 0 ? RpcCallResult::NotSent : RpcCallResult::Uncertain;
    }
    response.clear();
    std::array<char, 4096> buffer{};
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeout_milliseconds_);
    while (response.size() <= MAX_RESPONSE) {
        /* The whole request is already on the wire: from here on a cancel,
           timeout or early close means the outcome is unknown, never "not sent". */
        if (Cancelled(cancel_)) {
            net::Close(fd);
            return RpcCallResult::Uncertain;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            net::Close(fd);
            return RpcCallResult::Uncertain;
        }
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        if (left < 1) {
            net::Close(fd);
            return RpcCallResult::Uncertain;
        }
        if (!WaitReady(fd, POLLIN, static_cast<int>(left), cancel_)) {
            net::Close(fd);
            return RpcCallResult::Uncertain;
        }
        const ssize_t received = net::Recv(fd, buffer.data(), buffer.size(), 0);
        if (received == 0) break;
        if (received < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (received < 0) {
            net::Close(fd);
            return RpcCallResult::Uncertain;
        }
        response.append(buffer.data(), static_cast<std::size_t>(received));
    }
    net::Close(fd);
    const std::size_t body = response.find("\r\n\r\n");
    if (response.size() > MAX_RESPONSE || response.rfind("HTTP/1.1 200 ", 0) != 0 ||
        body == std::string::npos) {
        return RpcCallResult::Uncertain;
    }
    std::size_t content_length = 0;
    if (!ContentLength(response, body, content_length) ||
        response.size() - (body + 4) != content_length) {
        return RpcCallResult::Uncertain;
    }
    response.erase(0, body + 4);
    return response.empty() ? RpcCallResult::Uncertain : RpcCallResult::Response;
}
} // namespace q512::miner
