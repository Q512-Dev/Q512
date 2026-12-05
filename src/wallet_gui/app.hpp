// Q512 desktop wallet (Dear ImGui). One window: wallet, encrypted cargo,
// solo miner, network/peers, RPC console and the AI port.
#pragma once

#include "wallet_gui/backend.hpp"
#include "wallet_gui/platform.hpp"

#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

struct ImFont;

namespace q512::gui {

struct Fonts
{
    ImFont* body{nullptr};
    ImFont* strong{nullptr};
    ImFont* title{nullptr};
    ImFont* huge{nullptr};
    ImFont* mono{nullptr};
    ImFont* small{nullptr};
};

class App
{
public:
    explicit App(Fonts fonts, float scale);
    ~App();
    void Frame();                       // draw one frame
    void OnFilesDropped(const std::string& path);
    bool WantsQuitConfirm();            // true = show confirm instead of quitting
    bool QuitApproved() const { return quit_approved_; }
    void RequestQuit();
    bool Busy() const;                  // something animating / running

private:
    enum class Page { Overview, Send, Receive, History, Cargo, Mining, Network, Console, AiPort, About };

    // pages
    void DrawTopBar();
    void DrawSidebar();
    void DrawOverview();
    void DrawSend();
    void DrawReceive();
    void DrawHistory();
    void DrawCargo();
    void DrawMining();
    void DrawNetwork();
    void DrawConsole();
    void DrawAiPort();
    void DrawAbout();
    void DrawWalletSetup();
    void DrawModals();
    void DrawFileBrowser();

    // actions
    void OpenWallet(const std::string& path);
    void StartNode();
    void StopNode();
    void StartMiner();
    void StopMiner();
    void PumpProcesses();
    void PumpTasks();
    void AddCargoFile(const std::string& path);
    void RunConsole(const std::string& line);
    void AskPassword(const std::string& purpose, std::function<void(const std::string&)> then);
    void Toast(const std::string& text, bool error = false);
    void LoadPrefs();
    void SavePrefs();
    std::string PortableWalletPref(const std::string& path) const;
    std::string ResolveWalletPref(const std::string& value) const;
    std::string SyncText(float& progress, bool& synced) const;

    Fonts fonts_;
    float scale_{1.0f};
    Page page_{Page::Overview};
    std::string dir_;
    NodeConf conf_;
    StatusPoller poller_;
    NodeStatus status_;

    // node / miner processes
    ChildProcess node_;
    ChildProcess miner_;
    bool node_started_by_us_{false};
    bool autostart_node_{true};
    bool autostart_tried_{false};
    double first_offline_at_{-1};
    std::deque<std::string> node_log_;
    std::deque<std::string> miner_log_;
    std::string node_error_;

    // wallet
    std::unique_ptr<Wallet> wallet_;
    std::string wallet_path_;
    std::string address_;
    std::string commitment_hex_;
    std::string cargo_key_;
    char setup_path_[512]{};
    char new_pw_[256]{};
    char new_pw2_[256]{};

    // send
    char send_to_[160]{};
    char send_amount_[48]{};
    int fee_choice_{1};
    bool attach_cargo_{true};
    bool have_prepared_{false};
    PreparedPayment prepared_;
    std::string prepared_password_;
    double prepared_at_{0};
    std::string send_error_;
    std::string last_txid_;

    // cargo
    std::vector<CargoFile> cargo_files_;
    char cargo_note_[CARGO_CAPACITY + 1]{};
    int cargo_target_{0};             // 0 = me, 1 = recipient key
    char cargo_key_input_[4096]{};
    UnloadResult last_unload_;
    bool have_unload_{false};

    // mining
    char payout_[160]{};
    int threads_{1};
    int priority_{1};                 // 0 low, 1 belownormal, 2 normal
    double miner_hs_{0};
    std::vector<float> hs_history_;
    std::uint64_t miner_hashes_{0};
    int blocks_accepted_{0};
    int blocks_side_{0};
    double miner_started_at_{0};
    std::string miner_error_;

    // network
    char peer_input_[160]{};
    bool peer_save_{true};
    bool upnp_{false};            // opt-in router port mapping (gui.conf upnp=1)
    std::string upnp_message_;
    std::string peer_message_;

    // console
    char console_input_[1024]{};
    std::vector<std::string> console_lines_;
    std::vector<std::string> console_history_;
    int console_history_pos_{-1};
    bool console_scroll_{false};

    // AI port (session approvals; transport not wired yet)
    bool ai_session_open_{false};
    bool ai_allow_read_{false};
    bool ai_allow_propose_{false};
    bool ai_allow_cargo_{false};
    int ai_minutes_{30};
    double ai_opened_at_{0};
    std::vector<std::string> ai_log_;

    // modals
    bool pw_open_{false};
    std::string pw_purpose_;
    char pw_buf_[256]{};
    std::function<void(const std::string&)> pw_then_;
    bool unload_warning_{false};
    bool unload_single_{false};        // unload one transaction (from Receive) instead of all
    std::uint64_t unload_height_{0};
    TxId unload_txid_{};
    bool recv_show_mined_{false};
    bool quit_confirm_{false};
    bool quit_approved_{false};
    bool browser_open_{false};
    std::string browser_dir_;
    std::vector<std::string> browser_selected_;

    // toasts
    struct ToastItem { std::string text; bool error; double until; };
    std::vector<ToastItem> toasts_;

    // async tasks
    struct Task { std::future<std::function<void()>> result; };
    std::vector<Task> tasks_;
    void Run(std::function<std::function<void()>()> work);
    std::shared_ptr<std::mutex> wallet_mutex_{std::make_shared<std::mutex>()};
};

} // namespace q512::gui
