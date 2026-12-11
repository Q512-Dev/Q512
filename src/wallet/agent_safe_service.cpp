#include "wallet/agent_safe_service.hpp"
#include "wallet/cargo_read.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include <openssl/crypto.h>
#include <algorithm>
#include <set>
namespace q512 { namespace {
bool ValidFeePolicy(WalletFeePolicy policy){switch(policy.priority){case WalletFeePriority::Slow:return policy.base_units_per_byte==WALLET_SLOW_FEE_RATE;case WalletFeePriority::Standard:return policy.base_units_per_byte==WALLET_STANDARD_FEE_RATE;case WalletFeePriority::Fast:return policy.base_units_per_byte==WALLET_FAST_FEE_RATE;case WalletFeePriority::Custom:return policy.base_units_per_byte>0;}return false;}
std::vector<WalletOutput> SelectedOutputs(const std::vector<WalletOutput>&available,const Transaction&tx){std::vector<WalletOutput> selected;for(const auto&input:tx.inputs){const auto it=std::find_if(available.begin(),available.end(),[&](const auto&output){return output.outpoint==input.previous;});if(it==available.end())return {};selected.push_back(*it);}return selected;}
bool SamePreparedPolicy(const TransactionProposal&p,const WalletFeeResult&r){return p.fee_rate_mode&&p.serialized_size>0&&p.fee_priority==r.priority&&p.fee_rate==r.base_units_per_byte&&p.fee==r.fee&&p.serialized_size==r.serialized_size&&p.fee_rate<=static_cast<std::uint64_t>(MAX_MONEY)/p.serialized_size&&p.fee>=p.fee_rate*p.serialized_size;}
}
AgentSafeWalletService::AgentSafeWalletService(Wallet& wallet, SpendingPolicy policy):wallet_(wallet),policy_(std::move(policy)){}
AgentSafeWalletInfo AgentSafeWalletService::ReadInfo(Network network,const std::vector<WalletOutput>& outputs)const{AgentSafeWalletInfo i;i.address=wallet_.Address(network);const auto h=OwnerCommitment(wallet_.PublicKey());i.ownership_commitment.assign(h.begin(),h.end());i.balance=wallet_.Balance(outputs);i.history=wallet_.History();return i;}
bool AgentSafeWalletService::Prepare(const std::vector<WalletOutput>& available,const Bytes& recipient,Amount amount,std::uint64_t fee,TransactionProposal& out){
 if(available.empty()||available.size()>1000||!MoneyRange(amount)||amount<=0||amount>policy_.maximum_amount||fee>policy_.maximum_fee||recipient.size()!=LEGACY_OWNER_COMMITMENT_SIZE||(!policy_.allowed_recipients.empty()&&!policy_.allowed_recipients.contains(recipient))||static_cast<std::uint64_t>(amount)>static_cast<std::uint64_t>(MAX_MONEY)-fee)return false;
 const auto oh=OwnerCommitment(wallet_.PublicKey());const Bytes owner(oh.begin(),oh.end());Transaction tx;tx.version=TRANSACTION_VERSION;tx.public_key=wallet_.PublicKey();std::uint64_t total=0;std::set<OutPoint> seen;std::vector<WalletOutput> chosen;
 for(const auto& c:available){if(!c.confirmed||!c.spendable||c.output.script!=owner||!MoneyRange(c.output.value)||!seen.insert(c.outpoint).second)continue;total+=static_cast<std::uint64_t>(c.output.value);tx.inputs.push_back({c.outpoint});chosen.push_back(c);if(total>=static_cast<std::uint64_t>(amount)+fee)break;}
 const auto required=static_cast<std::uint64_t>(amount)+fee;if(total<required||tx.inputs.empty()||total>static_cast<std::uint64_t>(MAX_MONEY))return false;tx.outputs.push_back({amount,recipient});if(total>required)tx.outputs.push_back({static_cast<Amount>(total-required),owner});tx.fee=fee;
 TransactionProposal p;p.recipient=recipient;p.amount=amount;p.fee=fee;p.change=static_cast<Amount>(total-required);p.total_input=static_cast<Amount>(total);p.total_output=static_cast<Amount>(total-fee);p.outputs=tx.outputs;for(const auto& i:tx.inputs)p.selected_inputs.push_back(i.previous);p.canonical_unsigned=SerializeTransaction(tx);p.id=Hash256Bytes(p.canonical_unsigned);
 if(std::any_of(proposals_.begin(),proposals_.end(),[&](const auto& x){return x.view.id==p.id;}))return false;
 const auto active=std::count_if(proposals_.begin(),proposals_.end(),[](const auto& proposal){return !proposal.uncertain;});if(active>=AGENT_SAFE_MAX_ACTIVE_PROPOSALS)return false;
 proposals_.push_back({p,chosen,tx,{},{},false,false});out=p;return true;}
bool AgentSafeWalletService::Prepare(const std::vector<WalletOutput>&available,const Bytes&recipient,Amount amount,WalletFeePolicy fee_policy,TransactionProposal&out){
 if(available.empty()||available.size()>1000||!MoneyRange(amount)||amount<=0||amount>policy_.maximum_amount||recipient.size()!=LEGACY_OWNER_COMMITMENT_SIZE||(!policy_.allowed_recipients.empty()&&!policy_.allowed_recipients.contains(recipient))||!ValidFeePolicy(fee_policy))return false;
 Transaction tx;WalletFeeResult result;if(!wallet_.PrepareSpendWithFeeRate(available,recipient,amount,fee_policy,tx,result)||result.fee>policy_.maximum_fee)return false;
 auto chosen=SelectedOutputs(available,tx);if(chosen.size()!=tx.inputs.size())return false;std::uint64_t total=0;for(const auto&output:chosen){const auto value=static_cast<std::uint64_t>(output.output.value);if(value>static_cast<std::uint64_t>(MAX_MONEY)-total)return false;total+=value;}
 TransactionProposal p;p.recipient=recipient;p.amount=amount;p.fee=result.fee;p.change=static_cast<Amount>(total-static_cast<std::uint64_t>(amount)-result.fee);p.total_input=static_cast<Amount>(total);p.total_output=static_cast<Amount>(total-result.fee);p.outputs=tx.outputs;for(const auto&i:tx.inputs)p.selected_inputs.push_back(i.previous);p.canonical_unsigned=SerializeTransaction(tx);p.id=Hash256Bytes(p.canonical_unsigned);p.fee_rate_mode=true;p.fee_priority=result.priority;p.fee_rate=result.base_units_per_byte;p.serialized_size=static_cast<std::uint64_t>(result.serialized_size);
 if(std::any_of(proposals_.begin(),proposals_.end(),[&](const auto&x){return x.view.id==p.id;}))return false;const auto active=std::count_if(proposals_.begin(),proposals_.end(),[](const auto&proposal){return !proposal.uncertain;});if(active>=AGENT_SAFE_MAX_ACTIVE_PROPOSALS)return false;proposals_.push_back({p,std::move(chosen),tx,{},{},false,false});out=p;return true;}
bool AgentSafeWalletService::Authorize(const Hash256& id,const std::string& password,Transaction& out,const ChainParams& params){auto it=std::find_if(proposals_.begin(),proposals_.end(),[&](const auto& p){return p.view.id==id;});if(it==proposals_.end()||password.empty())return false;wallet_.Lock();if(!wallet_.Unlock(password))return false;Transaction signed_tx;if(it->view.fee_rate_mode){WalletFeeResult result;const WalletFeePolicy policy{it->view.fee_priority,it->view.fee_rate};if(!ValidFeePolicy(policy)||!wallet_.CreateSpendWithFeeRate(it->available,it->view.recipient,it->view.amount,policy,signed_tx,result,params)||!SamePreparedPolicy(it->view,result)||SerializeTransaction(signed_tx).size()!=it->view.serialized_size){wallet_.Lock();return false;}}else if(!wallet_.CreateSpend(it->available,it->view.recipient,it->view.amount,it->view.fee,signed_tx,params)){wallet_.Lock();return false;}Transaction unsigned_copy=signed_tx;unsigned_copy.signature.clear();if(SerializeTransaction(unsigned_copy)!=it->view.canonical_unsigned){wallet_.Lock();return false;}PendingHistoryArtifact artifact;if(!wallet_.PreparePendingHistoryArtifact(id,signed_tx,password,artifact,params)){wallet_.Lock();return false;}it->authorized=signed_tx;it->artifact=std::move(artifact);out=signed_tx;wallet_.Lock();return true;}
bool AgentSafeWalletService::ReserveSubmissionRecovery(const Hash256&id){auto it=std::find_if(proposals_.begin(),proposals_.end(),[&](const auto&p){return p.view.id==id;});if(it==proposals_.end()||it->uncertain||!it->authorized||!it->artifact)return false;if(it->recovery_reserved)return true;if(GetRecoverySlotCount()>=AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS)return false;it->recovery_reserved=true;return true;}
AgentSubmissionResult AgentSafeWalletService::SubmitDetailed(const Hash256& id,const Submitter& submitter){auto it=std::find_if(proposals_.begin(),proposals_.end(),[&](const auto& p){return p.view.id==id;});if(it!=proposals_.end()&&it->uncertain)return AgentSubmissionResult::SubmissionUncertain;if(it==proposals_.end()||!it->authorized||!it->artifact||!submitter)return AgentSubmissionResult::Rejected;if(!it->recovery_reserved&&!ReserveSubmissionRecovery(id))return AgentSubmissionResult::Rejected;it=std::find_if(proposals_.begin(),proposals_.end(),[&](const auto& p){return p.view.id==id;});const auto submitted=submitter(*it->authorized);if(submitted==NodeSubmissionResult::Rejected){it->recovery_reserved=false;return AgentSubmissionResult::Rejected;}if(submitted==NodeSubmissionResult::Uncertain){it->uncertain=true;return AgentSubmissionResult::SubmissionUncertain;}if(!wallet_.CommitPendingHistoryArtifact(*it->artifact,id,*it->authorized)){it->uncertain=true;return AgentSubmissionResult::HistoryCommitFailed;}RemoveProposal(it);return AgentSubmissionResult::Submitted;}
bool AgentSafeWalletService::Submit(const Hash256& id,const Submitter& submitter){return SubmitDetailed(id,submitter)==AgentSubmissionResult::Submitted;}
bool AgentSafeWalletService::InvalidateProposal(const Hash256& id){auto it=std::find_if(proposals_.begin(),proposals_.end(),[&](const auto& p){return p.view.id==id;});if(it==proposals_.end()||it->uncertain)return false;RemoveProposal(it);return true;}
void AgentSafeWalletService::RemoveProposal(std::vector<PendingProposal>::iterator proposal){if(proposal->artifact){auto& encrypted=proposal->artifact->encrypted_wallet_file;if(!encrypted.empty())OPENSSL_cleanse(encrypted.data(),encrypted.size());encrypted.clear();proposal->artifact.reset();}proposal->authorized.reset();proposals_.erase(proposal);}
std::size_t AgentSafeWalletService::GetPendingProposalCount()const noexcept{return proposals_.size();}
std::size_t AgentSafeWalletService::GetUncertainProposalCount()const noexcept{return static_cast<std::size_t>(std::count_if(proposals_.begin(),proposals_.end(),[](const auto& proposal){return proposal.uncertain;}));}
std::size_t AgentSafeWalletService::GetRecoverySlotCount()const noexcept{return static_cast<std::size_t>(std::count_if(proposals_.begin(),proposals_.end(),[](const auto& proposal){return proposal.uncertain||proposal.recovery_reserved;}));}
bool AgentSafeWalletService::HasPendingRecoveryArtifact(const Hash256&id)const{const auto it=std::find_if(proposals_.begin(),proposals_.end(),[&](const auto& proposal){return proposal.view.id==id;});return it!=proposals_.end()&&it->uncertain&&it->authorized.has_value()&&it->artifact.has_value()&&!it->artifact->encrypted_wallet_file.empty();}
bool AgentSafeWalletService::UpdatePolicy(const SpendingPolicy& policy){if(!MoneyRange(policy.maximum_amount)||policy.maximum_amount<=0||policy.maximum_fee>static_cast<std::uint64_t>(MAX_MONEY)||policy.allowed_recipients.size()>128)return false;for(const auto& recipient:policy.allowed_recipients)if(recipient.size()!=LEGACY_OWNER_COMMITMENT_SIZE)return false;policy_=policy;return true;}

AgentSafeWalletService::~AgentSafeWalletService()
{
    if (!cargo_password_.empty()) OPENSSL_cleanse(cargo_password_.data(), cargo_password_.size());
}

void AgentSafeWalletService::SetCargoPassword(const std::string& password)
{
    if (!cargo_password_.empty()) OPENSSL_cleanse(cargo_password_.data(), cargo_password_.size());
    cargo_password_ = password;
}

CargoReadStatus AgentSafeWalletService::ReadCargo(const Transaction& transaction, CargoReadResult& result) const
{
    CargoReadStatus status = ReadCargoForWallet(wallet_, transaction, result);
    if (status != CargoReadStatus::WalletLocked || cargo_password_.empty()) return status;
    /* The payload carries cargo and the wallet is locked: unlock for this one
       read. The guard locks the wallet again however this function exits. */
    struct Relock {
        Wallet& wallet;
        ~Relock() { wallet.Lock(); }
    } relock{wallet_};
    if (!wallet_.Unlock(cargo_password_)) return CargoReadStatus::WalletLocked;
    return ReadCargoForWallet(wallet_, transaction, result);
}
}
