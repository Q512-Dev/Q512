// Portable socket layer for Q512.
//
// On POSIX every helper is a thin pass-through to the original system call,
// so Linux and macOS behaviour is unchanged. On Windows the helpers map onto
// Winsock 2 and translate WSAGetLastError() into the errno values that the
// callers already test (EINTR, EINPROGRESS, EALREADY, ...).
//
// Sockets are carried as int on every platform. Winsock SOCKET values are
// kernel handles, which Windows guarantees fit in 32 bits, and
// INVALID_SOCKET narrows to -1.
#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <sys/types.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#ifndef SHUT_RD
#define SHUT_RD SD_RECEIVE
#endif
#ifndef SHUT_WR
#define SHUT_WR SD_SEND
#endif
#ifndef SHUT_RDWR
#define SHUT_RDWR SD_BOTH
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#endif

namespace q512::net {

#ifdef _WIN32
using PollFd = WSAPOLLFD;
using PollCount = ULONG;
// Windows has no fcntl() status flags for sockets. Callers only ever OR in
// NONBLOCK_FLAG and later restore what GetStatusFlags returned, and every
// Q512 socket starts out blocking, so GetStatusFlags reports 0.
inline constexpr int NONBLOCK_FLAG = 0x4000;
// SO_REUSEADDR on Windows lets a second process steal a bound port; the
// exclusive option gives the POSIX "fail if in use" behaviour instead.
inline constexpr int REUSE_ADDRESS_OPTION = SO_EXCLUSIVEADDRUSE;
#else
using PollFd = pollfd;
using PollCount = nfds_t;
inline constexpr int NONBLOCK_FLAG = O_NONBLOCK;
inline constexpr int REUSE_ADDRESS_OPTION = SO_REUSEADDR;
#endif

#ifdef _WIN32
inline int TranslateError(int wsa_error, bool connecting = false) noexcept
{
    switch (wsa_error) {
    case WSAEINTR: return EINTR;
    case WSAEWOULDBLOCK: return connecting ? EINPROGRESS : EWOULDBLOCK;
    case WSAEINPROGRESS: return EINPROGRESS;
    case WSAEALREADY: return EALREADY;
    case WSAEINVAL: return EINVAL;
    case WSAEBADF:
    case WSAENOTSOCK: return EBADF;
    case WSAEACCES: return EACCES;
    case WSAEADDRINUSE: return EADDRINUSE;
    case WSAEADDRNOTAVAIL: return EADDRNOTAVAIL;
    case WSAECONNREFUSED: return ECONNREFUSED;
    case WSAECONNRESET: return ECONNRESET;
    case WSAECONNABORTED: return ECONNABORTED;
    case WSAENOTCONN: return ENOTCONN;
    case WSAETIMEDOUT: return ETIMEDOUT;
    case WSAEMSGSIZE: return EMSGSIZE;
    case WSAENETUNREACH: return ENETUNREACH;
    case WSAEHOSTUNREACH: return EHOSTUNREACH;
    case WSAEAFNOSUPPORT:
    case WSAEPFNOSUPPORT:
    case WSAESOCKTNOSUPPORT: return EAFNOSUPPORT;
    case WSAEPROTONOSUPPORT: return EPROTONOSUPPORT;
    case WSAENOPROTOOPT: return ENOPROTOOPT;
    case WSAEMFILE: return EMFILE;
    case WSAENOBUFS: return ENOBUFS;
    default: return EIO;
    }
}

inline void SetErrnoFromSocket(bool connecting = false) noexcept
{
    errno = TranslateError(WSAGetLastError(), connecting);
}

// Winsock must be started before the first socket call. Every translation
// unit that includes this header links this initializer in, so the runtime
// is up before main() runs.
class WinsockRuntime {
public:
    WinsockRuntime() noexcept
    {
        WSADATA data{};
        started_ = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~WinsockRuntime()
    {
        if (started_) WSACleanup();
    }
    WinsockRuntime(const WinsockRuntime&) = delete;
    WinsockRuntime& operator=(const WinsockRuntime&) = delete;
    bool Started() const noexcept { return started_; }

private:
    bool started_{false};
};

inline WinsockRuntime winsock_runtime;

inline int FromSocket(SOCKET socket) noexcept
{
    return socket == INVALID_SOCKET ? -1 : static_cast<int>(socket);
}

inline SOCKET ToSocket(int fd) noexcept
{
    return fd < 0 ? INVALID_SOCKET : static_cast<SOCKET>(fd);
}
#endif

inline bool Initialize() noexcept
{
#ifdef _WIN32
    return winsock_runtime.Started();
#else
    return true;
#endif
}

inline int Socket(int family, int type, int protocol) noexcept
{
#ifdef _WIN32
    const int fd = FromSocket(::socket(family, type, protocol));
    if (fd < 0) SetErrnoFromSocket();
    return fd;
#else
    return ::socket(family, type, protocol);
#endif
}

inline int Close(int fd) noexcept
{
#ifdef _WIN32
    if (::closesocket(ToSocket(fd)) != 0) {
        SetErrnoFromSocket();
        return -1;
    }
    return 0;
#else
    return ::close(fd);
#endif
}

inline int Shutdown(int fd, int how) noexcept
{
#ifdef _WIN32
    if (::shutdown(ToSocket(fd), how) != 0) {
        SetErrnoFromSocket();
        return -1;
    }
    return 0;
#else
    return ::shutdown(fd, how);
#endif
}

inline int SetSockOpt(
    int fd, int level, int option, const void* value, socklen_t length) noexcept
{
#ifdef _WIN32
    if (::setsockopt(ToSocket(fd), level, option,
            static_cast<const char*>(value), length) != 0) {
        SetErrnoFromSocket();
        return -1;
    }
    return 0;
#else
    return ::setsockopt(fd, level, option, value, length);
#endif
}

inline int GetSockOpt(
    int fd, int level, int option, void* value, socklen_t* length) noexcept
{
#ifdef _WIN32
    if (::getsockopt(ToSocket(fd), level, option,
            static_cast<char*>(value), length) != 0) {
        SetErrnoFromSocket();
        return -1;
    }
    return 0;
#else
    return ::getsockopt(fd, level, option, value, length);
#endif
}

inline int Bind(int fd, const sockaddr* address, socklen_t length) noexcept
{
#ifdef _WIN32
    if (::bind(ToSocket(fd), address, length) != 0) {
        SetErrnoFromSocket();
        return -1;
    }
    return 0;
#else
    return ::bind(fd, address, length);
#endif
}

inline int Listen(int fd, int backlog) noexcept
{
#ifdef _WIN32
    if (::listen(ToSocket(fd), backlog) != 0) {
        SetErrnoFromSocket();
        return -1;
    }
    return 0;
#else
    return ::listen(fd, backlog);
#endif
}

inline int Connect(int fd, const sockaddr* address, socklen_t length) noexcept
{
#ifdef _WIN32
    if (::connect(ToSocket(fd), address, length) != 0) {
        SetErrnoFromSocket(true);
        return -1;
    }
    return 0;
#else
    return ::connect(fd, address, length);
#endif
}

inline int Accept(int fd, sockaddr* address, socklen_t* length) noexcept
{
#ifdef _WIN32
    const int accepted = FromSocket(::accept(ToSocket(fd), address, length));
    if (accepted < 0) SetErrnoFromSocket();
    return accepted;
#else
    return ::accept(fd, address, length);
#endif
}

inline int GetSockName(int fd, sockaddr* address, socklen_t* length) noexcept
{
#ifdef _WIN32
    int native_length = static_cast<int>(*length);
    if (::getsockname(ToSocket(fd), address, &native_length) != 0) {
        SetErrnoFromSocket();
        return -1;
    }
    *length = static_cast<socklen_t>(native_length);
    return 0;
#else
    return ::getsockname(fd, address, length);
#endif
}

// Send timeout only (SO_SNDTIMEO): a blocked send() gives up after this.
inline bool SetSendTimeout(int fd, int timeout_milliseconds) noexcept
{
#ifdef _WIN32
    const DWORD timeout = static_cast<DWORD>(timeout_milliseconds);
    return SetSockOpt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0;
#else
    timeval timeout{};
    timeout.tv_sec = timeout_milliseconds / 1000;
    timeout.tv_usec = (timeout_milliseconds % 1000) * 1000;
    return ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0;
#endif
}

// TCP keepalive so the OS also notices a dead path (belt and braces next
// to the application-level tip poll, which is what actually detects it).
inline void EnableKeepAlive(int fd) noexcept
{
    const int on = 1;
    SetSockOpt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
}

inline ssize_t Send(int fd, const void* data, std::size_t size, int flags) noexcept
{
#ifdef _WIN32
    const int chunk = size > 0x40000000u ? 0x40000000 : static_cast<int>(size);
    const int sent = ::send(ToSocket(fd), static_cast<const char*>(data), chunk, flags);
    if (sent == SOCKET_ERROR) {
        SetErrnoFromSocket();
        return -1;
    }
    return sent;
#else
    return ::send(fd, data, size, flags);
#endif
}

inline ssize_t Recv(int fd, void* data, std::size_t size, int flags) noexcept
{
#ifdef _WIN32
    const int chunk = size > 0x40000000u ? 0x40000000 : static_cast<int>(size);
    const int received = ::recv(ToSocket(fd), static_cast<char*>(data), chunk, flags);
    if (received == SOCKET_ERROR) {
        SetErrnoFromSocket();
        return -1;
    }
    return received;
#else
    return ::recv(fd, data, size, flags);
#endif
}

inline int Poll(PollFd* descriptors, PollCount count, int timeout_milliseconds) noexcept
{
#ifdef _WIN32
    const int ready = ::WSAPoll(descriptors, count, timeout_milliseconds);
    if (ready == SOCKET_ERROR) {
        SetErrnoFromSocket();
        return -1;
    }
    return ready;
#else
    return ::poll(descriptors, count, timeout_milliseconds);
#endif
}

inline int GetStatusFlags(int fd) noexcept
{
#ifdef _WIN32
    return fd < 0 ? -1 : 0;
#else
    return ::fcntl(fd, F_GETFL, 0);
#endif
}

inline int SetStatusFlags(int fd, int flags) noexcept
{
#ifdef _WIN32
    u_long nonblocking = (flags & NONBLOCK_FLAG) != 0 ? 1 : 0;
    if (::ioctlsocket(ToSocket(fd), FIONBIO, &nonblocking) != 0) {
        SetErrnoFromSocket();
        return -1;
    }
    return 0;
#else
    return ::fcntl(fd, F_SETFL, flags);
#endif
}

// SO_RCVTIMEO / SO_SNDTIMEO take a timeval on POSIX and a DWORD of
// milliseconds on Windows.
inline bool SetIoTimeouts(int fd, int timeout_milliseconds) noexcept
{
#ifdef _WIN32
    const DWORD timeout = static_cast<DWORD>(timeout_milliseconds);
    return SetSockOpt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
        SetSockOpt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0;
#else
    timeval timeout{};
    timeout.tv_sec = timeout_milliseconds / 1000;
    timeout.tv_usec = (timeout_milliseconds % 1000) * 1000;
    return ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0;
#endif
}

// Receive timeout only (SO_RCVTIMEO): a blocked recv() gives up after this.
inline bool SetReceiveTimeout(int fd, int timeout_milliseconds) noexcept
{
#ifdef _WIN32
    const DWORD timeout = static_cast<DWORD>(timeout_milliseconds);
    return SetSockOpt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0;
#else
    timeval timeout{};
    timeout.tv_sec = timeout_milliseconds / 1000;
    timeout.tv_usec = (timeout_milliseconds % 1000) * 1000;
    return ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0;
#endif
}

// Process id, used by tests to pick per-process ports and temp paths.
inline unsigned long TestProcessId() noexcept
{
#ifdef _WIN32
    return static_cast<unsigned long>(::GetCurrentProcessId());
#else
    return static_cast<unsigned long>(::getpid());
#endif
}

// Waits up to timeout_milliseconds for fd to become readable (or accept
// ready). Returns >0 ready, 0 timeout, <0 error. Replaces select(), whose
// fd_set cannot hold Winsock handles as ints.
inline int WaitReadable(int fd, int timeout_milliseconds) noexcept
{
    PollFd descriptor{};
#ifdef _WIN32
    descriptor.fd = ToSocket(fd);
#else
    descriptor.fd = fd;
#endif
    descriptor.events = POLLIN;
    return Poll(&descriptor, 1, timeout_milliseconds);
}

// Shutting down a listening socket wakes a blocked accept() on Linux but not
// on Windows, where only closing the handle does.
inline constexpr bool SHUTDOWN_WAKES_ACCEPT =
#ifdef _WIN32
    false;
#else
    true;
#endif

} // namespace q512::net
