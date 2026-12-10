#include "wallet/agent_safe_ipc_client.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "wallet/agent_safe_win.hpp"
#include <chrono>
#else
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace q512 {
namespace {

constexpr unsigned MAX_JSON_DEPTH = 32;

struct JsonValue
{
    enum class Type
    {
        String,
        Number,
        Object,
        Array,
        Bool,
        Null
    };

    Type type{Type::Null};

    std::string string_value;

    std::vector<
        std::pair<std::string,JsonValue>> object;

    std::vector<JsonValue> array;

    std::size_t begin{0};
    std::size_t end{0};
};

class JsonParser
{
public:
    explicit JsonParser(
        const std::string& text)
        : text_(text)
    {
    }

    bool Parse(JsonValue& value)
    {
        position_=0;

        if(!ParseValue(
               value,
               0))
            return false;

        Whitespace();

        return position_==text_.size();
    }

private:
    void Whitespace()
    {
        while(position_<text_.size()){
            const char c=text_[position_];

            if(c!=' ' &&
               c!='\n' &&
               c!='\r' &&
               c!='\t')
                break;

            ++position_;
        }
    }

    bool ParseString(
        std::string& value)
    {
        if(position_>=text_.size() ||
           text_[position_]!='"')
            return false;

        ++position_;
        value.clear();

        while(position_<text_.size()){
            char c=text_[position_++];

            if(c=='"')
                return true;

            if(static_cast<unsigned char>(c)<32)
                return false;

            if(c=='\\'){
                if(position_>=text_.size())
                    return false;

                const char escaped=
                    text_[position_++];

                if(escaped!='"' &&
                   escaped!='\\' &&
                   escaped!='/')
                    return false;

                value+=escaped;
                continue;
            }

            value+=c;
        }

        return false;
    }

    bool ParseObject(
        JsonValue& value,
        unsigned depth)
    {
        value.type=JsonValue::Type::Object;
        ++position_;

        Whitespace();

        if(position_<text_.size() &&
           text_[position_]=='}'){
            ++position_;
            value.end=position_;
            return true;
        }

        while(true){
            Whitespace();

            std::string key;

            if(!ParseString(key))
                return false;

            for(const auto& existing:
                value.object){
                if(existing.first==key)
                    return false;
            }

            Whitespace();

            if(position_>=text_.size() ||
               text_[position_]!=':')
                return false;

            ++position_;

            JsonValue child;

            if(!ParseValue(
                   child,
                   depth+1))
                return false;

            value.object.emplace_back(
                std::move(key),
                std::move(child));

            Whitespace();

            if(position_>=text_.size())
                return false;

            if(text_[position_]=='}'){
                ++position_;
                value.end=position_;
                return true;
            }

            if(text_[position_]!=',')
                return false;

            ++position_;
        }
    }

    bool ParseArray(
        JsonValue& value,
        unsigned depth)
    {
        value.type=JsonValue::Type::Array;
        ++position_;

        Whitespace();

        if(position_<text_.size() &&
           text_[position_]==']'){
            ++position_;
            value.end=position_;
            return true;
        }

        while(true){
            JsonValue child;

            if(!ParseValue(
                   child,
                   depth+1))
                return false;

            value.array.push_back(
                std::move(child));

            Whitespace();

            if(position_>=text_.size())
                return false;

            if(text_[position_]==']'){
                ++position_;
                value.end=position_;
                return true;
            }

            if(text_[position_]!=',')
                return false;

            ++position_;
        }
    }

    bool ParseValue(
        JsonValue& value,
        unsigned depth)
    {
        if(depth>MAX_JSON_DEPTH)
            return false;

        Whitespace();

        if(position_>=text_.size())
            return false;

        value.begin=position_;

        const char c=text_[position_];

        if(c=='"'){
            value.type=
                JsonValue::Type::String;

            if(!ParseString(
                   value.string_value))
                return false;

            value.end=position_;
            return true;
        }

        if(c=='{')
            return ParseObject(
                value,
                depth);

        if(c=='[')
            return ParseArray(
                value,
                depth);

        if(c>='0' && c<='9'){
            value.type=
                JsonValue::Type::Number;

            const auto begin=position_;

            while(position_<text_.size() &&
                  text_[position_]>='0' &&
                  text_[position_]<='9')
                ++position_;

            value.string_value.assign(
                text_.data()+begin,
                position_-begin);

            value.end=position_;
            return true;
        }

        if(text_.compare(
               position_,
               4,
               "true")==0){
            value.type=
                JsonValue::Type::Bool;

            value.string_value="true";
            position_+=4;
            value.end=position_;
            return true;
        }

        if(text_.compare(
               position_,
               5,
               "false")==0){
            value.type=
                JsonValue::Type::Bool;

            value.string_value="false";
            position_+=5;
            value.end=position_;
            return true;
        }

        if(text_.compare(
               position_,
               4,
               "null")==0){
            value.type=
                JsonValue::Type::Null;

            position_+=4;
            value.end=position_;
            return true;
        }

        return false;
    }

    const std::string& text_;
    std::size_t position_{0};
};

const JsonValue* Field(
    const JsonValue& object,
    const std::string& name)
{
    if(object.type!=
       JsonValue::Type::Object)
        return nullptr;

    for(const auto& entry:
        object.object){
        if(entry.first==name)
            return &entry.second;
    }

    return nullptr;
}

bool ExactObject(
    const JsonValue& value,
    std::initializer_list<const char*> names)
{
    if(value.type!=
       JsonValue::Type::Object)
        return false;

    if(value.object.size()!=names.size())
        return false;

    for(const char* name:names){
        if(!Field(value,name))
            return false;
    }

    return true;
}

bool ParseUnsigned(
    const JsonValue& value,
    std::uint64_t& result)
{
    if(value.type!=
       JsonValue::Type::Number ||
       value.string_value.empty())
        return false;

    const char* begin=
        value.string_value.data();

    const char* end=
        begin+
        value.string_value.size();

    const auto parsed=
        std::from_chars(
            begin,
            end,
            result);

    return parsed.ec==std::errc{} &&
           parsed.ptr==end;
}

bool ParseObjectDocument(
    const std::string& text)
{
    JsonValue value;
    JsonParser parser(text);

    return parser.Parse(value) &&
           value.type==
               JsonValue::Type::Object;
}

bool SafeEnvelopeString(
    const std::string& value,
    std::size_t maximum,
    bool allow_empty)
{
    if((!allow_empty && value.empty()) ||
       value.size()>maximum)
        return false;

    for(unsigned char c:value){
        if(c<32)
            return false;
    }

    return true;
}

std::string Escape(
    const std::string& value)
{
    std::string escaped;
    escaped.reserve(value.size());

    for(char c:value){
        if(c=='"' || c=='\\')
            escaped+='\\';

        escaped+=c;
    }

    return escaped;
}

std::string GenerateRequestId()
{
    static std::atomic<std::uint64_t>
        counter{1};

    const auto sequence=
        counter.fetch_add(
            1,
            std::memory_order_relaxed);

    return
        "ipc-"+
        std::to_string(
            static_cast<unsigned long long>(
#ifdef _WIN32
                GetCurrentProcessId()))+
#else
                getpid()))+
#endif
        "-"+
        std::to_string(
            static_cast<unsigned long long>(
                sequence));
}

