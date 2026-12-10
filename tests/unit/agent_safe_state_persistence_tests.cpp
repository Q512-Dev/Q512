#include "test_require.hpp"

#include "crypto/hash.hpp"
#include "core/serialize.hpp"
#include "wallet/agent_safe_adapter.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include "agent_safe_test_platform.hpp"
#include <vector>

namespace {
using namespace q512;

struct Fixture {
    explicit Fixture(const std::string& suffix)
        : root("/tmp/q512-agent-state-"+std::to_string(agent_test::Pid())+"-"+suffix),
          wallet_path(root+"/wallet.q5w"),state_path(root+"/agent.state")
    {
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        Q512_REQUIRE(agent_test::MakePrivate(root));
        Q512_REQUIRE(wallet.Create(wallet_path,"password"));
        const auto hash=OwnerCommitment(wallet.PublicKey());owner.assign(hash.begin(),hash.end());
        Restart();
    }
    ~Fixture(){adapter.reset();service.reset();wallet.Close();std::filesystem::remove_all(root);}
    WalletOutput Output(std::uint64_t marker) const {WalletOutput output;for(unsigned i=0;i<8;++i)output.outpoint.txid[i]=static_cast<Byte>(marker>>(i*8));output.output={100000,owner};output.confirmed=output.spendable=true;return output;}
    void Restart(Network network=Network::Regtest){adapter.reset();service.reset();wallet.Lock();service=std::make_unique<AgentSafeWalletService>(wallet);adapter=std::make_unique<AgentSafeWalletAdapter>(*service,"",[&]{return now;},state_path,network,[&]{return allow_write;});if(adapter->IsStateReady()){Q512_REQUIRE(adapter->CreateSession(Capability(WalletCapability::Prepare),86400,prepare));Q512_REQUIRE(adapter->CreateSession(Capability(WalletCapability::Authorize),86400,authorize));Q512_REQUIRE(adapter->CreateSession(Capability(WalletCapability::Submit),86400,submit));Q512_REQUIRE(adapter->CreateSession(Capability(WalletCapability::Read),86400,read));}}
    ManagedProposal Prepare(std::uint64_t marker,std::uint64_t ttl=1000){ManagedProposal proposal;Q512_REQUIRE(adapter->Prepare(prepare,{Output(marker)},owner,100,10,ttl,proposal));return proposal;}
    ManagedProposal PrepareRate(std::uint64_t marker,WalletFeePolicy policy){ManagedProposal proposal;Q512_REQUIRE(adapter->Prepare(prepare,{Output(marker)},owner,100,policy,1000,proposal));return proposal;}
    void Authorize(const Hash256&id){Transaction tx;Q512_REQUIRE(adapter->Authorize(authorize,id,"password",tx,RegtestParams()));Q512_REQUIRE(wallet.IsLocked());}
    ProposalStatus Status(const Hash256&id){ManagedProposal proposal;Q512_REQUIRE(adapter->ReadProposal(read,id,proposal));return proposal.status;}
    std::string root,wallet_path,state_path;std::uint64_t now{100};bool allow_write{true};Wallet wallet;Bytes owner;std::unique_ptr<AgentSafeWalletService>service;std::unique_ptr<AgentSafeWalletAdapter>adapter;std::string prepare,authorize,submit,read;
};

Bytes ReadBytes(const std::string&path){std::ifstream in(path,std::ios::binary);return Bytes(std::istreambuf_iterator<char>(in),{});}

void TestAuthorizedRestart()
{
    Fixture f("authorized");const auto proposal=f.Prepare(1);f.Authorize(proposal.proposal.id);f.Restart();Q512_REQUIRE(f.adapter->IsStateReady());Q512_REQUIRE(f.Status(proposal.proposal.id)==ProposalStatus::Authorized);Q512_REQUIRE(f.wallet.IsLocked());int calls=0;Q512_REQUIRE(f.adapter->Submit(f.submit,proposal.proposal.id,[&](const Transaction&){++calls;return NodeSubmissionResult::Accepted;}));Q512_REQUIRE(calls==1);Q512_REQUIRE(f.wallet.IsLocked());
}

void TestFeeRateRestart()
{
    Fixture f("fee-rate");const auto prepared=f.PrepareRate(11,WalletFeePolicy::Standard());Q512_REQUIRE(prepared.proposal.fee_rate_mode&&prepared.proposal.fee_priority==WalletFeePriority::Standard&&prepared.proposal.fee_rate==WALLET_STANDARD_FEE_RATE&&prepared.proposal.serialized_size>0);const auto fee=prepared.proposal.fee,size=prepared.proposal.serialized_size;f.Restart();ManagedProposal recovered;Q512_REQUIRE(f.adapter->ReadProposal(f.read,prepared.proposal.id,recovered));Q512_REQUIRE(recovered.proposal.fee_rate_mode&&recovered.proposal.fee==fee&&recovered.proposal.fee_rate==WALLET_STANDARD_FEE_RATE&&recovered.proposal.serialized_size==size);Transaction tx;Q512_REQUIRE(f.adapter->Authorize(f.authorize,prepared.proposal.id,"password",tx,RegtestParams()));Q512_REQUIRE(tx.fee==fee&&SerializeTransaction(tx).size()==size);f.Restart();Q512_REQUIRE(f.adapter->IsStateReady());Q512_REQUIRE(f.Status(prepared.proposal.id)==ProposalStatus::Authorized);
}

void TestSubmittingCrashRecovery()
{
    Fixture f("submitting");const auto proposal=f.Prepare(2);f.Authorize(proposal.proposal.id);int calls=0;try{(void)f.adapter->Submit(f.submit,proposal.proposal.id,[&](const Transaction&)->NodeSubmissionResult{++calls;throw std::runtime_error("simulated process death");});Q512_REQUIRE(false);}catch(const std::runtime_error&){}Q512_REQUIRE(calls==1);f.Restart();Q512_REQUIRE(f.adapter->IsStateReady());Q512_REQUIRE(f.Status(proposal.proposal.id)==ProposalStatus::SubmissionUncertain);calls=0;Q512_REQUIRE(!f.adapter->Submit(f.submit,proposal.proposal.id,[&](const Transaction&){++calls;return NodeSubmissionResult::Accepted;}));Q512_REQUIRE(calls==0);Q512_REQUIRE(f.service->HasPendingRecoveryArtifact(proposal.proposal.id));
}

void TestTransportUncertainRestart()
{
    Fixture f("transport");const auto proposal=f.Prepare(3);f.Authorize(proposal.proposal.id);int calls=0;Q512_REQUIRE(!f.adapter->Submit(f.submit,proposal.proposal.id,[&](const Transaction&){++calls;return NodeSubmissionResult::Uncertain;}));Q512_REQUIRE(calls==1);f.Restart();Q512_REQUIRE(f.adapter->IsStateReady());Q512_REQUIRE(f.Status(proposal.proposal.id)==ProposalStatus::SubmissionUncertain);Q512_REQUIRE(f.service->HasPendingRecoveryArtifact(proposal.proposal.id));calls=0;Q512_REQUIRE(!f.adapter->Submit(f.submit,proposal.proposal.id,[&](const Transaction&){++calls;return NodeSubmissionResult::Accepted;}));Q512_REQUIRE(calls==0);
}

void TestTerminalRestartAndNoResurrection()
{
    Fixture f("terminal");const auto submitted=f.Prepare(4);f.Authorize(submitted.proposal.id);Q512_REQUIRE(f.adapter->Submit(f.submit,submitted.proposal.id,[](const Transaction&){return NodeSubmissionResult::Accepted;}));const auto cancelled=f.Prepare(5);Q512_REQUIRE(f.adapter->Cancel(f.prepare,cancelled.proposal.id));const auto expired=f.Prepare(6,1);++f.now;f.Restart();Q512_REQUIRE(f.adapter->IsStateReady());Q512_REQUIRE(f.Status(submitted.proposal.id)==ProposalStatus::Submitted);Q512_REQUIRE(f.Status(cancelled.proposal.id)==ProposalStatus::Cancelled);Q512_REQUIRE(f.Status(expired.proposal.id)==ProposalStatus::Expired);ManagedProposal duplicate;Q512_REQUIRE(!f.adapter->Prepare(f.prepare,{f.Output(4)},f.owner,100,10,1000,duplicate));
}

void TestCorruptAndUnsafeFiles()
{
    {Fixture f("corrupt");const auto proposal=f.Prepare(7);(void)proposal;auto bytes=ReadBytes(f.state_path);bytes.resize(bytes.size()/2);{std::ofstream out(f.state_path,std::ios::binary|std::ios::trunc);out.write(reinterpret_cast<const char*>(bytes.data()),static_cast<std::streamsize>(bytes.size()));}f.Restart();Q512_REQUIRE(!f.adapter->IsStateReady());}
    {Fixture f("mode");const auto proposal=f.Prepare(8);(void)proposal;Q512_REQUIRE(agent_test::MakeShared(f.state_path));f.Restart();Q512_REQUIRE(!f.adapter->IsStateReady());}
    
#ifndef _WIN32  /* Wine cannot create symlinks */
    {Fixture f("symlink");f.adapter.reset();f.service.reset();std::filesystem::remove(f.state_path);std::filesystem::create_symlink(f.wallet_path,f.state_path);f.Restart();Q512_REQUIRE(!f.adapter->IsStateReady());}
#endif
}

void TestBinding()
{
    {Fixture f("network");const auto proposal=f.Prepare(9);(void)proposal;f.Restart(Network::Testnet);Q512_REQUIRE(!f.adapter->IsStateReady());}
    const std::string root="/tmp/q512-agent-state-binding-"+std::to_string(agent_test::Pid());std::filesystem::remove_all(root);std::filesystem::create_directories(root);Q512_REQUIRE(agent_test::MakePrivate(root));Wallet first,second;Q512_REQUIRE(first.Create(root+"/a.q5w","password"));Q512_REQUIRE(second.Create(root+"/b.q5w","password"));AgentSafeWalletService first_service(first);AgentSafeWalletAdapter first_adapter(first_service,"",[]{return 100;},root+"/state",Network::Regtest);Q512_REQUIRE(first_adapter.IsStateReady());AgentSafeWalletService second_service(second);AgentSafeWalletAdapter second_adapter(second_service,"",[]{return 100;},root+"/state",Network::Regtest);Q512_REQUIRE(!second_adapter.IsStateReady());first.Close();second.Close();std::filesystem::remove_all(root);
}

void TestAtomicFailureBeforeNode()
{
    Fixture f("atomic");const auto proposal=f.Prepare(10);f.Authorize(proposal.proposal.id);const auto before=ReadBytes(f.state_path);const std::string persisted(before.begin(),before.end());Q512_REQUIRE(persisted.find("password")==std::string::npos);Q512_REQUIRE(persisted.find(f.prepare)==std::string::npos);Q512_REQUIRE(persisted.find(f.authorize)==std::string::npos);Q512_REQUIRE(persisted.find(f.submit)==std::string::npos);f.allow_write=false;int calls=0;Q512_REQUIRE(!f.adapter->Submit(f.submit,proposal.proposal.id,[&](const Transaction&){++calls;return NodeSubmissionResult::Accepted;}));Q512_REQUIRE(calls==0);Q512_REQUIRE(f.Status(proposal.proposal.id)==ProposalStatus::Authorized);Q512_REQUIRE(ReadBytes(f.state_path)==before);for(const auto&entry:std::filesystem::directory_iterator(f.root))Q512_REQUIRE(entry.path().filename().string().find("agent.state.tmp.")==std::string::npos);f.allow_write=true;f.Restart();Q512_REQUIRE(f.adapter->IsStateReady());Q512_REQUIRE(f.Status(proposal.proposal.id)==ProposalStatus::Authorized);
}

void TestCapacityAfterRestart()
{
    Fixture f("capacity");std::vector<Hash256> ids;for(std::uint64_t i=0;i<AGENT_SAFE_MAX_ACTIVE_PROPOSALS;++i)ids.push_back(f.Prepare(1000+i).proposal.id);f.Restart();Q512_REQUIRE(f.adapter->IsStateReady());Q512_REQUIRE(f.adapter->GetActiveProposalCount()==AGENT_SAFE_MAX_ACTIVE_PROPOSALS);ManagedProposal blocked;Q512_REQUIRE(!f.adapter->Prepare(f.prepare,{f.Output(9999)},f.owner,100,10,1000,blocked));for(const auto&id:ids){Q512_REQUIRE(f.Status(id)==ProposalStatus::Prepared);Q512_REQUIRE(f.adapter->Cancel(f.prepare,id));}for(std::uint64_t i=0;i<AGENT_SAFE_MAX_TERMINAL_TOMBSTONES;++i){const auto proposal=f.Prepare(2000+i);Q512_REQUIRE(f.adapter->Cancel(f.prepare,proposal.proposal.id));}Q512_REQUIRE(f.adapter->GetRetainedTerminalCount()==AGENT_SAFE_MAX_TERMINAL_TOMBSTONES);f.Restart();Q512_REQUIRE(f.adapter->IsStateReady());Q512_REQUIRE(f.adapter->GetRetainedTerminalCount()==AGENT_SAFE_MAX_TERMINAL_TOMBSTONES);
}

void TestUncertainCapacityAfterRestart()
{
    Fixture f("uncertain-capacity");std::vector<Hash256> ids;for(std::uint64_t i=0;i<AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS;++i){const auto proposal=f.Prepare(3000+i);f.Authorize(proposal.proposal.id);Q512_REQUIRE(!f.adapter->Submit(f.submit,proposal.proposal.id,[](const Transaction&){return NodeSubmissionResult::Uncertain;}));ids.push_back(proposal.proposal.id);}f.Restart();Q512_REQUIRE(f.adapter->IsStateReady());Q512_REQUIRE(f.adapter->GetUncertainProposalCount()==AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS);Q512_REQUIRE(f.service->GetRecoverySlotCount()==AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS);const auto blocked=f.Prepare(5000);f.Authorize(blocked.proposal.id);int calls=0;Q512_REQUIRE(!f.adapter->Submit(f.submit,blocked.proposal.id,[&](const Transaction&){++calls;return NodeSubmissionResult::Uncertain;}));Q512_REQUIRE(calls==0);Q512_REQUIRE(f.Status(blocked.proposal.id)==ProposalStatus::Authorized);for(const auto&id:ids)Q512_REQUIRE(f.service->HasPendingRecoveryArtifact(id));
}
}

int main(){TestAuthorizedRestart();TestFeeRateRestart();TestSubmittingCrashRecovery();TestTransportUncertainRestart();TestTerminalRestartAndNoResurrection();TestCorruptAndUnsafeFiles();TestBinding();TestAtomicFailureBeforeNode();TestCapacityAfterRestart();TestUncertainCapacityAfterRestart();return 0;}
