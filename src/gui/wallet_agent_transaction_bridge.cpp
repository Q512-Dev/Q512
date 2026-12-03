#include "gui/wallet_agent_transaction_bridge.hpp"
#include "wallet/agent_safe_ipc_client.hpp"
#include "wallet/agent_token_store.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>

#include <algorithm>
#include <charconv>
#include <limits>

namespace q512::gui {
namespace {

PrepareResult RunPrepare(const std::string& socket,const std::filesystem::path& path,const std::string& recipient,std::uint64_t amount,std::uint64_t fee,std::uint64_t ttl)
{
    if (socket.empty() || path.empty()) return {PrepareState::NotConfigured, {}, {}, "Wallet preparation is not configured"};
    std::string token;
    if (!agent_token::Read(path,token)) return {PrepareState::AccessDenied, {}, {}, "Prepare access denied"};
    AgentSafeIpcClient client(socket);
    const QJsonObject params{{"recipient",QString::fromStdString(recipient)},{"amount",static_cast<qint64>(amount)},{"fee",static_cast<qint64>(fee)},{"ttl",static_cast<qint64>(ttl)}};
    const auto call=client.Call(token,"tx.prepare",QJsonDocument(params).toJson(QJsonDocument::Compact).toStdString(),"gui-prepare");
    std::fill(token.begin(),token.end(),'\0'); token.clear();
    return InterpretPrepareResponse(call.transport_error,call.success,call.error_code,call.result_json);
}

PrepareResult RunPrepare(const std::string& socket,const std::filesystem::path& path,const std::string& recipient,std::uint64_t amount,WalletFeePolicy policy,std::uint64_t ttl)
{
    if (socket.empty() || path.empty()) return {PrepareState::NotConfigured, {}, {}, "Wallet preparation is not configured"};
    const bool valid_policy=(policy.priority==WalletFeePriority::Slow&&policy.base_units_per_byte==WALLET_SLOW_FEE_RATE)||(policy.priority==WalletFeePriority::Standard&&policy.base_units_per_byte==WALLET_STANDARD_FEE_RATE)||(policy.priority==WalletFeePriority::Fast&&policy.base_units_per_byte==WALLET_FAST_FEE_RATE)||(policy.priority==WalletFeePriority::Custom&&policy.base_units_per_byte>0&&policy.base_units_per_byte<=static_cast<std::uint64_t>(std::numeric_limits<qint64>::max()));
    if(!valid_policy)return {PrepareState::InvalidRequest, {}, {}, "Invalid transaction request"};
    std::string priority;
    switch(policy.priority){case WalletFeePriority::Slow:priority="slow";break;case WalletFeePriority::Standard:priority="standard";break;case WalletFeePriority::Fast:priority="fast";break;case WalletFeePriority::Custom:priority="custom";break;}
    std::string token;
    if (!agent_token::Read(path,token)) return {PrepareState::AccessDenied, {}, {}, "Prepare access denied"};
    QJsonObject params{{"recipient",QString::fromStdString(recipient)},{"amount",static_cast<qint64>(amount)},{"fee_priority",QString::fromStdString(priority)},{"ttl",static_cast<qint64>(ttl)}};
    if(policy.priority==WalletFeePriority::Custom)params.insert("fee_rate",static_cast<qint64>(policy.base_units_per_byte));
    AgentSafeIpcClient client(socket);
    const auto call=client.Call(token,"tx.prepare",QJsonDocument(params).toJson(QJsonDocument::Compact).toStdString(),"gui-prepare");
    std::fill(token.begin(),token.end(),'\0');token.clear();
    return InterpretPrepareResponse(call.transport_error,call.success,call.error_code,call.result_json);
}

AuthorizeResult RunAuthorize(const std::string& socket,const std::filesystem::path& path,const std::string& proposal,std::string password)
{
    if (socket.empty() || path.empty()) { std::fill(password.begin(),password.end(),'\0'); password.clear(); return {AuthorizeState::NotConfigured, {}, {}, "Wallet authorization is not configured"}; }
    std::string token;
    if (!agent_token::Read(path,token)) { std::fill(password.begin(),password.end(),'\0'); password.clear(); return {AuthorizeState::AuthorizationFailed, {}, {}, "Authorization failed"}; }
    AgentSafeIpcClient client(socket);
    const QJsonObject params{{"proposal_id",QString::fromStdString(proposal)},{"password",QString::fromStdString(password)}};
    const auto call=client.Call(token,"tx.authorize",QJsonDocument(params).toJson(QJsonDocument::Compact).toStdString(),"gui-authorize");
    std::fill(password.begin(),password.end(),'\0'); password.clear();
    std::fill(token.begin(),token.end(),'\0'); token.clear();
    auto result=InterpretAuthorizeResponse(call.transport_error,call.success,call.error_code,call.result_json);
    if (result.state==AuthorizeState::Success && result.proposal_id!=proposal) return {AuthorizeState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    return result;
}

SubmitResult RunSubmit(const std::string& socket,const std::filesystem::path& path,const std::string& proposal)
{
    if (socket.empty() || path.empty()) return {SubmitState::NotConfigured, {}, {}, "Wallet submission is not configured"};
    std::string token;
    if (!agent_token::Read(path,token)) return {SubmitState::AccessDenied, {}, {}, "Submit access denied"};
    AgentSafeIpcClient client(socket);
    const QJsonObject params{{"proposal_id",QString::fromStdString(proposal)}};
    const auto call=client.Call(token,"tx.submit",QJsonDocument(params).toJson(QJsonDocument::Compact).toStdString(),"gui-submit");
    std::fill(token.begin(),token.end(),'\0'); token.clear();
    return InterpretSubmitResponse(call.transport_error,call.success,call.error_code,call.result_json,proposal);
}

}

std::optional<WalletFeePolicy> FeePolicyForChoice(FeePriorityChoice choice,std::uint64_t custom_rate)
{
    switch(choice){case FeePriorityChoice::Slow:return WalletFeePolicy::Slow();case FeePriorityChoice::Standard:return WalletFeePolicy::Standard();case FeePriorityChoice::Fast:return WalletFeePolicy::Fast();case FeePriorityChoice::Custom:if(custom_rate>0)return WalletFeePolicy::Custom(custom_rate);}
    return std::nullopt;
}

bool ParseCustomFeeRate(const std::string& text,std::uint64_t& rate)
{
    if(text.empty()||text.find_first_not_of("0123456789")!=std::string::npos)return false;
    std::uint64_t parsed=0;const auto result=std::from_chars(text.data(),text.data()+text.size(),parsed);if(result.ec!=std::errc{}||result.ptr!=text.data()+text.size()||parsed==0)return false;rate=parsed;return true;
}

const char* FeePriorityName(WalletFeePriority priority) noexcept
{
    switch(priority){case WalletFeePriority::Slow:return "Slow";case WalletFeePriority::Standard:return "Standard";case WalletFeePriority::Fast:return "Fast";case WalletFeePriority::Custom:return "Custom";}return "Unknown";
}

bool PreparedFeeDisplayState::Apply(std::uint64_t amount,WalletFeePolicy selected,const PrepareResult& result) noexcept
{
    Clear();
    if(!result.fee_rate_mode||result.fee_rate!=selected.base_units_per_byte||result.fee_rate==0||result.serialized_size==0||result.fee_rate>std::numeric_limits<std::uint64_t>::max()/result.serialized_size||result.fee<result.fee_rate*result.serialized_size||amount>std::numeric_limits<std::uint64_t>::max()-result.fee)return false;
    valid=true;policy=selected;fee=result.fee;fee_rate=result.fee_rate;serialized_size=result.serialized_size;total_debit=amount+result.fee;return true;
}

void PreparedFeeDisplayState::Clear() noexcept
{
    valid=false;policy=WalletFeePolicy::Standard();fee=0;fee_rate=0;serialized_size=0;total_debit=0;
}

PrepareResult InterpretPrepareResponse(const std::string& transport_error,bool success,const std::string& error_code,const std::string& result_json)
{
    if (!transport_error.empty()) return {PrepareState::AgentOffline, {}, {}, "Wallet agent unavailable"};
    if (!success) {
        if (error_code=="unauthorized" || error_code=="capability_denied") return {PrepareState::AccessDenied, {}, {}, "Prepare access denied"};
        if (error_code=="policy_denied") return {PrepareState::PolicyDenied, {}, {}, "Transaction denied by Agent-Safe policy"};
        if (error_code=="schema_error" || error_code=="invalid_request") return {PrepareState::InvalidRequest, {}, {}, "Invalid transaction request"};
        return {PrepareState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    }
    QJsonParseError error{}; const auto doc=QJsonDocument::fromJson(QByteArray::fromStdString(result_json),&error);
    if (error.error!=QJsonParseError::NoError || !doc.isObject()) return {PrepareState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    const auto object=doc.object();
    if (!object.value("proposal_id").isString() || !object.value("status").isString() || object.value("proposal_id").toString().isEmpty() || object.value("status").toString()!="prepared") return {PrepareState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    const bool any_fee=object.contains("fee")||object.contains("fee_rate")||object.contains("serialized_size");
    PrepareResult result{PrepareState::Success,object.value("proposal_id").toString().toStdString(),"prepared",{}};
    if(!any_fee)return result;
    const qint64 fee=object.value("fee").toInteger(-1),rate=object.value("fee_rate").toInteger(-1),size=object.value("serialized_size").toInteger(-1);
    if(fee<0||rate<=0||size<=0||static_cast<std::uint64_t>(rate)>std::numeric_limits<std::uint64_t>::max()/static_cast<std::uint64_t>(size)||static_cast<std::uint64_t>(fee)<static_cast<std::uint64_t>(rate)*static_cast<std::uint64_t>(size))return {PrepareState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    result.fee_rate_mode=true;result.fee=static_cast<std::uint64_t>(fee);result.fee_rate=static_cast<std::uint64_t>(rate);result.serialized_size=static_cast<std::uint64_t>(size);return result;
}

AuthorizeResult InterpretAuthorizeResponse(const std::string& transport_error,bool success,const std::string& error_code,const std::string& result_json)
{
    if (!transport_error.empty()) return {AuthorizeState::AgentOffline, {}, {}, "Wallet agent unavailable"};
    if (!success) {
        if (error_code=="expired") return {AuthorizeState::Expired, {}, {}, "Proposal expired"};
        if (error_code=="not_found") return {AuthorizeState::NotFound, {}, {}, "Proposal not found"};
        if (error_code=="invalid_state") return {AuthorizeState::InvalidState, {}, {}, "Proposal is not ready for authorization"};
        if (error_code=="schema_error" || error_code=="invalid_request") return {AuthorizeState::InvalidRequest, {}, {}, "Invalid authorization request"};
        if (error_code=="unauthorized" || error_code=="capability_denied") return {AuthorizeState::AuthorizationFailed, {}, {}, "Authorization failed"};
        return {AuthorizeState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    }
    QJsonParseError error{}; const auto doc=QJsonDocument::fromJson(QByteArray::fromStdString(result_json),&error);
    if (error.error!=QJsonParseError::NoError || !doc.isObject()) return {AuthorizeState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    const auto object=doc.object();
    if (!object.value("proposal_id").isString() || !object.value("txid").isString() || object.value("proposal_id").toString().isEmpty() || object.value("txid").toString().isEmpty()) return {AuthorizeState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    return {AuthorizeState::Success,object.value("proposal_id").toString().toStdString(),object.value("txid").toString().toStdString(),{}};
}

SubmitResult InterpretSubmitResponse(const std::string& transport_error,bool success,const std::string& error_code,const std::string& result_json,const std::string& expected_proposal_id)
{
    if (!transport_error.empty()) return {SubmitState::AgentOffline, {}, {}, "Wallet agent unavailable"};
    if (!success) {
        if (error_code=="unauthorized" || error_code=="capability_denied") return {SubmitState::AccessDenied, {}, {}, "Submit access denied"};
        if (error_code=="not_found") return {SubmitState::NotFound, {}, {}, "Proposal not found"};
        if (error_code=="expired") return {SubmitState::Expired, {}, {}, "Proposal expired"};
        if (error_code=="invalid_state") return {SubmitState::InvalidState, {}, {}, "Proposal is not authorized"};
        if (error_code=="submission_failed") return {SubmitState::SubmissionFailed, {}, {}, "Transaction submission failed"};
        if (error_code=="submission_uncertain") return {SubmitState::SubmissionUncertain, {}, {}, "Submission outcome is uncertain"};
        if (error_code=="schema_error" || error_code=="invalid_request") return {SubmitState::InvalidRequest, {}, {}, "Invalid submission request"};
        return {SubmitState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    }
    QJsonParseError error{}; const auto doc=QJsonDocument::fromJson(QByteArray::fromStdString(result_json),&error);
    if (error.error!=QJsonParseError::NoError || !doc.isObject()) return {SubmitState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    const auto object=doc.object();
    if (!object.value("proposal_id").isString() || !object.value("status").isString() || object.value("proposal_id").toString().isEmpty() || object.value("status").toString()!="submitted") return {SubmitState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    if (!expected_proposal_id.empty() && object.value("proposal_id").toString().toStdString()!=expected_proposal_id) return {SubmitState::InvalidResponse, {}, {}, "Invalid wallet-agent response"};
    return {SubmitState::Success,object.value("proposal_id").toString().toStdString(),"submitted",{}};
}

bool ParseQ512Amount(const std::string&t,std::uint64_t&out){if(t.empty()||t[0]=='-'||t.find_first_not_of("0123456789.")!=std::string::npos)return false;const auto dot=t.find('.');if(dot!=std::string::npos&&t.find('.',dot+1)!=std::string::npos)return false;const std::string whole=t.substr(0,dot),fraction=dot==std::string::npos?"":t.substr(dot+1);if(whole.empty()||fraction.size()>8)return false;std::uint64_t w=0,f=0;auto parse=[](const std::string&s,std::uint64_t&v){if(s.empty()){v=0;return true;}const auto r=std::from_chars(s.data(),s.data()+s.size(),v);return r.ec==std::errc{}&&r.ptr==s.data()+s.size();};constexpr auto maximum=static_cast<std::uint64_t>(std::numeric_limits<qint64>::max());if(!parse(whole,w)||!parse(fraction,f)||w>maximum/100000000)return false;for(size_t i=fraction.size();i<8;++i)f*=10;if(f>maximum-w*100000000)return false;out=w*100000000+f;return true;}

WalletAgentTransactionBridge::WalletAgentTransactionBridge(std::string socket,std::filesystem::path prepare_token,std::filesystem::path authorize_token,std::filesystem::path submit_token,QObject*p):QObject(p),socket_path_(std::move(socket)),prepare_token_path_(std::move(prepare_token)),authorize_token_path_(std::move(authorize_token)),submit_token_path_(std::move(submit_token)){qRegisterMetaType<PrepareResult>();qRegisterMetaType<AuthorizeResult>();qRegisterMetaType<SubmitResult>();}
WalletAgentTransactionBridge::~WalletAgentTransactionBridge(){if(worker_){worker_->requestInterruption();worker_->wait();}}
bool WalletAgentTransactionBridge::Busy()const noexcept{return busy_.load();}
void WalletAgentTransactionBridge::Prepare(std::string recipient,std::uint64_t amount,std::uint64_t fee,std::uint64_t ttl){if(busy_.exchange(true)){emit PrepareFinished({PrepareState::Busy,{}, {},"Preparation already in progress"});return;}if(worker_){if(!worker_->isFinished()){busy_.store(false);return;}delete worker_;worker_=nullptr;}worker_=QThread::create([this,recipient=std::move(recipient),amount,fee,ttl]{auto result=RunPrepare(socket_path_,prepare_token_path_,recipient,amount,fee,ttl);QMetaObject::invokeMethod(this,[this,result=std::move(result)]{busy_.store(false);emit PrepareFinished(result);},Qt::QueuedConnection);});worker_->setParent(this);worker_->start();}
void WalletAgentTransactionBridge::Prepare(std::string recipient,std::uint64_t amount,WalletFeePolicy fee_policy,std::uint64_t ttl){if(busy_.exchange(true)){emit PrepareFinished({PrepareState::Busy,{}, {},"Preparation already in progress"});return;}if(worker_){if(!worker_->isFinished()){busy_.store(false);return;}delete worker_;worker_=nullptr;}worker_=QThread::create([this,recipient=std::move(recipient),amount,fee_policy,ttl]{auto result=RunPrepare(socket_path_,prepare_token_path_,recipient,amount,fee_policy,ttl);QMetaObject::invokeMethod(this,[this,result=std::move(result)]{busy_.store(false);emit PrepareFinished(result);},Qt::QueuedConnection);});worker_->setParent(this);worker_->start();}
void WalletAgentTransactionBridge::Authorize(std::string proposal,std::string password){if(busy_.exchange(true)){std::fill(password.begin(),password.end(),'\0');password.clear();emit AuthorizeFinished({AuthorizeState::Busy,{}, {},"Transaction operation already in progress"});return;}if(worker_){if(!worker_->isFinished()){std::fill(password.begin(),password.end(),'\0');password.clear();busy_.store(false);return;}delete worker_;worker_=nullptr;}worker_=QThread::create([this,proposal=std::move(proposal),password=std::move(password)]()mutable{auto result=RunAuthorize(socket_path_,authorize_token_path_,proposal,std::move(password));QMetaObject::invokeMethod(this,[this,result=std::move(result)]{busy_.store(false);emit AuthorizeFinished(result);},Qt::QueuedConnection);});worker_->setParent(this);worker_->start();}
void WalletAgentTransactionBridge::Submit(std::string proposal){if(busy_.exchange(true)){emit SubmitFinished({SubmitState::Busy,{}, {},"Transaction operation already in progress"});return;}if(worker_){if(!worker_->isFinished()){busy_.store(false);return;}delete worker_;worker_=nullptr;}worker_=QThread::create([this,proposal=std::move(proposal)]{auto result=RunSubmit(socket_path_,submit_token_path_,proposal);QMetaObject::invokeMethod(this,[this,result=std::move(result)]{busy_.store(false);emit SubmitFinished(result);},Qt::QueuedConnection);});worker_->setParent(this);worker_->start();}

}
