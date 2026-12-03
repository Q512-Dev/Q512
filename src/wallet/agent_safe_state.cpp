#include "wallet/agent_safe_adapter.hpp"

#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"

#include <openssl/rand.h>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace q512 { namespace {

constexpr std::uint32_t STATE_VERSION = 2;
constexpr std::uint32_t LEGACY_STATE_VERSION = 1;
constexpr std::size_t MAX_STATE_SIZE = 64U * 1024U * 1024U;
constexpr std::size_t MAX_TRANSACTION_SIZE = 4U * 1024U * 1024U;
constexpr std::size_t MAX_SCRIPT_SIZE = 4096;
constexpr std::size_t MAX_ARTIFACT_SIZE = 256U * 1024U;
constexpr std::size_t MAX_STATE_PROPOSALS =
    AGENT_SAFE_MAX_ACTIVE_PROPOSALS +
    AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS +
    AGENT_SAFE_MAX_TERMINAL_TOMBSTONES;
constexpr Byte MAGIC[] = {'Q','5','S','T','A','T','E','1'};

struct Writer {
    Bytes data;
    void U8(std::uint8_t value) { data.push_back(value); }
    void U32(std::uint32_t value) { for(unsigned i=0;i<4;++i)data.push_back(static_cast<Byte>(value>>(i*8))); }
    void U64(std::uint64_t value) { for(unsigned i=0;i<8;++i)data.push_back(static_cast<Byte>(value>>(i*8))); }
    void I64(std::int64_t value) { U64(static_cast<std::uint64_t>(value)); }
    void Hash(const Hash256& value) { data.insert(data.end(),value.begin(),value.end()); }
    bool Blob(const Bytes& value) { if(value.size()>UINT32_MAX)return false;U32(static_cast<std::uint32_t>(value.size()));data.insert(data.end(),value.begin(),value.end());return data.size()<=MAX_STATE_SIZE; }
};

struct Reader {
    const Bytes& data; std::size_t offset{0};
    bool Take(std::size_t size,const Byte*& value){if(size>data.size()-offset)return false;value=data.data()+offset;offset+=size;return true;}
    bool U8(std::uint8_t& value){const Byte*p;if(!Take(1,p))return false;value=*p;return true;}
    bool U32(std::uint32_t& value){const Byte*p;if(!Take(4,p))return false;value=0;for(unsigned i=0;i<4;++i)value|=static_cast<std::uint32_t>(p[i])<<(i*8);return true;}
    bool U64(std::uint64_t& value){const Byte*p;if(!Take(8,p))return false;value=0;for(unsigned i=0;i<8;++i)value|=static_cast<std::uint64_t>(p[i])<<(i*8);return true;}
    bool I64(std::int64_t& value){std::uint64_t raw;if(!U64(raw))return false;value=static_cast<std::int64_t>(raw);return true;}
    bool Hash(Hash256& value){const Byte*p;if(!Take(value.size(),p))return false;std::copy(p,p+value.size(),value.begin());return true;}
    bool Blob(Bytes& value,std::size_t maximum){std::uint32_t size;if(!U32(size)||size>maximum)return false;const Byte*p;if(!Take(size,p))return false;value.assign(p,p+size);return true;}
};

bool PutOutPoint(Writer&w,const OutPoint&v){w.Hash(v.txid);w.U32(v.index);return true;}
bool GetOutPoint(Reader&r,OutPoint&v){return r.Hash(v.txid)&&r.U32(v.index);}
bool PutOutput(Writer&w,const TxOutput&v){w.I64(v.value);return w.Blob(v.script);}
bool GetOutput(Reader&r,TxOutput&v){return r.I64(v.value)&&MoneyRange(v.value)&&r.Blob(v.script,MAX_SCRIPT_SIZE);}
bool PutWalletOutput(Writer&w,const WalletOutput&v){PutOutPoint(w,v.outpoint);if(!PutOutput(w,v.output))return false;w.U8(v.confirmed?1:0);w.U8(v.spendable?1:0);return true;}
bool GetWalletOutput(Reader&r,WalletOutput&v){std::uint8_t confirmed,spendable;if(!GetOutPoint(r,v.outpoint)||!GetOutput(r,v.output)||!r.U8(confirmed)||!r.U8(spendable)||confirmed>1||spendable>1)return false;v.confirmed=confirmed!=0;v.spendable=spendable!=0;return true;}
bool PutTransaction(Writer&w,const Transaction&tx){return w.Blob(SerializeTransaction(tx));}
bool GetTransaction(Reader&r,Transaction&tx){Bytes encoded;if(!r.Blob(encoded,MAX_TRANSACTION_SIZE))return false;std::size_t offset=0;return DeserializeTransaction(encoded,offset,tx)&&offset==encoded.size()&&SerializeTransaction(tx)==encoded;}