#ifdef _WIN32
/* Windows transport (v1.0.3): local named pipe \\.\pipe\NAME. The client
   lets the server identify (not impersonate) it, and checks that the pipe
   is owned by the current user before sending anything. */
constexpr DWORD IPC_TIMEOUT_MILLISECONDS=1500;
bool ValidateSocketPath(const std::string& path)
{
    static const std::string prefix="\\\\.\\pipe\\";
    if(path.size()<=prefix.size()||path.size()>200||path.compare(0,prefix.size(),prefix)!=0)return false;
    for(std::size_t i=prefix.size();i<path.size();++i){const char c=path[i];if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'))return false;}
    return true;
}
bool PipeOwnedByCurrentUser(HANDLE pipe)
{
    PSID owner=nullptr;PSECURITY_DESCRIPTOR descriptor=nullptr;
    if(GetSecurityInfo(pipe,SE_KERNEL_OBJECT,OWNER_SECURITY_INFORMATION,&owner,nullptr,nullptr,nullptr,&descriptor)!=ERROR_SUCCESS)return false;
    const PSID user=agent_win::CurrentUserSid();
    const bool ok=owner&&user&&EqualSid(owner,user);
    LocalFree(descriptor);return ok;
}
HANDLE OpenPipe(const std::string& path,std::string& error)
{
    const std::wstring name=agent_win::Wide(path);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(IPC_TIMEOUT_MILLISECONDS);
    for(;;){
        HANDLE h=CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr);
        if(h!=INVALID_HANDLE_VALUE){
            if(!PipeOwnedByCurrentUser(h)){CloseHandle(h);error="peer validation failed";return INVALID_HANDLE_VALUE;}
            return h;
        }
        const auto now=std::chrono::steady_clock::now();
        if(GetLastError()!=ERROR_PIPE_BUSY||now>=deadline){error="connect failed";return INVALID_HANDLE_VALUE;}
        WaitNamedPipeW(name.c_str(),static_cast<DWORD>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline-now).count()+1));
    }
}
bool Transfer(HANDLE h,char* data,std::size_t size,bool write)
{
    HANDLE event=CreateEventW(nullptr,TRUE,FALSE,nullptr);if(!event)return false;
    bool ok=true;
    while(ok&&size){
        OVERLAPPED ov{};ov.hEvent=event;ResetEvent(event);
        const DWORD chunk=static_cast<DWORD>(std::min<std::size_t>(size,65536));DWORD n=0;
        const BOOL done=write?WriteFile(h,data,chunk,&n,&ov):ReadFile(h,data,chunk,&n,&ov);
        if(!done){
            if(GetLastError()!=ERROR_IO_PENDING){ok=false;break;}
            if(WaitForSingleObject(event,IPC_TIMEOUT_MILLISECONDS)!=WAIT_OBJECT_0){CancelIoEx(h,&ov);GetOverlappedResult(h,&ov,&n,TRUE);ok=false;break;}
        }
        if(!GetOverlappedResult(h,&ov,&n,FALSE)||n==0){ok=false;break;}
        data+=n;size-=n;
    }
    CloseHandle(event);return ok;
}
bool WriteAll(HANDLE h,const char* data,std::size_t size){return Transfer(h,const_cast<char*>(data),size,true);}
bool ReadAll(HANDLE h,char* data,std::size_t size){return Transfer(h,data,size,false);}
void CloseConnection(HANDLE h){CloseHandle(h);}

