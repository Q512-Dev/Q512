#include "node/rpc.hpp"
#include "core/address.hpp"

#include "crypto/hash.hpp"

#include "chain/block.hpp"
#include "consensus/consensus.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "node/block_processor.hpp"
#include "node/block_template.hpp"

#include "compat/build_info.hpp"
#include "compat/net.hpp"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <thread>

namespace q512 {

namespace {
constexpr std::int64_t RPC_RECEIVE_POLL_SLICE_MILLISECONDS = 100;
}

namespace {
bool BuilderHasKey(const std::string& json, const char* key);

constexpr std::size_t MAX_RPC_REQUEST =
    2 * MAX_BLOCK_SIZE + 64 * 1024;

constexpr std::uint64_t MAX_WALLET_SCAN_BLOCKS = 16;
constexpr std::size_t MAX_WALLET_SCAN_TRANSACTIONS = 256;
constexpr std::size_t MAX_WALLET_SCAN_RESPONSE = 2 * 1024 * 1024;

class JsonSyntaxParser
{
public:
    explicit JsonSyntaxParser(const std::string& text)
        : text_(text)
    {
    }

    bool Parse()
    {
        SkipWhitespace();
        if (position_ == text_.size() || text_[position_] != '{' ||
            !ParseObject(0)) {
            return false;
        }
        SkipWhitespace();
        return position_ == text_.size();
    }

private:
    static constexpr std::size_t MAX_DEPTH = 64;

    void SkipWhitespace()
    {
        while (position_ < text_.size() &&
               std::isspace(static_cast<unsigned char>(text_[position_]))) {
            ++position_;
        }
    }

    bool ParseValue(std::size_t depth)
    {
        if (depth > MAX_DEPTH) {
            return false;
        }
        SkipWhitespace();
        if (position_ == text_.size()) {
            return false;
        }
        switch (text_[position_]) {
        case '{':
            return ParseObject(depth);
        case '[':
            return ParseArray(depth);
        case '"':
            return ParseString();
        case 't':
            return ParseLiteral("true");
        case 'f':
            return ParseLiteral("false");
        case 'n':
            return ParseLiteral("null");
        default:
            return ParseNumber();
        }
    }

    bool ParseObject(std::size_t depth)
    {
        ++position_;
        SkipWhitespace();
        if (Consume('}')) {
            return true;
        }
        while (true) {
            if (!ParseString()) {
                return false;
            }
            SkipWhitespace();
            if (!Consume(':') || !ParseValue(depth + 1)) {
                return false;
            }
            SkipWhitespace();
            if (Consume('}')) {
                return true;
            }
            if (!Consume(',')) {
                return false;
            }
            SkipWhitespace();
        }
    }

    bool ParseArray(std::size_t depth)
    {
        ++position_;
        SkipWhitespace();
        if (Consume(']')) {
            return true;
        }
        while (true) {
            if (!ParseValue(depth + 1)) {
                return false;
            }
            SkipWhitespace();
            if (Consume(']')) {
                return true;
            }
            if (!Consume(',')) {
                return false;
            }
            SkipWhitespace();
        }
    }

    bool ParseString()
    {
        if (!Consume('"')) {
            return false;
        }
        while (position_ < text_.size()) {
            const unsigned char c =
                static_cast<unsigned char>(text_[position_++]);
            if (c == '"') {
                return true;
            }
            if (c < 0x20) {
                return false;
            }
            if (c != '\\') {
                continue;
            }
            if (position_ == text_.size()) {
                return false;
            }
            const char escaped = text_[position_++];
            if (escaped == 'u') {
                for (unsigned int i = 0; i < 4; ++i) {
                    if (position_ == text_.size() ||
                        !std::isxdigit(static_cast<unsigned char>(
                            text_[position_++]))) {
                        return false;
                    }
                }
            }
            else if (escaped != '"' && escaped != '\\' && escaped != '/' &&
                     escaped != 'b' && escaped != 'f' && escaped != 'n' &&
                     escaped != 'r' && escaped != 't') {
                return false;
            }
        }
        return false;
    }

    bool ParseNumber()
    {
        const std::size_t begin = position_;
        Consume('-');
        if (Consume('0')) {
            if (position_ < text_.size() &&
                std::isdigit(static_cast<unsigned char>(text_[position_]))) {
                return false;
            }
        }
        else {
            if (position_ == text_.size() || text_[position_] < '1' ||
                text_[position_] > '9') {
                return false;
            }
            while (position_ < text_.size() &&
                   std::isdigit(static_cast<unsigned char>(text_[position_]))) {
                ++position_;
            }
        }
        if (Consume('.')) {
            if (position_ == text_.size() ||
                !std::isdigit(static_cast<unsigned char>(text_[position_]))) {
                return false;
            }
            while (position_ < text_.size() &&
                   std::isdigit(static_cast<unsigned char>(text_[position_]))) {
                ++position_;
            }
        }
        if (position_ < text_.size() &&
            (text_[position_] == 'e' || text_[position_] == 'E')) {
            ++position_;
            if (position_ < text_.size() &&
                (text_[position_] == '+' || text_[position_] == '-')) {
                ++position_;
            }
            if (position_ == text_.size() ||
                !std::isdigit(static_cast<unsigned char>(text_[position_]))) {
                return false;
            }
            while (position_ < text_.size() &&
                   std::isdigit(static_cast<unsigned char>(text_[position_]))) {
                ++position_;
            }
        }
        return position_ != begin;
    }

    bool ParseLiteral(const char* literal)
    {
        const std::size_t length = std::char_traits<char>::length(literal);
        if (text_.compare(position_, length, literal) != 0) {
            return false;
        }
        position_ += length;
        return true;
    }

    bool Consume(char expected)
    {
        if (position_ == text_.size() || text_[position_] != expected) {
            return false;
        }
        ++position_;
        return true;
    }