bool PutProposal(Writer&w,const TransactionProposal&p){w.Hash(p.id);if(!w.Blob(p.recipient))return false;w.I64(p.amount);w.U64(p.fee);w.I64(p.change);w.I64(p.total_input);w.I64(p.total_output);if(p.selected_inputs.size()>1000||p.outputs.size()>1000)return false;w.U32(static_cast<std::uint32_t>(p.selected_inputs.size()));for(const auto&v:p.selected_inputs)PutOutPoint(w,v);w.U32(static_cast<std::uint32_t>(p.outputs.size()));for(const auto&v:p.outputs)if(!PutOutput(w,v))return false;if(!w.Blob(p.canonical_unsigned))return false;w.U8(p.fee_rate_mode?1:0);w.U8(static_cast<std::uint8_t>(p.fee_priority));w.U64(p.fee_rate);w.U64(p.serialized_size);return true;}
bool GetProposal(Reader&r,std::uint32_t version,TransactionProposal&p){std::uint32_t count;if(!r.Hash(p.id)||!r.Blob(p.recipient,MAX_SCRIPT_SIZE)||!r.I64(p.amount)||!r.U64(p.fee)||!r.I64(p.change)||!r.I64(p.total_input)||!r.I64(p.total_output)||!r.U32(count)||count>1000)return false;p.selected_inputs.resize(count);for(auto&v:p.selected_inputs)if(!GetOutPoint(r,v))return false;if(!r.U32(count)||count>1000)return false;p.outputs.resize(count);for(auto&v:p.outputs)if(!GetOutput(r,v))return false;if(!r.Blob(p.canonical_unsigned,MAX_TRANSACTION_SIZE))return false;if(version==LEGACY_STATE_VERSION)return true;std::uint8_t mode,priority;if(!r.U8(mode)||mode>1||!r.U8(priority)||priority>static_cast<std::uint8_t>(WalletFeePriority::Custom)||!r.U64(p.fee_rate)||!r.U64(p.serialized_size))return false;p.fee_rate_mode=mode!=0;p.fee_priority=static_cast<WalletFeePriority>(priority);if(!p.fee_rate_mode)return p.fee_rate==0&&p.serialized_size==0;const WalletFeePolicy policy{p.fee_priority,p.fee_rate};const bool valid=(policy.priority==WalletFeePriority::Slow&&policy.base_units_per_byte==WALLET_SLOW_FEE_RATE)||(policy.priority==WalletFeePriority::Standard&&policy.base_units_per_byte==WALLET_STANDARD_FEE_RATE)||(policy.priority==WalletFeePriority::Fast&&policy.base_units_per_byte==WALLET_FAST_FEE_RATE)||(policy.priority==WalletFeePriority::Custom&&policy.base_units_per_byte>0);return valid&&p.serialized_size>0&&p.fee_rate<=static_cast<std::uint64_t>(MAX_MONEY)/p.serialized_size&&p.fee>=p.fee_rate*p.serialized_size;}

