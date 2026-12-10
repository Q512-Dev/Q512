#include "wallet/agent_safe_adapter.hpp"
#include "crypto/hash.hpp"
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
namespace q512 { namespace {
constexpr std::size_t MAX_SESSIONS=32,MAX_AUDIT=1000;constexpr std::uint64_t MIN_TTL=1,MAX_TTL=86400;
std::string Hex(const Hash256& h){std::ostringstream o;o<<std::hex<<std::setfill('0');for(Byte b:h)o<<std::setw(2)<<(unsigned)b;return o.str();}
bool Unhex(const std::string&s,Hash256&h){if(s.size()!=64)return false;for(size_t i=0;i<32;++i){auto d=[](char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};int a=d(s[i*2]),b=d(s[i*2+1]);if(a<0||b<0)return false;h[i]=(Byte)((a<<4)|b);}return true;}
}
AgentSafeWalletAdapter::AgentSafeWalletAdapter(AgentSafeWalletService&s,std::string path,Clock clock,std::string state_path,Network network,StateWriteHook state_write_hook):service_(s),audit_path_(std::move(path)),clock_(std::move(clock)),state_path_(std::move(state_path)),network_(network),state_write_hook_(std::move(state_write_hook)){LoadAudit();state_ready_=LoadState();}
bool AgentSafeWalletAdapter::CreateSession(AdapterCapabilities caps,std::uint64_t ttl,std::string& token){std::lock_guard l(mutex_);if(ttl<MIN_TTL||ttl>MAX_TTL)return false;Expire();if(sessions_.size()>=MAX_SESSIONS)return false;Bytes raw(32);if(RAND_bytes(raw.data(),raw.size())!=1)return false;static constexpr char d[]="0123456789abcdef";token.clear();for(Byte b:raw){token+=d[b>>4];token+=d[b&15];}sessions_.push_back({Hash256Bytes(raw),caps,clock_()+ttl});Audit("authentication",true);return true;}
bool AgentSafeWalletAdapter::BootstrapSession(const std::string&token,AdapterCapabilities caps,std::uint64_t ttl){std::lock_guard l(mutex_);if(ttl<MIN_TTL||ttl>MAX_TTL||token.size()!=64)return false;Bytes raw;raw.reserve(32);for(size_t i=0;i<64;i+=2){auto d=[](char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};int a=d(token[i]),b=d(token[i+1]);if(a<0||b<0)return false;raw.push_back((Byte)((a<<4)|b));}Expire();if(sessions_.size()>=MAX_SESSIONS)return false;const auto hash=Hash256Bytes(raw);for(const auto&s:sessions_)if(CRYPTO_memcmp(hash.data(),s.token_hash.data(),hash.size())==0)return false;sessions_.push_back({hash,caps,clock_()+ttl});Audit("bootstrap",true);return true;}
bool AgentSafeWalletAdapter::RevokeSession(const std::string&admin,const std::string&token){std::lock_guard l(mutex_);Expire();if(!Authenticate(admin,WalletCapability::Admin)||token.size()!=64)return false;Bytes raw;raw.reserve(32);for(size_t i=0;i<64;i+=2){auto d=[](char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};int a=d(token[i]),b=d(token[i+1]);if(a<0||b<0)return false;raw.push_back((Byte)((a<<4)|b));}const auto hash=Hash256Bytes(raw);const auto old=sessions_.size();sessions_.erase(std::remove_if(sessions_.begin(),sessions_.end(),[&](const auto&s){return CRYPTO_memcmp(hash.data(),s.token_hash.data(),hash.size())==0;}),sessions_.end());Audit("session-revoke",old!=sessions_.size());return true;}
bool AgentSafeWalletAdapter::AuthorizeAdmin(const std::string&token){std::lock_guard l(mutex_);Expire();return Authenticate(token,WalletCapability::Admin);}
AdapterLookupResult AgentSafeWalletAdapter::AuthenticateResult(
    const std::string&t,
    WalletCapability cap)
{
    if(t.size()!=64){
        Audit("authentication",false);
        return AdapterLookupResult::Unauthorized;
    }

    Bytes raw;
    raw.reserve(32);

    for(size_t i=0;i<64;i+=2){
        auto d=[](char c){
            return c>='0'&&c<='9'?c-'0':
                   c>='a'&&c<='f'?c-'a'+10:-1;
        };

        int a=d(t[i]),b=d(t[i+1]);

        if(a<0||b<0){
            Audit("authentication",false);
            return AdapterLookupResult::Unauthorized;
        }

        raw.push_back((Byte)((a<<4)|b));
    }

    const auto hash=Hash256Bytes(raw);

    for(const auto&s:sessions_){
        if(CRYPTO_memcmp(
               hash.data(),
               s.token_hash.data(),
               hash.size())==0){

            if(s.expires_at<=clock_()){
                Audit("authentication",false);
                return AdapterLookupResult::Unauthorized;
            }

            if((s.capabilities&Capability(cap))==0){
                Audit("capability-denied",false);
                return AdapterLookupResult::CapabilityDenied;
            }

            return AdapterLookupResult::Ok;
        }
    }

    Audit("authentication",false);
    return AdapterLookupResult::Unauthorized;
}

bool AgentSafeWalletAdapter::Authenticate(
    const std::string&t,
    WalletCapability cap)
{
    return AuthenticateResult(t,cap)==AdapterLookupResult::Ok;
}

AdapterLookupResult AgentSafeWalletAdapter::CheckAccess(
    const std::string&t,
    WalletCapability cap)
{
    std::lock_guard l(mutex_);
    Expire();
    return AuthenticateResult(t,cap);
}

AdapterLookupResult AgentSafeWalletAdapter::InspectProposal(
    const std::string&t,
    WalletCapability cap,
    const Hash256&id,
    ManagedProposal&out)
{
    std::lock_guard l(mutex_);
    Expire();

    const auto access=AuthenticateResult(t,cap);

    if(access!=AdapterLookupResult::Ok)
        return access;

    auto*m=Find(id);

    if(!m)
        return AdapterLookupResult::NotFound;

    out=*m;
    return AdapterLookupResult::Ok;
}

void AgentSafeWalletAdapter::Expire(){const auto now=clock_();sessions_.erase(std::remove_if(sessions_.begin(),sessions_.end(),[&](const auto&s){return s.expires_at<=now;}),sessions_.end());bool changed=false;for(auto&p:proposals_)if((p.status==ProposalStatus::Prepared||p.status==ProposalStatus::Authorized)&&p.expires_at<=now){const auto id=p.proposal.id;service_.InvalidateProposal(id);MakeTerminal(p,ProposalStatus::Expired);Audit("proposal-expired",true,id);changed=true;}PruneTerminalTombstones();if(changed&&!SaveState())state_ready_=false;}
std::size_t AgentSafeWalletAdapter::ActiveProposalCount()const{return static_cast<std::size_t>(std::count_if(proposals_.begin(),proposals_.end(),[](const auto& proposal){return proposal.status==ProposalStatus::Prepared||proposal.status==ProposalStatus::Authorized||proposal.status==ProposalStatus::Submitting;}));}
void AgentSafeWalletAdapter::MakeTerminal(ManagedProposal&proposal,ProposalStatus status){const auto id=proposal.proposal.id;proposal.proposal=TransactionProposal{};proposal.proposal.id=id;proposal.status=status;}
void AgentSafeWalletAdapter::PruneTerminalTombstones(){auto safe=[](const auto&proposal){return proposal.status==ProposalStatus::Submitted||proposal.status==ProposalStatus::Cancelled||proposal.status==ProposalStatus::Expired;};std::size_t retained=static_cast<std::size_t>(std::count_if(proposals_.begin(),proposals_.end(),safe));while(retained>AGENT_SAFE_MAX_TERMINAL_TOMBSTONES){const auto oldest=std::find_if(proposals_.begin(),proposals_.end(),safe);if(oldest==proposals_.end())break;proposals_.erase(oldest);--retained;}}
ManagedProposal* AgentSafeWalletAdapter::Find(const Hash256&id){auto i=std::find_if(proposals_.begin(),proposals_.end(),[&](const auto&p){return p.proposal.id==id;});return i==proposals_.end()?nullptr:&*i;}
CargoReadStatus AgentSafeWalletAdapter::ReadCargo(const std::string&t,const Transaction& transaction,CargoReadResult& result){std::lock_guard l(mutex_);Expire();if(!Authenticate(t,WalletCapability::Read))return CargoReadStatus::Malformed;return service_.ReadCargo(transaction,result);}
bool AgentSafeWalletAdapter::ReadInfo(const std::string&t,Network n,const std::vector<WalletOutput>&o,AgentSafeWalletInfo&i){std::lock_guard l(mutex_);Expire();if(!Authenticate(t,WalletCapability::Read))return false;i=service_.ReadInfo(n,o);Audit("read",true);return true;}
bool AgentSafeWalletAdapter::Prepare(const std::string&t,const std::vector<WalletOutput>&o,const Bytes&r,Amount a,std::uint64_t f,std::uint64_t ttl,ManagedProposal&out){std::lock_guard l(mutex_);Expire();if(!state_ready_||!Authenticate(t,WalletCapability::Prepare))return false;if(ttl<MIN_TTL||ttl>MAX_TTL||ActiveProposalCount()>=AGENT_SAFE_MAX_ACTIVE_PROPOSALS){Audit("prepare",false);return false;}TransactionProposal p;if(!service_.Prepare(o,r,a,f,p)){Audit("policy-denied",false);return false;}if(Find(p.id)){service_.InvalidateProposal(p.id);Audit("duplicate-proposal",false,p.id);return false;}ManagedProposal m{p,clock_(),clock_()+ttl,ProposalStatus::Prepared};proposals_.push_back(m);if(!SaveState()){proposals_.pop_back();service_.InvalidateProposal(p.id);Audit("state-persistence",false,p.id);return false;}out=m;Audit("prepared",true,p.id);return true;}
bool AgentSafeWalletAdapter::Prepare(const std::string&t,const std::vector<WalletOutput>&o,const Bytes&r,Amount a,WalletFeePolicy f,std::uint64_t ttl,ManagedProposal&out){std::lock_guard l(mutex_);Expire();if(!state_ready_||!Authenticate(t,WalletCapability::Prepare))return false;if(ttl<MIN_TTL||ttl>MAX_TTL||ActiveProposalCount()>=AGENT_SAFE_MAX_ACTIVE_PROPOSALS){Audit("prepare",false);return false;}TransactionProposal p;if(!service_.Prepare(o,r,a,f,p)){Audit("policy-denied",false);return false;}if(Find(p.id)){service_.InvalidateProposal(p.id);Audit("duplicate-proposal",false,p.id);return false;}ManagedProposal m{p,clock_(),clock_()+ttl,ProposalStatus::Prepared};proposals_.push_back(m);if(!SaveState()){proposals_.pop_back();service_.InvalidateProposal(p.id);Audit("state-persistence",false,p.id);return false;}out=m;Audit("prepared",true,p.id);return true;}
bool AgentSafeWalletAdapter::Authorize(const std::string&t,const Hash256&id,const std::string&pw,Transaction&tx,const ChainParams&p){std::lock_guard l(mutex_);Expire();if(!state_ready_||!Authenticate(t,WalletCapability::Authorize))return false;auto*m=Find(id);if(!m||m->status!=ProposalStatus::Prepared){Audit("authorization",false,id);return false;}if(!service_.Authorize(id,pw,tx,p)){Audit("authorization",false,id);return false;}m->status=ProposalStatus::Authorized;if(!SaveState()){state_ready_=false;Audit("state-persistence",false,id);return false;}Audit("authorization",true,id);return true;}
bool AgentSafeWalletAdapter::Submit(const std::string&t,const Hash256&id,const AgentSafeWalletService::Submitter&s){std::unique_lock l(mutex_);Expire();if(!state_ready_||!Authenticate(t,WalletCapability::Submit))return false;auto*m=Find(id);if(!m||m->status!=ProposalStatus::Authorized){Audit("submission-replay",false,id);return false;}if(!s){Audit("submission",false,id);return false;}{std::lock_guard service_lock(service_mutex_);if(!service_.ReserveSubmissionRecovery(id)){Audit("submission-capacity",false,id);return false;}}m->status=ProposalStatus::Submitting;if(!SaveState()){m->status=ProposalStatus::Authorized;auto service=std::find_if(service_.proposals_.begin(),service_.proposals_.end(),[&](const auto&p){return p.view.id==id;});if(service!=service_.proposals_.end())service->recovery_reserved=false;Audit("submission-state-persistence",false,id);return false;}l.unlock();AgentSubmissionResult result;{std::lock_guard service_lock(service_mutex_);result=service_.SubmitDetailed(id,s);}l.lock();m=Find(id);if(!m)return false;if(result==AgentSubmissionResult::Submitted)MakeTerminal(*m,ProposalStatus::Submitted);else if(result==AgentSubmissionResult::HistoryCommitFailed||result==AgentSubmissionResult::SubmissionUncertain)MakeTerminal(*m,ProposalStatus::SubmissionUncertain);else m->status=ProposalStatus::Authorized;const char*action=result==AgentSubmissionResult::HistoryCommitFailed?"submission-history-failed":result==AgentSubmissionResult::SubmissionUncertain?"submission-uncertain":"submission";PruneTerminalTombstones();if(!SaveState()){m=Find(id);if(m&&m->status!=ProposalStatus::SubmissionUncertain)MakeTerminal(*m,ProposalStatus::SubmissionUncertain);state_ready_=false;Audit("submission-state-persistence",false,id);return false;}Audit(action,result==AgentSubmissionResult::Submitted,id);return result==AgentSubmissionResult::Submitted;}
bool AgentSafeWalletAdapter::Cancel(const std::string&t,const Hash256&id){std::lock_guard l(mutex_);Expire();if(!state_ready_||!Authenticate(t,WalletCapability::Prepare))return false;auto*m=Find(id);if(!m)return false;if(m->status==ProposalStatus::Cancelled)return true;if(m->status!=ProposalStatus::Prepared&&m->status!=ProposalStatus::Authorized){Audit("cancel",false,id);return false;}const auto managed_backup=proposals_;const auto service_backup=service_.proposals_;service_.InvalidateProposal(id);MakeTerminal(*m,ProposalStatus::Cancelled);PruneTerminalTombstones();if(!SaveState()){proposals_=managed_backup;service_.proposals_=service_backup;Audit("state-persistence",false,id);return false;}Audit("cancel",true,id);return true;}
bool AgentSafeWalletAdapter::ReadProposal(const std::string&t,const Hash256&id,ManagedProposal&out){std::lock_guard l(mutex_);Expire();if(!Authenticate(t,WalletCapability::Read))return false;auto*m=Find(id);if(!m)return false;out=*m;return true;}
bool AgentSafeWalletAdapter::ReadPolicy(const std::string&t,SpendingPolicy&p){std::lock_guard l(mutex_);if(!Authenticate(t,WalletCapability::Read))return false;p=service_.Policy();return true;}
bool AgentSafeWalletAdapter::UpdatePolicy(const std::string&t,const SpendingPolicy&p){std::lock_guard l(mutex_);if(!Authenticate(t,WalletCapability::Admin))return false;const bool ok=service_.UpdatePolicy(p);Audit("policy-update",ok);return ok;}
bool AgentSafeWalletAdapter::ReadAudit(const std::string&t,std::size_t max,std::vector<WalletAuditEvent>&out){std::lock_guard l(mutex_);if(!Authenticate(t,WalletCapability::Read)||max==0||max>100)return false;const auto begin=audit_.size()>max?audit_.size()-max:0;out.assign(audit_.begin()+begin,audit_.end());return true;}
std::size_t AgentSafeWalletAdapter::GetActiveProposalCount()const{std::lock_guard l(mutex_);return ActiveProposalCount();}
std::size_t AgentSafeWalletAdapter::GetRetainedTerminalCount()const{std::lock_guard l(mutex_);return proposals_.size()-ActiveProposalCount();}
std::size_t AgentSafeWalletAdapter::GetUncertainProposalCount()const{std::lock_guard l(mutex_);return static_cast<std::size_t>(std::count_if(proposals_.begin(),proposals_.end(),[](const auto&proposal){return proposal.status==ProposalStatus::SubmissionUncertain;}));}
void AgentSafeWalletAdapter::Audit(std::string action,bool ok,const Hash256&id){audit_.push_back({next_event_++,clock_(),std::move(action),ok,id});if(audit_.size()>MAX_AUDIT)audit_.erase(audit_.begin(),audit_.begin()+(audit_.size()-MAX_AUDIT));SaveAudit();}
void AgentSafeWalletAdapter::SaveAudit()const
{
    if(audit_path_.empty())return;

    struct stat existing{};
    errno=0;

    if(lstat(audit_path_.c_str(),&existing)==0){
        if(!S_ISREG(existing.st_mode) ||
           existing.st_uid!=geteuid() ||
           (existing.st_mode&0077))
            return;
    }else if(errno!=ENOENT){
        return;
    }

    const auto temp=audit_path_+".tmp";

    const int fd=open(
        temp.c_str(),
        O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,
        0600);

    if(fd<0)return;

    std::string data="Q5AUDIT1\n";

    for(const auto&e:audit_){
        data+=std::to_string(e.id)+'|'
            +std::to_string(e.timestamp)+'|'
            +e.action+'|'
            +(e.success?"1":"0")+'|'
            +Hex(e.proposal_id)+'\n';
    }

    bool ok=true;
    size_t off=0;

    while(off<data.size()){
        const auto n=write(
            fd,
            data.data()+off,
            data.size()-off);

        if(n<0&&errno==EINTR)continue;

        if(n<=0){
            ok=false;
            break;
        }

        off+=(size_t)n;
    }

    if(ok && fsync(fd)!=0)
        ok=false;

    if(close(fd)!=0)
        ok=false;

    if(!ok){
        unlink(temp.c_str());
        return;
    }

    /*
     * Revalidate the destination immediately before replacement.
     * Never replace an unsafe object that appeared or changed
     * while the temporary audit was being written.
     */
    struct stat current{};
    errno=0;

    if(lstat(audit_path_.c_str(),&current)==0){
        if(!S_ISREG(current.st_mode) ||
           current.st_uid!=geteuid() ||
           (current.st_mode&0077)){
            unlink(temp.c_str());
            return;
        }
    }else if(errno!=ENOENT){
        unlink(temp.c_str());
        return;
    }

    if(rename(temp.c_str(),audit_path_.c_str())!=0){
        unlink(temp.c_str());
        return;
    }

    const auto slash = audit_path_.find_last_of('/');
    const std::string directory =
        slash == std::string::npos ? "." :
        (slash == 0 ? "/" : audit_path_.substr(0, slash));

    const int dirfd=open(
        directory.c_str(),
        O_RDONLY|O_DIRECTORY);

    if(dirfd>=0){
        (void)fsync(dirfd);
        close(dirfd);
    }
}

void AgentSafeWalletAdapter::LoadAudit(){if(audit_path_.empty())return;struct stat s{};if(lstat(audit_path_.c_str(),&s)||!S_ISREG(s.st_mode)||s.st_uid!=geteuid()||(s.st_mode&0077))return;std::ifstream f(audit_path_);std::string line;if(!f||!std::getline(f,line)||line!="Q5AUDIT1")return;std::vector<WalletAuditEvent> parsed;while(std::getline(f,line)){std::istringstream in(line);std::string a,b,c,d,e,extra;if(!std::getline(in,a,'|')||!std::getline(in,b,'|')||!std::getline(in,c,'|')||!std::getline(in,d,'|')||!std::getline(in,e)||std::getline(in,extra))continue;WalletAuditEvent x;try{x.id=std::stoull(a);x.timestamp=std::stoull(b);}catch(...){continue;}if(c.size()>128||(d!="0"&&d!="1"))continue;x.action=c;x.success=d=="1";if(!Unhex(e,x.proposal_id))continue;parsed.push_back(x);}if(parsed.size()>MAX_AUDIT)parsed.erase(parsed.begin(),parsed.end()-MAX_AUDIT);audit_=std::move(parsed);for(const auto&e:audit_)next_event_=std::max(next_event_,e.id+1);}
}