    const std::string& text_;
    std::size_t position_{0};
};

bool ValidRpcJson(const std::string& request)
{
    const std::size_t separator = request.find("\r\n\r\n");
    const std::string body = separator == std::string::npos
        ? request
        : request.substr(separator + 4);
    JsonSyntaxParser parser(body);
    return parser.Parse();
}

std::string EscapeJson(
    const std::string& value)
{
    std::string out;

    out.reserve(
        value.size() + 16);

    for (const char c : value) {

        switch (c) {

        case '"':
            out += "\\\"";
            break;

        case '\\':
            out += "\\\\";
            break;

        case '\n':
            out += "\\n";
            break;

        case '\r':
            out += "\\r";
            break;

        case '\t':
            out += "\\t";
            break;

        default:
            out += c;
            break;
        }
    }

    return out;
}

std::string HashToString(
    const BlockHash& hash)
{
    std::ostringstream out;

    out << std::hex
        << std::setfill('0');

    for (const auto byte : hash) {

        out << std::setw(2)
            << static_cast<unsigned int>(
                byte);
    }

    return out.str();
}

std::string BytesToHex(
    const Bytes& bytes)
{
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (const auto byte : bytes) {
        out << std::setw(2)
            << static_cast<unsigned int>(byte);
    }
    return out.str();
}

int HexDigit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool DecodeHex(
    const std::string& encoded,
    std::size_t maximum_size,
    Bytes& decoded)
{
    if (encoded.empty() || (encoded.size() & 1U) != 0 ||
        encoded.size() / 2 > maximum_size) {
        return false;
    }

    Bytes bytes;
    bytes.reserve(encoded.size() / 2);
    for (std::size_t i = 0; i < encoded.size(); i += 2) {
        const int high = HexDigit(encoded[i]);
        const int low = HexDigit(encoded[i + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        bytes.push_back(static_cast<Byte>((high << 4) | low));
    }
    decoded = std::move(bytes);
    return true;
}

std::uint64_t CurrentUnixTime()
{
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    return seconds < 0 ? 0 : static_cast<std::uint64_t>(seconds);
}

bool ParseJsonKey(
    const std::string& json,
    std::size_t& position,
    std::string& key)
{
    if (position == json.size() || json[position++] != '"') {
        return false;
    }
    key.clear();
    while (position < json.size()) {
        const char c = json[position++];
        if (c == '"') {
            return true;
        }
        if (c != '\\') {
            key += c;
            continue;
        }
        if (position == json.size()) {
            return false;
        }
        const char escaped = json[position++];
        if (escaped != 'u') {
            switch (escaped) {
            case '"': key += '"'; break;
            case '\\': key += '\\'; break;
            case '/': key += '/'; break;
            case 'b': key += '\b'; break;
            case 'f': key += '\f'; break;
            case 'n': key += '\n'; break;
            case 'r': key += '\r'; break;
            case 't': key += '\t'; break;
            default: return false;
            }
            continue;
        }
        unsigned int code = 0;
        for (unsigned int i = 0; i < 4; ++i) {
            if (position == json.size()) {
                return false;
            }
            const int digit = HexDigit(json[position++]);
            if (digit < 0) {
                return false;
            }
            code = (code << 4) | static_cast<unsigned int>(digit);
        }
        key += code <= 0x7f ? static_cast<char>(code) : '\0';
    }
    return false;
}

bool FindUniqueTopLevelValue(
    const std::string& json,
    const std::string& wanted,
    std::size_t& value_position)
{
    const std::size_t separator = json.find("\r\n\r\n");
    std::size_t position = separator == std::string::npos
        ? 0
        : separator + 4;
    while (position < json.size() &&
           std::isspace(static_cast<unsigned char>(json[position]))) {
        ++position;
    }
    if (position == json.size() || json[position++] != '{') {
        return false;
    }

    std::size_t matches = 0;
    while (position < json.size()) {
        while (position < json.size() &&
               std::isspace(static_cast<unsigned char>(json[position]))) {
            ++position;
        }
        if (position == json.size() || json[position] == '}') {
            break;
        }

        std::string key;
        if (!ParseJsonKey(json, position, key)) {
            return false;
        }
        while (position < json.size() &&
               std::isspace(static_cast<unsigned char>(json[position]))) {
            ++position;
        }
        if (position == json.size() || json[position++] != ':') {
            return false;
        }
        while (position < json.size() &&
               std::isspace(static_cast<unsigned char>(json[position]))) {
            ++position;
        }
        if (position == json.size()) {
            return false;
        }
        if (key == wanted) {
            value_position = position;
            if (++matches > 1) {
                return false;
            }
        }

        std::size_t nesting = 0;
        bool in_string = false;
        bool escaped = false;
        for (; position < json.size(); ++position) {
            const char c = json[position];
            if (in_string) {
                if (escaped) {
                    escaped = false;
                }
                else if (c == '\\') {
                    escaped = true;
                }
                else if (c == '"') {
                    in_string = false;
                }
                continue;
            }
            if (c == '"') {
                in_string = true;
            }
            else if (c == '{' || c == '[') {
                ++nesting;
            }
            else if (c == '}' || c == ']') {
                if (nesting == 0) {
                    break;
                }
                --nesting;
            }
            else if (c == ',' && nesting == 0) {
                ++position;
                break;
            }
        }
    }
    return matches == 1;
}

bool ExtractString(
    const std::string& json,
    const std::string& key,
    std::string& value)
{
    std::size_t begin = 0;
    if (!FindUniqueTopLevelValue(json, key, begin)) {
        return false;
    }

    if (begin >= json.size() ||
        json[begin] != '"') {
        return false;
    }

    ++begin;

    std::string result;

    bool escaped = false;

    for (
        std::size_t i = begin;
        i < json.size();
        ++i) {

        const char c =
            json[i];

        if (escaped) {

            switch (c) {

            case '"':
                result += '"';
                break;

            case '\\':
                result += '\\';
                break;

            case 'n':
                result += '\n';
                break;

            case 'r':
                result += '\r';
                break;

            case 't':
                result += '\t';
                break;

            default:
                result += c;
                break;
            }

            escaped = false;
            continue;
        }

        if (c == '\\') {
            escaped = true;
            continue;
        }

        if (c == '"') {

            value =
                std::move(result);

            return true;
        }

        result += c;
    }

    return false;
}

bool ExtractUnsigned(
    const std::string& json,
    const std::string& key,
    std::uint64_t& value)
{
    std::size_t begin = 0;
    if (!FindUniqueTopLevelValue(json, key, begin)) return false;
    if (begin == json.size() || !std::isdigit(static_cast<unsigned char>(json[begin]))) return false;
    std::uint64_t parsed = 0;
    for (; begin < json.size() && std::isdigit(static_cast<unsigned char>(json[begin])); ++begin) {
        const unsigned digit = static_cast<unsigned>(json[begin] - '0');
        if (parsed > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return false;
        parsed = parsed * 10 + digit;
    }
    value = parsed;
    return true;
}

std::string JsonError(
    const std::string& message)
{
    return
        "{\"error\":\"" +
        EscapeJson(message) +
        "\"}";
}

std::string JsonOk(
    const std::string& result)
{
    return
        "{\"result\":" +
        result +
        "}";
}

bool SendAll(
    int fd,
    const void* data,
    std::size_t size)
{
#ifdef __APPLE__
    const int no_sigpipe = 1;
    if (net::SetSockOpt(
            fd,
            SOL_SOCKET,
            SO_NOSIGPIPE,
            &no_sigpipe,
            sizeof(no_sigpipe)) != 0) {
        return false;
    }
    constexpr int send_flags = 0;
#else
    constexpr int send_flags = MSG_NOSIGNAL;
#endif

    const auto* bytes =
        static_cast<const std::uint8_t*>(
            data);

    while (size > 0) {

        const ssize_t sent =
            net::Send(
                fd,
                bytes,
                size,
                send_flags);

        if (sent <= 0) {
            return false;
        }

        bytes += sent;

        size -=
            static_cast<std::size_t>(
                sent);
    }

    return true;
}

} // namespace

RPCServer::RPCServer(
    NodeDB& db,
    ChainState& chain,
    std::mutex& chain_mutex,
    P2PServer& p2p,
    Mempool& mempool,
    BlockBroadcaster block_broadcaster,
    RPCTransportLimits transport_limits)
    : db_(db),
      chain_(chain),
      chain_mutex_(chain_mutex),
      p2p_(p2p),
      mempool_(mempool),
      block_broadcaster_(std::move(block_broadcaster)),
      transport_limits_(transport_limits)
{
}

RPCServer::~RPCServer()
{
    Stop();
}

bool RPCServer::Start(
    std::uint16_t port)
{
    std::lock_guard<std::mutex> lock(
        lifecycle_mutex_);

    if (running_) {
        return false;
    }

    listen_fd_ =
        net::Socket(
            AF_INET,
            SOCK_STREAM,
            0);

    if (listen_fd_ < 0) {
        return false;
    }

    int reuse = 1;

    net::SetSockOpt(
        listen_fd_,
        SOL_SOCKET,
        net::REUSE_ADDRESS_OPTION,
        &reuse,
        sizeof(reuse));

    sockaddr_in address{};

    address.sin_family =
        AF_INET;

    address.sin_addr.s_addr =
        htonl(INADDR_LOOPBACK);

    address.sin_port =
        htons(port);

    if (net::Bind(
            listen_fd_,
            reinterpret_cast<sockaddr*>(
                &address),
            sizeof(address)) < 0) {

        net::Close(listen_fd_);

        listen_fd_ = -1;

        return false;
    }

    if (net::Listen(
            listen_fd_,
            32) < 0) {

        net::Close(listen_fd_);

        listen_fd_ = -1;

        return false;
    }

    running_ = true;
    tip_wait_stop_.store(false, std::memory_order_release);

    accept_thread_ =
        std::thread(
            &RPCServer::AcceptLoop,
            this);

    return true;
}

void RPCServer::Stop()
{
    {
        std::lock_guard<std::mutex> lock(
            lifecycle_mutex_);

        if (!running_) {
            return;
        }

        running_ = false;
        tip_wait_stop_.store(true, std::memory_order_release);

        if (listen_fd_ >= 0) {

            net::Shutdown(
                listen_fd_,
                SHUT_RDWR);

            net::Close(listen_fd_);

            listen_fd_ = -1;
        }
    }

    tip_cv_.notify_all();

    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }

    {
        std::lock_guard<std::mutex> lock(
            clients_mutex_);

        for (const int fd : client_fds_) {
            net::Shutdown(
                fd,
                SHUT_RDWR);
        }
    }

    std::vector<ClientWorker> workers;
    {
        std::lock_guard<std::mutex> lock(
            workers_mutex_);
        workers.swap(client_workers_);
    }

    for (auto& worker : workers) {
        if (worker.thread.joinable()) {
            worker.thread.join();
        }
    }

    std::lock_guard<std::mutex> lock(
        clients_mutex_);

    client_fds_.clear();
}

void RPCServer::AcceptLoop()
{
    int listener_fd = -1;
    {
        std::lock_guard<std::mutex> lock(
            lifecycle_mutex_);
        listener_fd = listen_fd_;
    }

    while (true) {

        ReapCompletedWorkers();

        {
            std::lock_guard<std::mutex> lock(
                lifecycle_mutex_);

            if (!running_) {
                break;
            }
        }

        pollfd listener{};
        listener.fd = listener_fd;
        listener.events = POLLIN;

        const int ready = net::Poll(&listener, 1, 100);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            continue;
        }
        if (ready == 0 || (listener.revents & POLLIN) == 0) {
            continue;
        }

        sockaddr_in address{};
        socklen_t length =
            sizeof(address);

        const int fd =
            net::Accept(
                listener_fd,
                reinterpret_cast<sockaddr*>(
                    &address),
                &length);

        if (fd < 0) {

            std::lock_guard<std::mutex> lock(
                lifecycle_mutex_);

            if (!running_) {
                break;
            }

            continue;
        }

        ReapCompletedWorkers();

        bool accepted = false;
        {
            std::lock_guard<std::mutex> lock(
                clients_mutex_);

            if (client_fds_.size() <
                transport_limits_.max_active_clients) {
                client_fds_.insert(fd);
                accepted = true;
            }
        }

        if (!accepted) {
            net::Shutdown(fd, SHUT_RDWR);
            net::Close(fd);
            continue;
        }

        auto completed =
            std::make_shared<std::atomic<bool>>(false);
        std::thread thread(
            &RPCServer::ClientLoop,
            this,
            fd,
            completed);
        {
            std::lock_guard<std::mutex> lock(
                workers_mutex_);
            client_workers_.push_back(
                {std::move(thread), std::move(completed)});
        }
    }

    ReapCompletedWorkers();
}

void RPCServer::ReapCompletedWorkers()
{
    std::vector<std::thread> completed;
    {
        std::lock_guard<std::mutex> lock(
            workers_mutex_);
        auto worker = client_workers_.begin();
        while (worker != client_workers_.end()) {
            if (worker->completed->load(std::memory_order_acquire)) {
                completed.push_back(std::move(worker->thread));
                worker = client_workers_.erase(worker);
            }
            else {
                ++worker;
            }
        }
    }

    for (auto& thread : completed) {
        if (thread.joinable()) {
            thread.join();
        }
    }
}

bool RPCServer::ReceiveRequest(
    int fd,
    std::string& request)
{
    request.clear();

    char buffer[4096];
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(
            transport_limits_.request_timeout_milliseconds);

    while (
        request.size() <
        MAX_RPC_REQUEST) {

        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return false;
        }

        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - now);
        // Wait in short slices and re-check the stop flag. On Linux,
        // Stop()'s shutdown() wakes poll() at once, but Windows WSAPoll does
        // not report a local shutdown, so an idle client would otherwise
        // hold Stop() for the whole request timeout.
        if (tip_wait_stop_.load(std::memory_order_acquire)) {
            return false;
        }
        const int timeout = static_cast<int>(std::min<std::int64_t>(
            std::max<std::int64_t>(1, remaining.count()),
            RPC_RECEIVE_POLL_SLICE_MILLISECONDS));
        pollfd client{};
        client.fd = fd;
        client.events = POLLIN;
        const int ready = net::Poll(&client, 1, timeout);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (ready == 0) {
            continue;
        }
        if ((client.revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
            return false;
        }

        const ssize_t received =
            net::Recv(
                fd,
                buffer,
                sizeof(buffer),
                0);

        if (received <= 0) {
            return false;
        }

        request.append(
            buffer,
            static_cast<std::size_t>(
                received));

        const std::size_t first =
            request.find('{');

        const std::size_t last =
            request.rfind('}');

        if (first !=
                std::string::npos &&
            last !=
                std::string::npos &&
            last > first) {

            return true;
        }
    }

