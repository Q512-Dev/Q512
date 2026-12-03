#include "wallet/agent_safe_ipc_client.hpp"
#include "test_require.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <string>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace q512;

namespace {

enum class ServerMode
{
    Framed,
    CloseEarly,
    TruncatedHeader,
    TruncatedBody,
    ZeroFrame,
    OversizedFrame,
    Stall
};

struct ServerPlan
{
    ServerMode mode{
        ServerMode::Framed};

    std::string response;

    std::size_t chunk_size{0};

    bool watch_for_retry{false};
    bool require_submit{false};
};

bool ReadExact(
    int fd,
    char* data,
    std::size_t size)
{
    std::size_t offset=0;

    while(offset<size){
        const auto n=
            read(
                fd,
                data+offset,
                size-offset);

        if(n<0 && errno==EINTR)
            continue;

        if(n<=0)
            return false;

        offset+=
            static_cast<std::size_t>(n);
    }

    return true;
}

bool WriteExact(
    int fd,
    const char* data,
    std::size_t size,
    std::size_t chunk)
{
    std::size_t offset=0;

    while(offset<size){
        const std::size_t amount=
            chunk==0
                ?size-offset
                :std::min(
                    chunk,
                    size-offset);

        const auto n=
            send(
                fd,
                data+offset,
                amount,
                MSG_NOSIGNAL);

        if(n<0 && errno==EINTR)
            continue;

        if(n<=0)
            return false;

        offset+=
            static_cast<std::size_t>(n);

        if(chunk!=0)
            usleep(1000);
    }

    return true;
}

bool ReadRequestFrame(
    int fd,
    std::string& request)
{
    char header[4]{};

    if(!ReadExact(
           fd,
           header,
           sizeof(header)))
        return false;

    const std::uint32_t size=
        (static_cast<unsigned char>(
             header[0])<<24) |
        (static_cast<unsigned char>(
             header[1])<<16) |
        (static_cast<unsigned char>(
             header[2])<<8) |
        static_cast<unsigned char>(
            header[3]);

    if(size==0 ||
       size>
           AgentSafeIpcClient::
               MAX_REQUEST)
        return false;

    request.assign(
        size,
        '\0');

    return ReadExact(
        fd,
        request.data(),
        request.size());
}

std::string RequestId(
    const std::string& request)
{
    const std::string marker=
        "\"id\":\"";

    const auto begin=
        request.find(marker);

    if(begin==std::string::npos)
        return {};

    const auto value_begin=
        begin+marker.size();

    const auto end=
        request.find(
            '"',
            value_begin);

    if(end==std::string::npos)
        return {};

    return request.substr(
        value_begin,
        end-value_begin);
}

std::string ReplaceRequestId(
    std::string response,
    const std::string& request)
{
    const std::string marker="@ID@";

    const auto position=
        response.find(marker);

    if(position!=std::string::npos){
        response.replace(
            position,
            marker.size(),
            RequestId(request));
    }

    return response;
}

pid_t SpawnServer(
    const std::string& path,
    const ServerPlan& plan)
{
    int ready[2]{};

    Q512_REQUIRE(
        pipe(ready)==0);

    const pid_t child=fork();

    Q512_REQUIRE(child>=0);

    if(child==0){
        close(ready[0]);

        unlink(path.c_str());

        const int listener=
            socket(
                AF_UNIX,
                SOCK_STREAM,
                0);

        if(listener<0)
            _exit(20);

        sockaddr_un address{};
        address.sun_family=AF_UNIX;

        if(path.size()>=
           sizeof(address.sun_path))
            _exit(21);

        std::memcpy(
            address.sun_path,
            path.c_str(),
            path.size()+1);

        const socklen_t address_length=
            static_cast<socklen_t>(
                offsetof(
                    sockaddr_un,
                    sun_path)+
                path.size()+1);

        if(bind(
               listener,
               reinterpret_cast<sockaddr*>(
                   &address),
               address_length)!=0)
            _exit(22);

        if(chmod(
               path.c_str(),
               0600)!=0)
            _exit(23);

        if(listen(
               listener,
               4)!=0)
            _exit(24);

        const char ready_byte='R';

        if(write(
               ready[1],
               &ready_byte,
               1)!=1)
            _exit(25);

        close(ready[1]);

        int client;

        do{
            client=accept(
                listener,
                nullptr,
                nullptr);
        }while(client<0 &&
               errno==EINTR);

        if(client<0)
            _exit(26);

        std::string request;

        if(!ReadRequestFrame(
               client,
               request))
            _exit(27);

        if(plan.require_submit &&
           request.find(
               "\"method\":\"tx.submit\"")==
               std::string::npos)
            _exit(28);

        if(plan.mode==
           ServerMode::CloseEarly){
            close(client);
            close(listener);
            _exit(0);
        }

        if(plan.mode==ServerMode::Stall){
            sleep(3);
            close(client);
            close(listener);
            _exit(0);
        }

        if(plan.mode==
           ServerMode::TruncatedHeader){
            const char bytes[2]={0,0};

            (void)WriteExact(
                client,
                bytes,
                sizeof(bytes),
                0);

            close(client);
            close(listener);
            _exit(0);
        }

        if(plan.mode==
           ServerMode::ZeroFrame){
            const char bytes[4]={0,0,0,0};

            (void)WriteExact(
                client,
                bytes,
                sizeof(bytes),
                0);

            close(client);
            close(listener);
            _exit(0);
        }

        if(plan.mode==
           ServerMode::OversizedFrame){
            const std::uint32_t size=
                static_cast<std::uint32_t>(
                    AgentSafeIpcClient::
                        MAX_RESPONSE+1);

            char bytes[4]{
                static_cast<char>(
                    size>>24),
                static_cast<char>(
                    size>>16),
                static_cast<char>(
                    size>>8),
                static_cast<char>(
                    size)
            };

            (void)WriteExact(
                client,
                bytes,
                sizeof(bytes),
                0);

            close(client);
            close(listener);
            _exit(0);
        }

        if(plan.mode==
           ServerMode::TruncatedBody){
            const std::uint32_t size=64;

            char bytes[4]{
                static_cast<char>(
                    size>>24),
                static_cast<char>(
                    size>>16),
                static_cast<char>(
                    size>>8),
                static_cast<char>(
                    size)
            };

            (void)WriteExact(
                client,
                bytes,
                sizeof(bytes),
                0);

            const std::string short_body=
                "{\"version\":1}";

            (void)WriteExact(
                client,
                short_body.data(),
                short_body.size(),
                0);

            close(client);
            close(listener);
            _exit(0);
        }

        const std::string response=
            ReplaceRequestId(
                plan.response,
                request);

        const std::uint32_t size=
            static_cast<std::uint32_t>(
                response.size());

        char header[4]{
            static_cast<char>(
                size>>24),
            static_cast<char>(
                size>>16),
            static_cast<char>(
                size>>8),
            static_cast<char>(
                size)
        };

        if(!WriteExact(
               client,
               header,
               sizeof(header),
               plan.chunk_size))
            _exit(29);

        if(!WriteExact(
               client,
               response.data(),
               response.size(),
               plan.chunk_size))
            _exit(30);

        close(client);

        if(plan.watch_for_retry){
            pollfd descriptor{};
            descriptor.fd=listener;
            descriptor.events=POLLIN;

            int polled;

            do{
                polled=poll(
                    &descriptor,
                    1,
                    200);
            }while(polled<0 &&
                   errno==EINTR);

            if(polled>0 &&
               (descriptor.revents&
                POLLIN)){
                int replay=
                    accept(
                        listener,
                        nullptr,
                        nullptr);

                if(replay>=0)
                    close(replay);

                close(listener);
                _exit(31);
            }
        }

        close(listener);
        _exit(0);
    }

    close(ready[1]);

    char ready_byte=0;

    const auto received=
        read(
            ready[0],
            &ready_byte,
            1);

    close(ready[0]);

    Q512_REQUIRE(
        received==1 &&
        ready_byte=='R');

    return child;
}

void WaitServer(
    pid_t child)
{
    int status=0;

    Q512_REQUIRE(
        waitpid(
            child,
            &status,
            0)==child);

    Q512_REQUIRE(
        WIFEXITED(status));

    Q512_REQUIRE(
        WEXITSTATUS(status)==0);
}

AgentSafeIpcClientResult CallServer(
    const std::string& root,
    const std::string& name,
    const ServerPlan& plan,
    const std::string& token,
    const std::string& method,
    const std::string& params,
    const std::string& request_id={})
{
    const std::string socket_path=
        root+"/"+name+".sock";

    const pid_t child=
        SpawnServer(
            socket_path,
            plan);

    AgentSafeIpcClient client(
        socket_path);

    const auto result=
        client.Call(
            token,
            method,
            params,
            request_id);

    WaitServer(child);

    std::error_code error;
    std::filesystem::remove(
        socket_path,
        error);

    return result;
}

int CreateDeadSocket(
    const std::string& path,
    mode_t mode=0600)
{
    unlink(path.c_str());

    const int fd=
        socket(
            AF_UNIX,
            SOCK_STREAM,
            0);

    Q512_REQUIRE(fd>=0);

    sockaddr_un address{};
    address.sun_family=AF_UNIX;

    Q512_REQUIRE(
        path.size()<
        sizeof(address.sun_path));

    std::memcpy(
        address.sun_path,
        path.c_str(),
        path.size()+1);

    const socklen_t address_length=
        static_cast<socklen_t>(
            offsetof(
                sockaddr_un,
                sun_path)+
            path.size()+1);

    Q512_REQUIRE(
        bind(
            fd,
            reinterpret_cast<sockaddr*>(
                &address),
            address_length)==0);

    Q512_REQUIRE(
        chmod(
            path.c_str(),
            mode)==0);

    return fd;
}

}

