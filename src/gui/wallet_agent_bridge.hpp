#pragma once

#include <QObject>
#include <QThread>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

namespace q512::gui {

enum class WalletAgentState { NotConfigured, AgentOffline, AccessDenied, NodeDataUnavailable, Ready, InvalidResponse };

struct WalletAgentSnapshot {
    WalletAgentState state{WalletAgentState::NotConfigured};
    std::string address;
    std::string ownership_commitment;
    std::uint64_t confirmed{0};
    std::uint64_t spendable{0};
    std::uint64_t history_count{0};
    std::uint64_t maximum_amount{0};
    std::uint64_t maximum_fee{0};
    std::size_t allowed_recipient_count{0};
    std::string diagnostic;
};

std::string FormatQ512Amount(std::uint64_t base_units);

class WalletAgentBridge final : public QObject {
    Q_OBJECT
public:
    WalletAgentBridge(std::string socket_path, std::filesystem::path read_token_path, QObject* parent=nullptr);
    ~WalletAgentBridge() override;
    void Refresh();
    bool Busy() const noexcept;
signals:
    void SnapshotReady(const q512::gui::WalletAgentSnapshot& snapshot);
private:
    std::string socket_path_;
    std::filesystem::path read_token_path_;
    std::atomic_bool busy_{false};
    QThread* worker_{nullptr};
};

}

Q_DECLARE_METATYPE(q512::gui::WalletAgentSnapshot)
