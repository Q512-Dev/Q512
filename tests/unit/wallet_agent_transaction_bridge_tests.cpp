#include "gui/wallet_agent_transaction_bridge.hpp"
#include "test_require.hpp"
#include <limits>
using namespace q512::gui;
int main(){std::uint64_t value=0;Q512_REQUIRE(ParseQ512Amount("1",value)&&value==100000000);Q512_REQUIRE(ParseQ512Amount("1.0",value)&&value==100000000);Q512_REQUIRE(ParseQ512Amount("1.25000000",value)&&value==125000000);Q512_REQUIRE(ParseQ512Amount("0.00000001",value)&&value==1);for(const auto* invalid:{"","-1","1e2","1,0","1.000000000","x",".","1..0","92233720369"})Q512_REQUIRE(!ParseQ512Amount(invalid,value));
Q512_REQUIRE(DEFAULT_FEE_PRIORITY_CHOICE==FeePriorityChoice::Standard);
const auto slow=FeePolicyForChoice(FeePriorityChoice::Slow),standard=FeePolicyForChoice(FeePriorityChoice::Standard),fast_policy=FeePolicyForChoice(FeePriorityChoice::Fast);Q512_REQUIRE(slow&&slow->priority==q512::WalletFeePriority::Slow&&slow->base_units_per_byte==q512::WALLET_SLOW_FEE_RATE);Q512_REQUIRE(standard&&standard->priority==q512::WalletFeePriority::Standard&&standard->base_units_per_byte==q512::WALLET_STANDARD_FEE_RATE);Q512_REQUIRE(fast_policy&&fast_policy->priority==q512::WalletFeePriority::Fast&&fast_policy->base_units_per_byte==q512::WALLET_FAST_FEE_RATE);
std::uint64_t custom_rate=0;Q512_REQUIRE(ParseCustomFeeRate("7",custom_rate)&&custom_rate==7);for(const auto* invalid:{"","0","-1","1.5"," 2","2 ","18446744073709551616"})Q512_REQUIRE(!ParseCustomFeeRate(invalid,custom_rate));const auto custom=FeePolicyForChoice(FeePriorityChoice::Custom,7);Q512_REQUIRE(custom&&custom->priority==q512::WalletFeePriority::Custom&&custom->base_units_per_byte==7);Q512_REQUIRE(!FeePolicyForChoice(FeePriorityChoice::Custom));
const auto success=InterpretPrepareResponse("",true,"",R"({"proposal_id":"proposal-1","status":"prepared"})");Q512_REQUIRE(success.state==PrepareState::Success&&success.proposal_id=="proposal-1"&&success.status=="prepared");
const auto rate_success=InterpretPrepareResponse("",true,"",R"({"proposal_id":"proposal-2","status":"prepared","fee":10818,"fee_rate":2,"serialized_size":5409})");Q512_REQUIRE(rate_success.state==PrepareState::Success&&rate_success.fee_rate_mode&&rate_success.fee==10818&&rate_success.fee_rate==2&&rate_success.serialized_size==5409);
PreparedFeeDisplayState display;Q512_REQUIRE(!display.valid&&display.policy.priority==q512::WalletFeePriority::Standard);Q512_REQUIRE(display.Apply(100000000,q512::WalletFeePolicy::Standard(),rate_success));Q512_REQUIRE(display.valid&&display.fee==10818&&display.total_debit==100010818&&display.policy.priority==q512::WalletFeePriority::Standard);const auto immutable_priority=display.policy.priority;const auto immutable_fee=display.fee;const auto fast=FeePolicyForChoice(FeePriorityChoice::Fast);Q512_REQUIRE(fast&&display.policy.priority==immutable_priority&&display.fee==immutable_fee);display.Clear();Q512_REQUIRE(!display.valid&&display.fee==0&&display.total_debit==0);Q512_REQUIRE(display.Apply(100000000,q512::WalletFeePolicy::Standard(),rate_success));display.Clear();Q512_REQUIRE(!display.valid);Q512_REQUIRE(!display.Apply(std::numeric_limits<std::uint64_t>::max(),q512::WalletFeePolicy::Standard(),rate_success));Q512_REQUIRE(!display.Apply(100000000,q512::WalletFeePolicy::Slow(),rate_success));
Q512_REQUIRE(InterpretPrepareResponse("",true,"",R"({"proposal_id":"proposal-2","status":"prepared","fee":10818,"fee_rate":2})").state==PrepareState::InvalidResponse);
Q512_REQUIRE(InterpretPrepareResponse("",true,"",R"({"proposal_id":"proposal-2","status":"prepared","fee":10818,"fee_rate":0,"serialized_size":5409})").state==PrepareState::InvalidResponse);
Q512_REQUIRE(InterpretPrepareResponse("",true,"",R"({"proposal_id":"proposal-2","status":"prepared","fee":10817,"fee_rate":2,"serialized_size":5409})").state==PrepareState::InvalidResponse);
Q512_REQUIRE(InterpretPrepareResponse("",false,"policy_denied","").state==PrepareState::PolicyDenied);
Q512_REQUIRE(InterpretPrepareResponse("",false,"unauthorized","").state==PrepareState::AccessDenied);
Q512_REQUIRE(InterpretPrepareResponse("",false,"capability_denied","").state==PrepareState::AccessDenied);
const std::string secret="raw-prepare-token";const auto offline=InterpretPrepareResponse(secret,false,"","");Q512_REQUIRE(offline.state==PrepareState::AgentOffline&&offline.diagnostic.find(secret)==std::string::npos);
Q512_REQUIRE(InterpretPrepareResponse("",true,"",R"({"proposal_id":"proposal-1"})").state==PrepareState::InvalidResponse);
Q512_REQUIRE(InterpretPrepareResponse("",true,"","not-json").state==PrepareState::InvalidResponse);
const auto authorized=InterpretAuthorizeResponse("",true,"",R"({"proposal_id":"proposal-1","txid":"tx-1"})");Q512_REQUIRE(authorized.state==AuthorizeState::Success&&authorized.proposal_id=="proposal-1"&&authorized.txid=="tx-1");
Q512_REQUIRE(InterpretAuthorizeResponse("",true,"",R"({"proposal_id":"proposal-1","txid":""})").state==AuthorizeState::InvalidResponse);
Q512_REQUIRE(InterpretAuthorizeResponse("",true,"",R"({"proposal_id":"proposal-1"})").state==AuthorizeState::InvalidResponse);
Q512_REQUIRE(InterpretAuthorizeResponse("",false,"expired","").state==AuthorizeState::Expired);
Q512_REQUIRE(InterpretAuthorizeResponse("",false,"not_found","").state==AuthorizeState::NotFound);
Q512_REQUIRE(InterpretAuthorizeResponse("",false,"invalid_state","").state==AuthorizeState::InvalidState);
Q512_REQUIRE(InterpretAuthorizeResponse("",false,"unauthorized","").state==AuthorizeState::AuthorizationFailed);
Q512_REQUIRE(InterpretAuthorizeResponse("",false,"capability_denied","").state==AuthorizeState::AuthorizationFailed);
const std::string password="wallet-password";const auto unavailable=InterpretAuthorizeResponse(password,false,"","");Q512_REQUIRE(unavailable.state==AuthorizeState::AgentOffline&&unavailable.diagnostic.find(password)==std::string::npos);
Q512_REQUIRE(InterpretAuthorizeResponse("",true,"","not-json").state==AuthorizeState::InvalidResponse);
const auto submitted=InterpretSubmitResponse("",true,"",R"({"proposal_id":"proposal-1","status":"submitted"})");Q512_REQUIRE(submitted.state==SubmitState::Success&&submitted.proposal_id=="proposal-1"&&submitted.status=="submitted");
Q512_REQUIRE(InterpretSubmitResponse("",true,"",R"({"proposal_id":"proposal-2","status":"submitted"})","proposal-1").state==SubmitState::InvalidResponse);
Q512_REQUIRE(InterpretSubmitResponse("",true,"",R"({"status":"submitted"})").state==SubmitState::InvalidResponse);
Q512_REQUIRE(InterpretSubmitResponse("",true,"",R"({"proposal_id":"proposal-1","status":"authorized"})").state==SubmitState::InvalidResponse);
Q512_REQUIRE(InterpretSubmitResponse("",false,"unauthorized","").state==SubmitState::AccessDenied);
Q512_REQUIRE(InterpretSubmitResponse("",false,"capability_denied","").state==SubmitState::AccessDenied);
Q512_REQUIRE(InterpretSubmitResponse("",false,"not_found","").state==SubmitState::NotFound);
Q512_REQUIRE(InterpretSubmitResponse("",false,"expired","").state==SubmitState::Expired);
Q512_REQUIRE(InterpretSubmitResponse("",false,"invalid_state","").state==SubmitState::InvalidState);
Q512_REQUIRE(InterpretSubmitResponse("",false,"submission_failed","").state==SubmitState::SubmissionFailed);
const auto uncertain=InterpretSubmitResponse("",false,"submission_uncertain","");Q512_REQUIRE(uncertain.state==SubmitState::SubmissionUncertain);
const std::string submit_secret="raw-submit-token";const auto submit_offline=InterpretSubmitResponse(submit_secret,false,"","");Q512_REQUIRE(submit_offline.state==SubmitState::AgentOffline&&submit_offline.diagnostic.find(submit_secret)==std::string::npos);
Q512_REQUIRE(InterpretSubmitResponse("",true,"","not-json").state==SubmitState::InvalidResponse);
}