    return false;
}

std::size_t RPCServer::GetActiveClientCount() const
{
    std::lock_guard<std::mutex> lock(clients_mutex_);
    return client_fds_.size();
}

std::size_t RPCServer::GetOwnedWorkerCount() const
{
    std::lock_guard<std::mutex> lock(workers_mutex_);
    return client_workers_.size();
}

bool RPCServer::SendResponse(
    int fd,
    const std::string& response)
{
    const std::string header =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: " +
        std::to_string(
            response.size()) +
        "\r\n"
        "Connection: close\r\n"
        "\r\n";

    if (!SendAll(
            fd,
            header.data(),
            header.size())) {
        return false;
    }

    return SendAll(
        fd,
        response.data(),
        response.size());
}

void RPCServer::ClientLoop(
    int fd,
    const std::shared_ptr<std::atomic<bool>>& completed)
{
    try {
        std::string request;
        if (ReceiveRequest(fd, request)) {
            const std::string response = HandleRequest(request);
            SendResponse(fd, response);
        }
    }
    catch (const HashFailure& error) {
        std::cerr << "RPC client closed after hash failure: "
                  << error.what() << '\n';
    }
    catch (const std::exception& error) {
        std::cerr << "RPC client closed after worker failure: "
                  << error.what() << '\n';
    }
    catch (...) {
        std::cerr << "RPC client closed after unknown worker failure\n";
    }

    net::Shutdown(
        fd,
        SHUT_RDWR);

    net::Close(fd);

    {
        std::lock_guard<std::mutex> lock(
            clients_mutex_);

        client_fds_.erase(fd);
        completed->store(true, std::memory_order_release);
    }
}

std::string RPCServer::HandleRequest(
    const std::string& request)
{
    try {
        if (!ValidRpcJson(request)) {
            return JsonError("malformed-request");
        }

        std::string method;

        if (!ExtractString(
                request,
                "method",
                method)) {

            return JsonError(
                "missing-method");
        }

        if (method ==
            "getblockchaininfo") {

            return GetBlockchainInfo();
        }

        if (method == "version") {
            return GetVersion();
        }

        if (method ==
            "getblock") {

            if (BuilderHasKey(request, "height") || BuilderHasKey(request, "verbosity")) {
                return GetBlockVerbose(request);
            }
            return GetBlock(request);
        }

        if (method ==
            "getpeerinfo") {

            return GetPeerInfo();
        }

        if (method ==
            "getmininginfo") {

            return GetMiningInfo();
        }

        if (method ==
            "waitfornewblock") {

            return WaitForNewBlock(request);
        }

        if (method ==
            "getblocktemplate") {

            return GetBlockTemplate(request);
        }

        if (method ==
            "submitblock") {

            return SubmitBlock(request);
        }

        if (method ==
            "sendrawtransaction") {

            return SendRawTransaction(request);
        }

        if (method ==
            "listwalletunspent") {

            return ListWalletUnspent(request);
        }

        if (method == "scanwallettransactions") {
            return ScanWalletTransactions(request);
        }

        if (method == "gettransaction") {
            return GetTransactionRpc(request);
        }
        if (method == "getaddressbalance") {
            return GetAddressBalance(request);
        }
        if (method == "getrichlist") {
            return GetRichList(request);
        }
        if (method == "listcargo") {
            return ListCargo(request);
        }

        if (method == "addnode") {
            return AddNode(request);
        }

        if (method == "setupnp") {
            return SetUPnP(request);
        }

        return JsonError(
            "method-not-found");
    }
    catch (...) {
        return JsonError(
            "internal-failure");
    }
}

namespace {

std::string SyncStatusJson(const P2PSyncStatus& sync)
{
    return
        "\"syncpeers\":" + std::to_string(sync.peers) + ","
        "\"peerheight\":" + std::to_string(sync.have_peer_height ? sync.best_peer_height : 0) + ","
        "\"peerheightknown\":" + std::string(sync.have_peer_height ? "true" : "false") + ","
        "\"behind\":" + std::to_string(sync.behind) + ","
        "\"synced\":" + std::string(sync.synced ? "true" : "false") + ","
        "\"miningready\":" + std::string(sync.mining_ready ? "true" : "false") + ","
        "\"syncstatus\":\"" + EscapeJson(sync.reason) + "\"";
}

} // namespace

/* v1.0.3 additive fields; existing fields are untouched. */
static std::string SyncProgressJson(const P2PSyncProgress& progress)
{
    return
        ",\"syncstage\":\"" + EscapeJson(progress.stage) + "\"" +
        ",\"headersverified\":" + std::to_string(progress.headers_verified) +
        ",\"headerstotal\":" + std::to_string(progress.headers_total) +
        ",\"headerstotalestimated\":" + std::string(progress.estimated ? "true" : "false") +
        ",\"headerpowchecks\":" + std::to_string(progress.header_pow_checks);
}

std::string RPCServer::GetBlockchainInfo()
{
    // Read the peer count before taking the chain lock so the RPC never
    // holds chain_mutex_ while waiting on the P2P peer lock.
    const std::size_t connections =
        p2p_.GetPeerAddresses().size();
    const P2PSyncStatus sync = p2p_.GetSyncStatus();
    /* Takes chain_mutex_ itself, so it must run before we lock it. */
    const std::string progress_json = SyncProgressJson(p2p_.GetSyncProgress());

    std::lock_guard<std::mutex> lock(
        chain_mutex_);

    return JsonOk(
        "{"
        "\"chain\":\"main\","
        "\"blocks\":" +
        std::to_string(
            chain_.Height() + 1) +
        ","
        "\"height\":" +
        std::to_string(
            chain_.Height()) +
        ","
        "\"bestblockhash\":\"" +
        HashToString(
            chain_.Tip()) +
        "\","
        "\"genesis\":\"" +
        HashToString(
            chain_.Params().genesis_hash) +
        "\","
        "\"bits\":" +
        std::to_string(
            chain_.TipHeader().bits) +
        ","
        "\"tiptime\":" +
        std::to_string(
            chain_.TipHeader().timestamp) +
        ","
        "\"connections\":" +
        std::to_string(connections) +
        "," + SyncStatusJson(sync) +
        ",\"upnp\":\"" +
        EscapeJson(upnp_ ? upnp_->Status() : std::string("off")) + "\"" +
        ",\"version\":\"" + EscapeJson(kVersion) + "\"" +
        ",\"commit\":\"" + EscapeJson(kGitCommit) + "\"" +
        progress_json +
        "}");
}

std::string RPCServer::GetVersion()
{
    return JsonOk(
        "{\"version\":\"" + EscapeJson(kVersion) +
        "\",\"commit\":\"" + EscapeJson(kGitCommit) + "\"}");
}

std::string RPCServer::AddNode(
    const std::string& request)
{
    std::string node;

    if (!ExtractString(request, "node", node)) {
        return JsonError("missing-node");
    }

    NetworkEndpoint endpoint;

    if (!ParseEndpoint(node, endpoint)) {
        return JsonError("invalid-node");
    }

    // Remember it first so the node's background loop keeps retrying even
    // if this immediate attempt fails or the peer is already connected.
    p2p_.AddPersistentPeer(endpoint);
    const bool connected = p2p_.Connect(endpoint);

    return JsonOk(
        "{\"node\":\"" +
        EscapeJson(RenderEndpoint(endpoint)) +
        "\",\"connected\":" +
        (connected ? "true" : "false") +
        "}");
}

std::string RPCServer::SetUPnP(
    const std::string& request)
{
    if (upnp_ == nullptr) {
        return JsonError("upnp-not-available");
    }
    const bool enable =
        request.find("\"enable\":true") != std::string::npos ||
        request.find("\"enable\": true") != std::string::npos;
    upnp_->SetEnabled(enable);
    return JsonOk(
        std::string("{\"enabled\":") + (enable ? "true" : "false") +
        ",\"supported\":" + (UPnPAvailable() ? "true" : "false") +
        ",\"status\":\"" + EscapeJson(upnp_->Status()) + "\"}");
}

std::string RPCServer::GetBlock(
    const std::string& request)
{
    std::string hash_string;

    if (!ExtractString(
            request,
            "hash",
            hash_string)) {

        return JsonError(
            "missing-hash");
    }

    if (hash_string.size() != 64) {

        return JsonError(
            "invalid-hash");
    }

    BlockHash hash{};

    for (std::size_t i = 0;
         i < hash.size();
         ++i) {

        const std::string hex =
            hash_string.substr(
                i * 2,
                2);

        char* end = nullptr;

        const unsigned long value =
            std::strtoul(
                hex.c_str(),
                &end,
                16);

        if (end == nullptr ||
            *end != '\0' ||
            value > 255) {

            return JsonError(
                "invalid-hash");
        }

        hash[i] =
            static_cast<std::uint8_t>(
                value);
    }

    Bytes serialized;

    if (!db_.GetBlock(
            hash,
            serialized)) {

        return JsonError(
            "block-not-found");
    }

    return JsonOk(
        "{"
        "\"hash\":\"" +
        HashToString(hash) +
        "\","
        "\"size\":" +
        std::to_string(
            serialized.size()) +
        "}");
}

std::string RPCServer::GetPeerInfo()
{
    const auto peers =
        p2p_.GetPeerInfo();

    std::string json = "[";

    for (std::size_t i = 0;
         i < peers.size();
         ++i) {

        if (i != 0) {
            json += ",";
        }

        json +=
            "{\"addr\":\"" +
            EscapeJson(peers[i].address) +
            "\",\"inbound\":" + (peers[i].inbound ? "true" : "false") +
            ",\"handshaken\":" + (peers[i].handshaken ? "true" : "false") +
            ",\"startheight\":" + std::to_string(peers[i].claimed_height) +
            ",\"height\":" + std::to_string(peers[i].verified_height) +
            ",\"lastrecv\":" + std::to_string(peers[i].last_receive_seconds) +
            ",\"syncstage\":\"" + EscapeJson(peers[i].sync_stage) + "\"" +
            ",\"headersverified\":" + std::to_string(peers[i].headers_verified) +
            ",\"headerstotal\":" + std::to_string(p2p_.GetSyncProgress().headers_total) +
            ",\"subver\":\"" +
            EscapeJson(peers[i].subver.empty() ? std::string("<=1.0.2") : peers[i].subver) +
            "\"" +
            "}";
    }

    json += "]";

    return JsonOk(json);
}

std::string RPCServer::GetMiningInfo()
{
    NextBlockSnapshot snapshot;
    ChainWork chain_work;
    std::size_t mempool_transactions = 0;

    {
        std::lock_guard<std::mutex> lock(
            chain_mutex_);

        if (!chain_.GetNextBlockSnapshot(snapshot)) {
            return JsonError(
                "chain-snapshot-unavailable");
        }

        chain_work = chain_.TipWork();
        mempool_transactions = mempool_.Count();
    }

    return JsonOk(
        "{"
        "\"blocks\":" +
        std::to_string(
            snapshot.current_height) +
        ","
        "\"nextheight\":" +
        std::to_string(
            snapshot.next_height) +
        ","
        "\"currentblocksize\":0,"
        "\"difficulty_bits\":" +
        std::to_string(
            snapshot.next_bits) +
        ","
        "\"miningavailable\":true,"
        "\"mempoolavailable\":true,"
        "\"mempooltransactions\":" +
        std::to_string(mempool_transactions) + ","
        "\"chainwork\":\"" +
        chain_work
            .convert_to<std::string>() +
        "\"}");
}

std::string RPCServer::GetBlockTemplate(
    const std::string& request)
{
    {
        /* Mining gate: never hand out work on a tip the network has left
           behind (or while cut off from every configured peer). */
        const P2PSyncStatus sync = p2p_.GetSyncStatus();
        if (!sync.mining_ready) {
            return
                "{\"error\":\"node-not-synced\",\"message\":\"" +
                EscapeJson(sync.reason) + "\",\"height\":" +
                std::to_string(sync.local_height) + ",\"peerheight\":" +
                std::to_string(sync.best_peer_height) + "}";
        }
    }

    std::string payout_hex;
    if (!ExtractString(
            request,
            "payoutcommitment",
            payout_hex)) {
        return JsonError(
            "missing-payoutcommitment");
    }

    Bytes payout_commitment;
    if (!DecodeHex(
            payout_hex,
            LEGACY_OWNER_COMMITMENT_SIZE,
            payout_commitment) ||
        payout_commitment.size() !=
            LEGACY_OWNER_COMMITMENT_SIZE) {
        return JsonError(
            "invalid-payoutcommitment");
    }

    NextBlockSnapshot snapshot;
    std::vector<MempoolEntry> mempool_entries;
    {
        std::lock_guard<std::mutex> lock(
            chain_mutex_);

        if (!chain_.GetNextBlockSnapshot(snapshot)) {
            return JsonError(
                "chain-snapshot-unavailable");
        }
        if (!mempool_.GetTemplateSnapshot(
                chain_, mempool_entries)) {
            return JsonError(
                "mempool-snapshot-unavailable");
        }
    }

    CoinbaseOnlyBlockTemplate block_template;
    if (!BuildMempoolAwareBlockTemplate(
            snapshot,
            payout_commitment,
            CurrentUnixTime(),
            std::move(mempool_entries),
            block_template)) {
        return JsonError(
            "template-unavailable");
    }

    const Bytes coinbase =
        SerializeTransaction(
            block_template.block.transactions.front());
    const Bytes header =
        SerializeBlockHeader(
            block_template.block.header);
    const Bytes block =
        SerializeBlock(block_template.block);

    std::string transactions = "[";
    for (std::size_t i = 0;
         i < block_template.selected_transactions.size();
         ++i) {
        if (i != 0) {
            transactions += ",";
        }
        const MempoolEntry& entry =
            block_template.selected_transactions[i];
        transactions +=
            "{\"txid\":\"" + HashToString(entry.txid) +
            "\",\"hex\":\"" +
            BytesToHex(SerializeTransaction(entry.transaction)) +
            "\",\"fee\":" + std::to_string(entry.fee) +
            ",\"size\":" + std::to_string(entry.serialized_size) +
            "}";
    }
    transactions += "]";

    return JsonOk(
        "{"
        "\"version\":" +
        std::to_string(block_template.block.header.version) +
        ",\"previousblockhash\":\"" +
        HashToString(block_template.block.header.previous_block) +
        "\",\"height\":" +
        std::to_string(block_template.height) +
        ",\"bits\":" +
        std::to_string(block_template.block.header.bits) +
        ",\"curtime\":" +
        std::to_string(block_template.block.header.timestamp) +
        ",\"mintime\":" +
        std::to_string(block_template.minimum_timestamp) +
        ",\"coinbasevalue\":" +
        std::to_string(block_template.coinbase_value) +
        ",\"fees\":" +
        std::to_string(block_template.total_fees) + ","
        "\"coinbasetxn\":\"" + BytesToHex(coinbase) +
        "\",\"merkleroot\":\"" +
        HashToString(block_template.block.header.merkle_root) +
        "\",\"mergeminingformat\":0,"
        "\"mergeminingcommitment\":\"" +
        HashToString(block_template.block.header.merge_mining_commitment) +
        "\",\"nonce\":0,"
        "\"sizelimit\":" + std::to_string(MAX_BLOCK_SIZE) +
        ",\"mempoolavailable\":true,"
        "\"transactions\":" + transactions + ","
        "\"header\":\"" + BytesToHex(header) +
        "\",\"block\":\"" + BytesToHex(block) +
        "\"}");
}

std::string RPCServer::SubmitBlock(
    const std::string& request)
{
    std::string block_hex;
    if (!ExtractString(
            request,
            "block",
            block_hex)) {
        return JsonError(
            "missing-block");
    }

    Bytes serialized;
    if (!DecodeHex(
            block_hex,
            MAX_BLOCK_SIZE,
            serialized)) {
        return JsonError(
            "malformed-block-hex");
    }

    Block block;
    if (!DeserializeBlock(
            serialized,
            block)) {
        return JsonError(
            "malformed-block");
    }

    const BlockHash hash =
        BlockHashOf(block);
    BlockProcessingResult processing_result;
    bool active = false;

    {
        std::lock_guard<std::mutex> lock(
            chain_mutex_);

        processing_result =
            AcceptAndPersistBlock(
                db_,
                chain_,
                mempool_,
                block,
                CurrentUnixTime());

        if (processing_result ==
                BlockProcessingResult::Accepted ||
            processing_result ==
                BlockProcessingResult::AlreadyKnown) {
            active = chain_.Tip() == hash;
        }
    }

    if (processing_result ==
        BlockProcessingResult::AlreadyKnown) {
        return JsonOk(
            "{\"status\":\"duplicate\",\"hash\":\"" +
            HashToString(hash) +
            "\",\"active\":" +
            (active ? "true" : "false") + "}");
    }

    if (processing_result ==
        BlockProcessingResult::Rejected) {
        return JsonError(
            "consensus-invalid");
    }

    if (processing_result ==
        BlockProcessingResult::UnknownParent) {
        return JsonError(
            "unknown-parent");
    }

    if (processing_result ==
        BlockProcessingResult::PersistenceFailed) {
        return JsonError(
            "persistence-failed");
    }

    bool propagated = true;
    try {
        if (block_broadcaster_) {
            block_broadcaster_(block);
        }
        else {
            p2p_.BroadcastBlock(block);
        }
    }
    catch (...) {
        propagated = false;
    }

    if (active) {
        NotifyTipChanged();
    }

    return JsonOk(
        "{\"status\":\"" +
        std::string(active ? "accepted" : "side-chain") +
        "\",\"hash\":\"" + HashToString(hash) +
        "\",\"active\":" +
        (active ? "true" : "false") +
        ",\"propagated\":" +
        (propagated ? "true" : "false") + "}");
}

std::string RPCServer::SendRawTransaction(
    const std::string& request)
{
    std::string transaction_hex;
    if (!ExtractString(
            request,
            "tx",
            transaction_hex)) {
        return JsonError(
            "missing-tx");
    }

    Bytes serialized;
    if (!DecodeHex(
            transaction_hex,
            MAX_BLOCK_SIZE,
            serialized)) {
        return JsonError(
            "malformed-transaction-hex");
    }

    Transaction transaction;
    std::size_t offset = 0;
    if (!DeserializeTransaction(
            serialized,
            offset,
            transaction)) {
        return JsonError(
            "malformed-transaction");
    }
    if (offset != serialized.size()) {
        return JsonError(
            "trailing-transaction-data");
    }
    if (SerializeTransaction(transaction) != serialized) {
        return JsonError(
            "malformed-transaction");
    }

    const TxId txid = TransactionId(transaction);
    RejectReason reject_reason = RejectReason::None;
    const MempoolAdmissionResult result = mempool_.Admit(
        transaction, chain_, chain_mutex_, &reject_reason);

    switch (result) {
    case MempoolAdmissionResult::Accepted:
        try {
            p2p_.BroadcastTransaction(transaction);
        }
        catch (...) {
            /* Relay failure does not undo a successful local admission. */
        }
        return JsonOk(
            "{\"status\":\"accepted\",\"txid\":\"" +
            HashToString(txid) +
            "\",\"size\":" +
            std::to_string(serialized.size()) + "}");
    case MempoolAdmissionResult::Duplicate:
        return JsonError(
            "duplicate-transaction");
    case MempoolAdmissionResult::Conflict:
        return JsonError(
            "mempool-conflict");
    case MempoolAdmissionResult::Coinbase:
        return JsonError(
            "coinbase-rejected");
    case MempoolAdmissionResult::TransactionTooLarge:
        return JsonError(
            "transaction-too-large");
    case MempoolAdmissionResult::MempoolCountFull:
        return JsonError(
            "mempool-full-count");
    case MempoolAdmissionResult::MempoolBytesFull:
        return JsonError(
            "mempool-full-bytes");
    case MempoolAdmissionResult::Invalid:
        if (reject_reason == RejectReason::BadSignature) {
            return JsonError(
                "invalid-signature");
        }
        if (reject_reason == RejectReason::MissingInput) {
            return JsonError(
                "missing-or-spent-input");
        }
        if (reject_reason == RejectReason::ImmatureCoinbase) {
            return JsonError(
                "immature-coinbase-input");
        }
        return JsonError(
            "invalid-transaction");
    case MempoolAdmissionResult::InternalFailure:
        return JsonError(
            "internal-failure");
    }

    return JsonError(
        "internal-failure");
}

std::string RPCServer::ListWalletUnspent(
    const std::string& request)
{
    std::string commitment_hex;
    if (!ExtractString(request, "ownershipcommitment", commitment_hex)) {
        return JsonError("missing-ownershipcommitment");
    }
    Bytes commitment;
    if (!DecodeHex(commitment_hex, LEGACY_OWNER_COMMITMENT_SIZE, commitment) ||
        commitment.size() != LEGACY_OWNER_COMMITMENT_SIZE) {
        return JsonError("invalid-ownershipcommitment");
    }
    std::vector<OwnedUtxo> outputs;
    std::uint64_t height = 0;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        if (!chain_.GetOwnedUtxos(commitment, 1000, outputs)) {
            return JsonError("wallet-utxo-unavailable");
        }
        height = chain_.Height();
    }
    std::string result = "{\"height\":" + std::to_string(height) +
        ",\"outputs\":[";
    for (std::size_t i = 0; i < outputs.size(); ++i) {
        if (i != 0) result += ",";
        const OwnedUtxo& output = outputs[i];
        result += "{\"txid\":\"" + HashToString(output.outpoint.txid) +
            "\",\"vout\":" + std::to_string(output.outpoint.index) +
            ",\"value\":" + std::to_string(output.entry.output.value) +
            ",\"originatingheight\":" +
            std::to_string(output.entry.originating_height) +
            ",\"coinbase\":" + (output.entry.coinbase ? "true" : "false") +
            ",\"confirmed\":true,\"spendable\":" +
            (output.spendable ? "true" : "false") + "}";
    }
    result += "]}";
    return JsonOk(result);
}

