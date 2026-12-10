#include "wallet/agent_safe_ipc.hpp"
#include "core/serialize.hpp"
#include <cctype>
#include "core/address.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <climits>
#include <cerrno>
#include <cstring>
#ifdef _WIN32
#include "wallet/agent_safe_win.hpp"
#else
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace q512 { namespace {
#ifdef _WIN32
#elif defined(__APPLE__)
bool ConfigureNoSigPipe(int fd){const int enabled=1;return setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&enabled,sizeof(enabled))==0;}
constexpr int Q512_MSG_NOSIGNAL=0;
#else
bool ConfigureNoSigPipe(int){return true;}
constexpr int Q512_MSG_NOSIGNAL=MSG_NOSIGNAL;
#endif
struct J { enum T {String,Number,Object,Array,Bool,Null} t; std::string s; std::vector<std::pair<std::string,J>> o; std::vector<J> a; };
struct P { const char* p; const char* e; void ws(){while(p<e&&(*p==' '||*p=='\n'||*p=='\r'||*p=='\t'))++p;} bool str(std::string& x){if(p==e||*p++!='"')return false;x.clear();while(p<e&&*p!='"'){if(*p=='\\'){++p;if(p==e||(*p!='"'&&*p!='\\'&&*p!='/'))return false;} if((unsigned char)*p<32)return false;x+=*p++;}return p<e&&*p++=='"';} bool v(J& x){ws();if(p==e)return false;if(*p=='"'){x.t=J::String;return str(x.s);}if(*p=='{'){x.t=J::Object;++p;ws();if(p<e&&*p=='}'){++p;return true;}while(true){std::string k; if(!str(k)){return false;}ws();if(p==e||*p++!=':')return false;J z;if(!v(z))return false;for(auto&q:x.o)if(q.first==k)return false;x.o.emplace_back(std::move(k),std::move(z));ws();if(p<e&&*p=='}'){++p;return true;}if(p==e||*p++!=',')return false;ws();}}if(*p=='['){x.t=J::Array;++p;ws();if(p<e&&*p==']'){++p;return true;}while(true){J z;if(!v(z))return false;x.a.push_back(std::move(z));ws();if(p<e&&*p==']'){++p;return true;}if(p==e||*p++!=',')return false;ws();}}if(*p>='0'&&*p<='9'){x.t=J::Number;const char*b=p;while(p<e&&*p>='0'&&*p<='9')++p;x.s.assign(b,p);return true;}if(e-p>=4&&std::memcmp(p,"true",4)==0){p+=4;x.t=J::Bool;x.s="true";return true;}if(e-p>=5&&std::memcmp(p,"false",5)==0){p+=5;x.t=J::Bool;x.s="false";return true;}if(e-p>=4&&std::memcmp(p,"null",4)==0){p+=4;x.t=J::Null;return true;}return false;} };
const J* F(const J&o,const char*n){for(const auto&x:o.o)if(x.first==n)return &x.second;return nullptr;}
bool U(const J&j,std::uint64_t&v){return j.t==J::Number&&!j.s.empty()&&std::from_chars(j.s.data(),j.s.data()+j.s.size(),v).ec==std::errc{};}
std::string Hex(const Bytes&b){static constexpr char d[]="0123456789abcdef";std::string x;x.reserve(b.size()*2);for(Byte v:b){x+=d[v>>4];x+=d[v&15];}return x;}
bool H(const std::string&s,Hash256& h){if(s.size()!=64)return false;auto d=[](char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;};for(size_t i=0;i<h.size();++i){int a=d(s[2*i]),b=d(s[2*i+1]);if(a<0||b<0)return false;h[i]=(Byte)((a<<4)|b);}return true;}
std::string X(const Hash256&h){return Hex(Bytes(h.begin(),h.end()));}
std::string E(const std::string&s){std::string x;for(char c:s){if(c=='"'||c=='\\')x+='\\';x+=c;}return x;}
std::string Reply(const std::string&id,bool ok,const std::string&body){return "{\"version\":1,\"id\":\""+E(id)+"\",\"ok\":"+(ok?"true,\"result\":":"false,\"error\":")+body+"}";}
const char* StableCode(const char* code,const char* message)
{
    const std::string c(code);(void)message;

    if(c=="invalid_request"||c=="malformed"||c=="frame")
        return "invalid_request";

    if(c=="schema_error"||c=="schema"||c=="INVALID_PARAMS")
        return "schema_error";

    if(c=="unsupported_version")
        return "unsupported_version";

    if(c=="unauthorized")
        return "unauthorized";

    if(c=="capability_denied"||c=="CAPABILITY_DENIED")
        return "capability_denied";

    if(c=="unknown_method"||c=="method"||c=="UNKNOWN_METHOD")
        return "unknown_method";

    if(c=="not_found")
        return "not_found";

    /* v1.0.3 cargo.read codes */
    if(c=="wallet_locked")return "wallet_locked";
    if(c=="no_cargo")return "no_cargo";
    if(c=="not_for_this_wallet")return "not_for_this_wallet";
    if(c=="malformed_payload")return "malformed_payload";
    if(c=="node_unavailable")return "node_unavailable";

    if(c=="invalid_state")
        return "invalid_state";

    if(c=="policy_denied")
        return "policy_denied";

    if(c=="expired")
        return "expired";

    if(c=="submission_failed")
        return "submission_failed";

    if(c=="submission_uncertain")
        return "submission_uncertain";

    if(c=="rotation_failed")
        return "rotation_failed";

    if(c=="internal_error"||c=="response_too_large"||c=="INTERNAL_ERROR")
        return "internal_error";

    return "internal_error";
}

std::string Err(const std::string&id,const char*c,const char*m){return Reply(id,false,"{\"code\":\""+std::string(StableCode(c,m))+"\",\"message\":\""+std::string(m)+"\"}");}
bool Exact(const J&j,std::initializer_list<const char*> names){if(j.t!=J::Object)return false; if(j.o.size()!=names.size())return false;for(auto n:names)if(!F(j,n))return false;return true;}
const char* State(ProposalStatus s){static constexpr const char* n[]={"prepared","authorized","submitting","submitted","submission_uncertain","cancelled","expired"};return n[(int)s];}
using Deadline=std::chrono::steady_clock::time_point;
#ifndef _WIN32
bool WaitFor(int fd,short events,const Deadline&deadline){while(true){const auto now=std::chrono::steady_clock::now();if(now>=deadline)return false;const auto remaining=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-now);const int timeout=static_cast<int>(std::min<std::int64_t>(std::max<std::int64_t>(1,remaining.count()),INT_MAX));pollfd descriptor{};descriptor.fd=fd;descriptor.events=events;const int result=poll(&descriptor,1,timeout);if(result<0&&errno==EINTR)continue;if(result<=0)return false;return (descriptor.revents&(events|POLLERR|POLLHUP|POLLNVAL))!=0;}}
bool ReadExact(int fd,char*data,std::size_t size,const Deadline&deadline){while(size){if(!WaitFor(fd,POLLIN,deadline))return false;const ssize_t count=recv(fd,data,size,MSG_DONTWAIT);if(count<0&&(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK))continue;if(count<=0)return false;data+=count;size-=static_cast<std::size_t>(count);}return true;}
bool WriteExact(int fd,const char*data,std::size_t size,const Deadline&deadline){if(!ConfigureNoSigPipe(fd))return false;while(size){if(!WaitFor(fd,POLLOUT,deadline))return false;const ssize_t count=send(fd,data,size,Q512_MSG_NOSIGNAL|MSG_DONTWAIT);if(count<0&&(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK))continue;if(count<=0)return false;data+=count;size-=static_cast<std::size_t>(count);}return true;}
#else
/* Overlapped pipe I/O bounded by a deadline; the stop event aborts waits. */
bool WaitIo(HANDLE pipe,OVERLAPPED&ov,HANDLE stop,const Deadline&deadline,DWORD&transferred){
    for(;;){
        const auto now=std::chrono::steady_clock::now();
        DWORD timeout=0;
        if(now<deadline)timeout=static_cast<DWORD>(std::min<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline-now).count()+1,0x7ffffffe));
        HANDLE events[2]={ov.hEvent,stop};
        const DWORD r=WaitForMultipleObjects(stop?2:1,events,FALSE,timeout);
        if(r==WAIT_OBJECT_0)return GetOverlappedResult(pipe,&ov,&transferred,FALSE)!=0;
        CancelIoEx(pipe,&ov);
        GetOverlappedResult(pipe,&ov,&transferred,TRUE);
        return false;
    }
}
bool PipeTransfer(HANDLE pipe,HANDLE stop,char*data,std::size_t size,bool write,const Deadline&deadline){
    HANDLE event=CreateEventW(nullptr,TRUE,FALSE,nullptr);if(!event)return false;
    bool ok=true;
    while(ok&&size){
        OVERLAPPED ov{};ov.hEvent=event;ResetEvent(event);
        const DWORD chunk=static_cast<DWORD>(std::min<std::size_t>(size,65536));
        DWORD n=0;
        const BOOL started=write?WriteFile(pipe,data,chunk,&n,&ov):ReadFile(pipe,data,chunk,&n,&ov);
        if(!started){if(GetLastError()!=ERROR_IO_PENDING){ok=false;break;}if(!WaitIo(pipe,ov,stop,deadline,n)){ok=false;break;}}
        else if(!GetOverlappedResult(pipe,&ov,&n,FALSE)){ok=false;break;}
        if(n==0){ok=false;break;}
        data+=n;size-=n;
    }
    CloseHandle(event);return ok;
}
/* Identify the connected client by impersonating it just long enough to read
   its token user SID. Anonymous-level clients have no token and are refused. */
