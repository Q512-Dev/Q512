#include "wallet/agent_safe_ipc.hpp"
#include "wallet/agent_token_store.hpp"
#include "crypto/hash.hpp"
#include "test_require.hpp"
#include <filesystem>
#include <fstream>
#include <iterator>
#include "agent_safe_test_platform.hpp"
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif
using namespace q512;
int main() {
 const std::string root="/tmp/q512-ipc-"+std::to_string(agent_test::Pid()); std::filesystem::remove_all(root); std::filesystem::create_directory(root);
 Wallet w; Q512_REQUIRE(w.Create(root+"/w.q5w","pw")); const auto h=OwnerCommitment(w.PublicKey()); WalletOutput u; u.outpoint.txid.fill(7); u.output.value=100000; u.output.script=Bytes(h.begin(),h.end()); u.confirmed=u.spendable=true; w.Lock();
 AgentSafeWalletService service(w); std::uint64_t now=100; AgentSafeWalletAdapter adapter(service,root+"/audit",[&]{return now;}); std::string read,prepare,auth,submit,admin;
 Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Read),100,read));
 Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Prepare),100,prepare));
 Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Authorize),100,auth));
 Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Submit),100,submit));
 Q512_REQUIRE(adapter.CreateSession(Capability(WalletCapability::Admin)|Capability(WalletCapability::Read),100,admin));
 bool rotated=false; AgentSafeIpcServer s(adapter,Network::Regtest,RegtestParams(),[&](std::vector<WalletOutput>&o){o={u};return true;},[](const Transaction&){return NodeSubmissionResult::Accepted;},[&](const std::string& name){rotated=name=="read";return rotated;});
 std::string framed,payload; Q512_REQUIRE(AgentSafeIpcServer::Frame("{}",framed)); Q512_REQUIRE(AgentSafeIpcServer::Unframe(framed,payload)&&payload=="{}"); Q512_REQUIRE(!AgentSafeIpcServer::Unframe(std::string(4,'\0'),payload)); Q512_REQUIRE(!AgentSafeIpcServer::Unframe(framed+"x",payload)); Q512_REQUIRE(AgentSafeIpcServer::PeerAllowedForTest(1000u,1000u)); Q512_REQUIRE(!AgentSafeIpcServer::PeerAllowedForTest(1001u,1000u));
 auto call=[&](const std::string&t,const std::string&m,const std::string&p){return s.HandlePayload("{\"version\":1,\"id\":\"x\",\"method\":\""+m+"\",\"token\":\""+t+"\",\"params\":"+p+"}");};

 auto extract_id=[](const std::string& response){
     const auto key=response.find("\"proposal_id\":\"");
     Q512_REQUIRE(key!=std::string::npos);
     const auto begin=key+15;
     Q512_REQUIRE(begin+64<=response.size());
     return response.substr(begin,64);
 };

 Q512_REQUIRE(call(read,"wallet.info","{}").find("\"ok\":true")!=std::string::npos); Q512_REQUIRE(call("bad","wallet.info","{}").find("unauthorized")!=std::string::npos); Q512_REQUIRE(call(submit,"tx.submit","{\"proposal_id\":\"00\",\"password\":\"pw\"}").find("schema_error")!=std::string::npos);
 Q512_REQUIRE(s.HandlePayload("{").find("invalid_request")!=std::string::npos); Q512_REQUIRE(call(read,"unknown.method","{}").find("unknown_method")!=std::string::npos); Q512_REQUIRE(call(read,"wallet.info","{\"extra\":1}").find("schema_error")!=std::string::npos); Q512_REQUIRE(call("bad","wallet.info","{}").find("unauthorized")!=std::string::npos);

 {
     const auto version_error=
         s.HandlePayload(
             "{\"version\":2,\"id\":\"version-test\","
             "\"method\":\"wallet.info\",\"token\":\""+
             read+
             "\",\"params\":{}}");

     Q512_REQUIRE(
         version_error.find("unsupported_version")!=
         std::string::npos);

     Q512_REQUIRE(
         version_error.find("\"id\":\"version-test\"")!=
         std::string::npos);
 }

 Q512_REQUIRE(
     call(submit,"wallet.info","{}")
         .find("capability_denied")!=std::string::npos);

 std::string short_read;

 Q512_REQUIRE(
     adapter.CreateSession(
         Capability(WalletCapability::Read),
         1,
         short_read));

 now+=2;

 Q512_REQUIRE(
     call(short_read,"wallet.info","{}")
         .find("unauthorized")!=std::string::npos);

 const auto address=w.Address(Network::Regtest); auto r=call(prepare,"tx.prepare","{\"recipient\":\""+address+"\",\"amount\":500,\"fee\":10,\"ttl\":10}"); Q512_REQUIRE(r.find("\"ok\":true")!=std::string::npos); const auto at=r.find("proposal_id"); Q512_REQUIRE(at!=std::string::npos); const auto begin=r.find('"',r.find('"',at)+1)+1; const auto id=r.substr(begin,64);
 Q512_REQUIRE(call(auth,"tx.authorize","{\"proposal_id\":\""+id+"\",\"password\":\"pw\"}").find("\"ok\":true")!=std::string::npos&&w.IsLocked());
 Q512_REQUIRE(call(submit,"tx.submit","{\"proposal_id\":\""+id+"\"}").find("submitted")!=std::string::npos);

 for(const auto& request:std::vector<std::string>{
     "{\"recipient\":\""+address+"\",\"amount\":501,\"fee_priority\":\"slow\",\"ttl\":10}",
     "{\"recipient\":\""+address+"\",\"amount\":502,\"fee_priority\":\"standard\",\"ttl\":10}",
     "{\"recipient\":\""+address+"\",\"amount\":503,\"fee_priority\":\"fast\",\"ttl\":10}",
     "{\"recipient\":\""+address+"\",\"amount\":504,\"fee_priority\":\"custom\",\"fee_rate\":7,\"ttl\":10}"}) {
     const auto rate_response=call(prepare,"tx.prepare",request);
     Q512_REQUIRE(rate_response.find("\"ok\":true")!=std::string::npos);
     Q512_REQUIRE(rate_response.find("\"fee\":")!=std::string::npos);
     Q512_REQUIRE(rate_response.find("\"fee_rate\":")!=std::string::npos);
     Q512_REQUIRE(rate_response.find("\"serialized_size\":")!=std::string::npos);
     const auto rate_id=extract_id(rate_response);
     Q512_REQUIRE(call(auth,"tx.authorize","{\"proposal_id\":\""+rate_id+"\",\"password\":\"pw\"}").find("\"ok\":true")!=std::string::npos);
     Q512_REQUIRE(call(submit,"tx.submit","{\"proposal_id\":\""+rate_id+"\"}").find("submitted")!=std::string::npos);
 }
 Q512_REQUIRE(call(prepare,"tx.prepare","{\"recipient\":\""+address+"\",\"amount\":505,\"fee\":10,\"fee_priority\":\"slow\",\"ttl\":10}").find("schema_error")!=std::string::npos);
 Q512_REQUIRE(call(prepare,"tx.prepare","{\"recipient\":\""+address+"\",\"amount\":505,\"fee_priority\":\"custom\",\"ttl\":10}").find("schema_error")!=std::string::npos);
 Q512_REQUIRE(call(prepare,"tx.prepare","{\"recipient\":\""+address+"\",\"amount\":505,\"fee_priority\":\"standard\",\"fee_rate\":2,\"ttl\":10}").find("schema_error")!=std::string::npos);
 Q512_REQUIRE(call(prepare,"tx.prepare","{\"recipient\":\""+address+"\",\"amount\":505,\"fee_priority\":\"unknown\",\"ttl\":10}").find("schema_error")!=std::string::npos);

 Q512_REQUIRE(call(read,"policy.get","{}").find("\"maximum_amount\"")!=std::string::npos);
 Q512_REQUIRE(call(read,"policy.update","{\"maximum_amount\":400,\"maximum_fee\":20,\"allowed_recipients\":[]}").find("\"ok\":false")!=std::string::npos);
 Q512_REQUIRE(call(prepare,"tx.prepare","{\"recipient\":\""+address+"\",\"amount\":99999999999999999,\"fee\":0,\"ttl\":10}").find("schema_error")!=std::string::npos);
 Q512_REQUIRE(call(admin,"policy.update","{\"maximum_amount\":400,\"maximum_fee\":20,\"allowed_recipients\":[]}").find("\"ok\":true")!=std::string::npos);
 Q512_REQUIRE(call(admin,"policy.get","{}").find("\"maximum_amount\":400")!=std::string::npos);


 // Policy denial has a stable code.
 Q512_REQUIRE(
     call(
         prepare,
         "tx.prepare",
         "{\"recipient\":\""+address+
         "\",\"amount\":401,\"fee\":10,\"ttl\":10}")
         .find("policy_denied")!=std::string::npos);

 // Unknown proposal is distinguishable only after valid capability auth.
 const std::string unknown_id(64,'f');

 Q512_REQUIRE(
     call(
         read,
         "tx.status",
         "{\"proposal_id\":\""+unknown_id+"\"}")
         .find("not_found")!=std::string::npos);

 // Prepared-but-not-authorized proposal cannot be submitted.
 auto state_response=
     call(
         prepare,
         "tx.prepare",
         "{\"recipient\":\""+address+
         "\",\"amount\":100,\"fee\":10,\"ttl\":10}");

 Q512_REQUIRE(
     state_response.find("\"ok\":true")!=std::string::npos);

 const auto state_id=extract_id(state_response);

 Q512_REQUIRE(
     call(
         submit,
         "tx.submit",
         "{\"proposal_id\":\""+state_id+"\"}")
         .find("invalid_state")!=std::string::npos);

 // Expired proposal gets its own lifecycle code.
 auto expiry_response=
     call(
         prepare,
         "tx.prepare",
         "{\"recipient\":\""+address+
         "\",\"amount\":110,\"fee\":10,\"ttl\":1}");

 Q512_REQUIRE(
     expiry_response.find("\"ok\":true")!=std::string::npos);

 const auto expiry_id=extract_id(expiry_response);

 now+=2;

 Q512_REQUIRE(
     call(
         auth,
         "tx.authorize",
         "{\"proposal_id\":\""+expiry_id+
         "\",\"password\":\"pw\"}")
         .find("expired")!=std::string::npos);

 // Network rejection is submission_failed and leaves proposal
 // authorized for a later legitimate retry.
 auto rejected_response=
     call(
         prepare,
         "tx.prepare",
         "{\"recipient\":\""+address+
         "\",\"amount\":120,\"fee\":10,\"ttl\":10}");

 Q512_REQUIRE(
     rejected_response.find("\"ok\":true")!=std::string::npos);

 const auto rejected_id=extract_id(rejected_response);

 Q512_REQUIRE(
     call(
         auth,
         "tx.authorize",
         "{\"proposal_id\":\""+rejected_id+
         "\",\"password\":\"pw\"}")
         .find("\"ok\":true")!=std::string::npos);

 AgentSafeIpcServer reject_server(
     adapter,
     Network::Regtest,
     RegtestParams(),
     [&](std::vector<WalletOutput>&o){
         o={u};
         return true;
     },
     [](const Transaction&){
         return NodeSubmissionResult::Rejected;
     },
     [&](const std::string&){
         return false;
     });

 auto reject_call=
     [&](const std::string&t,
         const std::string&m,
         const std::string&p){
         return reject_server.HandlePayload(
             "{\"version\":1,\"id\":\"reject\","
             "\"method\":\""+m+
             "\",\"token\":\""+t+
             "\",\"params\":"+p+"}");
     };

 Q512_REQUIRE(
     reject_call(
         submit,
         "tx.submit",
         "{\"proposal_id\":\""+rejected_id+"\"}")
         .find("submission_failed")!=std::string::npos);

 // SubmissionUncertain: network accepts, local history commit fails.
 // Tampering with the on-disk wallet after authorization breaks the
 // authorization artifact's wallet-file binding.
 const auto uncertain_wallet_path=root+"/uncertain.q5w";

 Wallet uncertain_wallet;

 Q512_REQUIRE(
     uncertain_wallet.Create(
         uncertain_wallet_path,
         "pw"));

 const auto uncertain_owner=
     OwnerCommitment(
         uncertain_wallet.PublicKey());

 WalletOutput uncertain_output;
 uncertain_output.outpoint.txid.fill(9);
 uncertain_output.output.value=1000;
 uncertain_output.output.script=
     Bytes(
         uncertain_owner.begin(),
         uncertain_owner.end());
 uncertain_output.confirmed=true;
 uncertain_output.spendable=true;

 uncertain_wallet.Lock();

 AgentSafeWalletService uncertain_service(
     uncertain_wallet);

 std::uint64_t uncertain_now=100;

 AgentSafeWalletAdapter uncertain_adapter(
     uncertain_service,
     root+"/uncertain-audit",
     [&]{return uncertain_now;});

 std::string uncertain_read;
 std::string uncertain_prepare;
 std::string uncertain_auth;
 std::string uncertain_submit;

 Q512_REQUIRE(
     uncertain_adapter.CreateSession(
         Capability(WalletCapability::Read),
         100,
         uncertain_read));

 Q512_REQUIRE(
     uncertain_adapter.CreateSession(
         Capability(WalletCapability::Prepare),
         100,
         uncertain_prepare));

 Q512_REQUIRE(
     uncertain_adapter.CreateSession(
         Capability(WalletCapability::Authorize),
         100,
         uncertain_auth));

 Q512_REQUIRE(
     uncertain_adapter.CreateSession(
         Capability(WalletCapability::Submit),
         100,
         uncertain_submit));

 int network_submit_calls=0;

 AgentSafeIpcServer uncertain_server(
     uncertain_adapter,
     Network::Regtest,
     RegtestParams(),
     [&](std::vector<WalletOutput>&o){
         o={uncertain_output};
         return true;
     },
     [&](const Transaction&){
         ++network_submit_calls;
         return NodeSubmissionResult::Accepted;
     },
     {});

 auto uncertain_call=
     [&](const std::string&t,
         const std::string&m,
         const std::string&p){
         return uncertain_server.HandlePayload(
             "{\"version\":1,\"id\":\"uncertain\","
             "\"method\":\""+m+
             "\",\"token\":\""+t+
             "\",\"params\":"+p+"}");
     };

 const auto uncertain_address=
     uncertain_wallet.Address(
         Network::Regtest);

 auto uncertain_prepare_response=
     uncertain_call(
         uncertain_prepare,
         "tx.prepare",
         "{\"recipient\":\""+
         uncertain_address+
         "\",\"amount\":500,\"fee\":10,\"ttl\":10}");

 Q512_REQUIRE(
     uncertain_prepare_response.find("\"ok\":true")!=
     std::string::npos);

 const auto uncertain_id=
     extract_id(
         uncertain_prepare_response);

 Q512_REQUIRE(
     uncertain_call(
         uncertain_auth,
         "tx.authorize",
         "{\"proposal_id\":\""+
         uncertain_id+
         "\",\"password\":\"pw\"}")
         .find("\"ok\":true")!=std::string::npos);

 {
     std::ofstream tamper(
         uncertain_wallet_path,
         std::ios::binary|std::ios::app);

     Q512_REQUIRE((bool)tamper);
     tamper.put('\0');
     tamper.flush();
     Q512_REQUIRE((bool)tamper);
 }

 const auto uncertain_submit_response=
     uncertain_call(
         uncertain_submit,
         "tx.submit",
         "{\"proposal_id\":\""+
         uncertain_id+
         "\"}");

 Q512_REQUIRE(
     uncertain_submit_response.find(
         "submission_uncertain")!=std::string::npos);

 Q512_REQUIRE(
     network_submit_calls==1);

 // Terminal uncertainty must never replay the network submission.
 Q512_REQUIRE(
     uncertain_call(
         uncertain_submit,
         "tx.submit",
         "{\"proposal_id\":\""+
         uncertain_id+
         "\"}")
         .find("submission_uncertain")!=std::string::npos);

 Q512_REQUIRE(
     network_submit_calls==1);

 Q512_REQUIRE(
     uncertain_call(
         uncertain_read,
         "tx.status",
         "{\"proposal_id\":\""+
         uncertain_id+
         "\"}")
         .find("submission_uncertain")!=std::string::npos);


 const auto audit_response=call(admin,"audit.read","{\"limit\":10}");
 Q512_REQUIRE(audit_response.find("\"ok\":true")!=std::string::npos);
 Q512_REQUIRE(audit_response.find("\"events\"")!=std::string::npos);
 Q512_REQUIRE(audit_response.find("pw")==std::string::npos);
 Q512_REQUIRE(audit_response.find(admin)==std::string::npos);

 Q512_REQUIRE(call(read,"session.revoke","{\"token\":\""+submit+"\"}").find("\"ok\":false")!=std::string::npos);
 Q512_REQUIRE(call(admin,"session.revoke","{\"token\":\""+submit+"\"}").find("revoked")!=std::string::npos);

 Q512_REQUIRE(
     call(submit,"wallet.info","{}")
         .find("unauthorized")!=std::string::npos);


 Q512_REQUIRE(call(read,"session.rotate","{\"name\":\"read\"}").find("\"ok\":false")!=std::string::npos);
 Q512_REQUIRE(call(admin,"session.rotate","{\"name\":\"bad\"}").find("\"ok\":false")!=std::string::npos);
 Q512_REQUIRE(call(admin,"session.rotate","{\"name\":\"read\"}").find("rotated")!=std::string::npos&&rotated);

 const auto token_dir=std::filesystem::path(root)/"tokens"; std::filesystem::create_directory(token_dir); Q512_REQUIRE(agent_test::MakePrivate(token_dir));
 const auto read_file=token_dir/"read.token", admin_file=token_dir/"admin.token"; Q512_REQUIRE(agent_token::Bootstrap(adapter,Capability(WalletCapability::Read),read_file)); Q512_REQUIRE(agent_token::Bootstrap(adapter,Capability(WalletCapability::Admin)|Capability(WalletCapability::Read),admin_file)); std::string old_read,new_read,admin_file_token; Q512_REQUIRE(agent_token::Read(read_file,old_read)&&agent_token::Read(admin_file,admin_file_token)); Q512_REQUIRE(agent_token::Rotate(adapter,Capability(WalletCapability::Read),read_file,admin_file)); Q512_REQUIRE(agent_token::Read(read_file,new_read)&&new_read!=old_read); AgentSafeWalletInfo info; Q512_REQUIRE(!adapter.ReadInfo(old_read,Network::Regtest,{u},info)); Q512_REQUIRE(adapter.ReadInfo(new_read,Network::Regtest,{u},info)); Q512_REQUIRE(agent_fs::CheckPrivateFile(agent_test::U8(read_file))==agent_fs::Status::Private); Q512_REQUIRE(!std::filesystem::exists(agent_test::U8(read_file)+".rotate.tmp"));

 // A rotated token must remain usable after a fresh adapter restart,
 // while the old token must not be resurrected.
 AgentSafeWalletService restart_service(w);
 AgentSafeWalletAdapter restart_adapter(
     restart_service,
     root+"/audit-restart",
     [&]{return now;});
 Q512_REQUIRE(
     agent_token::Bootstrap(
         restart_adapter,
         Capability(WalletCapability::Read),
         read_file));
 AgentSafeWalletInfo restart_info;
 Q512_REQUIRE(
     restart_adapter.ReadInfo(
         new_read,
         Network::Regtest,
         {u},
         restart_info));
 Q512_REQUIRE(
     !restart_adapter.ReadInfo(
         old_read,
         Network::Regtest,
         {u},
         restart_info));

 // Unsafe permissions must fail closed without revoking the
 // previously valid session.
 const auto unsafe_file=token_dir/"unsafe.token";
 Q512_REQUIRE(
     agent_token::Bootstrap(
         adapter,
         Capability(WalletCapability::Read),
         unsafe_file));
 std::string unsafe_token;
 Q512_REQUIRE(
     agent_token::Read(
         unsafe_file,
         unsafe_token));
 Q512_REQUIRE(
     agent_test::MakeShared(unsafe_file));
 Q512_REQUIRE(
     !agent_token::Rotate(
         adapter,
         Capability(WalletCapability::Read),
         unsafe_file,
         admin_file));
 Q512_REQUIRE(
     adapter.ReadInfo(
         unsafe_token,
         Network::Regtest,
         {u},
         info));
 Q512_REQUIRE(
     agent_test::MakePrivate(unsafe_file));

 // Symlink and non-regular token targets must fail closed.
