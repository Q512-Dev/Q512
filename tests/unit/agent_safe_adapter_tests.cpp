#include "test_require.hpp"
#include "wallet/agent_safe_adapter.hpp"
#include "crypto/hash.hpp"
#include <filesystem>
#include <fstream>
#include <sstream>
#include "agent_safe_test_platform.hpp"
using namespace q512;
int main(){const std::string root="/tmp/q512-adapter-"+std::to_string((long long)getpid());std::filesystem::remove_all(root);std::filesystem::create_directories(root);Wallet w;Q512_REQUIRE(w.Create(root+"/w.q5w","pw"));const auto h=OwnerCommitment(w.PublicKey());Bytes owner(h.begin(),h.end()),recipient(32,0x22);WalletOutput u;u.outpoint.txid.fill(3);u.output={1000,owner};u.confirmed=u.spendable=true;w.Lock();SpendingPolicy policy;policy.maximum_amount=600;policy.maximum_fee=20;AgentSafeWalletService service(w,policy);std::uint64_t now=100;AgentSafeWalletAdapter adapter(service,root+"/audit",[&]{return now;});std::string read,prepare,authorize,submit,admin;Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Read),10,read));Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Prepare),10,prepare));Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Authorize),10,authorize));Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Submit),10,submit));Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Admin)|Capability(WalletCapability::Read),10,admin));ManagedProposal p;Q512_REQUIRE(adapter.Prepare(prepare,{u},recipient,500,10,5,p));Transaction tx;Q512_REQUIRE(!adapter.Authorize(read,p.proposal.id,"pw",tx,RegtestParams()));Q512_REQUIRE(adapter.Cancel(prepare,p.proposal.id));Q512_REQUIRE(!adapter.Authorize(authorize,p.proposal.id,"pw",tx,RegtestParams()));ManagedProposal live;Q512_REQUIRE(adapter.Prepare(prepare,{u},recipient,498,10,5,live));Q512_REQUIRE(adapter.Authorize(authorize,live.proposal.id,"pw",tx,RegtestParams()));Q512_REQUIRE(!adapter.Submit(read,live.proposal.id,[](const Transaction&){return NodeSubmissionResult::Accepted;}));Q512_REQUIRE(!adapter.Submit(submit,live.proposal.id,[](const Transaction&){return NodeSubmissionResult::Rejected;}));Q512_REQUIRE(adapter.Submit(submit,live.proposal.id,[](const Transaction&){return NodeSubmissionResult::Accepted;}));Q512_REQUIRE(!adapter.Submit(submit,live.proposal.id,[](const Transaction&){return NodeSubmissionResult::Accepted;}));SpendingPolicy changed=policy;changed.maximum_amount=100;Q512_REQUIRE(!adapter.UpdatePolicy(read,changed));Q512_REQUIRE(adapter.UpdatePolicy(admin,changed));std::vector<WalletAuditEvent> audit;Q512_REQUIRE(adapter.ReadAudit(admin,100,audit)&&!audit.empty());for(const auto&e:audit)Q512_REQUIRE(e.action.find("pw")==std::string::npos);

/*
 * Phase 4B durable audit retention / recovery tests.
 */
const std::string zero_id(64,'0');

auto read_file=[](const std::string& path){
    std::ifstream f(path,std::ios::binary);
    std::ostringstream out;
    out<<f.rdbuf();
    return out.str();
};

auto audit_ids=[&](const std::string& path){
    std::vector<std::uint64_t> ids;
    std::ifstream f(path);
    std::string line;

    Q512_REQUIRE(
        std::getline(f,line) &&
        line=="Q5AUDIT1");

    while(std::getline(f,line)){
        const auto split=line.find('|');
        Q512_REQUIRE(split!=std::string::npos);
        ids.push_back(
            std::stoull(line.substr(0,split)));
    }

    return ids;
};

/*
 * Oversized historical file:
 * Load newest 1000 only, then create one event.
 * Expected durable range becomes IDs 7..1006.
 */
const auto retention_path=root+"/audit-retention";

{
    std::ofstream f(retention_path,std::ios::trunc);
    Q512_REQUIRE((bool)f);

    f<<"Q5AUDIT1\n";

    for(std::uint64_t i=1;i<=1005;++i){
        f<<i
         <<"|100|historical|1|"
         <<zero_id
         <<'\n';
    }

    f.flush();
    Q512_REQUIRE((bool)f);
}

Q512_REQUIRE(
    agent_test::MakePrivate(retention_path));

