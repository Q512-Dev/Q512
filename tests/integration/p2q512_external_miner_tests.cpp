#include "../unit/test_require.hpp"

#include "consensus/pow.hpp"
#include "consensus/consensus.hpp"
#include "core/serialize.hpp"
#include "miner/rpc_client.hpp"
#include "pool/stratum_protocol.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <string>
#include <sys/prctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using namespace q512;

class Child {
public:
    ~Child() { Stop(); }

    bool Start(const std::string& executable, const std::vector<std::string>& arguments,
               const std::string& log_path)
    {
        if (pid_ > 0) return false;
        pid_ = fork();
        if (pid_ < 0) return false;
        if (pid_ == 0) {
            if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 || getppid() == 1) _exit(126);
            const int log = open(log_path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
            if (log >= 0) {
                dup2(log, STDOUT_FILENO);
                dup2(log, STDERR_FILENO);
                close(log);
            }
            std::vector<std::string> storage = arguments;
            std::vector<char*> argv{const_cast<char*>(executable.c_str())};
            for (auto& argument : storage) argv.push_back(argument.data());
            argv.push_back(nullptr);
            execv(executable.c_str(), argv.data());
            _exit(127);
        }
        return true;
    }

    bool Stop()
    {
        if (pid_ <= 0) return true;
        if (kill(pid_, SIGTERM) != 0 && errno != ESRCH) return false;
        int status = 0;
        while (waitpid(pid_, &status, 0) < 0) if (errno != EINTR) return false;
        pid_ = -1;
        return true;
    }

    bool WaitForExit(std::chrono::seconds timeout, int& exit_code)
    {
        if (pid_ <= 0) return false;
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            int status = 0;
            const pid_t result = waitpid(pid_, &status, WNOHANG);
            if (result == pid_) {
                pid_ = -1;
                if (!WIFEXITED(status)) return false;
                exit_code = WEXITSTATUS(status);
                return true;
            }
            if (result < 0 && errno != EINTR) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }

private:
    pid_t pid_{-1};
};