#else
bool ValidateSocketPath(
    const std::string& path)
{
    if(path.empty() ||
       path.find('\0')!=std::string::npos ||
       path.size()>=
           sizeof(sockaddr_un::sun_path))
        return false;

    const auto slash=path.find_last_of('/');
    std::string parent=
        slash==std::string::npos?".":
        (slash==0?"/":path.substr(0,slash));

    struct stat parent_stat{};

    if(lstat(
           parent.c_str(),
           &parent_stat)!=0)
        return false;

    if(!S_ISDIR(parent_stat.st_mode) ||
       parent_stat.st_uid!=geteuid() ||
       (parent_stat.st_mode&0022)!=0)
        return false;

    struct stat socket_stat{};

    if(lstat(
           path.c_str(),
           &socket_stat)!=0)
        return false;

    if(!S_ISSOCK(socket_stat.st_mode) ||
       socket_stat.st_uid!=geteuid() ||
       (socket_stat.st_mode&0077)!=0)
        return false;

    return true;
}

#ifdef __APPLE__
bool ConfigureNoSigPipe(int fd){const int enabled=1;return setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&enabled,sizeof(enabled))==0;}
constexpr int Q512_MSG_NOSIGNAL=0;
#else
bool ConfigureNoSigPipe(int){return true;}
constexpr int Q512_MSG_NOSIGNAL=MSG_NOSIGNAL;
#endif

bool WriteAll(
    int fd,
    const char* data,
    std::size_t size)
{
    if(!ConfigureNoSigPipe(fd)) return false;

    std::size_t offset=0;

    while(offset<size){
        const auto written=
            send(
                fd,
                data+offset,
                size-offset,
                Q512_MSG_NOSIGNAL);

        if(written<0 &&
           errno==EINTR)
            continue;

        if(written<=0)
            return false;

        offset+=
            static_cast<std::size_t>(
                written);
    }

    return true;
}

bool ReadAll(
    int fd,
    char* data,
    std::size_t size)
{
    if(!ConfigureNoSigPipe(fd)) return false;

    std::size_t offset=0;

    while(offset<size){
        const auto received=
            read(
                fd,
                data+offset,
                size-offset);

        if(received<0 &&
           errno==EINTR)
            continue;

        if(received<=0)
            return false;

        offset+=
            static_cast<std::size_t>(
                received);
    }

    return true;
}