std::string RPCServer::ScanWalletTransactions(const std::string& request)
{
    std::string commitment_hex;
    if (!ExtractString(request, "ownershipcommitment", commitment_hex)) return JsonError("missing-ownershipcommitment");
    Bytes commitment;
    if (!DecodeHex(commitment_hex, LEGACY_OWNER_COMMITMENT_SIZE, commitment) || commitment.size() != LEGACY_OWNER_COMMITMENT_SIZE) return JsonError("invalid-ownershipcommitment");

    std::uint64_t start_height = 0;
    if (request.find("\"startheight\"") != std::string::npos && !ExtractUnsigned(request, "startheight", start_height)) return JsonError("invalid-startheight");
    std::uint64_t max_blocks = MAX_WALLET_SCAN_BLOCKS;
    if (request.find("\"maxblocks\"") != std::string::npos && !ExtractUnsigned(request, "maxblocks", max_blocks)) return JsonError("invalid-maxblocks");
    if (max_blocks == 0 || max_blocks > MAX_WALLET_SCAN_BLOCKS) return JsonError("invalid-maxblocks");

    struct SnapshotBlock { BlockHash hash; std::uint64_t height; Bytes serialized; };
    std::vector<SnapshotBlock> blocks;
    std::uint64_t tip_height = 0;
    BlockHash tip_hash{};
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        tip_height = chain_.Height();
        tip_hash = chain_.Tip();
        if (start_height > tip_height || start_height > std::numeric_limits<std::uint64_t>::max() - max_blocks) {
            return JsonOk("{\"tipheight\":" + std::to_string(tip_height) + ",\"tiphash\":\"" + HashToString(tip_hash) + "\",\"nextheight\":" + std::to_string(tip_height + 1) + ",\"transactions\":[]}");
        }
        const std::uint64_t end = std::min(tip_height, start_height + max_blocks - 1);
        blocks.reserve(static_cast<std::size_t>(end - start_height + 1));
        for (std::uint64_t height = start_height; height <= end; ++height) {
            BlockHash hash; Bytes serialized;
            if (!chain_.GetActiveBlockHash(height, hash) || !db_.GetBlock(hash, serialized)) return JsonError("active-block-unavailable");
            blocks.push_back({hash, height, std::move(serialized)});
        }
    }

    std::set<OutPoint> owned;
    std::string result = "{\"tipheight\":" + std::to_string(tip_height) + ",\"tiphash\":\"" + HashToString(tip_hash) + "\",\"nextheight\":" + std::to_string(blocks.back().height + 1) + ",\"transactions\":[";
    std::size_t returned = 0;
    for (const auto& snapshot : blocks) {
        Block block;
        if (!DeserializeBlock(snapshot.serialized, block) || SerializeBlock(block) != snapshot.serialized) return JsonError("active-block-unavailable");
        for (std::size_t index = 0; index < block.transactions.size(); ++index) {
            const Transaction& transaction = block.transactions[index];
            bool spends_owned = false;
            for (const TxInput& input : transaction.inputs) if (owned.erase(input.previous) != 0) spends_owned = true;
            /* Normal transactions are authorized by one owner key, so this
             * also makes a later paginated scan find wallet spends whose
             * created outpoint appeared in an earlier page. */
            if (!transaction.public_key.empty()) {
                const Hash256 transaction_owner = OwnerCommitment(transaction.public_key);
                spends_owned = spends_owned ||
                    Bytes(transaction_owner.begin(), transaction_owner.end()) == commitment;
            }
            bool creates_owned = false;
            const TxId txid = TransactionId(transaction);
            for (std::size_t output_index = 0; output_index < transaction.outputs.size(); ++output_index) {
                if (transaction.outputs[output_index].script == commitment) {
                    owned.insert({txid, static_cast<std::uint32_t>(output_index)});
                    creates_owned = true;
                }
            }
            if (!spends_owned && !creates_owned) continue;
            const std::string txhex = BytesToHex(SerializeTransaction(transaction));
            const std::string entry = "{\"txid\":\"" + HashToString(txid) + "\",\"blockhash\":\"" + HashToString(snapshot.hash) + "\",\"height\":" + std::to_string(snapshot.height) + ",\"index\":" + std::to_string(index) + ",\"coinbase\":" + (index == 0 ? "true" : "false") + ",\"hex\":\"" + txhex + "\"}";
            if (++returned > MAX_WALLET_SCAN_TRANSACTIONS || result.size() + entry.size() + 2 > MAX_WALLET_SCAN_RESPONSE) return JsonError("scan-result-too-large");
            if (returned != 1) result += ',';
            result += entry;
        }
    }
    result += "]}";
    return JsonOk(result);
}