std::uint16_t UnusedLoopbackPort()
{
    const int descriptor = socket(AF_INET, SOCK_STREAM, 0);
    Q512_REQUIRE(descriptor >= 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    Q512_REQUIRE(bind(descriptor, reinterpret_cast<sockaddr*>(&address),
                        sizeof(address)) == 0);
    socklen_t size = sizeof(address);
    Q512_REQUIRE(getsockname(descriptor, reinterpret_cast<sockaddr*>(&address),
                               &size) == 0);
    const std::uint16_t port = ntohs(address.sin_port);
    close(descriptor);
    Q512_REQUIRE(port != 51213 && port != 51215 && port != 51212 && port != 51214);
    return port;
}

bool WaitForRpc(const miner::RpcClient& rpc)
{
    for (int attempt = 0; attempt < 120; ++attempt) {
        std::string response;
        if (rpc.Call("{\"method\":\"getblockchaininfo\"}", response) &&
            response.find("\"result\"") != std::string::npos) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

bool FileContains(const std::string& path, const std::string& expected)
{
    std::ifstream input(path);
    if (!input.is_open()) return false;
    const std::string contents(
        (std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return contents.find(expected) != std::string::npos;
}

bool RpcUnsigned(const std::string& json, const std::string& key, std::uint64_t& value)
{
    const std::string marker = "\"" + key + "\":";
    std::size_t position = json.find(marker);
    if (position == std::string::npos) return false;
    position += marker.size();
    if (position == json.size() || json[position] < '0' || json[position] > '9') return false;
    value = 0;
    while (position < json.size() && json[position] >= '0' && json[position] <= '9')
        value = value * 10 + static_cast<unsigned int>(json[position++] - '0');
    return true;
}

bool RpcString(const std::string& json, const std::string& key, std::string& value)
{
    const std::string marker = "\"" + key + "\":\"";
    std::size_t position = json.find(marker);
    if (position == std::string::npos) return false;
    position += marker.size();
    const std::size_t end = json.find('"', position);
    if (end == std::string::npos) return false;
    value = json.substr(position, end - position);
    return true;
}

struct ChainInfo { std::uint64_t height{0}; std::string best_hash; };
bool GetChainInfo(const miner::RpcClient& rpc, ChainInfo& info)
{
    std::string response;
    return rpc.Call("{\"method\":\"getblockchaininfo\"}", response) &&
        RpcUnsigned(response, "height", info.height) &&
        RpcString(response, "bestblockhash", info.best_hash) &&
        info.best_hash.size() == 64;
}

int Connect(std::uint16_t port)
{
    const int descriptor = socket(AF_INET, SOCK_STREAM, 0);
    if (descriptor < 0) return -1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    for (int attempt = 0; attempt < 100; ++attempt) {
        if (connect(descriptor, reinterpret_cast<sockaddr*>(&address),
                    sizeof(address)) == 0) {
            const timeval timeout{5, 0};
            setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            setsockopt(descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
            return descriptor;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    close(descriptor);
    return -1;
}

bool SendLine(int descriptor, const std::string& line)
{
    const std::string framed = line + '\n';
    return send(descriptor, framed.data(), framed.size(), MSG_NOSIGNAL) ==
        static_cast<ssize_t>(framed.size());
}

bool ReadObject(int descriptor, stratum::JsonObject& object)
{
    std::string line;
    char byte = 0;
    while (line.size() < stratum::MAX_MESSAGE_SIZE) {
        if (recv(descriptor, &byte, 1, 0) <= 0) return false;
        if (byte == '\n') return stratum::ParseStrictTopLevelObject(line, object);
        if (byte != '\r') line.push_back(byte);
    }
    return false;
}

bool SubscribeAndAuthorize(int descriptor, const std::string& worker)
{
    if (!SendLine(descriptor, "{\"id\":1,\"method\":\"mining.subscribe\"}")) return false;
    stratum::JsonObject response;
    std::uint64_t id = 0;
    if (!ReadObject(descriptor, response) ||
        !stratum::ExactFields(response, {"id", "result"}) ||
        !stratum::UnsignedField(response, "id", id) || id != 1) return false;
    if (!SendLine(descriptor,
        "{\"id\":2,\"method\":\"mining.authorize\",\"worker\":\"" +
        stratum::Escape(worker) + "\"}")) return false;
    response.clear();
    bool accepted = false;
    return ReadObject(descriptor, response) &&
        stratum::ExactFields(response, {"id", "result"}) &&
        stratum::UnsignedField(response, "id", id) && id == 2 &&
        stratum::BooleanField(response, "result", accepted) && accepted;
}

struct MiningJob { std::string id; BlockHeader header; std::uint32_t bits{0}; };
bool ReadJob(int descriptor, MiningJob& job)
{
    while (true) {
        stratum::JsonObject object;
        if (!ReadObject(descriptor, object)) return false;
        std::string method;
        if (!stratum::StringField(object, "method", 32, method)) return false;
        if (method == "mining.set_target") continue;
        if (method != "mining.notify") return false;
        std::string id, header_hex, block_hex;
        std::uint64_t height = 0, bits = 0;
        bool clean = false;
        if (!stratum::ExactFields(object,
                {"method", "job_id", "height", "bits", "header", "block", "clean_jobs"}) ||
            !stratum::StringField(object, "job_id", stratum::JOB_ID_HEX_SIZE, id) ||
            !stratum::ValidJobId(id) ||
            !stratum::StringField(object, "header", 242, header_hex) ||
            !stratum::StringField(object, "block", 2 * MAX_BLOCK_SIZE, block_hex) ||
            !stratum::UnsignedField(object, "height", height) ||
            !stratum::UnsignedField(object, "bits", bits) || bits > UINT32_MAX ||
            !stratum::BooleanField(object, "clean_jobs", clean) || !clean) return false;
        Bytes header_bytes;
        header_bytes.reserve(header_hex.size() / 2);
        for (std::size_t i = 0; i < header_hex.size(); i += 2) {
            auto d = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
            header_bytes.push_back(static_cast<Byte>((d(header_hex[i]) << 4) | d(header_hex[i + 1])));
        }
        std::size_t offset = 0;
        BlockHeader header;
        if (!DeserializeBlockHeader(header_bytes, offset, header) ||
            offset != header_bytes.size() || header.bits != bits) return false;
        job = {std::move(id), std::move(header), static_cast<std::uint32_t>(bits)};
        return true;
    }
}

bool ResultStatus(int descriptor, const std::string& expected)
{
    while (true) {
        stratum::JsonObject object;
        if (!ReadObject(descriptor, object)) return false;
        std::string method;
        if (!stratum::StringField(object, "method", 32, method)) return false;
        if (method == "mining.set_target" || method == "mining.notify") continue;
        std::string status;
        return method == "mining.result" &&
            stratum::ExactFields(object, {"method", "status"}) &&
            stratum::StringField(object, "status", 32, status) && status == expected;
    }
}

std::string Submit(const std::string& worker, const std::string& job,
                   std::uint64_t nonce)
{
    return "{\"id\":3,\"method\":\"mining.submit\",\"worker\":\"" + worker +
        "\",\"job_id\":\"" + job + "\",\"nonce\":" +
        std::to_string(nonce) + ",\"result_hash\":\"not-trusted\"}";
}

void CheckStrictParserBaseline()
{
    stratum::JsonObject object;
    Q512_REQUIRE(!stratum::ParseStrictTopLevelObject(
        "{\"method\":\"mining.ping\",\"method\":\"mining.submit\"}", object));
    Q512_REQUIRE(!stratum::ParseStrictTopLevelObject(
        "{\"method\":\"mining.ping\"} trailing", object));
    Q512_REQUIRE(stratum::ParseStrictTopLevelObject(
        "{\"decoy\":{\"method\":\"mining.submit\",\"job_id\":\"x\"}}", object));
    Q512_REQUIRE(!stratum::ExactFields(object, {"id", "method"}));
    object.clear();
    Q512_REQUIRE(stratum::ParseStrictTopLevelObject(
        "{\"id\":1,\"method\":7}", object));
    std::string method;
    Q512_REQUIRE(!stratum::StringField(object, "method", 32, method));
}
} // namespace

int main(int argc, char** argv)
{
    Q512_REQUIRE(argc == 4);
    CheckStrictParserBaseline();
    char temporary[] = "/tmp/q512-p2q512-test-XXXXXX";
    Q512_REQUIRE(mkdtemp(temporary) != nullptr);
    const std::string data_directory = temporary;
    const std::uint16_t p2p_port = UnusedLoopbackPort();
    const std::uint16_t rpc_port = UnusedLoopbackPort();
    const std::uint16_t pool_port = UnusedLoopbackPort();
    Child node, pool;
    Q512_REQUIRE(node.Start(argv[1], {
        "--data-dir=" + data_directory, "--p2p-port=" + std::to_string(p2p_port),
        "--rpc-port=" + std::to_string(rpc_port),
        "--development-allow-provisional-mainnet"}, data_directory + "/node.log"));
    miner::RpcClient rpc("127.0.0.1", rpc_port);
    Q512_REQUIRE(WaitForRpc(rpc));
    ChainInfo initial;
    Q512_REQUIRE(GetChainInfo(rpc, initial));
    Q512_REQUIRE(initial.height == 0);

    Q512_REQUIRE(pool.Start(argv[2], {
        "--rpc-host=127.0.0.1", "--rpc-port=" + std::to_string(rpc_port),
        "--listen-port=" + std::to_string(pool_port),
        "--payout-commitment=" + std::string(64, '1')}, data_directory + "/pool.log"));

    // Initialize RandomX before receiving a bounded-lifetime clean job.
    RandomXMiningContext randomx;
    std::unique_ptr<RandomXMiningWorker> worker;
    Q512_REQUIRE(randomx.Initialize());
    Q512_REQUIRE(randomx.CreateWorker(worker));

    const int first = Connect(pool_port);
    Q512_REQUIRE(first >= 0);
    Q512_REQUIRE(SubscribeAndAuthorize(first, "worker-one"));
    MiningJob job;
    Q512_REQUIRE(ReadJob(first, job));

    // A second malformed client must not terminate the authorized first worker.
    const int second = Connect(pool_port);
    Q512_REQUIRE(second >= 0);
    Q512_REQUIRE(SubscribeAndAuthorize(second, "worker-two"));
    Q512_REQUIRE(SendLine(second,
        "{\"id\":9,\"method\":\"mining.ping\",\"method\":\"mining.submit\"}"));
    close(second);
    Q512_REQUIRE(SendLine(first, "{\"id\":4,\"method\":\"mining.ping\"}"));
    stratum::JsonObject pong;
    Q512_REQUIRE(ReadObject(first, pong));
    std::string pong_method;
    Q512_REQUIRE(stratum::StringField(pong, "method", 32, pong_method));
    Q512_REQUIRE(pong_method == "mining.pong");

    std::uint64_t solution = 0;
    bool solved = false;
    for (; solution < 1000000; ++solution) {
        job.header.nonce = solution;
        Hash256 hash{};
        Q512_REQUIRE(worker->Hash(job.header, hash));
        if (HashMeetsProofTarget(job.bits, hash)) { solved = true; break; }
    }
    Q512_REQUIRE(solved);
    Q512_REQUIRE(SendLine(first, Submit("worker-one", job.id, solution)));
    Q512_REQUIRE(ResultStatus(first, "accepted"));
    Q512_REQUIRE(SendLine(first, Submit("worker-one", job.id, solution)));
    Q512_REQUIRE(ResultStatus(first, "duplicate"));

    const std::string accepted_job_id = job.id;
    MiningJob replacement;
    Q512_REQUIRE(ReadJob(first, replacement));
    Q512_REQUIRE(replacement.id != accepted_job_id);
    Q512_REQUIRE(SendLine(first, Submit("worker-one", accepted_job_id, solution + 1)));
    Q512_REQUIRE(ResultStatus(first, "stale"));
    close(first);

    ChainInfo accepted;
    Q512_REQUIRE(GetChainInfo(rpc, accepted));
    Q512_REQUIRE(accepted.height == initial.height + 1);
    Q512_REQUIRE(accepted.best_hash != initial.best_hash);
    Q512_REQUIRE(pool.Stop());
    Q512_REQUIRE(FileContains(
        data_directory + "/pool.log", "q512-p2q512 listening 127.0.0.1:"));
    Q512_REQUIRE(node.Stop());

    Q512_REQUIRE(node.Start(argv[1], {
        "--data-dir=" + data_directory, "--p2p-port=" + std::to_string(p2p_port),
        "--rpc-port=" + std::to_string(rpc_port),
        "--development-allow-provisional-mainnet"}, data_directory + "/restart.log"));
    Q512_REQUIRE(WaitForRpc(rpc));
    ChainInfo recovered;
    Q512_REQUIRE(GetChainInfo(rpc, recovered));
    Q512_REQUIRE(recovered.height == accepted.height);
    Q512_REQUIRE(recovered.best_hash == accepted.best_hash);
    Q512_REQUIRE(node.Stop());

    // Independent executable-path proof: launch the actual reference miner,
    // then verify its accepted block survives a node restart byte-for-byte by hash.
    char reference_temporary[] = "/tmp/q512-reference-miner-test-XXXXXX";
    Q512_REQUIRE(mkdtemp(reference_temporary) != nullptr);
    const std::string reference_data_directory = reference_temporary;
    const std::uint16_t reference_p2p_port = UnusedLoopbackPort();
    const std::uint16_t reference_rpc_port = UnusedLoopbackPort();
    const std::uint16_t reference_pool_port = UnusedLoopbackPort();
    Child reference_node, reference_pool, reference_miner;
    Q512_REQUIRE(reference_node.Start(argv[1], {
        "--data-dir=" + reference_data_directory,
        "--p2p-port=" + std::to_string(reference_p2p_port),
        "--rpc-port=" + std::to_string(reference_rpc_port),
        "--development-allow-provisional-mainnet"},
        reference_data_directory + "/node.log"));
    miner::RpcClient reference_rpc("127.0.0.1", reference_rpc_port);
    Q512_REQUIRE(WaitForRpc(reference_rpc));
    ChainInfo reference_initial;
    Q512_REQUIRE(GetChainInfo(reference_rpc, reference_initial));
    Q512_REQUIRE(reference_initial.height == 0);

    Child invalid_pool_host, invalid_pool_port;
    Q512_REQUIRE(invalid_pool_host.Start(argv[2], {
        "--rpc-host=127.0.0.1",
        "--rpc-port=" + std::to_string(reference_rpc_port),
        "--listen-host=not a valid host",
        "--listen-port=" + std::to_string(reference_pool_port),
        "--payout-commitment=" + std::string(64, '2')},
        reference_data_directory + "/invalid-pool-host.log"));
    int invalid_exit = -1;
    Q512_REQUIRE(invalid_pool_host.WaitForExit(
        std::chrono::seconds(15), invalid_exit));
    Q512_REQUIRE(invalid_exit != 0);
    Q512_REQUIRE(invalid_pool_port.Start(argv[2], {
        "--rpc-host=127.0.0.1",
        "--rpc-port=" + std::to_string(reference_rpc_port),
        "--listen-host=127.0.0.1", "--listen-port=invalid",
        "--payout-commitment=" + std::string(64, '2')},
        reference_data_directory + "/invalid-pool-port.log"));
    Q512_REQUIRE(invalid_pool_port.WaitForExit(
        std::chrono::seconds(15), invalid_exit));
    Q512_REQUIRE(invalid_exit != 0);

    Q512_REQUIRE(reference_pool.Start(argv[2], {
        "--rpc-host=127.0.0.1",
        "--rpc-port=" + std::to_string(reference_rpc_port),
        "--listen-host=0.0.0.0",
        "--listen-port=" + std::to_string(reference_pool_port),
        "--payout-commitment=" + std::string(64, '2')},
        reference_data_directory + "/pool.log"));
    Child invalid_miner_host, invalid_miner_port, invalid_miner_threads;
    Q512_REQUIRE(invalid_miner_host.Start(argv[3], {
        "not a valid host", std::to_string(reference_pool_port)},
        reference_data_directory + "/invalid-miner-host.log"));
    Q512_REQUIRE(invalid_miner_host.WaitForExit(
        std::chrono::seconds(15), invalid_exit));
    Q512_REQUIRE(invalid_exit != 0);
    Q512_REQUIRE(invalid_miner_port.Start(argv[3], {
        "localhost", "invalid"},
        reference_data_directory + "/invalid-miner-port.log"));
    Q512_REQUIRE(invalid_miner_port.WaitForExit(
        std::chrono::seconds(15), invalid_exit));
    Q512_REQUIRE(invalid_exit != 0);
    Q512_REQUIRE(invalid_miner_threads.Start(argv[3], {
        "localhost", std::to_string(reference_pool_port), "--threads=0"},
        reference_data_directory + "/invalid-miner-threads.log"));
    Q512_REQUIRE(invalid_miner_threads.WaitForExit(
        std::chrono::seconds(15), invalid_exit));
    Q512_REQUIRE(invalid_exit != 0);
    Q512_REQUIRE(invalid_miner_threads.Start(argv[3], {
        "localhost", std::to_string(reference_pool_port), "--threads=65"},
        reference_data_directory + "/oversized-miner-threads.log"));
    Q512_REQUIRE(invalid_miner_threads.WaitForExit(
        std::chrono::seconds(15), invalid_exit));
    Q512_REQUIRE(invalid_exit != 0);

    Q512_REQUIRE(reference_miner.Start(argv[3], {
        "localhost", std::to_string(reference_pool_port), "--threads=2"},
        reference_data_directory + "/miner.log"));
    int reference_miner_exit = -1;
    Q512_REQUIRE(reference_miner.WaitForExit(
        std::chrono::seconds(120), reference_miner_exit));
    Q512_REQUIRE(reference_miner_exit == 0);
    ChainInfo reference_accepted;
    Q512_REQUIRE(GetChainInfo(reference_rpc, reference_accepted));
    Q512_REQUIRE(reference_accepted.height == 1);
    Q512_REQUIRE(reference_accepted.best_hash != reference_initial.best_hash);
    Q512_REQUIRE(reference_pool.Stop());
    Q512_REQUIRE(FileContains(
        reference_data_directory + "/pool.log", "q512-p2q512 listening 0.0.0.0:"));
    Q512_REQUIRE(reference_node.Stop());
    Q512_REQUIRE(reference_node.Start(argv[1], {
        "--data-dir=" + reference_data_directory,
        "--p2p-port=" + std::to_string(reference_p2p_port),
        "--rpc-port=" + std::to_string(reference_rpc_port),
        "--development-allow-provisional-mainnet"},
        reference_data_directory + "/restart.log"));
    Q512_REQUIRE(WaitForRpc(reference_rpc));
    ChainInfo reference_recovered;
    Q512_REQUIRE(GetChainInfo(reference_rpc, reference_recovered));
    Q512_REQUIRE(reference_recovered.height == 1);
    Q512_REQUIRE(reference_recovered.best_hash == reference_accepted.best_hash);

    std::cout << "q512-p2q512 integration\n"
              << "subscribe: OK\n"
              << "authorize: OK\n"
              << "valid job: OK\n"
              << "network solution: accepted\n"
              << "duplicate: rejected\n"
              << "stale: rejected\n"
              << "accepted height: " << accepted.height << '\n'
              << "accepted hash: " << accepted.best_hash << '\n'
              << "LMDB restart recovery: OK\n"
              << "reference miner executable: exit " << reference_miner_exit << '\n'
              << "reference accepted height: " << reference_accepted.height << '\n'
              << "reference accepted hash: " << reference_accepted.best_hash << '\n'
              << "reference LMDB restart recovery: OK\n";
    return 0;
}