AgentSafeWalletService retention_service(w,policy);

AgentSafeWalletAdapter retention_adapter(
    retention_service,
    retention_path,
    [&]{return now;});

std::string retention_token;

Q512_REQUIRE(
    retention_adapter.CreateSession(
        Capability(WalletCapability::Read),
        10,
        retention_token));

auto ids=audit_ids(retention_path);

Q512_REQUIRE(ids.size()==1000);
Q512_REQUIRE(ids.front()==7);
Q512_REQUIRE(ids.back()==1006);

#ifndef _WIN32
struct stat retention_mode{};

Q512_REQUIRE(
    lstat(retention_path.c_str(),&retention_mode)==0);

Q512_REQUIRE(
    (retention_mode.st_mode&0777)==0600);
#endif
Q512_REQUIRE(
    agent_fs::CheckPrivateFile(retention_path)==agent_fs::Status::Private);

/*
 * Restart from the retained file.
 * next_event_ must continue monotonically at 1007.
 */
AgentSafeWalletService retention_restart_service(w,policy);

AgentSafeWalletAdapter retention_restart(
    retention_restart_service,
    retention_path,
    [&]{return now;});

std::string restart_token;

Q512_REQUIRE(
    retention_restart.CreateSession(
        Capability(WalletCapability::Read),
        10,
        restart_token));

ids=audit_ids(retention_path);

Q512_REQUIRE(ids.size()==1000);
Q512_REQUIRE(ids.front()==8);
Q512_REQUIRE(ids.back()==1007);

/*
 * Malformed records are ignored while valid surrounding
 * records survive. The next ID follows the largest valid ID.
 */
const auto malformed_path=root+"/audit-malformed";

{
    std::ofstream f(malformed_path,std::ios::trunc);
    Q512_REQUIRE((bool)f);

    f<<"Q5AUDIT1\n";
    f<<"10|100|first-valid|1|"<<zero_id<<"\n";
    f<<"this is malformed\n";
    f<<"11|not-a-time|bad-time|1|"<<zero_id<<"\n";
    f<<"12|102|second-valid|0|"<<zero_id<<"\n";
    f<<"13|103|extra-field|1|"<<zero_id<<"|junk\n";
    f.flush();
    Q512_REQUIRE((bool)f);
}

Q512_REQUIRE(
    agent_test::MakePrivate(malformed_path));

AgentSafeWalletService malformed_service(w,policy);

AgentSafeWalletAdapter malformed_adapter(
    malformed_service,
    malformed_path,
    [&]{return now;});

std::string malformed_token;

Q512_REQUIRE(
    malformed_adapter.CreateSession(
        Capability(WalletCapability::Read),
        10,
        malformed_token));

const auto malformed_text=read_file(malformed_path);

Q512_REQUIRE(
    malformed_text.find("first-valid")!=std::string::npos);

Q512_REQUIRE(
    malformed_text.find("second-valid")!=std::string::npos);

Q512_REQUIRE(
    malformed_text.find("this is malformed")==std::string::npos);

Q512_REQUIRE(
    malformed_text.find("bad-time")==std::string::npos);

Q512_REQUIRE(
    malformed_text.find("extra-field")==std::string::npos);

auto malformed_ids=audit_ids(malformed_path);

Q512_REQUIRE(malformed_ids.size()==3);
Q512_REQUIRE(malformed_ids[0]==10);
Q512_REQUIRE(malformed_ids[1]==12);
Q512_REQUIRE(malformed_ids[2]==13);

/*
 * Unsafe existing permissions must not be overwritten.
 */
const auto unsafe_path=root+"/audit-unsafe";

{
    std::ofstream f(unsafe_path,std::ios::trunc);
    Q512_REQUIRE((bool)f);
    f<<"Q5AUDIT1\n";
    f<<"1|100|sentinel|1|"<<zero_id<<"\n";
}

Q512_REQUIRE(
    agent_test::MakeShared(unsafe_path));

const auto unsafe_before=read_file(unsafe_path);

AgentSafeWalletService unsafe_service(w,policy);

AgentSafeWalletAdapter unsafe_adapter(
    unsafe_service,
    unsafe_path,
    [&]{return now;});

std::string unsafe_session;

Q512_REQUIRE(
    unsafe_adapter.CreateSession(
        Capability(WalletCapability::Read),
        10,
        unsafe_session));

Q512_REQUIRE(
    read_file(unsafe_path)==unsafe_before);