bool PutArtifact(Writer&w,const PendingHistoryArtifact&a){w.Hash(a.proposal_id);w.Hash(a.txid);w.Hash(a.transaction_authentication_hash);w.Hash(a.base_wallet_hash);if(!w.Blob(a.encrypted_wallet_file))return false;w.Hash(a.record.txid);w.U8(static_cast<std::uint8_t>(a.record.direction));w.U8(static_cast<std::uint8_t>(a.record.state));w.I64(a.record.amount);w.U64(a.record.fee);w.Hash(a.record.block_hash);w.U64(a.record.block_height);w.U8(a.consumed?1:0);return true;}
bool GetArtifact(Reader&r,PendingHistoryArtifact&a){std::uint8_t direction,state,consumed;if(!r.Hash(a.proposal_id)||!r.Hash(a.txid)||!r.Hash(a.transaction_authentication_hash)||!r.Hash(a.base_wallet_hash)||!r.Blob(a.encrypted_wallet_file,MAX_ARTIFACT_SIZE)||!r.Hash(a.record.txid)||!r.U8(direction)||!r.U8(state)||!r.I64(a.record.amount)||!r.U64(a.record.fee)||!r.Hash(a.record.block_hash)||!r.U64(a.record.block_height)||!r.U8(consumed))return false;if(direction<1||direction>3||state<1||state>3||consumed>1||consumed!=0||!MoneyRange(a.record.amount))return false;a.record.direction=static_cast<WalletTransactionDirection>(direction);a.record.state=static_cast<WalletTransactionState>(state);a.consumed=false;return true;}

bool SafeParent(const std::string& path){
    auto slash = path.find_last_of('/');
    std::string parent = slash == std::string::npos ? "." :
        (slash == 0 ? "/" : path.substr(0, slash));

    struct stat s{};
    return lstat(parent.c_str(), &s) == 0 &&
           S_ISDIR(s.st_mode) &&
           s.st_uid == geteuid() &&
           (s.st_mode & 0077) == 0;
}
bool SafeDestination(const std::string&path,bool&exists){struct stat s{};errno=0;if(lstat(path.c_str(),&s)==0){exists=true;return S_ISREG(s.st_mode)&&s.st_uid==geteuid()&&(s.st_mode&0077)==0;}exists=false;return errno==ENOENT;}
bool WriteAll(int fd,const Bytes&data){std::size_t offset=0;while(offset<data.size()){const auto n=write(fd,data.data()+offset,data.size()-offset);if(n<0&&errno==EINTR)continue;if(n<=0)return false;offset+=static_cast<std::size_t>(n);}return true;}
bool ReadStateFile(const std::string&path,Bytes&data,bool&missing){missing=false;if(!SafeParent(path))return false;bool exists=false;if(!SafeDestination(path,exists))return false;if(!exists){missing=true;return true;}const int fd=open(path.c_str(),O_RDONLY|O_NOFOLLOW);if(fd<0)return false;struct stat s{};bool ok=fstat(fd,&s)==0&&S_ISREG(s.st_mode)&&s.st_uid==geteuid()&&(s.st_mode&0077)==0&&s.st_size>=0&&static_cast<std::uint64_t>(s.st_size)<=MAX_STATE_SIZE;if(ok){data.resize(static_cast<std::size_t>(s.st_size));std::size_t off=0;while(off<data.size()){const auto n=read(fd,data.data()+off,data.size()-off);if(n<0&&errno==EINTR)continue;if(n<=0){ok=false;break;}off+=static_cast<std::size_t>(n);}}if(close(fd)!=0)ok=false;return ok;}
std::string TempPath(const std::string&path){Byte random[16];if(RAND_bytes(random,sizeof(random))!=1)return {};static constexpr char hex[]="0123456789abcdef";std::string suffix=".tmp.";for(Byte b:random){suffix+=hex[b>>4];suffix+=hex[b&15];}return path+suffix;}
bool AtomicWriteState(const std::string&path,const Bytes&data,const AgentSafeWalletAdapter::StateWriteHook&hook){if(!SafeParent(path))return false;bool exists=false;if(!SafeDestination(path,exists))return false;const auto temp=TempPath(path);if(temp.empty())return false;const int fd=open(temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);if(fd<0)return false;bool ok=WriteAll(fd,data)&&fsync(fd)==0;if(close(fd)!=0)ok=false;if(!ok||(hook&&!hook())){unlink(temp.c_str());return false;}if(!SafeDestination(path,exists)){unlink(temp.c_str());return false;}if(rename(temp.c_str(),path.c_str())!=0){unlink(temp.c_str());return false;}const auto slash=path.find_last_of('/');std::string parent=slash==std::string::npos?".":(slash==0?"/":path.substr(0,slash));const int dirfd=open(parent.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW);if(dirfd<0)return false;ok=fsync(dirfd)==0;if(close(dirfd)!=0)ok=false;return ok;}