void CloseConnection(int fd){close(fd);}
#endif

void InvalidResponse(
    AgentSafeIpcClientResult& result)
{
    result.success=false;
    result.result_json.clear();
    result.error_code.clear();
    result.error_message.clear();
    result.transport_error=
        "invalid response";
}

bool ContainsBearer(
    const std::string& value,
    const std::string& token)
{
    /*
     * Production bearer tokens are 256-bit hex strings.
     * Avoid false positives for deliberately short invalid
     * tokens while still protecting real token material.
     */
    return token.size()>=32 &&
           value.find(token)!=
               std::string::npos;
}

bool ParseResponse(
    const std::string& body,
    const std::string& expected_id,
    const std::string& bearer,
    AgentSafeIpcClientResult& result)
{
    JsonValue root;
    JsonParser parser(body);

    if(!parser.Parse(root) ||
       root.type!=
           JsonValue::Type::Object){
        InvalidResponse(result);
        return false;
    }

    const JsonValue* version=
        Field(root,"version");

    const JsonValue* id=
        Field(root,"id");

    const JsonValue* ok=
        Field(root,"ok");

    if(!version ||
       !id ||
       !ok ||
       id->type!=
           JsonValue::Type::String ||
       ok->type!=
           JsonValue::Type::Bool){
        InvalidResponse(result);
        return false;
    }

    std::uint64_t protocol_version=0;

    if(!ParseUnsigned(
           *version,
           protocol_version) ||
       protocol_version!=1 ||
       id->string_value!=expected_id){
        InvalidResponse(result);
        return false;
    }

    if(ok->string_value=="true"){
        if(!ExactObject(
               root,
               {
                   "version",
                   "id",
                   "ok",
                   "result"
               })){
            InvalidResponse(result);
            return false;
        }

        const JsonValue* payload=
            Field(root,"result");

        if(!payload ||
           payload->end<payload->begin ||
           payload->end>body.size()){
            InvalidResponse(result);
            return false;
        }

        const std::string raw=
            body.substr(
                payload->begin,
                payload->end-
                    payload->begin);

        if(ContainsBearer(
               raw,
               bearer)){
            InvalidResponse(result);
            return false;
        }

        result.success=true;
        result.result_json=raw;
        result.error_code.clear();
        result.error_message.clear();
        result.transport_error.clear();

        return true;
    }

    if(ok->string_value!="false"){
        InvalidResponse(result);
        return false;
    }

    if(!ExactObject(
           root,
           {
               "version",
               "id",
               "ok",
               "error"
           })){
        InvalidResponse(result);
        return false;
    }

    const JsonValue* error=
        Field(root,"error");

    if(!error ||
       !ExactObject(
           *error,
           {
               "code",
               "message"
           })){
        InvalidResponse(result);
        return false;
    }

    const JsonValue* code=
        Field(*error,"code");

    const JsonValue* message=
        Field(*error,"message");

    if(!code ||
       !message ||
       code->type!=
           JsonValue::Type::String ||
       message->type!=
           JsonValue::Type::String ||
       code->string_value.empty() ||
       code->string_value.size()>128 ||
       message->string_value.size()>4096){
        InvalidResponse(result);
        return false;
    }

    if(ContainsBearer(
           code->string_value,
           bearer) ||
       ContainsBearer(
           message->string_value,
           bearer)){
        InvalidResponse(result);
        return false;
    }

    result.success=false;
    result.result_json.clear();
    result.error_code=
        code->string_value;
    result.error_message=
        message->string_value;
    result.transport_error.clear();

    return true;
}

}

AgentSafeIpcClient::AgentSafeIpcClient(
    std::string socket_path)
    : socket_path_(
          std::move(socket_path))
{
}