void RPCServer::NotifyTipChanged()
{
    BlockHash tip{};
    std::uint64_t height = 0;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        if (chain_.HasTip()) {
            tip = chain_.Tip();
            height = chain_.Height();
        }
    }
    NotifyTipChanged(tip, height);
}

void RPCServer::NotifyTipChanged(
    const BlockHash& tip,
    std::uint64_t height)
{
    {
        std::lock_guard<std::mutex> lock(tip_wait_mutex_);
        notified_tip_ = tip;
        notified_height_ = height;
        ++tip_notify_seq_;
    }
    tip_cv_.notify_all();
}

namespace {
/* txcount / cargocount of the active block at `height` (v1.0.3). */
std::string TipCountFields(NodeDB& db, ChainState& chain, std::uint64_t height)
{
    std::size_t txcount = 0;
    std::size_t cargocount = 0;
    BlockHash hash;
    Bytes serialized;
    Block block;
    if (chain.GetActiveBlockHash(height, hash) && db.GetBlock(hash, serialized) &&
        DeserializeBlock(serialized, block)) {
        txcount = block.transactions.size();
        for (const auto& tx : block.transactions) {
            const auto& p = tx.payload;
            if (!p.kem_ciphertext.empty() || !p.nonce.empty() || !p.tag.empty() ||
                !p.ciphertext.empty()) {
                ++cargocount;
            }
        }
    }
    return ",\"txcount\":" + std::to_string(txcount) +
           ",\"cargocount\":" + std::to_string(cargocount);
}
} // namespace