#ifndef _WIN32  /* Wine cannot create symlinks; agent_fs refuses reparse points */
 const auto symlink_file=token_dir/"symlink.token";
 Q512_REQUIRE(
     ::symlink(
         read_file.c_str(),
         symlink_file.c_str())==0);
 Q512_REQUIRE(
     !agent_token::Rotate(
         adapter,
         Capability(WalletCapability::Read),
         symlink_file,
         admin_file));
 Q512_REQUIRE(
     ::unlink(
         symlink_file.c_str())==0);

#endif
 const auto directory_file=token_dir/"directory.token";
 Q512_REQUIRE(
     std::filesystem::create_directory(
         directory_file));
 Q512_REQUIRE(
     !agent_token::Rotate(
         adapter,
         Capability(WalletCapability::Read),
         directory_file,
         admin_file));

 // Force the temporary-file write to fail after a new session
 // has been created. The old file/session must survive, and a
 // later rotation must still succeed (proving no session leak).
 const auto failure_dir=
     std::filesystem::path(root)/"write-failure";
 Q512_REQUIRE(
     std::filesystem::create_directory(
         failure_dir));
 Q512_REQUIRE(
     agent_test::MakePrivate(failure_dir));

 const auto failure_read=
     failure_dir/"read.token";
 const auto failure_admin=
     failure_dir/"admin.token";

 Q512_REQUIRE(
     agent_token::Bootstrap(
         adapter,
         Capability(WalletCapability::Read),
         failure_read));
 Q512_REQUIRE(
     agent_token::Bootstrap(
         adapter,
         Capability(WalletCapability::Admin) |
             Capability(WalletCapability::Read),
         failure_admin));

 std::string failure_old;
 Q512_REQUIRE(
     agent_token::Read(
         failure_read,
         failure_old));

 Q512_REQUIRE(
     agent_test::MakeReadOnlyDir(failure_dir));
 if(agent_test::ReadOnlyDirEnforced(failure_dir)){

 Q512_REQUIRE(
     !agent_token::Rotate(
         adapter,
         Capability(WalletCapability::Read),
         failure_read,
         failure_admin));

 Q512_REQUIRE(
     agent_test::MakePrivate(failure_dir));

 std::string failure_unchanged;
 Q512_REQUIRE(
     agent_token::Read(
         failure_read,
         failure_unchanged) &&
     failure_unchanged==failure_old);

 Q512_REQUIRE(
     adapter.ReadInfo(
         failure_old,
         Network::Regtest,
         {u},
         info));

 Q512_REQUIRE(
     !std::filesystem::exists(
         failure_read.string()+".rotate.tmp"));
 }

 Q512_REQUIRE(
     agent_token::Rotate(
         adapter,
         Capability(WalletCapability::Read),
         failure_read,
         failure_admin));

 std::string failure_new;
 Q512_REQUIRE(
     agent_token::Read(
         failure_read,
         failure_new) &&
     failure_new!=failure_old);

 Q512_REQUIRE(
     !adapter.ReadInfo(
         failure_old,
         Network::Regtest,
         {u},
         info));

 Q512_REQUIRE(
     adapter.ReadInfo(
         failure_new,
         Network::Regtest,
         {u},
         info));

 // Raw rotated tokens must never appear in the durable audit file.
 {
     std::ifstream audit_file(root+"/audit");
     const std::string audit_text(
         (std::istreambuf_iterator<char>(audit_file)),
         std::istreambuf_iterator<char>());

     Q512_REQUIRE(
         audit_text.find(new_read)==std::string::npos);
     Q512_REQUIRE(
         audit_text.find(failure_old)==std::string::npos);
     Q512_REQUIRE(
         audit_text.find(failure_new)==std::string::npos);
 }


 Q512_REQUIRE(call(submit,"wallet.info","{}").find("\"ok\":false")!=std::string::npos);
 Q512_REQUIRE(call(admin,"session.revoke","{\"token\":\""+submit+"\"}").find("revoked")!=std::string::npos);

 std::string error; if(s.Start(root+"/agent.sock",error)) s.Stop();
 std::filesystem::remove_all(root);
}
