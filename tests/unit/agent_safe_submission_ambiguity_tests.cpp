#include "test_require.hpp"

#include "consensus/chain_params.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "miner/rpc_client.hpp"
#include "wallet/agent_safe_adapter.hpp"
#include "wallet/agent_safe_submission.hpp"

#include "compat/net.hpp"
#include "agent_safe_test_platform.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

namespace {

using namespace q512;

std::string Hex(const TxId& txid)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string encoded;
    for (const Byte byte : txid) {
        encoded.push_back(digits[byte >> 4]);
        encoded.push_back(digits[byte & 15]);
    }
    return encoded;
}

std::string HttpResponse(const std::string& body)
{
    return "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
           "Content-Length: " + std::to_string(body.size()) +
           "\r\nConnection: close\r\n\r\n" + body;
}

bool SendAll(int fd, const std::string& data)
{
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t sent = net::Send(
            fd, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
        if (sent <= 0) {
            return false;
        }
        offset += static_cast<std::size_t>(sent);
    }
    return true;
}

class FakeNode
{
public:
    enum class Behavior { Respond, Close, Timeout };

    FakeNode(std::uint16_t port, Behavior behavior, std::string response)
        : behavior_(behavior), response_(std::move(response))
    {
        listen_fd_ = net::Socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        Q512_REQUIRE(listen_fd_ >= 0);
        int reuse = 1;
        Q512_REQUIRE(net::SetSockOpt(
            listen_fd_, SOL_SOCKET, net::REUSE_ADDRESS_OPTION, &reuse, sizeof(reuse)) == 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(port);
        Q512_REQUIRE(net::Bind(
            listen_fd_, reinterpret_cast<sockaddr*>(&address),
            sizeof(address)) == 0);
        Q512_REQUIRE(net::Listen(listen_fd_, 1) == 0);
        thread_ = std::thread([this]() { Run(); });
    }

    ~FakeNode()
    {
        if (listen_fd_ >= 0) {
            net::Shutdown(listen_fd_, SHUT_RDWR);
            net::Close(listen_fd_);
        }
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    int RequestCount() const { return requests_.load(); }
    bool CompleteRequestReceived() const { return complete_.load(); }

private:
    void Run()
    {
        sockaddr_in peer{};
        socklen_t peer_size = sizeof(peer);
        const int fd = net::Accept(
            listen_fd_, reinterpret_cast<sockaddr*>(&peer), &peer_size);
        if (fd < 0) {
            return;
        }
        ++requests_;

        std::string request;
        char buffer[2048];
        std::size_t expected = 0;
        while (request.size() < 3 * 1024 * 1024) {
            const ssize_t received = net::Recv(fd, buffer, sizeof(buffer), 0);
            if (received <= 0) {
                break;
            }
            request.append(buffer, static_cast<std::size_t>(received));
            const std::size_t headers = request.find("\r\n\r\n");
            if (headers != std::string::npos && expected == 0) {
                const std::string key = "Content-Length: ";
                const std::size_t length = request.find(key);
                if (length != std::string::npos) {
                    expected = headers + 4 + std::stoul(
                        request.substr(length + key.size()));
                }
            }
            if (expected != 0 && request.size() >= expected) {
                complete_.store(true);
                break;
            }
        }

        if (behavior_ == Behavior::Respond) {
            SendAll(fd, response_);
        }
        else if (behavior_ == Behavior::Timeout) {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
        }
        net::Shutdown(fd, SHUT_RDWR);
        net::Close(fd);
    }

    Behavior behavior_;
    std::string response_;
    int listen_fd_{-1};
    std::thread thread_;
    std::atomic<int> requests_{0};
    std::atomic<bool> complete_{false};
};

struct AuthorizedProposal
{
    explicit AuthorizedProposal(const std::string& suffix)
        : root("/tmp/q512-submission-ambiguity-" +
               std::to_string(agent_test::Pid()) + "-" + suffix),
          adapter(service, root + "/audit", []() { return 100; })
    {
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        Q512_REQUIRE(wallet.Create(root + "/wallet.q5w", "pw"));
        const Hash256 hash = OwnerCommitment(wallet.PublicKey());
        const Bytes owner(hash.begin(), hash.end());
        output.outpoint.txid.fill(0x42);
        output.output = {1000, owner};
        output.confirmed = true;
        output.spendable = true;
        wallet.Lock();
        Q512_REQUIRE(adapter.CreateSession(
            Capability(WalletCapability::Prepare), 100, prepare_token));
        Q512_REQUIRE(adapter.CreateSession(
            Capability(WalletCapability::Authorize), 100, authorize_token));
        Q512_REQUIRE(adapter.CreateSession(
            Capability(WalletCapability::Submit), 100, submit_token));
        Q512_REQUIRE(adapter.CreateSession(
            Capability(WalletCapability::Read), 100, read_token));
        Q512_REQUIRE(adapter.Prepare(
            prepare_token, {output}, owner, 500, 10, 20, proposal));
        Q512_REQUIRE(adapter.Authorize(
            authorize_token, proposal.proposal.id, "pw", transaction,
            RegtestParams()));
    }

    ~AuthorizedProposal()
    {
        wallet.Close();
        std::filesystem::remove_all(root);
    }

    ProposalStatus Status()
    {
        ManagedProposal current;
        Q512_REQUIRE(adapter.ReadProposal(
            read_token, proposal.proposal.id, current));
        return current.status;
    }

    std::string root;
    Wallet wallet;
    AgentSafeWalletService service{wallet};
    AgentSafeWalletAdapter adapter;
    WalletOutput output;
    std::string prepare_token;
    std::string authorize_token;
    std::string submit_token;
    std::string read_token;
    ManagedProposal proposal;
    Transaction transaction;
};

std::uint16_t Port(unsigned offset)
{
    return static_cast<std::uint16_t>(
        52000 + (static_cast<unsigned>(agent_test::Pid()) % 1000) * 5 + offset);
}

void RunScenario(
    const std::string& name,
    unsigned port_offset,
    FakeNode::Behavior behavior,
    const std::function<std::string(const Transaction&)>& response,
    ProposalStatus expected,
    bool submit_success,
    bool verify_no_replay)
{
    AuthorizedProposal context(name);
    FakeNode node(
        Port(port_offset), behavior,
        response(context.transaction));
    miner::RpcClient rpc("127.0.0.1", Port(port_offset), 150);
    const auto submitter = [&](const Transaction& transaction) {
        return SubmitTransactionToNode(rpc, transaction);
    };

    Q512_REQUIRE(
        context.adapter.Submit(
            context.submit_token,
            context.proposal.proposal.id,
            submitter) == submit_success);
    Q512_REQUIRE(node.CompleteRequestReceived());
    Q512_REQUIRE(node.RequestCount() == 1);
    Q512_REQUIRE(context.Status() == expected);

    if (verify_no_replay) {
        Q512_REQUIRE(!context.adapter.Submit(
            context.submit_token,
            context.proposal.proposal.id,
            submitter));
        Q512_REQUIRE(node.RequestCount() == 1);
        std::vector<WalletAuditEvent> audit;
        Q512_REQUIRE(context.adapter.ReadAudit(
            context.read_token, 100, audit));
        bool uncertain = false;
        for (const auto& event : audit) {
            uncertain |= event.action == "submission-uncertain";
            Q512_REQUIRE(event.action.find("password") == std::string::npos);
            Q512_REQUIRE(event.action.find("token") == std::string::npos);
        }
        Q512_REQUIRE(uncertain);
    }
}

} // namespace

int main()
{
    RunScenario(
        "accepted", 0, FakeNode::Behavior::Respond,
        [](const Transaction& transaction) {
            return HttpResponse(
                "{\"result\":{\"status\":\"accepted\",\"txid\":\"" +
                Hex(TransactionId(transaction)) + "\"}}");
        },
        ProposalStatus::Submitted, true, false);

    RunScenario(
        "rejected", 1, FakeNode::Behavior::Respond,
        [](const Transaction&) {
            return HttpResponse("{\"error\":\"mempool-conflict\"}");
        },
        ProposalStatus::Authorized, false, false);

    RunScenario(
        "lost", 2, FakeNode::Behavior::Close,
        [](const Transaction&) { return std::string{}; },
        ProposalStatus::SubmissionUncertain, false, true);

    RunScenario(
        "malformed", 3, FakeNode::Behavior::Respond,
        [](const Transaction&) {
            return HttpResponse("{\"result\":");
        },
        ProposalStatus::SubmissionUncertain, false, true);

    RunScenario(
        "timeout", 4, FakeNode::Behavior::Timeout,
        [](const Transaction&) { return std::string{}; },
        ProposalStatus::SubmissionUncertain, false, true);
    return 0;
}
