#include "test_require.hpp"

#include "crypto/hash.hpp"
#include "wallet/agent_safe_ipc.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace {

using namespace q512;

int Connect(const std::string& path)
{
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    Q512_REQUIRE(fd >= 0);
    timeval timeout{2, 0};
    Q512_REQUIRE(setsockopt(
        fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    Q512_REQUIRE(path.size() < sizeof(address.sun_path));
    std::copy(path.begin(), path.end(), address.sun_path);
    Q512_REQUIRE(connect(
        fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    return fd;
}

bool SendAll(int fd, const std::string& data)
{
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t sent = send(
            fd, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
        if (sent <= 0) {
            return false;
        }
        offset += static_cast<std::size_t>(sent);
    }
    return true;
}

bool ReceiveAll(int fd, char* data, std::size_t size)
{
    while (size > 0) {
        const ssize_t received = recv(fd, data, size, 0);
        if (received <= 0) {
            return false;
        }
        data += received;
        size -= static_cast<std::size_t>(received);
    }
    return true;
}

std::size_t OpenDescriptorCount()
{
    return static_cast<std::size_t>(std::distance(
        std::filesystem::directory_iterator("/proc/self/fd"),
        std::filesystem::directory_iterator()));
}

struct Serving
{
    explicit Serving(AgentSafeIpcServer& server)
        : thread([&]() {
              result = server.ServeOne(error);
              done.store(true);
          })
    {
    }

    ~Serving()
    {
        if (thread.joinable()) {
            thread.join();
        }
    }

    bool Wait(std::chrono::milliseconds maximum)
    {
        const auto deadline = std::chrono::steady_clock::now() + maximum;
        while (std::chrono::steady_clock::now() < deadline) {
            if (done.load()) {
                thread.join();
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return done.load();
    }

    std::atomic<bool> done{false};
    bool result{false};
    std::string error;
    std::thread thread;
};

void Close(int fd)
{
    shutdown(fd, SHUT_RDWR);
    close(fd);
}

void RequireTimedCompletion(
    AgentSafeIpcServer& server,
    Serving& serving,
    int fd)
{
    const bool timely = serving.Wait(std::chrono::seconds(1));
    if (!timely) {
        Close(fd);
    }
    if (serving.thread.joinable()) {
        serving.thread.join();
    }
    Q512_REQUIRE(timely);
    Q512_REQUIRE(serving.result);
    Q512_REQUIRE(server.GetActiveClientCount() == 0);
    if (timely) {
        close(fd);
    }
}

std::string Request(
    const std::string& token,
    const std::string& method = "wallet.info")
{
    return "{\"version\":1,\"id\":\"lifecycle\",\"method\":\"" +
        method + "\",\"token\":\"" + token +
        "\",\"params\":" + (method == "audit.read" ? "{\"limit\":100}" : "{}") +
        "}";
}

std::string RoundTrip(
    AgentSafeIpcServer& server,
    const std::string& path,
    const std::string& request)
{
    Serving serving(server);
    const int fd = Connect(path);
    std::string frame;
    Q512_REQUIRE(AgentSafeIpcServer::Frame(request, frame));
    Q512_REQUIRE(SendAll(fd, frame));

    char header[4]{};
    Q512_REQUIRE(ReceiveAll(fd, header, sizeof(header)));
    const std::uint32_t size =
        (static_cast<unsigned char>(header[0]) << 24) |
        (static_cast<unsigned char>(header[1]) << 16) |
        (static_cast<unsigned char>(header[2]) << 8) |
        static_cast<unsigned char>(header[3]);
    Q512_REQUIRE(size > 0 && size <= AgentSafeIpcServer::MAX_RESPONSE);
    std::string payload(size, '\0');
    Q512_REQUIRE(ReceiveAll(fd, payload.data(), payload.size()));
    close(fd);
    Q512_REQUIRE(serving.Wait(std::chrono::seconds(1)));
    Q512_REQUIRE(serving.result);
    return payload;
}

void RequireUsable(
    AgentSafeIpcServer& server,
    const std::string& path,
    const std::string& token)
{
    const std::string response = RoundTrip(server, path, Request(token));
    Q512_REQUIRE(response.find("\"version\":1") != std::string::npos);
    Q512_REQUIRE(response.find("\"ok\":true") != std::string::npos);
}

} // namespace

int main()
{
    const std::string root = "/tmp/q512-ipc-lifecycle-" +
        std::to_string(static_cast<long long>(getpid()));
    std::error_code filesystem_error;
    std::filesystem::remove_all(root, filesystem_error);
    Q512_REQUIRE(std::filesystem::create_directory(root));
    Q512_REQUIRE(chmod(root.c_str(), 0700) == 0);

    Wallet wallet;
    Q512_REQUIRE(wallet.Create(root + "/wallet.q5w", "password"));
    const Hash256 owner_hash = OwnerCommitment(wallet.PublicKey());
    WalletOutput output;
    output.outpoint.txid.fill(0x31);
    output.output = {1000, Bytes(owner_hash.begin(), owner_hash.end())};
    output.confirmed = true;
    output.spendable = true;
    wallet.Lock();

    AgentSafeWalletService service(wallet);
    AgentSafeWalletAdapter adapter(
        service, root + "/audit", []() { return 100; });
    std::string read_token;
    Q512_REQUIRE(adapter.CreateSession(
        Capability(WalletCapability::Read), 100, read_token));

    AgentSafeIpcTransportLimits limits;
    limits.request_timeout_milliseconds = 150;
    limits.response_timeout_milliseconds = 150;
    limits.response_socket_buffer_bytes = 1024;
    AgentSafeIpcServer server(
        adapter,
        Network::Regtest,
        RegtestParams(),
        [&](std::vector<WalletOutput>& outputs) {
            outputs = {output};
            return true;
        },
        [](const Transaction&) { return NodeSubmissionResult::Accepted; },
        {},
        limits);
    const std::string path = root + "/agent.sock";
    std::string error;
    Q512_REQUIRE(server.Start(path, error));

    // Silent client.
    {
        Serving serving(server);
        const int fd = Connect(path);
        RequireTimedCompletion(server, serving, fd);
        RequireUsable(server, path, read_token);
    }

    // Partial four-byte frame header.
    {
        Serving serving(server);
        const int fd = Connect(path);
        const char header[2]{0, 0};
        Q512_REQUIRE(send(fd, header, sizeof(header), MSG_NOSIGNAL) == 2);
        RequireTimedCompletion(server, serving, fd);
        RequireUsable(server, path, read_token);
    }

    // Complete header, partial payload.
    {
        Serving serving(server);
        const int fd = Connect(path);
        std::string frame;
        Q512_REQUIRE(AgentSafeIpcServer::Frame(
            Request(read_token), frame));
        Q512_REQUIRE(send(fd, frame.data(), 9, MSG_NOSIGNAL) == 9);
        RequireTimedCompletion(server, serving, fd);
        RequireUsable(server, path, read_token);
    }

    // Tiny progress cannot extend the absolute request deadline.
    {
        Serving serving(server);
        const int fd = Connect(path);
        std::string frame;
        Q512_REQUIRE(AgentSafeIpcServer::Frame(
            Request(read_token), frame));
        const auto begin = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < 8 && !serving.done.load(); ++i) {
            send(fd, frame.data() + i, 1, MSG_NOSIGNAL);
            std::this_thread::sleep_for(std::chrono::milliseconds(45));
        }
        const bool timely = serving.Wait(std::chrono::seconds(1));
        const auto elapsed = std::chrono::steady_clock::now() - begin;
        if (!timely) {
            Close(fd);
        }
        if (serving.thread.joinable()) {
            serving.thread.join();
        }
        Q512_REQUIRE(timely);
        Q512_REQUIRE(elapsed < std::chrono::milliseconds(500));
        Q512_REQUIRE(server.GetActiveClientCount() == 0);
        if (timely) {
            close(fd);
        }
        RequireUsable(server, path, read_token);
    }

    // Populate a response larger than the constrained send buffer.
    for (unsigned i = 0; i < 100; ++i) {
        AgentSafeWalletInfo info;
        Q512_REQUIRE(adapter.ReadInfo(
            read_token, Network::Regtest, {output}, info));
    }
    {
        Serving serving(server);
        const int fd = Connect(path);
        std::string frame;
        Q512_REQUIRE(AgentSafeIpcServer::Frame(
            Request(read_token, "audit.read"), frame));
        Q512_REQUIRE(SendAll(fd, frame));
        RequireTimedCompletion(server, serving, fd);
        RequireUsable(server, path, read_token);
    }

    // Stable error framing and same-UID normal request behavior remain intact.
    const std::string denied = RoundTrip(server, path, Request("invalid"));
    Q512_REQUIRE(denied.find("\"code\":\"unauthorized\"") !=
        std::string::npos);

    // Repeated timeout cycles do not leak active fds.
    const std::size_t before_fds = OpenDescriptorCount();
    for (unsigned i = 0; i < 5; ++i) {
        Serving serving(server);
        const int fd = Connect(path);
        RequireTimedCompletion(server, serving, fd);
    }
    const std::size_t after_fds = OpenDescriptorCount();
    Q512_REQUIRE(server.GetActiveClientCount() == 0);
    Q512_REQUIRE(after_fds <= before_fds + 1);

    // Stop wakes a client stalled mid-payload without closing it twice.
    {
        Serving serving(server);
        const int fd = Connect(path);
        const char header[4]{0, 0, 0, 20};
        Q512_REQUIRE(send(fd, header, sizeof(header), MSG_NOSIGNAL) == 4);
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::seconds(1);
        while (server.GetActiveClientCount() != 1 &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        Q512_REQUIRE(server.GetActiveClientCount() == 1);
        const auto begin = std::chrono::steady_clock::now();
        server.Stop();
        Q512_REQUIRE(serving.Wait(std::chrono::seconds(1)));
        Q512_REQUIRE(std::chrono::steady_clock::now() - begin <
            std::chrono::milliseconds(500));
        Q512_REQUIRE(server.GetActiveClientCount() == 0);
        close(fd);
    }

    std::filesystem::remove_all(root, filesystem_error);
    return 0;
}
