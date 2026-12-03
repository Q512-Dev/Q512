#include "gui/wallet_agent_bridge.hpp"
#include "wallet/agent_safe_ipc_client.hpp"
#include "wallet/agent_token_store.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>

namespace q512::gui { namespace {

bool Unsigned(const QJsonValue& value, std::uint64_t& out)
{
    if (!value.isDouble()) return false;
    const double number=value.toDouble();
    if (!std::isfinite(number) || number<0 || std::floor(number)!=number || number>9007199254740991.0) return false;
    out=static_cast<std::uint64_t>(number);
    return true;
}

bool Object(const std::string& json, QJsonObject& out)
{
    QJsonParseError error{};
    const auto document=QJsonDocument::fromJson(QByteArray::fromStdString(json),&error);
    if (error.error!=QJsonParseError::NoError || !document.isObject()) return false;
    out=document.object();
    return true;
}

WalletAgentSnapshot Collect(const std::string& socket_path,const std::filesystem::path& token_path)
{
    WalletAgentSnapshot snapshot;
    if (socket_path.empty() || token_path.empty()) { snapshot.diagnostic="Wallet agent is not configured"; return snapshot; }
    std::string token;
    if (!agent_token::Read(token_path,token)) { snapshot.state=WalletAgentState::AccessDenied; snapshot.diagnostic="Wallet access is unavailable"; return snapshot; }
    AgentSafeIpcClient client(socket_path);
    const auto policy=client.Call(token,"policy.get","{}","gui-policy");
    if (!policy.transport_error.empty()) { snapshot.state=WalletAgentState::AgentOffline; snapshot.diagnostic="Wallet agent is offline"; }
    else if (!policy.success && (policy.error_code=="unauthorized" || policy.error_code=="capability_denied")) { snapshot.state=WalletAgentState::AccessDenied; snapshot.diagnostic="Wallet access was denied"; }
    else if (!policy.success) { snapshot.state=WalletAgentState::InvalidResponse; snapshot.diagnostic="Wallet agent returned an invalid response"; }
    else {
        QJsonObject object;
        if (!Object(policy.result_json,object) || !Unsigned(object.value("maximum_amount"),snapshot.maximum_amount) || !Unsigned(object.value("maximum_fee"),snapshot.maximum_fee) || !object.value("allowed_recipients").isArray()) {
            snapshot.state=WalletAgentState::InvalidResponse; snapshot.diagnostic="Wallet policy response was invalid";
        } else {
            snapshot.allowed_recipient_count=static_cast<std::size_t>(object.value("allowed_recipients").toArray().size());
            const auto info=client.Call(token,"wallet.info","{}","gui-info");
            const auto balance=client.Call(token,"wallet.balance","{}","gui-balance");
            const auto history=client.Call(token,"wallet.history","{}","gui-history");
            const auto access_denied=[](const AgentSafeIpcClientResult& result){return !result.success&&(result.error_code=="unauthorized"||result.error_code=="capability_denied");};
            if (access_denied(info)||access_denied(balance)||access_denied(history)) { snapshot.state=WalletAgentState::AccessDenied; snapshot.diagnostic="Wallet access was denied"; }
            else if (!info.success || !balance.success || !history.success) { snapshot.state=WalletAgentState::NodeDataUnavailable; snapshot.diagnostic="Wallet node data is unavailable"; }
            else {
                QJsonObject i,b,h;
                if (!Object(info.result_json,i) || !i.value("address").isString() || !i.value("ownership_commitment").isString() || !Object(balance.result_json,b) || !Unsigned(b.value("confirmed"),snapshot.confirmed) || !Unsigned(b.value("spendable"),snapshot.spendable) || !Object(history.result_json,h) || !Unsigned(h.value("count"),snapshot.history_count)) {
                    snapshot.state=WalletAgentState::InvalidResponse; snapshot.diagnostic="Wallet data response was invalid";
                } else { snapshot.address=i.value("address").toString().toStdString(); snapshot.ownership_commitment=i.value("ownership_commitment").toString().toStdString(); snapshot.state=WalletAgentState::Ready; snapshot.diagnostic="Wallet agent is ready"; }
            }
        }
    }
    std::fill(token.begin(),token.end(),'\0'); token.clear();
    return snapshot;
}

}

std::string FormatQ512Amount(std::uint64_t units){std::ostringstream out;out<<(units/100000000)<<'.'<<std::setw(8)<<std::setfill('0')<<(units%100000000)<<" Q512";return out.str();}

WalletAgentBridge::WalletAgentBridge(std::string socket_path,std::filesystem::path token_path,QObject* parent):QObject(parent),socket_path_(std::move(socket_path)),read_token_path_(std::move(token_path)){qRegisterMetaType<WalletAgentSnapshot>();}
WalletAgentBridge::~WalletAgentBridge(){if(worker_){worker_->requestInterruption();worker_->wait();}}
bool WalletAgentBridge::Busy()const noexcept{return busy_.load();}
void WalletAgentBridge::Refresh(){if(busy_.exchange(true))return;if(worker_){if(!worker_->isFinished()){busy_.store(false);return;}delete worker_;worker_=nullptr;}worker_=QThread::create([this]{auto snapshot=Collect(socket_path_,read_token_path_);QMetaObject::invokeMethod(this,[this,snapshot=std::move(snapshot)]{busy_.store(false);emit SnapshotReady(snapshot);},Qt::QueuedConnection);});worker_->setParent(this);worker_->start();}

}
