#pragma once
#include <QObject>
#include <QThread>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include "wallet/wallet.hpp"
namespace q512::gui {
enum class PrepareState { Success,NotConfigured,AgentOffline,AccessDenied,PolicyDenied,InvalidRequest,InvalidResponse,Busy };
struct PrepareResult { PrepareState state{PrepareState::InvalidRequest}; std::string proposal_id,status,diagnostic; bool fee_rate_mode{false}; std::uint64_t fee{0},fee_rate{0},serialized_size{0}; };
enum class FeePriorityChoice : std::uint8_t { Slow, Standard, Fast, Custom };
inline constexpr FeePriorityChoice DEFAULT_FEE_PRIORITY_CHOICE=FeePriorityChoice::Standard;
std::optional<WalletFeePolicy> FeePolicyForChoice(FeePriorityChoice choice,std::uint64_t custom_rate=0);
bool ParseCustomFeeRate(const std::string& text,std::uint64_t& rate);
const char* FeePriorityName(WalletFeePriority priority) noexcept;
struct PreparedFeeDisplayState {
    bool Apply(std::uint64_t amount,WalletFeePolicy policy,const PrepareResult& result) noexcept;
    void Clear() noexcept;
    bool valid{false};
    WalletFeePolicy policy{};
    std::uint64_t fee{0},fee_rate{0},serialized_size{0},total_debit{0};
};
enum class AuthorizeState { Success,NotConfigured,AgentOffline,AuthorizationFailed,InvalidState,Expired,NotFound,InvalidRequest,InvalidResponse,Busy };
struct AuthorizeResult { AuthorizeState state{AuthorizeState::InvalidRequest}; std::string proposal_id,txid,diagnostic; };
enum class SubmitState { Success,NotConfigured,AgentOffline,AccessDenied,NotFound,Expired,InvalidState,SubmissionFailed,SubmissionUncertain,InvalidRequest,InvalidResponse,Busy };
struct SubmitResult { SubmitState state{SubmitState::InvalidRequest}; std::string proposal_id,status,diagnostic; };
bool ParseQ512Amount(const std::string& text,std::uint64_t& base_units);
PrepareResult InterpretPrepareResponse(const std::string& transport_error,
                                       bool success,
                                       const std::string& error_code,
                                       const std::string& result_json);
AuthorizeResult InterpretAuthorizeResponse(const std::string& transport_error,
                                           bool success,
                                           const std::string& error_code,
                                           const std::string& result_json);
SubmitResult InterpretSubmitResponse(const std::string& transport_error,
                                     bool success,
                                     const std::string& error_code,
                                     const std::string& result_json,
                                     const std::string& expected_proposal_id = {});
class WalletAgentTransactionBridge final : public QObject {
    Q_OBJECT

public:
    WalletAgentTransactionBridge(std::string socket_path,
                                 std::filesystem::path prepare_token_path,
                                 std::filesystem::path authorize_token_path,
                                 std::filesystem::path submit_token_path,
                                 QObject* parent = nullptr);
    ~WalletAgentTransactionBridge() override;

    void Prepare(std::string recipient,
                 std::uint64_t amount,
                 std::uint64_t fee,
                 std::uint64_t ttl);
    void Prepare(std::string recipient,
                 std::uint64_t amount,
                 WalletFeePolicy fee_policy,
                 std::uint64_t ttl);
    void Authorize(std::string proposal_id,std::string password);
    void Submit(std::string proposal_id);
    bool Busy() const noexcept;

signals:
    void PrepareFinished(const q512::gui::PrepareResult& result);
    void AuthorizeFinished(const q512::gui::AuthorizeResult& result);
    void SubmitFinished(const q512::gui::SubmitResult& result);

private:
    std::string socket_path_;
    std::filesystem::path prepare_token_path_;
    std::filesystem::path authorize_token_path_;
    std::filesystem::path submit_token_path_;
    std::atomic_bool busy_{false};
    QThread* worker_{nullptr};
};
}
Q_DECLARE_METATYPE(q512::gui::PrepareResult)
Q_DECLARE_METATYPE(q512::gui::AuthorizeResult)
Q_DECLARE_METATYPE(q512::gui::SubmitResult)
