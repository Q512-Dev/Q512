#pragma once

#include <QMainWindow>
#include <QTimer>
#include <QString>
#include <optional>
#include "gui/wallet_agent_bridge.hpp"
#include "gui/wallet_agent_transaction_bridge.hpp"

class QLabel;
class QProgressBar;
class QNetworkAccessManager;
class QLineEdit;
class QPushButton;
class QButtonGroup;
class QToolButton;
class QWidget;

namespace q512::gui {

struct MainWindowConfig {
    QString wallet_agent_socket;
    QString wallet_agent_read_token;
    QString wallet_agent_prepare_token;
    QString wallet_agent_authorize_token;
    QString wallet_agent_submit_token;
};

class MainWindow final : public QMainWindow
{
public:
    explicit MainWindow(MainWindowConfig config = {}, QWidget* parent = nullptr);
    ~MainWindow() override;

private:
    void Refresh();
    void RequestRpc(const QString& method);
    void ApplyBlockchainInfo(const QByteArray& data);
    void ApplyPeerInfo(const QByteArray& data);
    void ApplyMiningInfo(const QByteArray& data);
    void SetNodeState(bool online, const QString& detail);
    void ApplyWalletSnapshot(const WalletAgentSnapshot& snapshot);
    void PrepareTransaction();
    void ApplyPrepareResult(const PrepareResult& result);
    void AuthorizeTransaction();
    void ApplyAuthorizeResult(const AuthorizeResult& result);
    void SubmitTransaction();
    void ApplySubmitResult(const SubmitResult& result);
    void InvalidatePreparedReview();
    void UpdateFeeSummary();
    void SetSendInputsEnabled(bool enabled);
    std::optional<WalletFeePolicy> CurrentFeePolicy() const;

    QLabel* node_state_{nullptr};
    QLabel* wallet_status_{nullptr};
    QLabel* height_value_{nullptr};
    QLabel* tip_value_{nullptr};
    QLabel* difficulty_value_{nullptr};
    QLabel* work_value_{nullptr};
    QLabel* peers_value_{nullptr};
    QLabel* wallet_balance_value_{nullptr};
    QLabel* spendable_value_{nullptr};
    QLabel* dashboard_address_value_{nullptr};
    QLabel* dashboard_history_value_{nullptr};
    QLabel* receive_address_value_{nullptr};
    QLabel* transactions_count_value_{nullptr};
    QLabel* agent_safe_status_{nullptr};
    QLabel* agent_maximum_amount_{nullptr};
    QLabel* agent_maximum_fee_{nullptr};
    QLabel* agent_recipient_policy_{nullptr};
    QLabel* wallet_state_{nullptr};
    QLabel* wallet_detail_{nullptr};
    QProgressBar* sync_bar_{nullptr};
    QLabel* sync_text_{nullptr};
    QTimer refresh_timer_;
    QNetworkAccessManager* network_{nullptr};
    WalletAgentBridge* wallet_agent_bridge_{nullptr};
    WalletAgentTransactionBridge* transaction_bridge_{nullptr};
    QLineEdit* send_recipient_{nullptr};
    QLineEdit* send_amount_{nullptr};
    QButtonGroup* fee_priority_group_{nullptr};
    QToolButton* advanced_fee_toggle_{nullptr};
    QWidget* custom_fee_panel_{nullptr};
    QLineEdit* custom_fee_rate_{nullptr};
    QLabel* network_fee_value_{nullptr};
    QLabel* total_debit_value_{nullptr};
    QLabel* fee_rate_value_{nullptr};
    QPushButton* prepare_button_{nullptr};
    QPushButton* authorize_button_{nullptr};
    QPushButton* submit_button_{nullptr};
    QLabel* prepare_error_{nullptr};
    QLabel* prepare_review_{nullptr};
    QString pending_recipient_;
    QString pending_proposal_id_;
    QString pending_txid_;
    std::uint64_t pending_amount_{0};
    std::uint64_t pending_fee_{0};
    WalletFeePolicy pending_fee_policy_{WalletFeePolicy::Standard()};
    PreparedFeeDisplayState prepared_fee_state_{};
    int rpc_port_{51213};
};

} // namespace q512::gui