bool PipeClientIsCurrentUser(HANDLE pipe){
    if(!ImpersonateNamedPipeClient(pipe))return false;
    HANDLE token=nullptr;
    const BOOL opened=OpenThreadToken(GetCurrentThread(),TOKEN_QUERY,TRUE,&token);
    if(!RevertToSelf())std::abort();  /* never keep running as the client */
    if(!opened)return false;
    const bool same=agent_win::TokenIsCurrentUser(token);
    CloseHandle(token);return same;
}
#endif
bool RequiredCapability(
    const std::string& method,
    WalletCapability& capability)
{
    if(method=="wallet.info"||
       method=="wallet.balance"||
       method=="wallet.history"||
       method=="tx.status"||
       method=="policy.get"||
       method=="audit.read"||
       method=="cargo.read"){
        capability=WalletCapability::Read;
        return true;
    }

    if(method=="tx.prepare"||
       method=="tx.cancel"){
        capability=WalletCapability::Prepare;
        return true;
    }

    if(method=="tx.authorize"){
        capability=WalletCapability::Authorize;
        return true;
    }

    if(method=="tx.submit"){
        capability=WalletCapability::Submit;
        return true;
    }

    if(method=="policy.update"||
       method=="session.revoke"||
       method=="session.rotate"){
        capability=WalletCapability::Admin;
        return true;
    }

    return false;
}

}
AgentSafeIpcServer::AgentSafeIpcServer(AgentSafeWalletAdapter&a,Network n,const ChainParams&p,OutputProvider o,Submitter s,Rotator rotate,AgentSafeIpcTransportLimits limits):adapter_(a),network_(n),params_(p),outputs_(std::move(o)),submitter_(std::move(s)),rotator_(std::move(rotate)),transport_limits_(limits){}
AgentSafeIpcServer::~AgentSafeIpcServer(){Stop();}
bool AgentSafeIpcServer::PeerAllowedForTest(std::uint32_t peer,std::uint32_t self){return peer==self;}
bool AgentSafeIpcServer::ValidEndpoint(const std::string&endpoint){
#ifdef _WIN32
    static const std::string prefix="\\\\.\\pipe\\";
    if(endpoint.size()<=prefix.size()||endpoint.size()>200||endpoint.compare(0,prefix.size(),prefix)!=0)return false;
    for(std::size_t i=prefix.size();i<endpoint.size();++i){const char c=endpoint[i];if(!(std::isalnum(static_cast<unsigned char>(c))||c=='-'||c=='_'||c=='.'))return false;}
    return true;
#else
    return !endpoint.empty()&&endpoint.find('\0')==std::string::npos&&endpoint.size()<sizeof(sockaddr_un::sun_path);
#endif
}
bool AgentSafeIpcServer::Frame(const std::string&payload,std::string&out){if(payload.empty()||payload.size()>MAX_RESPONSE)return false;out.resize(4);const auto n=(std::uint32_t)payload.size();out[0]=n>>24;out[1]=n>>16;out[2]=n>>8;out[3]=n;out+=payload;return true;}
bool AgentSafeIpcServer::Unframe(const std::string&in,std::string&out){if(in.size()<4)return false;const std::uint32_t n=((unsigned char)in[0]<<24)|((unsigned char)in[1]<<16)|((unsigned char)in[2]<<8)|(unsigned char)in[3];if(!n||n>MAX_REQUEST||in.size()!=4+n)return false;out.assign(in.data()+4,n);return true;}
#ifndef _WIN32
bool AgentSafeIpcServer::Start(const std::string&path,std::string&error){if(path.empty()||path.size()>=sizeof(sockaddr_un::sun_path)){error="unsafe socket path";return false;}const auto slash=path.find_last_of('/');std::string parent=slash==std::string::npos?".":(slash==0?"/":path.substr(0,slash));struct stat ds{};if(lstat(parent.c_str(),&ds)||!S_ISDIR(ds.st_mode)||ds.st_uid!=geteuid()||(ds.st_mode&S_IWOTH)){error="unsafe socket parent";return false;}struct stat st{};if(lstat(path.c_str(),&st)==0){if(!S_ISSOCK(st.st_mode)||st.st_uid!=geteuid()){error="unsafe existing socket path";return false;}if(unlink(path.c_str())){error="stale socket removal failed";return false;}}else if(errno!=ENOENT){error="socket path check failed";return false;}const int listener=socket(AF_UNIX,SOCK_STREAM,0);if(listener<0){error="socket failed";return false;}sockaddr_un a{};a.sun_family=AF_UNIX;std::strncpy(a.sun_path,path.c_str(),sizeof(a.sun_path)-1);if(bind(listener,(sockaddr*)&a,sizeof(a))||chmod(path.c_str(),0600)||listen(listener,8)){close(listener);struct stat failed{};if(lstat(path.c_str(),&failed)==0&&S_ISSOCK(failed.st_mode)&&failed.st_uid==geteuid())unlink(path.c_str());error="socket bind failed";return false;}{std::lock_guard lock(transport_mutex_);listen_fd_=listener;active_client_fd_=-1;stopping_=false;path_=path;}return true;}
void AgentSafeIpcServer::Stop(){std::string path;{std::lock_guard lock(transport_mutex_);stopping_=true;if(listen_fd_>=0){shutdown(listen_fd_,SHUT_RDWR);close(listen_fd_);listen_fd_=-1;}if(active_client_fd_>=0)shutdown(active_client_fd_,SHUT_RDWR);path.swap(path_);}if(!path.empty()){struct stat s{};if(lstat(path.c_str(),&s)==0&&S_ISSOCK(s.st_mode)&&s.st_uid==geteuid())unlink(path.c_str());}}
#else
bool AgentSafeIpcServer::Start(const std::string&path,std::string&error){
    if(!ValidEndpoint(path)){error="unsafe pipe name";return false;}
    const std::wstring name=agent_win::Wide(path);
    agent_win::OwnerOnlySecurity security;
    if(name.empty()||!security.Ok()){error="pipe security setup failed";return false;}
    std::lock_guard lock(transport_mutex_);
    if(pipe_){error="server already started";return false;}
    /* FILE_FLAG_FIRST_PIPE_INSTANCE: fail if anyone already owns this name
       (the Unix equivalent of refusing an unsafe existing socket path). */
    HANDLE pipe=CreateNamedPipeW(name.c_str(),PIPE_ACCESS_DUPLEX|FILE_FLAG_FIRST_PIPE_INSTANCE|FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,
        static_cast<DWORD>(std::max(65536,transport_limits_.response_socket_buffer_bytes)),65536,0,security.Attributes());
    if(pipe==INVALID_HANDLE_VALUE){error=GetLastError()==ERROR_ACCESS_DENIED?"pipe name already in use":"pipe create failed";return false;}
    if(!agent_win::HandleIsPrivate(pipe,SE_KERNEL_OBJECT)){CloseHandle(pipe);error="pipe security check failed";return false;}
    HANDLE stop=CreateEventW(nullptr,TRUE,FALSE,nullptr),connect=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(!stop||!connect){if(stop)CloseHandle(stop);if(connect)CloseHandle(connect);CloseHandle(pipe);error="event create failed";return false;}
    pipe_=pipe;stop_event_=stop;connect_event_=connect;
    connect_overlapped_=std::shared_ptr<void>(new OVERLAPPED{},[](void*p){delete static_cast<OVERLAPPED*>(p);});
    connect_pending_=false;active_client_fd_=-1;stopping_=false;path_=path;listen_fd_=0;
    return true;
}
void AgentSafeIpcServer::Stop(){
    std::lock_guard lock(transport_mutex_);
    stopping_=true;
    if(stop_event_)SetEvent(static_cast<HANDLE>(stop_event_));
    if(pipe_&&!serving_){
        if(connect_pending_){CancelIoEx(static_cast<HANDLE>(pipe_),static_cast<OVERLAPPED*>(connect_overlapped_.get()));DWORD n=0;GetOverlappedResult(static_cast<HANDLE>(pipe_),static_cast<OVERLAPPED*>(connect_overlapped_.get()),&n,TRUE);connect_pending_=false;}
        CloseHandle(static_cast<HANDLE>(pipe_));pipe_=nullptr;
        CloseHandle(static_cast<HANDLE>(stop_event_));stop_event_=nullptr;
        CloseHandle(static_cast<HANDLE>(connect_event_));connect_event_=nullptr;
        connect_overlapped_.reset();listen_fd_=-1;path_.clear();
    }
}
#endif
std::size_t AgentSafeIpcServer::GetActiveClientCount()const{std::lock_guard lock(transport_mutex_);return active_client_fd_>=0?1:0;}
std::string AgentSafeIpcServer::HandlePayload(const std::string&r){auto x=Dispatch(r);return x.size()<=MAX_RESPONSE?x:Err("","response_too_large","response exceeds limit");}
std::string AgentSafeIpcServer::Dispatch(const std::string&r){P p{r.data(),r.data()+r.size()};J q;if(!p.v(q)){return Err("","malformed","invalid request");}p.ws();if(p.p!=p.e||!Exact(q,{"version","id","method","token","params"}))return Err("","schema","invalid envelope");const J*v=F(q,"version"),*id=F(q,"id"),*m=F(q,"method"),*t=F(q,"token"),*z=F(q,"params");std::uint64_t ver;

if(!v||
   !U(*v,ver)||
   !id||id->t!=J::String||
   !m||m->t!=J::String||
   !t||t->t!=J::String||
   !z||z->t!=J::Object||
   id->s.size()>128||
   m->s.size()>64||
   t->s.size()>256)
    return Err(
        id&&id->t==J::String?id->s:"",
        "schema_error",
        "invalid envelope");

if(ver!=1)
    return Err(
        id->s,
        "unsupported_version",
        "unsupported IPC version");

const std::string& token=t->s;

WalletCapability required{};

if(!RequiredCapability(m->s,required))
    return Err(
        id->s,
        "unknown_method",
        "unknown method");

const auto access=
    adapter_.CheckAccess(token,required);

if(access==AdapterLookupResult::Unauthorized)
    return Err(
        id->s,
        "unauthorized",
        "request denied");

if(access==AdapterLookupResult::CapabilityDenied)
    return Err(
        id->s,
        "capability_denied",
        "capability denied");

if(access!=AdapterLookupResult::Ok)
    return Err(
        id->s,
        "internal_error",
        "request failed");

if(m->s=="cargo.read"){
        /* v1.0.3: decrypt cargo sent to this wallet. The plaintext is untrusted
           data; it is returned as bytes, never interpreted. */
        const J* txid_j=F(*z,"txid"); const J* bh_j=F(*z,"blockhash"); const J* h_j=F(*z,"height"); const J* tx_j=F(*z,"tx");
        for (const auto& kv : z->o) {
            if (kv.first != "txid" && kv.first != "blockhash" && kv.first != "height" && kv.first != "tx")
                return Err(id->s,"schema","unexpected params");
        }
        const bool have_tx = tx_j != nullptr;
        if (have_tx) {
            if (txid_j || bh_j || h_j || tx_j->t != J::String) return Err(id->s,"schema","tx cannot be combined with txid/blockhash/height");
        } else {
            if (!txid_j || txid_j->t != J::String || txid_j->s.size() != 64 || ((bh_j != nullptr) == (h_j != nullptr)))
                return Err(id->s,"schema","expected txid plus blockhash or height, or tx");
            if (bh_j && (bh_j->t != J::String || bh_j->s.size() != 64)) return Err(id->s,"schema","invalid blockhash");
        }
        AgentSafeIpcServer::CargoLookup lookup;
        if (have_tx) lookup.tx_hex = tx_j->s;
        else {
            lookup.txid = txid_j->s;
            for (auto& c : lookup.txid) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (bh_j) lookup.blockhash = bh_j->s;
            if (h_j) { if (!U(*h_j, lookup.height)) return Err(id->s,"schema","invalid height"); lookup.have_height = true; }
        }
        Transaction transaction;
        std::string fetch_error;
        if (have_tx) {
            Bytes raw;
            if (lookup.tx_hex.empty() || lookup.tx_hex.size() % 2 != 0) return Err(id->s,"malformed_payload","invalid tx hex");
            for (std::size_t i = 0; i < lookup.tx_hex.size(); i += 2) {
                unsigned v = 0;
                for (int n = 0; n < 2; ++n) {
                    const char c = lookup.tx_hex[i + n]; v <<= 4;
                    if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
                    else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
                    else return Err(id->s,"malformed_payload","invalid tx hex");
                }
                raw.push_back((Byte)v);
            }
            std::size_t raw_offset = 0; if (!DeserializeTransaction(raw, raw_offset, transaction) || raw_offset != raw.size() || SerializeTransaction(transaction) != raw) return Err(id->s,"malformed_payload","invalid transaction");
        } else {
            if (!cargo_fetcher_) return Err(id->s,"node_unavailable","node lookup unavailable");
            if (!cargo_fetcher_(lookup, transaction, fetch_error)) return Err(id->s,"not_found","transaction not found");
            const TxId got = TransactionId(transaction);
            if (Hex(Bytes(got.begin(), got.end())) != lookup.txid) return Err(id->s,"not_found","transaction not found");
        }
        CargoReadResult result;
        const CargoReadStatus status = adapter_.ReadCargo(token, transaction, result);
        if (status != CargoReadStatus::Ok) return Err(id->s, CargoReadStatusCode(status), CargoReadStatusCode(status));
        std::string body = "{\"txid\":\"" + Hex(Bytes(result.txid.begin(), result.txid.end())) +
            "\",\"size\":" + std::to_string(result.size) +
            ",\"format\":" + std::to_string(result.format) +
            ",\"plaintext_hex\":\"" + Hex(result.plaintext) + "\"" +
            ",\"utf8\":" + (result.utf8 ? "true" : "false");
        if (result.utf8) {
            std::string text; 
            for (Byte b : result.plaintext) {
                const char c = static_cast<char>(b);
                if (c == '"' || c == '\\') { text += '\\'; text += c; }
                else if (c == '\n') text += "\\n";
                else if (c == '\r') text += "\\r";
                else if (c == '\t') text += "\\t";
                else text += c;
            }
            body += ",\"utf8_text\":\"" + text + "\"";
        }
        body += ",\"untrusted\":true}";
        return Reply(id->s, true, body);
    }
    
auto needOutputs=[&](std::vector<WalletOutput>&o){return outputs_&&outputs_(o);};if(m->s=="wallet.info"||m->s=="wallet.balance"||m->s=="wallet.history"){if(!Exact(*z,{}))return Err(id->s,"schema","unexpected params");std::vector<WalletOutput>o;AgentSafeWalletInfo i;if(!needOutputs(o))return Err(id->s,"internal_error","wallet outputs unavailable");if(!adapter_.ReadInfo(token,network_,o,i))return Err(id->s,"unauthorized","request denied");if(m->s=="wallet.balance")return Reply(id->s,true,"{\"confirmed\":"+std::to_string(i.balance.confirmed)+",\"spendable\":"+std::to_string(i.balance.spendable)+"}");if(m->s=="wallet.history")return Reply(id->s,true,"{\"count\":"+std::to_string(i.history.size())+"}");return Reply(id->s,true,"{\"address\":\""+E(i.address)+"\",\"ownership_commitment\":\""+Hex(i.ownership_commitment)+"\"}");}
if(m->s=="tx.prepare"){
    const bool absolute=Exact(*z,{"recipient","amount","fee","ttl"});
    const bool tier=Exact(*z,{"recipient","amount","fee_priority","ttl"});
    const bool custom=Exact(*z,{"recipient","amount","fee_priority","fee_rate","ttl"});
    if(!absolute&&!tier&&!custom)return Err(id->s,"schema","invalid params");
    const J*rr=F(*z,"recipient"),*aa=F(*z,"amount"),*tt=F(*z,"ttl");
    std::uint64_t a,ttl;Hash256 owner{};
    if(!rr||rr->t!=J::String||!aa||!U(*aa,a)||!tt||!U(*tt,ttl)||a>MAX_MONEY||ttl<1||ttl>86400||!DecodeAddress(rr->s,network_,owner))return Err(id->s,"schema","invalid params");
    Bytes recipient(owner.begin(),owner.end());std::vector<WalletOutput>o;ManagedProposal mp;if(!needOutputs(o))return Err(id->s,"internal_error","wallet outputs unavailable");
    if(absolute){std::uint64_t f;const J*ff=F(*z,"fee");if(!ff||!U(*ff,f)||f>MAX_MONEY)return Err(id->s,"schema","invalid params");if(!adapter_.Prepare(token,o,recipient,(Amount)a,f,ttl,mp))return Err(id->s,"policy_denied","prepare denied");return Reply(id->s,true,"{\"proposal_id\":\""+X(mp.proposal.id)+"\",\"status\":\"prepared\"}");}
    const J*pp=F(*z,"fee_priority");if(!pp||pp->t!=J::String)return Err(id->s,"schema","invalid params");WalletFeePolicy policy;
    if(pp->s=="slow"&&!custom)policy=WalletFeePolicy::Slow();else if(pp->s=="standard"&&!custom)policy=WalletFeePolicy::Standard();else if(pp->s=="fast"&&!custom)policy=WalletFeePolicy::Fast();else if(pp->s=="custom"&&custom){std::uint64_t rate;const J*fr=F(*z,"fee_rate");if(!fr||!U(*fr,rate)||rate==0) return Err(id->s,"schema","invalid params");policy=WalletFeePolicy::Custom(rate);}else return Err(id->s,"schema","invalid params");
    if(!adapter_.Prepare(token,o,recipient,(Amount)a,policy,ttl,mp))return Err(id->s,"policy_denied","prepare denied");
    return Reply(id->s,true,"{\"proposal_id\":\""+X(mp.proposal.id)+"\",\"status\":\"prepared\",\"fee\":"+std::to_string(mp.proposal.fee)+",\"fee_rate\":"+std::to_string(mp.proposal.fee_rate)+",\"serialized_size\":"+std::to_string(mp.proposal.serialized_size)+"}");
}
auto proposal=[&](bool password,bool submit){
    Hash256 h{};
    const J*x=F(*z,"proposal_id");

    if((password&&!Exact(*z,{"proposal_id","password"}))||
       (!password&&!Exact(*z,{"proposal_id"}))||
       !x||
       x->t!=J::String||
       !H(x->s,h))
        return Err(
            id->s,
            "schema_error",
            "invalid params");

    const WalletCapability capability=
        password
            ?WalletCapability::Authorize
            :(submit
                ?WalletCapability::Submit
                :WalletCapability::Prepare);

    ManagedProposal before;

    const auto lookup=
        adapter_.InspectProposal(
            token,
            capability,
            h,
            before);

    if(lookup==AdapterLookupResult::Unauthorized)
        return Err(
            id->s,
            "unauthorized",
            "request denied");

    if(lookup==AdapterLookupResult::CapabilityDenied)
        return Err(
            id->s,
            "capability_denied",
            "capability denied");

    if(lookup==AdapterLookupResult::NotFound)
        return Err(
            id->s,
            "not_found",
            "proposal not found");

    if(lookup!=AdapterLookupResult::Ok)
        return Err(
            id->s,
            "internal_error",
            "proposal lookup failed");

    if(before.status==ProposalStatus::Expired)
        return Err(
            id->s,
            "expired",
            "proposal expired");

    if(password){
        if(before.status!=ProposalStatus::Prepared)
            return Err(
                id->s,
                "invalid_state",
                "proposal is not prepared");

        const J*pw=F(*z,"password");

        if(!pw||
           pw->t!=J::String||
           pw->s.size()>1024)
            return Err(
                id->s,
                "schema_error",
                "invalid params");

        Transaction tx;
        std::string temp=pw->s;

        const bool ok=
            adapter_.Authorize(
                token,
                h,
                temp,
                tx,
                params_);

        std::fill(
            temp.begin(),
            temp.end(),
            '\0');

        if(!ok)
            return Err(
                id->s,
                "unauthorized",
                "authorization failed");

        return Reply(
            id->s,
            true,
            "{\"proposal_id\":\""+
            X(h)+
            "\",\"txid\":\""+
            X(TransactionId(tx))+
            "\"}");
    }

    if(submit){
        if(before.status==ProposalStatus::SubmissionUncertain)
            return Err(
                id->s,
                "submission_uncertain",
                "submission outcome is uncertain");

        if(before.status!=ProposalStatus::Authorized)
            return Err(
                id->s,
                "invalid_state",
                "proposal is not authorized");

        if(adapter_.Submit(token,h,submitter_))
            return Reply(
                id->s,
                true,
                "{\"proposal_id\":\""+
                X(h)+
                "\",\"status\":\"submitted\"}");

        ManagedProposal after;

        const auto post=
            adapter_.InspectProposal(
                token,
                WalletCapability::Submit,
                h,
                after);

        if(post==AdapterLookupResult::Ok &&
           after.status==ProposalStatus::SubmissionUncertain)
            return Err(
                id->s,
                "submission_uncertain",
                "submission outcome is uncertain");

        return Err(
            id->s,
            "submission_failed",
            "submission failed");
    }

    if(before.status!=ProposalStatus::Prepared &&
       before.status!=ProposalStatus::Authorized &&
       before.status!=ProposalStatus::Cancelled)
        return Err(
            id->s,
            "invalid_state",
            "proposal cannot be cancelled");

    return adapter_.Cancel(token,h)
        ?Reply(
            id->s,
            true,
            "{\"status\":\"cancelled\"}")
        :Err(
            id->s,
            "internal_error",
            "cancellation failed");
};

if(m->s=="tx.authorize")return proposal(true,false);
if(m->s=="tx.submit")return proposal(false,true);
if(m->s=="tx.cancel")return proposal(false,false);

if(m->s=="tx.status"){
    if(!Exact(*z,{"proposal_id"}))
        return Err(
            id->s,
            "schema_error",
            "invalid params");

    Hash256 h{};
    const J*x=F(*z,"proposal_id");

    if(!x||
       x->t!=J::String||
       !H(x->s,h))
        return Err(
            id->s,
            "schema_error",
            "invalid params");

    ManagedProposal mp;

    const auto lookup=
        adapter_.InspectProposal(
            token,
            WalletCapability::Read,
            h,
            mp);

    if(lookup==AdapterLookupResult::NotFound)
        return Err(
            id->s,
            "not_found",
            "proposal not found");

    if(lookup==AdapterLookupResult::Unauthorized)
        return Err(
            id->s,
            "unauthorized",
            "request denied");

    if(lookup==AdapterLookupResult::CapabilityDenied)
        return Err(
            id->s,
            "capability_denied",
            "capability denied");

    if(lookup!=AdapterLookupResult::Ok)
        return Err(
            id->s,
            "internal_error",
            "status lookup failed");

    return Reply(
        id->s,
        true,
        "{\"status\":\""+
        std::string(State(mp.status))+
        "\"}");
}

if(m->s=="policy.get"){
    if(!Exact(*z,{}))
        return Err(id->s,"schema","unexpected params");

    SpendingPolicy policy;
    if(!adapter_.ReadPolicy(token,policy))
        return Err(id->s,"internal_error","policy read failed");

    std::string recipients="[";
    bool first=true;
    for(const auto& recipient:policy.allowed_recipients){
        if(!first)recipients+=",";
        first=false;
        recipients+="\""+Hex(recipient)+"\"";
    }
    recipients+="]";

    return Reply(id->s,true,
        "{\"maximum_amount\":"+std::to_string(policy.maximum_amount)+
        ",\"maximum_fee\":"+std::to_string(policy.maximum_fee)+
        ",\"allowed_recipients\":"+recipients+"}");
}

if(m->s=="policy.update"){
    if(!Exact(*z,{"maximum_amount","maximum_fee","allowed_recipients"}))
        return Err(id->s,"schema","invalid params");

    const J*ma=F(*z,"maximum_amount");
    const J*mf=F(*z,"maximum_fee");
    const J*ar=F(*z,"allowed_recipients");

    std::uint64_t maximum_amount=0;
    std::uint64_t maximum_fee=0;

    if(!ma||!mf||!ar||
       !U(*ma,maximum_amount)||
       !U(*mf,maximum_fee)||
       maximum_amount==0||
       maximum_amount>static_cast<std::uint64_t>(MAX_MONEY)||
       maximum_fee>static_cast<std::uint64_t>(MAX_MONEY)||
       ar->t!=J::Array||
       ar->a.size()>128)
        return Err(id->s,"schema","invalid policy");

    SpendingPolicy policy;
    policy.maximum_amount=static_cast<Amount>(maximum_amount);
    policy.maximum_fee=maximum_fee;

    for(const auto& item:ar->a){
        if(item.t!=J::String)
            return Err(id->s,"schema","invalid recipient");

        Hash256 recipient{};
        if(!H(item.s,recipient))
            return Err(id->s,"schema","invalid recipient");

        policy.allowed_recipients.insert(
            Bytes(recipient.begin(),recipient.end()));
    }

    if(!adapter_.UpdatePolicy(token,policy))
        return Err(id->s,"policy_denied","policy update denied");

    return Reply(id->s,true,"{\"status\":\"updated\"}");
}

if(m->s=="audit.read"){
    if(!Exact(*z,{"limit"}))
        return Err(id->s,"schema","invalid params");

    const J*limit_value=F(*z,"limit");
    std::uint64_t limit=0;

    if(!limit_value||
       !U(*limit_value,limit)||
       limit==0||
       limit>100)
        return Err(id->s,"schema","invalid limit");

    std::vector<WalletAuditEvent> events;
    if(!adapter_.ReadAudit(
            token,
            static_cast<std::size_t>(limit),
            events))
        return Err(id->s,"internal_error","audit read failed");

    std::string body="{\"events\":[";
    bool first=true;

    for(const auto& event:events){
        if(!first)body+=",";
        first=false;

        body+="{\"id\":"+std::to_string(event.id)+
              ",\"timestamp\":"+std::to_string(event.timestamp)+
              ",\"action\":\""+E(event.action)+"\""+
              ",\"success\":"+(event.success?"true":"false")+
              ",\"proposal_id\":\""+X(event.proposal_id)+"\"}";
    }

    body+="]}";

    return Reply(id->s,true,body);
}

if(m->s=="session.revoke"){
    if(!Exact(*z,{"token"}))return Err(id->s,"INVALID_PARAMS","invalid params");
    const J* target=F(*z,"token");
    if(!target||target->t!=J::String||target->s.size()!=64)return Err(id->s,"INVALID_PARAMS","invalid token");
    if(!adapter_.RevokeSession(token,target->s))return Err(id->s,"CAPABILITY_DENIED","revocation denied");
    return Reply(id->s,true,"{\"status\":\"revoked\"}");
}
if(m->s=="session.rotate"){
    if(!Exact(*z,{"name"}))return Err(id->s,"INVALID_PARAMS","invalid params");
    const J* name=F(*z,"name");
    if(!name||name->t!=J::String||(name->s!="read"&&name->s!="prepare"&&name->s!="authorize"&&name->s!="submit"&&name->s!="admin"))return Err(id->s,"INVALID_PARAMS","invalid token name");
    if(!rotator_)return Err(id->s,"internal_error","rotation unavailable");
    if(!rotator_(name->s))return Err(id->s,"rotation_failed","rotation failed");
    return Reply(id->s,true,"{\"status\":\"rotated\"}");
}
return Err(id->s,"UNKNOWN_METHOD","unknown method");
}
#ifndef _WIN32
bool AgentSafeIpcServer::ServeOne(std::string&error){
int listener=-1;{std::lock_guard lock(transport_mutex_);listener=listen_fd_;if(listener<0){error="server not started";return false;}}
pollfd ready{};ready.fd=listener;ready.events=POLLIN;
int polled;do{polled=poll(&ready,1,250);}while(polled<0&&errno==EINTR);
if(polled==0)return true;
if(polled<0){std::lock_guard lock(transport_mutex_);if(stopping_)return true;error="poll failed";return false;}
int c;do{c=accept(listener,nullptr,nullptr);}while(c<0&&errno==EINTR);
if(c<0){std::lock_guard lock(transport_mutex_);if(stopping_)return true;error="accept failed";return false;}
{std::lock_guard lock(transport_mutex_);if(stopping_||active_client_fd_>=0){close(c);return stopping_;}active_client_fd_=c;}
const auto close_client=[&](){std::lock_guard lock(transport_mutex_);if(active_client_fd_==c)active_client_fd_=-1;close(c);};
if(transport_limits_.response_socket_buffer_bytes>0&&setsockopt(c,SOL_SOCKET,SO_SNDBUF,&transport_limits_.response_socket_buffer_bytes,sizeof(transport_limits_.response_socket_buffer_bytes))!=0){close_client();error="socket configuration failed";return false;}
#ifdef SO_PEERCRED
ucred cred{};socklen_t n=sizeof(cred);if(getsockopt(c,SOL_SOCKET,SO_PEERCRED,&cred,&n)||!PeerAllowedForTest(cred.uid,geteuid())){close_client();error="peer denied";return false;}
#endif
const auto request_deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(transport_limits_.request_timeout_milliseconds);
char header[4]{};if(!ReadExact(c,header,sizeof(header),request_deadline)){close_client();return true;}
const std::uint32_t length=(static_cast<unsigned char>(header[0])<<24)|(static_cast<unsigned char>(header[1])<<16)|(static_cast<unsigned char>(header[2])<<8)|static_cast<unsigned char>(header[3]);
std::string payload;
if(length==0||length>MAX_REQUEST){payload=Err("","frame","invalid frame");}
else{payload.resize(length);if(!ReadExact(c,payload.data(),payload.size(),request_deadline)){close_client();return true;}}
std::string frame;if(!Frame(HandlePayload(payload),frame)){close_client();error="response framing failed";return false;}
const auto response_deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(transport_limits_.response_timeout_milliseconds);
WriteExact(c,frame.data(),frame.size(),response_deadline);close_client();return true;}
#else
bool AgentSafeIpcServer::ServeOne(std::string&error){
HANDLE pipe=nullptr,stop=nullptr,connect=nullptr;OVERLAPPED*ov=nullptr;
{std::lock_guard lock(transport_mutex_);if(!pipe_){error="server not started";return false;}if(stopping_)return true;serving_=true;pipe=static_cast<HANDLE>(pipe_);stop=static_cast<HANDLE>(stop_event_);connect=static_cast<HANDLE>(connect_event_);ov=static_cast<OVERLAPPED*>(connect_overlapped_.get());}
struct Finish{AgentSafeIpcServer&s;~Finish(){bool stop_now=false;{std::lock_guard lock(s.transport_mutex_);s.serving_=false;stop_now=s.stopping_;}if(stop_now)s.Stop();}}finish{*this};
bool connected=false;
if(!connect_pending_){
    *ov=OVERLAPPED{};ov->hEvent=connect;ResetEvent(connect);
    if(ConnectNamedPipe(pipe,ov))connected=true;
    else{const DWORD e=GetLastError();if(e==ERROR_PIPE_CONNECTED)connected=true;else if(e==ERROR_IO_PENDING)connect_pending_=true;else{DisconnectNamedPipe(pipe);std::lock_guard lock(transport_mutex_);if(stopping_)return true;error="pipe connect failed";return false;}}
}
if(!connected){
    HANDLE events[2]={connect,stop};
    const DWORD r=WaitForMultipleObjects(2,events,FALSE,250);
    if(r==WAIT_TIMEOUT)return true;
    if(r!=WAIT_OBJECT_0)return true;  /* stop requested; Finish closes the pipe */
    DWORD n=0;connect_pending_=false;
    if(!GetOverlappedResult(pipe,ov,&n,FALSE)&&GetLastError()!=ERROR_PIPE_CONNECTED){DisconnectNamedPipe(pipe);return true;}
}
connect_pending_=false;
{std::lock_guard lock(transport_mutex_);active_client_fd_=1;}
const auto close_client=[&](){DisconnectNamedPipe(pipe);std::lock_guard lock(transport_mutex_);active_client_fd_=-1;};
const auto request_deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(transport_limits_.request_timeout_milliseconds);
char header[4]{};if(!PipeTransfer(pipe,stop,header,sizeof(header),false,request_deadline)){close_client();return true;}
if(!PipeClientIsCurrentUser(pipe)){close_client();error="peer denied";return false;}
const std::uint32_t length=(static_cast<unsigned char>(header[0])<<24)|(static_cast<unsigned char>(header[1])<<16)|(static_cast<unsigned char>(header[2])<<8)|static_cast<unsigned char>(header[3]);
std::string payload;
if(length==0||length>MAX_REQUEST){payload=Err("","frame","invalid frame");}
else{payload.resize(length);if(!PipeTransfer(pipe,stop,payload.data(),payload.size(),false,request_deadline)){close_client();return true;}}
std::string frame;if(!Frame(HandlePayload(payload),frame)){close_client();error="response framing failed";return false;}
const auto response_deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(transport_limits_.response_timeout_milliseconds);
if(PipeTransfer(pipe,stop,frame.data(),frame.size(),true,response_deadline)){
    /* DisconnectNamedPipe drops unread data, so wait (bounded) for the
       client to finish reading and close its end. */
    char sink[64];while(PipeTransfer(pipe,stop,sink,1,false,response_deadline)){}
}
close_client();return true;}
#endif
}