int main()
{
    const std::string root=
        "/tmp/q512-ipc-client-"+
        std::to_string(
            static_cast<long long>(
                getpid()));

    std::filesystem::remove_all(root);

    Q512_REQUIRE(
        std::filesystem::
            create_directory(root));

    Q512_REQUIRE(
        chmod(
            root.c_str(),
            0700)==0);

    const std::string token=
        "0123456789abcdef"
        "0123456789abcdef"
        "0123456789abcdef"
        "0123456789abcdef";

    /*
     * Real AF_UNIX round trip, supplied request ID,
     * successful result extraction, and deliberately
     * one-byte chunked response writes.
     */
    {
        ServerPlan plan;
        plan.response=
            "{\"version\":1,"
            "\"id\":\"@ID@\","
            "\"ok\":true,"
            "\"result\":{\"value\":7}}";

        plan.chunk_size=1;

        const auto result=
            CallServer(
                root,
                "success",
                plan,
                token,
                "wallet.info",
                "{}",
                "request-success");

        Q512_REQUIRE(result.success);
        Q512_REQUIRE(
            result.request_id==
            "request-success");

        Q512_REQUIRE(
            result.result_json==
            "{\"value\":7}");

        Q512_REQUIRE(
            result.error_code.empty());

        Q512_REQUIRE(
            result.transport_error.empty());
    }

    /*
     * Generated request IDs must be nonempty and must
     * not reuse the old constant "1".
     */
    {
        ServerPlan plan;
        plan.response=
            "{\"version\":1,"
            "\"id\":\"@ID@\","
            "\"ok\":true,"
            "\"result\":{}}";

        const auto first=
            CallServer(
                root,
                "generated-one",
                plan,
                token,
                "wallet.info",
                "{}");

        const auto second=
            CallServer(
                root,
                "generated-two",
                plan,
                token,
                "wallet.info",
                "{}");

        Q512_REQUIRE(first.success);
        Q512_REQUIRE(second.success);

        Q512_REQUIRE(
            !first.request_id.empty());

        Q512_REQUIRE(
            first.request_id!="1");

        Q512_REQUIRE(
            first.request_id!=
            second.request_id);
    }

    /*
     * Stable application error extraction.
     */
    {
        ServerPlan plan;
        plan.response=
            "{\"version\":1,"
            "\"id\":\"@ID@\","
            "\"ok\":false,"
            "\"error\":{"
            "\"code\":\"policy_denied\","
            "\"message\":\"policy rejected\""
            "}}";

        const auto result=
            CallServer(
                root,
                "application-error",
                plan,
                token,
                "tx.prepare",
                "{}",
                "request-error");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.ApplicationError());

        Q512_REQUIRE(
            result.error_code==
            "policy_denied");

        Q512_REQUIRE(
            result.error_message==
            "policy rejected");

        Q512_REQUIRE(
            result.transport_error.empty());
    }

    /*
     * Wrong response request ID.
     */
    {
        ServerPlan plan;
        plan.response=
            "{\"version\":1,"
            "\"id\":\"wrong-id\","
            "\"ok\":true,"
            "\"result\":{}}";

        const auto result=
            CallServer(
                root,
                "wrong-id",
                plan,
                token,
                "wallet.info",
                "{}",
                "expected-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "invalid response");
    }

    /*
     * Unsupported response protocol version.
     */
    {
        ServerPlan plan;
        plan.response=
            "{\"version\":2,"
            "\"id\":\"@ID@\","
            "\"ok\":true,"
            "\"result\":{}}";

        const auto result=
            CallServer(
                root,
                "bad-version",
                plan,
                token,
                "wallet.info",
                "{}",
                "version-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "invalid response");
    }

    /*
     * Malformed response document.
     */
    {
        ServerPlan plan;
        plan.response="{";

        const auto result=
            CallServer(
                root,
                "malformed",
                plan,
                token,
                "wallet.info",
                "{}",
                "malformed-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "invalid response");
    }

    /*
     * Valid JSON followed by trailing garbage must fail.
     */
    {
        ServerPlan plan;
        plan.response=
            "{\"version\":1,"
            "\"id\":\"@ID@\","
            "\"ok\":true,"
            "\"result\":{}}garbage";

        const auto result=
            CallServer(
                root,
                "trailing",
                plan,
                token,
                "wallet.info",
                "{}",
                "trailing-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "invalid response");
    }

    /*
     * Duplicate top-level fields must not spoof the parser.
     */
    {
        ServerPlan plan;
        plan.response=
            "{\"version\":1,"
            "\"id\":\"@ID@\","
            "\"ok\":false,"
            "\"ok\":true,"
            "\"result\":{}}";

        const auto result=
            CallServer(
                root,
                "duplicate",
                plan,
                token,
                "wallet.info",
                "{}",
                "duplicate-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "invalid response");
    }

    /*
     * Nested fields named id/ok/code do not alter the
     * validated top-level response interpretation.
     */
    {
        ServerPlan plan;
        plan.response=
            "{\"version\":1,"
            "\"id\":\"@ID@\","
            "\"ok\":true,"
            "\"result\":{"
            "\"id\":\"evil\","
            "\"ok\":false,"
            "\"code\":\"unauthorized\""
            "}}";

        const auto result=
            CallServer(
                root,
                "nested-spoof",
                plan,
                token,
                "wallet.info",
                "{}",
                "nested-id");

        Q512_REQUIRE(result.success);

        Q512_REQUIRE(
            result.result_json.find(
                "\"id\":\"evil\"")!=
            std::string::npos);
    }

    /*
     * Params must be exactly one JSON object.
     * These failures happen before any connection attempt.
     */
    {
        AgentSafeIpcClient client(
            root+"/does-not-exist.sock");

        const auto trailing=
            client.Call(
                token,
                "wallet.info",
                "{} trailing");

        Q512_REQUIRE(!trailing.success);
        Q512_REQUIRE(
            trailing.transport_error==
            "invalid request");

        const auto duplicate=
            client.Call(
                token,
                "wallet.info",
                "{\"x\":1,\"x\":2}");

        Q512_REQUIRE(!duplicate.success);
        Q512_REQUIRE(
            duplicate.transport_error==
            "invalid request");

        const auto array=
            client.Call(
                token,
                "wallet.info",
                "[]");

        Q512_REQUIRE(!array.success);
        Q512_REQUIRE(
            array.transport_error==
            "invalid request");
    }

    /*
     * Existing socket path with no listener:
     * validation succeeds, connection itself fails.
     */
    {
        const std::string path=
            root+"/dead.sock";

        const int fd=
            CreateDeadSocket(path);

        close(fd);

        AgentSafeIpcClient client(path);

        const auto result=
            client.Call(
                token,
                "wallet.info",
                "{}",
                "dead-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "connect failed");

        std::filesystem::remove(path);
    }

    /*
     * Server closes without sending any response.
     */
    {
        ServerPlan plan;
        plan.mode=
            ServerMode::CloseEarly;

        const auto result=
            CallServer(
                root,
                "close-early",
                plan,
                token,
                "wallet.info",
                "{}",
                "close-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "truncated response");
    }

    /*
     * Partial response header.
     */
    {
        ServerPlan plan;
        plan.mode=
            ServerMode::TruncatedHeader;

        const auto result=
            CallServer(
                root,
                "short-header",
                plan,
                token,
                "wallet.info",
                "{}",
                "header-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "truncated response");
    }

    /*
     * Truncated response body.
     */
    {
        ServerPlan plan;
        plan.mode=
            ServerMode::TruncatedBody;

        const auto result=
            CallServer(
                root,
                "short-body",
                plan,
                token,
                "wallet.info",
                "{}",
                "body-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "invalid response frame");
    }

    /*
     * Zero-size response frame.
     */
    {
        ServerPlan plan;
        plan.mode=
            ServerMode::ZeroFrame;

        const auto result=
            CallServer(
                root,
                "zero-frame",
                plan,
                token,
                "wallet.info",
                "{}",
                "zero-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "invalid response frame");
    }

    /*
     * Oversized response frame.
     */
    {
        ServerPlan plan;
        plan.mode=
            ServerMode::OversizedFrame;

        const auto result=
            CallServer(
                root,
                "oversized-frame",
                plan,
                token,
                "wallet.info",
                "{}",
                "oversized-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "invalid response frame");
    }

    /*
     * Non-socket path is rejected.
     */
    {
        const std::string path=
            root+"/regular-file";

        {
            std::ofstream file(path);
            Q512_REQUIRE((bool)file);
            file<<"not a socket\n";
        }

        Q512_REQUIRE(
            chmod(
                path.c_str(),
                0600)==0);

        AgentSafeIpcClient client(path);

        const auto result=
            client.Call(
                token,
                "wallet.info",
                "{}",
                "regular-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "unsafe socket path");

        std::filesystem::remove(path);
    }

    /*
     * Symlink socket path is never followed.
     */
    {
        const std::string target=
            root+"/symlink-target.sock";

        const std::string link=
            root+"/symlink.sock";

        const int fd=
            CreateDeadSocket(target);

        Q512_REQUIRE(
            symlink(
                target.c_str(),
                link.c_str())==0);

        AgentSafeIpcClient client(link);

        const auto result=
            client.Call(
                token,
                "wallet.info",
                "{}",
                "symlink-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "unsafe socket path");

        close(fd);
        std::filesystem::remove(link);
        std::filesystem::remove(target);
    }

    /*
     * Group/world-accessible socket path fails closed.
     */
    {
        const std::string path=
            root+"/unsafe-mode.sock";

        const int fd=
            CreateDeadSocket(
                path,
                0660);

        AgentSafeIpcClient client(path);

        const auto result=
            client.Call(
                token,
                "wallet.info",
                "{}",
                "mode-id");

        Q512_REQUIRE(!result.success);
        Q512_REQUIRE(
            result.transport_error==
            "unsafe socket path");

        close(fd);
        std::filesystem::remove(path);
    }

    /*
     * Malicious server echoing the real bearer token
     * must not cause that token to appear in any returned
     * diagnostic/result field.
     */
    {
        ServerPlan plan;
        plan.response=
            "{\"version\":1,"
            "\"id\":\"@ID@\","
            "\"ok\":false,"
            "\"error\":{"
            "\"code\":\"internal_error\","
            "\"message\":\""+
            token+
            "\""
            "}}";

        const auto result=
            CallServer(
                root,
                "token-echo",
                plan,
                token,
                "wallet.info",
                "{}",
                "token-id");

        Q512_REQUIRE(!result.success);

        Q512_REQUIRE(
            result.transport_error.find(
                token)==
            std::string::npos);

        Q512_REQUIRE(
            result.error_code.find(
                token)==
            std::string::npos);

        Q512_REQUIRE(
            result.error_message.find(
                token)==
            std::string::npos);

        Q512_REQUIRE(
            result.result_json.find(
                token)==
            std::string::npos);
    }

    /*
     * submission_uncertain is an application error.
     *
     * The fake server watches its listening socket after
     * replying. A second connection causes the child to
     * exit nonzero, proving Call() does not reconnect or
     * automatically replay tx.submit.
     */
    {
        ServerPlan plan;

        plan.response=
            "{\"version\":1,"
            "\"id\":\"@ID@\","
            "\"ok\":false,"
            "\"error\":{"
            "\"code\":\"submission_uncertain\","
            "\"message\":\"submission outcome uncertain\""
            "}}";

        plan.watch_for_retry=true;
        plan.require_submit=true;

        const auto result=
            CallServer(
                root,
                "submission-uncertain",
                plan,
                token,
                "tx.submit",
                "{\"proposal_id\":\""
                "0000000000000000"
                "0000000000000000"
                "0000000000000000"
                "0000000000000000"
                "\"}",
                "submit-id");

        Q512_REQUIRE(!result.success);

        Q512_REQUIRE(
            result.ApplicationError());

        Q512_REQUIRE(
            result.error_code==
            "submission_uncertain");

        Q512_REQUIRE(
            result.transport_error.empty());
    }

    /* A connected peer that never replies is bounded and is not retried. */
    {
        ServerPlan plan;
        plan.mode=ServerMode::Stall;
        plan.watch_for_retry=true;
        const auto started=std::chrono::steady_clock::now();
        const auto result=CallServer(root,"stalled",plan,token,"wallet.info","{}","stall-id");
        const auto elapsed=std::chrono::steady_clock::now()-started;
        Q512_REQUIRE(!result.success&&!result.transport_error.empty());
        Q512_REQUIRE(elapsed<std::chrono::seconds(5));
        Q512_REQUIRE(result.transport_error.find(token)==std::string::npos);
    }

    std::error_code error;
    std::filesystem::remove_all(
        root,
        error);
}