/*
 * A symlink audit path must never be followed or replace
 * the linked target.
 */
/* Wine cannot create symlinks (ENOSYS); reparse points are refused by agent_fs on Windows. */
#ifndef _WIN32
const auto symlink_target=root+"/audit-symlink-target";
const auto symlink_path=root+"/audit-symlink";

{
    std::ofstream f(symlink_target,std::ios::trunc);
    Q512_REQUIRE((bool)f);
    f<<"DO-NOT-TOUCH\n";
}

Q512_REQUIRE(
    agent_test::MakePrivate(symlink_target));

const auto symlink_before=read_file(symlink_target);

Q512_REQUIRE(
    ::symlink(
        symlink_target.c_str(),
        symlink_path.c_str())==0);

AgentSafeWalletService symlink_service(w,policy);

AgentSafeWalletAdapter symlink_adapter(
    symlink_service,
    symlink_path,
    [&]{return now;});

std::string symlink_session;

Q512_REQUIRE(
    symlink_adapter.CreateSession(
        Capability(WalletCapability::Read),
        10,
        symlink_session));

Q512_REQUIRE(
    std::filesystem::is_symlink(symlink_path));

Q512_REQUIRE(
    read_file(symlink_target)==symlink_before);
#endif

/*
 * A non-regular audit target must remain untouched.
 */
const auto directory_path=root+"/audit-directory";

Q512_REQUIRE(
    std::filesystem::create_directory(directory_path));

AgentSafeWalletService directory_service(w,policy);

AgentSafeWalletAdapter directory_adapter(
    directory_service,
    directory_path,
    [&]{return now;});

std::string directory_session;

Q512_REQUIRE(
    directory_adapter.CreateSession(
        Capability(WalletCapability::Read),
        10,
        directory_session));

Q512_REQUIRE(
    std::filesystem::is_directory(directory_path));

/*
 * Deterministic failed rewrite: occupy the exclusive temp
 * pathname. The previous authoritative audit must remain
 * byte-for-byte intact, and the pre-existing temp file must
 * not be overwritten or deleted.
 */
const auto failure_path=root+"/audit-failure";

{
    std::ofstream f(failure_path,std::ios::trunc);
    Q512_REQUIRE((bool)f);
    f<<"Q5AUDIT1\n";
    f<<"50|100|preserved|1|"<<zero_id<<"\n";
}

Q512_REQUIRE(
    agent_test::MakePrivate(failure_path));

AgentSafeWalletService failure_service(w,policy);

AgentSafeWalletAdapter failure_adapter(
    failure_service,
    failure_path,
    [&]{return now;});

const auto failure_before=read_file(failure_path);

const auto collision_path=failure_path+".tmp";

{
    std::ofstream f(collision_path,std::ios::trunc);
    Q512_REQUIRE((bool)f);
    f<<"UNRELATED-TEMP-SENTINEL\n";
}

Q512_REQUIRE(
    agent_test::MakePrivate(collision_path));

const auto collision_before=read_file(collision_path);

std::string failure_session;

Q512_REQUIRE(
    failure_adapter.CreateSession(
        Capability(WalletCapability::Read),
        10,
        failure_session));

Q512_REQUIRE(
    read_file(failure_path)==failure_before);

Q512_REQUIRE(
    read_file(collision_path)==collision_before);

Q512_REQUIRE(
    std::filesystem::remove(collision_path));

/*
 * After the obstruction is gone, the next write succeeds.
 * This also proves the in-memory event from the failed
 * persistence attempt remains recoverable.
 */
std::string recovery_session;

Q512_REQUIRE(
    failure_adapter.CreateSession(
        Capability(WalletCapability::Read),
        10,
        recovery_session));

const auto recovered_text=read_file(failure_path);

Q512_REQUIRE(
    recovered_text!=failure_before);

Q512_REQUIRE(
    recovered_text.find("preserved")!=std::string::npos);

Q512_REQUIRE(
    !std::filesystem::exists(collision_path));

/*
 * Durable audit must contain no raw session token or wallet
 * password material.
 */
const auto durable_audit=read_file(root+"/audit");

Q512_REQUIRE(
    durable_audit.find(read)==std::string::npos);

Q512_REQUIRE(
    durable_audit.find(admin)==std::string::npos);

Q512_REQUIRE(
    durable_audit.find("pw")==std::string::npos);


std::error_code ec;std::filesystem::remove_all(root,ec);}