bool IsSafeTerminal(ProposalStatus status){return status==ProposalStatus::Submitted||status==ProposalStatus::Cancelled||status==ProposalStatus::Expired;}

} // namespace

bool AgentSafeWalletAdapter::SaveState() const
{
    if(state_path_.empty())return true;
    Writer w;w.data.insert(w.data.end(),std::begin(MAGIC),std::end(MAGIC));w.U32(STATE_VERSION);w.U8(static_cast<std::uint8_t>(network_));w.Hash(OwnerCommitment(service_.wallet_.PublicKey()));
    if(proposals_.size()>MAX_STATE_PROPOSALS)return false;w.U32(static_cast<std::uint32_t>(proposals_.size()));
    for(const auto&managed:proposals_){w.U8(static_cast<std::uint8_t>(managed.status));w.U64(managed.created_at);w.U64(managed.expires_at);if(!PutProposal(w,managed.proposal))return false;const auto service=std::find_if(service_.proposals_.begin(),service_.proposals_.end(),[&](const auto&p){return p.view.id==managed.proposal.id;});const bool has_service=service!=service_.proposals_.end();w.U8(has_service?1:0);if(!has_service)continue;if(service->view.id!=managed.proposal.id||service->available.size()>1000||!PutProposal(w,service->view))return false;w.U32(static_cast<std::uint32_t>(service->available.size()));for(const auto&output:service->available)if(!PutWalletOutput(w,output))return false;if(!PutTransaction(w,service->unsigned_tx))return false;w.U8(service->authorized?1:0);if(service->authorized&&!PutTransaction(w,*service->authorized))return false;w.U8(service->artifact?1:0);if(service->artifact&&!PutArtifact(w,*service->artifact))return false;w.U8(service->uncertain?1:0);w.U8(service->recovery_reserved?1:0);}
    if(w.data.size()>MAX_STATE_SIZE-Hash256{}.size())return false;const auto checksum=Hash256Bytes(w.data);w.data.insert(w.data.end(),checksum.begin(),checksum.end());return AtomicWriteState(state_path_,w.data,state_write_hook_);
}