std::string RPCServer::WaitForNewBlock(const std::string& request)
{
    BlockHash watch{};
    bool have_watch = false;
    std::string tip_hex;
    if (ExtractString(request, "tip", tip_hex)) {
        Bytes raw;
        if (!DecodeHex(tip_hex, 32, raw) || raw.size() != 32) {
            return JsonError("invalid-tip");
        }
        std::copy(raw.begin(), raw.end(), watch.begin());
        have_watch = true;
    }

    std::uint64_t timeout_ms = 1000;
    if (ExtractUnsigned(request, "timeout", timeout_ms) && timeout_ms > 60000) {
        timeout_ms = 60000;   /* v1.0.3: cap raised from 5 s to 60 s */
    }

    const auto current = [&]() {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        return std::make_pair(chain_.Tip(), chain_.Height());
    };

    std::uint64_t start_seq = 0;
    {
        std::lock_guard<std::mutex> lock(tip_wait_mutex_);
        start_seq = tip_notify_seq_;
    }

    const auto sync_fields = [&]() {
        const P2PSyncStatus sync = p2p_.GetSyncStatus();
        return std::string(",\"synced\":") + (sync.synced ? "true" : "false") +
            ",\"miningready\":" + (sync.mining_ready ? "true" : "false");
    };

    auto [tip, height] = current();
    const auto count_fields = [&](std::uint64_t h, bool changed) {
        if (!changed) return std::string(",\"txcount\":0,\"cargocount\":0");
        std::lock_guard<std::mutex> lock(chain_mutex_);
        return TipCountFields(db_, chain_, h);
    };
    if (!have_watch || tip != watch) {
        return JsonOk(
            "{"
            "\"height\":" + std::to_string(height) + ","
            "\"bestblockhash\":\"" + HashToString(tip) + "\"" +
            sync_fields() +
            count_fields(height, have_watch) +
            "}");
    }

    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeout_ms);
    {
        std::unique_lock<std::mutex> lock(tip_wait_mutex_);
        tip_cv_.wait_until(lock, deadline, [&] {
            return tip_wait_stop_.load(std::memory_order_acquire) ||
                tip_notify_seq_ != start_seq;
        });
    }

    auto [latest, latest_height] = current();
    return JsonOk(
        "{"
        "\"height\":" + std::to_string(latest_height) + ","
        "\"bestblockhash\":\"" + HashToString(latest) + "\"" +
        sync_fields() +
        count_fields(latest_height, latest != watch) +
        "}");
}


