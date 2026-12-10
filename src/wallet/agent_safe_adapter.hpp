#pragma once
#include "wallet/cargo_read.hpp"
#include "wallet/agent_safe_service.hpp"
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
namespace q512 {
enum class WalletCapability:std::uint32_t{Read=1,Prepare=2,Authorize=4,Submit=8,Admin=16};
using AdapterCapabilities=std::uint32_t;
constexpr AdapterCapabilities Capability(WalletCapability c){return static_cast<AdapterCapabilities>(c);}
enum class ProposalStatus:std::uint8_t{Prepared,Authorized,Submitting,Submitted,SubmissionUncertain,Cancelled,Expired};
enum class AdapterLookupResult:std::uint8_t{Ok,Unauthorized,CapabilityDenied,NotFound};
struct ManagedProposal{TransactionProposal proposal;std::uint64_t created_at{0};std::uint64_t expires_at{0};ProposalStatus status{ProposalStatus::Prepared};};
struct WalletAuditEvent{std::uint64_t id{0};std::uint64_t timestamp{0};std::string action;bool success{false};Hash256 proposal_id{};};
class AgentSafeWalletAdapter{
public:
 using Clock=std::function<std::uint64_t()>;
 using StateWriteHook=std::function<bool()>;
 AgentSafeWalletAdapter(AgentSafeWalletService& service,std::string audit_path,Clock clock,std::string state_path={},Network network=Network::Mainnet,StateWriteHook state_write_hook={});
 bool IsStateReady() const noexcept { return state_ready_; }
 bool CreateSession(AdapterCapabilities capabilities,std::uint64_t ttl,std::string& token);
 bool BootstrapSession(const std::string& token,AdapterCapabilities capabilities,std::uint64_t ttl);
 bool RevokeSession(const std::string& admin_token,const std::string& token);
 bool AuthorizeAdmin(const std::string& token);
 AdapterLookupResult CheckAccess(const std::string& token,WalletCapability capability);
 AdapterLookupResult InspectProposal(const std::string& token,WalletCapability capability,const Hash256& id,ManagedProposal& proposal);
 CargoReadStatus ReadCargo(const std::string& token,const Transaction& transaction,CargoReadResult& result);
 bool ReadInfo(const std::string& token,Network network,const std::vector<WalletOutput>& outputs,AgentSafeWalletInfo& info);
 bool Prepare(const std::string& token,const std::vector<WalletOutput>& outputs,const Bytes& recipient,Amount amount,std::uint64_t fee,std::uint64_t ttl,ManagedProposal& proposal);
 bool Prepare(const std::string& token,const std::vector<WalletOutput>& outputs,const Bytes& recipient,Amount amount,WalletFeePolicy fee_policy,std::uint64_t ttl,ManagedProposal& proposal);
 bool Authorize(const std::string& token,const Hash256& id,const std::string& password,Transaction& transaction,const ChainParams& params=MainnetParams());
 bool Submit(const std::string& token,const Hash256& id,const AgentSafeWalletService::Submitter& submitter);
 bool Cancel(const std::string& token,const Hash256& id);
 bool ReadProposal(const std::string& token,const Hash256& id,ManagedProposal& proposal);
 bool ReadPolicy(const std::string& token,SpendingPolicy& policy);
 bool UpdatePolicy(const std::string& token,const SpendingPolicy& policy);
 bool ReadAudit(const std::string& token,std::size_t maximum,std::vector<WalletAuditEvent>& events);
 std::size_t GetActiveProposalCount() const;
 std::size_t GetRetainedTerminalCount() const;
 std::size_t GetUncertainProposalCount() const;
private:
 struct Session{Hash256 token_hash{};AdapterCapabilities capabilities{0};std::uint64_t expires_at{0};};
 AdapterLookupResult AuthenticateResult(const std::string&,WalletCapability); bool Authenticate(const std::string&,WalletCapability); ManagedProposal* Find(const Hash256&); void Expire(); void PruneTerminalTombstones(); std::size_t ActiveProposalCount() const; void MakeTerminal(ManagedProposal&,ProposalStatus); void Audit(std::string,bool,const Hash256& id = Hash256{}); void LoadAudit(); void SaveAudit()const; bool SaveState() const; bool LoadState();
 AgentSafeWalletService& service_;std::string audit_path_;Clock clock_;std::string state_path_;Network network_;StateWriteHook state_write_hook_;bool state_ready_{true};mutable std::mutex mutex_;std::mutex service_mutex_;std::vector<Session> sessions_;std::vector<ManagedProposal> proposals_;std::vector<WalletAuditEvent> audit_;std::uint64_t next_event_{1};
};
}