bool AgentSafeWalletAdapter::LoadState()
{
    if(state_path_.empty())return true;
    Bytes data;bool missing=false;if(!ReadStateFile(state_path_,data,missing))return false;if(missing)return SaveState();if(data.size()<Hash256{}.size())return false;Hash256 checksum;std::copy(data.end()-checksum.size(),data.end(),checksum.begin());Bytes body(data.begin(),data.end()-checksum.size());if(Hash256Bytes(body)!=checksum)return false;
    Reader r{body};const Byte*magic=nullptr;if(!r.Take(sizeof(MAGIC),magic)||!std::equal(std::begin(MAGIC),std::end(MAGIC),magic))return false;std::uint32_t version,count;std::uint8_t network;if(!r.U32(version)||(version!=STATE_VERSION&&version!=LEGACY_STATE_VERSION)||!r.U8(network)||network!=static_cast<std::uint8_t>(network_))return false;Hash256 identity;if(!r.Hash(identity)||identity!=OwnerCommitment(service_.wallet_.PublicKey())||!r.U32(count)||count>MAX_STATE_PROPOSALS)return false;
    std::vector<ManagedProposal> managed_values;std::vector<AgentSafeWalletService::PendingProposal> service_values;std::set<Hash256> ids;managed_values.reserve(count);
    bool recovered=version==LEGACY_STATE_VERSION;std::size_t active=0,uncertain=0,terminal=0;
    for(std::uint32_t i=0;i<count;++i){std::uint8_t raw_status,has_service;if(!r.U8(raw_status)||raw_status>static_cast<std::uint8_t>(ProposalStatus::Expired))return false;ManagedProposal managed;if(!r.U64(managed.created_at)||!r.U64(managed.expires_at)||!GetProposal(r,version,managed.proposal)||!ids.insert(managed.proposal.id).second||!r.U8(has_service)||has_service>1)return false;managed.status=static_cast<ProposalStatus>(raw_status);if(managed.status==ProposalStatus::Submitting){managed.status=ProposalStatus::SubmissionUncertain;recovered=true;}if(managed.status==ProposalStatus::Prepared||managed.status==ProposalStatus::Authorized)++active;else if(managed.status==ProposalStatus::SubmissionUncertain)++uncertain;else if(IsSafeTerminal(managed.status))++terminal;else return false;if(has_service){AgentSafeWalletService::PendingProposal service;if(!GetProposal(r,version,service.view)||service.view.id!=managed.proposal.id)return false;std::uint32_t outputs;if(!r.U32(outputs)||outputs>1000)return false;service.available.resize(outputs);for(auto&output:service.available)if(!GetWalletOutput(r,output))return false;if(!GetTransaction(r,service.unsigned_tx))return false;std::uint8_t present;if(!r.U8(present)||present>1)return false;if(present){Transaction tx;if(!GetTransaction(r,tx))return false;service.authorized=std::move(tx);}if(!r.U8(present)||present>1)return false;if(present){PendingHistoryArtifact artifact;if(!GetArtifact(r,artifact))return false;service.artifact=std::move(artifact);}std::uint8_t flag;if(!r.U8(flag)||flag>1)return false;service.uncertain=flag!=0;if(!r.U8(flag)||flag>1)return false;service.recovery_reserved=flag!=0;if(managed.status==ProposalStatus::SubmissionUncertain){service.uncertain=true;service.recovery_reserved=true;}service_values.push_back(std::move(service));}const bool needs_service=managed.status==ProposalStatus::Prepared||managed.status==ProposalStatus::Authorized||managed.status==ProposalStatus::SubmissionUncertain;if(needs_service!=static_cast<bool>(has_service))return false;managed_values.push_back(std::move(managed));}
    if(r.offset!=body.size()||active>AGENT_SAFE_MAX_ACTIVE_PROPOSALS||uncertain>AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS||terminal>AGENT_SAFE_MAX_TERMINAL_TOMBSTONES)return false;
    for(const auto&managed:managed_values){if(IsSafeTerminal(managed.status))continue;const auto it=std::find_if(service_values.begin(),service_values.end(),[&](const auto&p){return p.view.id==managed.proposal.id;});if(it==service_values.end()||SerializeTransaction(it->unsigned_tx)!=it->view.canonical_unsigned||Hash256Bytes(it->view.canonical_unsigned)!=it->view.id)return false;if(managed.status==ProposalStatus::Prepared||managed.status==ProposalStatus::Authorized){Writer managed_bytes,service_bytes;if(!PutProposal(managed_bytes,managed.proposal)||!PutProposal(service_bytes,it->view)||managed_bytes.data!=service_bytes.data)return false;}const bool authorized=managed.status==ProposalStatus::Authorized||managed.status==ProposalStatus::SubmissionUncertain;if(authorized!=static_cast<bool>(it->authorized)||authorized!=static_cast<bool>(it->artifact))return false;if(managed.status==ProposalStatus::Prepared&&(it->uncertain||it->recovery_reserved))return false;if(managed.status==ProposalStatus::Authorized&&(it->uncertain||it->recovery_reserved))return false;if(managed.status==ProposalStatus::SubmissionUncertain&&(!it->uncertain||!it->recovery_reserved))return false;if(it->authorized){if(!VerifyTransactionSignature(*it->authorized,ParamsForNetwork(network_))||it->artifact->proposal_id!=managed.proposal.id||it->artifact->txid!=TransactionId(*it->authorized)||it->artifact->transaction_authentication_hash!=TransactionAuthenticationHash(*it->authorized)||it->artifact->encrypted_wallet_file.empty())return false;if(it->view.fee_rate_mode&&(it->authorized->fee!=it->view.fee||SerializeTransaction(*it->authorized).size()!=it->view.serialized_size))return false;}}
    proposals_=std::move(managed_values);service_.proposals_=std::move(service_values);
    const auto now=clock_();for(auto&proposal:proposals_)if((proposal.status==ProposalStatus::Prepared||proposal.status==ProposalStatus::Authorized)&&proposal.expires_at<=now){service_.InvalidateProposal(proposal.proposal.id);MakeTerminal(proposal,ProposalStatus::Expired);recovered=true;}PruneTerminalTombstones();if(recovered&&!SaveState())return false;return true;
}

} // namespace q512