/* ---- v1.0.3 builder RPC ------------------------------------------------
   Read-only. Loopback only (the RPC listener binds 127.0.0.1). Cargo is
   reported as metadata (presence, format, sizes) and, when asked, as
   ciphertext hex. Plaintext is never returned by q512d. */

namespace {

bool BuilderHasKey(const std::string& json, const char* key)
{
    std::size_t position = 0;
    return FindUniqueTopLevelValue(json, key, position);
}

bool ExtractBool(const std::string& json, const char* key, bool& value)
{
    std::size_t position = 0;
    if (!FindUniqueTopLevelValue(json, key, position)) return false;
    if (json.compare(position, 4, "true") == 0) { value = true; return true; }
    if (json.compare(position, 5, "false") == 0) { value = false; return true; }
    return false;
}

bool ParseHashHex(const std::string& text, BlockHash& hash)
{
    if (text.size() != 64) return false;
    for (std::size_t i = 0; i < 32; ++i) {
        unsigned value = 0;
        for (int n = 0; n < 2; ++n) {
            const char c = text[i * 2 + n];
            value <<= 4;
            if (c >= '0' && c <= '9') value |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') value |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') value |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        hash[i] = static_cast<std::uint8_t>(value);
    }
    return true;
}

bool HasCargoPayload(const Transaction& transaction)
{
    const auto& p = transaction.payload;
    return !p.kem_ciphertext.empty() || !p.nonce.empty() ||
           !p.tag.empty() || !p.ciphertext.empty();
}

std::string CargoJson(const Transaction& transaction)
{
    const auto& p = transaction.payload;
    return std::string("{\"present\":") + (HasCargoPayload(transaction) ? "true" : "false") +
        ",\"format\":" + std::to_string(static_cast<unsigned>(p.version)) +
        ",\"ciphertextsize\":" + std::to_string(p.ciphertext.size()) +
        ",\"kemsize\":" + std::to_string(p.kem_ciphertext.size()) + "}";
}

std::string CommitmentAddress(const Bytes& script, Network network)
{
    if (script.size() != LEGACY_OWNER_COMMITMENT_SIZE) return std::string();
    Hash256 commitment{};
    std::copy(script.begin(), script.end(), commitment.begin());
    return EncodeAddress(network, commitment);
}

} // namespace

std::string RPCServer::TransactionJson(
    const Transaction& transaction,
    std::size_t index,
    bool include_hex) const
{
    const Network network = chain_.Params().network;
    const TxId txid = TransactionId(transaction);
    const bool coinbase = index == 0;
    std::string json = "{\"txid\":\"" + HashToString(txid) +
        "\",\"index\":" + std::to_string(index) +
        ",\"coinbase\":" + (coinbase ? "true" : "false") +
        ",\"size\":" + std::to_string(SerializeTransaction(transaction).size()) +
        ",\"fee\":" + std::to_string(transaction.fee) + ",\"vin\":[";
    if (!coinbase) {
        for (std::size_t i = 0; i < transaction.inputs.size(); ++i) {
            if (i != 0) json += ',';
            json += "{\"txid\":\"" + HashToString(transaction.inputs[i].previous.txid) +
                "\",\"vout\":" + std::to_string(transaction.inputs[i].previous.index) + "}";
        }
    }
    json += "],\"vout\":[";
    for (std::size_t i = 0; i < transaction.outputs.size(); ++i) {
        if (i != 0) json += ',';
        const std::string address = CommitmentAddress(transaction.outputs[i].script, network);
        json += "{\"n\":" + std::to_string(i) +
            ",\"value\":" + std::to_string(transaction.outputs[i].value) +
            ",\"address\":" + (address.empty() ? std::string("null") : "\"" + address + "\"") + "}";
    }
    json += "],\"cargo\":" + CargoJson(transaction);
    if (include_hex) {
        json += ",\"hex\":\"" + BytesToHex(SerializeTransaction(transaction)) + "\"";
    }
    json += "}";
    return json;
}

bool RPCServer::LoadActiveBlock(
    const BlockHash& hash,
    Block& block,
    Bytes& serialized,
    std::uint64_t& height) const
{
    /* Caller holds chain_mutex_. */
    if (!chain_.GetActiveBlockHeight(hash, height)) return false;
    if (!db_.GetBlock(hash, serialized)) return false;
    return DeserializeBlock(serialized, block);
}

std::string RPCServer::GetBlockVerbose(const std::string& request)
{
    const bool have_hash = BuilderHasKey(request, "hash");
    const bool have_height = BuilderHasKey(request, "height");
    std::uint64_t verbosity = 1;
    const bool have_verbosity = BuilderHasKey(request, "verbosity");
    if (have_verbosity && (!ExtractUnsigned(request, "verbosity", verbosity) || verbosity > 2)) {
        return JsonError("invalid-verbosity");
    }
    if (!have_verbosity) {
        /* Old clients send only "hash" and expect {hash,size}. */
        verbosity = have_height ? 1 : 0;
    }
    if (have_hash == have_height) {
        return JsonError(have_hash ? "hash-and-height" : "missing-hash");
    }

    BlockHash hash{};
    Block block;
    Bytes serialized;
    std::uint64_t height = 0;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        if (have_hash) {
            std::string text;
            if (!ExtractString(request, "hash", text) || !ParseHashHex(text, hash)) {
                return JsonError("invalid-hash");
            }
        }
        else {
            std::uint64_t wanted = 0;
            if (!ExtractUnsigned(request, "height", wanted)) return JsonError("invalid-height");
            if (!chain_.GetActiveBlockHash(wanted, hash)) return JsonError("block-not-found");
        }
        if (!LoadActiveBlock(hash, block, serialized, height)) {
            return JsonError("block-not-found");
        }
    }

    std::string json = "{\"hash\":\"" + HashToString(hash) +
        "\",\"size\":" + std::to_string(serialized.size());
    if (verbosity == 0) {
        return JsonOk(json + "}");
    }
    json += ",\"height\":" + std::to_string(height) +
        ",\"time\":" + std::to_string(block.header.timestamp) +
        ",\"bits\":" + std::to_string(block.header.bits) +
        ",\"nonce\":" + std::to_string(block.header.nonce) +
        ",\"merkleroot\":\"" + HashToString(block.header.merkle_root) + "\"" +
        ",\"previousblockhash\":\"" + HashToString(block.header.previous_block) + "\"" +
        ",\"txcount\":" + std::to_string(block.transactions.size()) + ",\"txs\":[";
    for (std::size_t i = 0; i < block.transactions.size(); ++i) {
        if (i != 0) json += ',';
        json += TransactionJson(block.transactions[i], i, false);
    }
    json += "]";
    if (verbosity == 2) {
        json += ",\"hex\":\"" + BytesToHex(serialized) + "\"";
    }
    json += "}";
    return JsonOk(json);
}

std::string RPCServer::GetTransactionRpc(const std::string& request)
{
    std::string txid_text;
    if (!ExtractString(request, "txid", txid_text)) return JsonError("missing-txid");
    BlockHash txid{};
    if (!ParseHashHex(txid_text, txid)) return JsonError("invalid-txid");
    const bool have_hash = BuilderHasKey(request, "blockhash");
    const bool have_height = BuilderHasKey(request, "height");
    if (have_hash == have_height) {
        return JsonError(have_hash ? "blockhash-and-height" : "missing-blockhash-or-height");
    }

    BlockHash hash{};
    Block block;
    Bytes serialized;
    std::uint64_t height = 0;
    std::uint64_t tip_height = 0;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        tip_height = chain_.Height();
        if (have_hash) {
            std::string text;
            if (!ExtractString(request, "blockhash", text) || !ParseHashHex(text, hash)) {
                return JsonError("invalid-blockhash");
            }
        }
        else {
            std::uint64_t wanted = 0;
            if (!ExtractUnsigned(request, "height", wanted)) return JsonError("invalid-height");
            if (!chain_.GetActiveBlockHash(wanted, hash)) return JsonError("block-not-found");
        }
        if (!LoadActiveBlock(hash, block, serialized, height)) return JsonError("block-not-found");
    }
    for (std::size_t i = 0; i < block.transactions.size(); ++i) {
        if (TransactionId(block.transactions[i]) != txid) continue;
        std::string json = TransactionJson(block.transactions[i], i, false);
        json.pop_back();   /* drop closing brace */
        json += ",\"blockhash\":\"" + HashToString(hash) +
            "\",\"height\":" + std::to_string(height) +
            ",\"confirmations\":" + std::to_string(tip_height - height + 1) + "}";
        return JsonOk(json);
    }
    return JsonError("transaction-not-found");
}