AgentSafeIpcClientResult
AgentSafeIpcClient::Call(
    const std::string& token,
    const std::string& method,
    const std::string& params_json,
    const std::string& supplied_request_id) const
{
    AgentSafeIpcClientResult result;

    result.request_id=
        supplied_request_id.empty()
            ?GenerateRequestId()
            :supplied_request_id;

    if(!SafeEnvelopeString(
           token,
           256,
           true) ||
       !SafeEnvelopeString(
           method,
           64,
           false) ||
       !SafeEnvelopeString(
           result.request_id,
           128,
           false) ||
       params_json.empty() ||
       params_json.size()>MAX_REQUEST ||
       !ParseObjectDocument(
           params_json)){
        result.transport_error=
            "invalid request";

        return result;
    }

    const std::string body=
        "{\"version\":1,\"id\":\""+
        Escape(result.request_id)+
        "\",\"method\":\""+
        Escape(method)+
        "\",\"token\":\""+
        Escape(token)+
        "\",\"params\":"+
        params_json+
        "}";

    if(body.empty() ||
       body.size()>MAX_REQUEST){
        result.transport_error=
            "request too large";

        return result;
    }

    if(!ValidateSocketPath(
           socket_path_)){
        result.transport_error=
            "unsafe socket path";

        return result;
    }

#ifdef _WIN32
    std::string open_error;
    const HANDLE fd=OpenPipe(socket_path_,open_error);
    if(fd==INVALID_HANDLE_VALUE){
        result.transport_error=open_error;
        return result;
    }
#else
    int fd=
        socket(
            AF_UNIX,
            SOCK_STREAM,
            0);

    if(fd<0){
        result.transport_error=
            "connect failed";

        return result;
    }

    constexpr long IPC_TIMEOUT_MICROSECONDS=1500000;
    timeval timeout{};
    timeout.tv_sec=IPC_TIMEOUT_MICROSECONDS/1000000;
    timeout.tv_usec=IPC_TIMEOUT_MICROSECONDS%1000000;
    if(setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))!=0 ||
       setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout))!=0){
        CloseConnection(fd);
        result.transport_error="transport setup failed";
        return result;
    }

    sockaddr_un address{};
    address.sun_family=AF_UNIX;

    std::memcpy(
        address.sun_path,
        socket_path_.c_str(),
        socket_path_.size()+1);

    const socklen_t address_length=
        static_cast<socklen_t>(
            offsetof(
                sockaddr_un,
                sun_path)+
            socket_path_.size()+1);

    if(connect(
           fd,
           reinterpret_cast<sockaddr*>(
               &address),
           address_length)!=0){
        CloseConnection(fd);

        result.transport_error=
            "connect failed";

        return result;
    }

#ifdef SO_PEERCRED
    ucred peer{};
    socklen_t peer_size=
        sizeof(peer);

    if(getsockopt(
           fd,
           SOL_SOCKET,
           SO_PEERCRED,
           &peer,
           &peer_size)!=0 ||
       peer.uid!=geteuid()){
        CloseConnection(fd);

        result.transport_error=
            "peer validation failed";

        return result;
    }
#endif
#endif

    std::string frame(
        4,
        '\0');

    const auto payload_size=
        static_cast<std::uint32_t>(
            body.size());

    frame[0]=
        static_cast<char>(
            payload_size>>24);

    frame[1]=
        static_cast<char>(
            payload_size>>16);

    frame[2]=
        static_cast<char>(
            payload_size>>8);

    frame[3]=
        static_cast<char>(
            payload_size);

    frame+=body;

    /*
     * Exactly one logical request is written.
     * There is deliberately no reconnect/replay path.
     */
    if(!WriteAll(
           fd,
           frame.data(),
           frame.size())){
        CloseConnection(fd);

        result.transport_error=
            "write failed";

        return result;
    }

    char header[4]{};

    if(!ReadAll(
           fd,
           header,
           sizeof(header))){
        CloseConnection(fd);

        result.transport_error=
            "truncated response";

        return result;
    }

    const std::uint32_t response_size=
        (static_cast<unsigned char>(
             header[0])<<24) |
        (static_cast<unsigned char>(
             header[1])<<16) |
        (static_cast<unsigned char>(
             header[2])<<8) |
        static_cast<unsigned char>(
            header[3]);

    if(response_size==0 ||
       response_size>MAX_RESPONSE){
        CloseConnection(fd);

        result.transport_error=
            "invalid response frame";

        return result;
    }

    std::string response(
        response_size,
        '\0');

    if(!ReadAll(
           fd,
           response.data(),
           response.size())){
        CloseConnection(fd);

        result.transport_error=
            "invalid response frame";

        return result;
    }

    CloseConnection(fd);

    ParseResponse(
        response,
        result.request_id,
        token,
        result);

    return result;
}

}