std::string RPCServer::GetAddressBalance(const std::string& request)
{
    std::string address;
    if (!ExtractString(request, "address", address)) return JsonError("missing-address");
    Hash256 commitment{};
    if (!DecodeAddress(address, chain_.Params().network, commitment)) {
        return JsonError("invalid-address");
    }
    bool list = false;
    if (BuilderHasKey(request, "listutxos") && !ExtractBool(request, "listutxos", list)) {
        return JsonError("invalid-listutxos");
    }
    std::uint64_t balance = 0;
    std::size_t count = 0;
    std::uint64_t height = 0;
    std::vector<OwnedUtxo> outputs;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        if (!chain_.GetAddressBalance(Bytes(commitment.begin(), commitment.end()),
                                      balance, count, list ? 1000 : 0, outputs)) {
            return JsonError("address-balance-unavailable");
        }
        height = chain_.Height();
    }
    std::string json = "{\"address\":\"" + EscapeJson(address) +
        "\",\"balance\":" + std::to_string(balance) +
        ",\"utxocount\":" + std::to_string(count) +
        ",\"height\":" + std::to_string(height);
    if (list) {
        json += ",\"utxos\":[";
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            if (i != 0) json += ',';
            const OwnedUtxo& o = outputs[i];
            json += "{\"txid\":\"" + HashToString(o.outpoint.txid) +
                "\",\"vout\":" + std::to_string(o.outpoint.index) +
                ",\"value\":" + std::to_string(o.entry.output.value) +
                ",\"originatingheight\":" + std::to_string(o.entry.originating_height) +
                ",\"coinbase\":" + (o.entry.coinbase ? "true" : "false") +
                ",\"spendable\":" + (o.spendable ? "true" : "false") + "}";
        }
        json += "]";
    }
    return JsonOk(json + "}");
}

std::string RPCServer::GetRichList(const std::string& request)
{
    std::uint64_t count = 25;
    if (BuilderHasKey(request, "count") && !ExtractUnsigned(request, "count", count)) {
        return JsonError("invalid-count");
    }
    if (count == 0 || count > 250) return JsonError("invalid-count");

    std::vector<ChainState::AddressBalance> balances;
    std::uint64_t height = 0;
    std::size_t total_utxos = 0;
    Network network = Network::Mainnet;
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        chain_.GetAddressBalances(balances);
        height = chain_.Height();
        total_utxos = chain_.ActiveUtxoCount();
        network = chain_.Params().network;
    }
    std::sort(balances.begin(), balances.end(),
              [](const ChainState::AddressBalance& a, const ChainState::AddressBalance& b) {
                  if (a.balance != b.balance) return a.balance > b.balance;
                  return a.commitment < b.commitment;
              });
    std::string json = "{\"height\":" + std::to_string(height) +
        ",\"totaladdresses\":" + std::to_string(balances.size()) +
        ",\"totalutxos\":" + std::to_string(total_utxos) + ",\"entries\":[";
    const std::size_t limit = std::min<std::size_t>(static_cast<std::size_t>(count), balances.size());
    for (std::size_t i = 0; i < limit; ++i) {
        if (i != 0) json += ',';
        const std::string address = CommitmentAddress(balances[i].commitment, network);
        json += "{\"rank\":" + std::to_string(i + 1) +
            ",\"address\":" + (address.empty() ? std::string("null") : "\"" + address + "\"") +
            ",\"balance\":" + std::to_string(balances[i].balance) +
            ",\"utxocount\":" + std::to_string(balances[i].utxo_count) + "}";
    }
    return JsonOk(json + "]}");
}

std::string RPCServer::ListCargo(const std::string& request)
{
    std::uint64_t start_height = 0;
    if (BuilderHasKey(request, "startheight") && !ExtractUnsigned(request, "startheight", start_height)) {
        return JsonError("invalid-startheight");
    }
    std::uint64_t max_blocks = 16;
    if (BuilderHasKey(request, "maxblocks") && !ExtractUnsigned(request, "maxblocks", max_blocks)) {
        return JsonError("invalid-maxblocks");
    }
    if (max_blocks == 0 || max_blocks > 64) return JsonError("invalid-maxblocks");
    bool include_hex = false;
    if (BuilderHasKey(request, "includehex") && !ExtractBool(request, "includehex", include_hex)) {
        return JsonError("invalid-includehex");
    }
    Bytes filter;
    bool have_filter = false;
    if (BuilderHasKey(request, "address")) {
        std::string address;
        Hash256 commitment{};
        if (!ExtractString(request, "address", address) ||
            !DecodeAddress(address, chain_.Params().network, commitment)) {
            return JsonError("invalid-address");
        }
        filter.assign(commitment.begin(), commitment.end());
        have_filter = true;
    }

    struct Snapshot { BlockHash hash; std::uint64_t height; Bytes serialized; };
    std::vector<Snapshot> blocks;
    std::uint64_t tip_height = 0;
    BlockHash tip_hash{};
    {
        std::lock_guard<std::mutex> lock(chain_mutex_);
        tip_height = chain_.Height();
        tip_hash = chain_.Tip();
        if (start_height <= tip_height) {
            const std::uint64_t end = std::min<std::uint64_t>(
                tip_height, start_height + max_blocks - 1 > tip_height ? tip_height
                                                                        : start_height + max_blocks - 1);
            for (std::uint64_t h = start_height; h <= end; ++h) {
                BlockHash hash; Bytes serialized;
                if (!chain_.GetActiveBlockHash(h, hash) || !db_.GetBlock(hash, serialized)) {
                    return JsonError("active-block-unavailable");
                }
                blocks.push_back({hash, h, std::move(serialized)});
            }
        }
    }

    std::string json = "{\"tipheight\":" + std::to_string(tip_height) +
        ",\"tiphash\":\"" + HashToString(tip_hash) + "\",\"nextheight\":" +
        std::to_string(blocks.empty() ? tip_height + 1 : blocks.back().height + 1) +
        ",\"cargos\":[";
    std::size_t returned = 0;
    for (const auto& snapshot : blocks) {
        Block block;
        if (!DeserializeBlock(snapshot.serialized, block)) return JsonError("active-block-unavailable");
        for (std::size_t index = 0; index < block.transactions.size(); ++index) {
            const Transaction& tx = block.transactions[index];
            if (!HasCargoPayload(tx)) continue;
            if (have_filter) {
                bool match = false;
                for (const auto& out : tx.outputs) match = match || out.script == filter;
                /* "spent from": the spending transaction is authorised by the
                   owner's key, so its owner commitment identifies the sender. */
                if (!match && !tx.public_key.empty()) {
                    const Hash256 owner = OwnerCommitment(tx.public_key);
                    match = Bytes(owner.begin(), owner.end()) == filter;
                }
                if (!match) continue;
            }
            std::string from = "null";
            if (!tx.public_key.empty()) {
                from = "\"" + AddressFromPublicKey(chain_.Params().network, tx.public_key) + "\"";
            }
            std::string to = "[";
            for (std::size_t o = 0; o < tx.outputs.size(); ++o) {
                if (o != 0) to += ',';
                const std::string a = CommitmentAddress(tx.outputs[o].script, chain_.Params().network);
                to += a.empty() ? std::string("null") : "\"" + a + "\"";
            }
            to += "]";
            std::string entry = "{\"txid\":\"" + HashToString(TransactionId(tx)) +
                "\",\"blockhash\":\"" + HashToString(snapshot.hash) +
                "\",\"height\":" + std::to_string(snapshot.height) +
                ",\"index\":" + std::to_string(index) +
                ",\"size\":" + std::to_string(SerializeTransaction(tx).size()) +
                ",\"fee\":" + std::to_string(tx.fee) +
                ",\"from\":" + from + ",\"to\":" + to +
                ",\"cargo\":" + CargoJson(tx);
            if (include_hex) {
                entry += ",\"hex\":\"" + BytesToHex(SerializeTransaction(tx)) + "\"";
            }
            entry += "}";
            if (json.size() + entry.size() + 2 > 2 * 1024 * 1024) return JsonError("cargo-result-too-large");
            if (returned++ != 0) json += ',';
            json += entry;
        }
    }
    return JsonOk(json + "]}");
}

} // namespace q512
