#include "wallet_gui/app.hpp"

#include "compat/build_info.hpp"
#include "consensus/consensus.hpp"
#include "consensus/chain_params.hpp"
#include "core/address.hpp"
#include "crypto/hash.hpp"
#include "miner/rpc_client.hpp"
#include "wallet_gui/theme.hpp"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <sstream>
#include <tuple>

namespace q512::gui {

namespace {

#if Q512_ENABLE_PROVISIONAL_MAINNET
constexpr bool DEVTEST = true;
#else
constexpr bool DEVTEST = false;
#endif

#ifdef _WIN32
constexpr const char* NODE_EXE = "q512d.exe";
constexpr const char* MINER_EXE = "q512-miner.exe";
#else
constexpr const char* NODE_EXE = "q512d";
constexpr const char* MINER_EXE = "q512-miner";
#endif

const char* PRIORITY_NAMES[] = {"low", "belownormal", "normal"};
const char* PRIORITY_LABELS[] = {"Low", "Below normal", "Normal"};

double Now() { return ImGui::GetTime(); }

std::int64_t UnixNow() { return static_cast<std::int64_t>(std::time(nullptr)); }

void Cleanse(char* buffer, std::size_t size) { volatile char* p = buffer; for (std::size_t i = 0; i < size; ++i) p[i] = 0; }
void Cleanse(std::string& text) { volatile char* p = text.data(); for (std::size_t i = 0; i < text.size(); ++i) p[i] = 0; text.clear(); }

std::string ShortHash(const std::string& hex, std::size_t keep = 10)
{
    if (hex.size() <= keep * 2 + 1) return hex;
    return hex.substr(0, keep) + "..." + hex.substr(hex.size() - 6);
}

std::string Ago(std::int64_t seconds)
{
    if (seconds < 0) seconds = 0;
    if (seconds < 90) return std::to_string(seconds) + " s";
    if (seconds < 90 * 60) return std::to_string(seconds / 60) + " min";
    if (seconds < 48 * 3600) return std::to_string(seconds / 3600) + " h";
    return std::to_string(seconds / 86400) + " days";
}

std::string FormatRate(double hs)
{
    char buffer[64];
    if (hs >= 1e6) std::snprintf(buffer, sizeof buffer, "%.2f MH/s", hs / 1e6);
    else if (hs >= 1e4) std::snprintf(buffer, sizeof buffer, "%.1f kH/s", hs / 1e3);
    else std::snprintf(buffer, sizeof buffer, "%.0f H/s", hs);
    return buffer;
}

void PushLog(std::deque<std::string>& log, std::string line)
{
    log.push_back(std::move(line));
    while (log.size() > 1500) log.pop_front();
}

} // namespace

App::App(Fonts fonts, float scale) : fonts_(fonts), scale_(scale)
{
    dir_ = ExecutableDir();
    conf_ = LoadNodeConf(JoinPath(dir_, "q512.conf"));
    threads_ = static_cast<int>(LogicalCpuCount());
    LoadPrefs();
    if (wallet_path_.empty()) wallet_path_ = JoinPath(dir_, "my.q5w");
    std::snprintf(setup_path_, sizeof setup_path_, "%s", wallet_path_.c_str());
    poller_.Start(conf_.rpcport);
    if (FileExists(wallet_path_)) OpenWallet(wallet_path_);
    console_lines_.push_back("# Q512 RPC console. Type 'help' for commands. Talks to 127.0.0.1:" + std::to_string(conf_.rpcport) + ".");
    browser_dir_ = dir_;
}

App::~App()
{
    poller_.Stop();
    miner_.Stop(5000);
    if (node_started_by_us_) node_.Stop(8000);
    for (auto& task : tasks_) if (task.result.valid()) task.result.wait();
    Cleanse(prepared_password_);
}

void App::Run(std::function<std::function<void()>()> work)
{
    tasks_.push_back({std::async(std::launch::async, std::move(work))});
}

bool App::Busy() const { return !tasks_.empty() || pw_open_ || !toasts_.empty(); }

void App::PumpTasks()
{
    for (auto it = tasks_.begin(); it != tasks_.end();) {
        if (it->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            auto apply = it->result.get();
            it = tasks_.erase(it);
            if (apply) apply();
        }
        else ++it;
    }
}

void App::Toast(const std::string& text, bool error)
{
    toasts_.push_back({text, error, Now() + (error ? 7.0 : 4.0)});
}

// The wallet path in gui.conf is stored relative to the program folder when
// the file is inside it, so moving or copying the whole folder (another
// drive, a USB stick) keeps pointing at the moved wallet.
std::string App::PortableWalletPref(const std::string& path) const
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path base = fs::weakly_canonical(fs::path(dir_), ec);
    const fs::path full = fs::weakly_canonical(fs::path(path), ec);
    if (!base.empty() && !full.empty()) {
        const fs::path rel = full.lexically_relative(base);
        if (!rel.empty() && *rel.begin() != "..") return rel.generic_string();
    }
    return path;
}

std::string App::ResolveWalletPref(const std::string& value) const
{
    namespace fs = std::filesystem;
    if (value.empty()) return value;
    const fs::path stored = fs::path(value);
    if (stored.is_relative()) return (fs::path(dir_) / stored).string();
    // Older versions saved an absolute path; if the folder was moved, fall
    // back to the same file name next to the program.
    if (!FileExists(value)) {
        const std::string local = (fs::path(dir_) / stored.filename()).string();
        if (FileExists(local)) return local;
    }
    return value;
}

// gui.conf lives next to the program; the node's q512.conf is never used
// for window settings because q512d rejects unknown keys.
void App::LoadPrefs()
{
    std::vector<std::uint8_t> raw;
    if (!ReadWholeFile(JoinPath(dir_, "gui.conf"), raw, 1 << 16)) return;
    std::istringstream in(std::string(raw.begin(), raw.end()));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "payout") std::snprintf(payout_, sizeof payout_, "%s", value.c_str());
        else if (key == "threads") threads_ = std::clamp(std::atoi(value.c_str()), 1, static_cast<int>(LogicalCpuCount()));
        else if (key == "priority") { for (int i = 0; i < 3; ++i) if (value == PRIORITY_NAMES[i]) priority_ = i; }
        else if (key == "autostart_node") autostart_node_ = value != "0";
        else if (key == "wallet") wallet_path_ = ResolveWalletPref(value);
        else if (key == "upnp") upnp_ = value == "1";
    }
}

void App::SavePrefs()
{
    std::string text = "# Q512 wallet window settings (written by q512-gui).\n";
    text += "payout=" + std::string(payout_) + "\n";
    text += "threads=" + std::to_string(threads_) + "\n";
    text += "priority=" + std::string(PRIORITY_NAMES[priority_]) + "\n";
    text += "autostart_node=" + std::string(autostart_node_ ? "1" : "0") + "\n";
    text += "wallet=" + PortableWalletPref(wallet_path_) + "\n";
    text += "upnp=" + std::string(upnp_ ? "1" : "0") + "\n";
    WriteWholeFile(JoinPath(dir_, "gui.conf"), std::vector<std::uint8_t>(text.begin(), text.end()));
}

void App::OpenWallet(const std::string& path)
{
    auto wallet = std::make_unique<Wallet>();
    if (!wallet->Open(path)) { Toast("Could not open wallet file " + path, true); return; }
    wallet_ = std::move(wallet);
    wallet_path_ = path;
    address_ = wallet_->Address(Network::Mainnet);
    commitment_hex_ = wallet_cli::OwnershipHex(*wallet_);
    cargo_key_ = FormatCargoKey(wallet_->EncryptionPublicKey());
    Bytes commitment;
    ParsePayout(commitment_hex_, commitment);
    poller_.SetWalletCommitment(commitment);
    SavePrefs();
}

void App::AskPassword(const std::string& purpose, std::function<void(const std::string&)> then)
{
    pw_purpose_ = purpose;
    pw_then_ = std::move(then);
    Cleanse(pw_buf_, sizeof pw_buf_);
    pw_open_ = true;
}

void App::StartNode()
{
    const std::string exe = JoinPath(dir_, NODE_EXE);
    if (!FileExists(exe)) { node_error_ = std::string(NODE_EXE) + " is not in this folder."; return; }
    std::vector<std::string> args;
#if Q512_ENABLE_PROVISIONAL_MAINNET
    args.push_back("--development-allow-provisional-mainnet");
#endif
    if (conf_.exists) args.push_back("--conf=q512.conf");
    if (upnp_) args.push_back("--upnp");
    std::string error;
    if (!node_.Start(exe, args, dir_, error)) { node_error_ = error; return; }
    node_started_by_us_ = true;
    node_error_.clear();
    PushLog(node_log_, "[gui] started " + std::string(NODE_EXE) + (DEVTEST ? " --development-allow-provisional-mainnet" : "") + (conf_.exists ? " --conf=q512.conf" : "") + (upnp_ ? " --upnp" : ""));
}

void App::StopNode()
{
    if (miner_.Running()) StopMiner();
    node_.Stop(8000);
    node_started_by_us_ = false;
    PushLog(node_log_, "[gui] node stopped");
}

void App::StartMiner()
{
    miner_error_.clear();
    Bytes payout;
    const std::string text(payout_);
    if (text.empty()) { miner_error_ = "Enter your payout address first. Mined coins go to it."; return; }
    if (!ParsePayout(text, payout)) { miner_error_ = "That payout is not a valid q51 address (or 64-hex commitment)."; return; }
    if (!status_.online) { miner_error_ = "The node is not running yet."; return; }
    const std::string exe = JoinPath(dir_, MINER_EXE);
    if (!FileExists(exe)) { miner_error_ = std::string(MINER_EXE) + " is not in this folder."; return; }
    std::vector<std::string> args = {
        "--rpc-host=127.0.0.1",
        "--rpc-port=" + std::to_string(conf_.rpcport),
        "--priority=" + std::string(PRIORITY_NAMES[priority_]),
        "--threads=" + std::to_string(threads_),
        "--payout-commitment=" + HexOf(payout),
    };
    std::string error;
    if (!miner_.Start(exe, args, dir_, error)) { miner_error_ = error; return; }
    miner_hs_ = 0; miner_hashes_ = 0; blocks_accepted_ = 0; blocks_side_ = 0;
    hs_history_.clear();
    miner_started_at_ = Now();
    PushLog(miner_log_, "[gui] miner started: " + std::to_string(threads_) + " threads, priority " + PRIORITY_NAMES[priority_]);
    SavePrefs();
}

void App::StopMiner()
{
    miner_.Stop(6000);
    PushLog(miner_log_, "[gui] miner stopped");
    miner_hs_ = 0;
}

void App::PumpProcesses()
{
    for (auto& line : node_.TakeLines()) PushLog(node_log_, std::move(line));
    for (auto& line : miner_.TakeLines()) {
        // Accept both "threads=N hashes=H H/s=R" and "height=N hashes=H H/s=R submit=...".
        // On a fast (easy-PoW) chain the 5 s aggregate line is often never printed.
        double hs = 0;
        std::uint64_t hashes = 0;
        bool have_hs = false, have_hashes = false;
        if (ParseMinerLine(line, hs, hashes, have_hs, have_hashes)) {
            if (have_hs) {
                miner_hs_ = hs;
                hs_history_.push_back(static_cast<float>(miner_hs_));
                if (hs_history_.size() > 120) hs_history_.erase(hs_history_.begin());
            }
            if (have_hashes) miner_hashes_ = hashes;
        }
        switch (ParseMinerSubmit(line)) {
        case MinerSubmitKind::Accepted: ++blocks_accepted_; break;
        case MinerSubmitKind::SideChain: ++blocks_side_; break;
        default: break;
        }
        PushLog(miner_log_, std::move(line));
    }
    const bool node_running = node_.Running();
    if (!node_running && node_started_by_us_) {
        PushLog(node_log_, "[gui] node exited with code " + std::to_string(node_.ExitCode()));
        node_started_by_us_ = false;
    }
    if (!miner_.Running() && miner_started_at_ > 0) {
        PushLog(miner_log_, "[gui] miner exited with code " + std::to_string(miner_.ExitCode()));
        miner_started_at_ = 0;
        miner_hs_ = 0;
    }
    // Attach if a node is already up; otherwise launch ours once.
    if (!status_.online && status_.polls >= 1 && !node_running && !autostart_tried_ && autostart_node_) {
        autostart_tried_ = true;
        StartNode();
    }
    if (status_.online) autostart_tried_ = true;
}

void App::Frame()
{
    status_ = poller_.Snapshot();
    PumpProcesses();
    PumpTasks();
    if (have_prepared_ && Now() - prepared_at_ > 180) {
        have_prepared_ = false;
        Cleanse(prepared_password_);
        send_error_ = "The reviewed payment expired. Review it again.";
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##root", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    DrawTopBar();
    DrawSidebar();
    ImGui::SameLine(0, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(26 * scale_, 20 * scale_));
    ImGui::BeginChild("##content", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
    if (!wallet_ && (page_ == Page::Overview || page_ == Page::Send || page_ == Page::Receive ||
                     page_ == Page::History || page_ == Page::Cargo)) {
        DrawWalletSetup();
    }
    else {
        switch (page_) {
        case Page::Overview: DrawOverview(); break;
        case Page::Send: DrawSend(); break;
        case Page::Receive: DrawReceive(); break;
        case Page::History: DrawHistory(); break;
        case Page::Cargo: DrawCargo(); break;
        case Page::Mining: DrawMining(); break;
        case Page::Network: DrawNetwork(); break;
        case Page::Console: DrawConsole(); break;
        case Page::AiPort: DrawAiPort(); break;
        case Page::About: DrawAbout(); break;
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    DrawModals();
    DrawFileBrowser();

    const double now = Now();
    toasts_.erase(std::remove_if(toasts_.begin(), toasts_.end(), [&](const ToastItem& t) { return t.until < now; }), toasts_.end());
    float y = viewport->WorkPos.y + viewport->WorkSize.y - 16 * scale_;
    int index = 0;
    for (auto it = toasts_.rbegin(); it != toasts_.rend(); ++it, ++index) {
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - 16 * scale_, y), 0, ImVec2(1, 1));
        ImGui::SetNextWindowBgAlpha(0.96f);
        ImGui::PushStyleColor(ImGuiCol_Border, it->error ? theme::Red : theme::Gold);
        ImGui::Begin(("##toast" + std::to_string(index)).c_str(), nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
        ImGui::PushTextWrapPos(420 * scale_);
        ImGui::TextColored(it->error ? theme::Red : theme::Text, "%s", it->text.c_str());
        ImGui::PopTextWrapPos();
        y -= ImGui::GetWindowHeight() + 8 * scale_;
        ImGui::End();
        ImGui::PopStyleColor();
    }
    ImGui::End();
}

std::string App::SyncText(float& progress, bool& synced) const
{
    progress = 0; synced = false;
    if (!status_.online) return const_cast<ChildProcess&>(node_).Running() ? "Node starting" : "Node offline";
    const std::int64_t age = status_.tiptime ? UnixNow() - static_cast<std::int64_t>(status_.tiptime) : 0;
    if (status_.sync_known) {
        // v1.0.1 node: SYNCED only when a live peer has confirmed it has
        // nothing past our tip. (The old rule, tip younger than 20 minutes,
        // stayed green while the node sat on a dead connection.)
        if (status_.synced) { progress = 1; synced = true; return "Synced"; }
        if (status_.peers == 0) return status_.height == 0 ? "At genesis, no peers yet" : "Waiting for peers (tip " + Ago(age) + " old)";
        if (status_.behind > 0) {
            const double have = static_cast<double>(status_.height);
            progress = static_cast<float>(have / static_cast<double>(status_.peer_height ? status_.peer_height : 1));
            return "Behind by " + std::to_string(status_.behind) + " block" + (status_.behind == 1 ? "" : "s") +
                   " (network at " + std::to_string(status_.peer_height) + ")";
        }
        progress = 1;
        return "Checking tip with peers";
    }
    if (status_.height == 0) { progress = 1; synced = status_.peers > 0; return status_.peers ? "At genesis, waiting for block 1" : "At genesis, no peers yet"; }
    if (age < 20 * 60) { progress = 1; synced = true; return "Synced"; }
    const double behind = static_cast<double>(age) / 120.0;
    progress = static_cast<float>(status_.height / (status_.height + behind));
    if (status_.peers == 0) return "Waiting for peers (tip " + Ago(age) + " old)";
    return "Syncing, tip " + Ago(age) + " old";
}

void App::DrawTopBar()
{
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float height = 64 * scale_;
    const float width = ImGui::GetContentRegionAvail().x;
    draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), ImGui::GetColorU32(theme::Panel));
    draw->AddLine(ImVec2(origin.x, origin.y + height - 1), ImVec2(origin.x + width, origin.y + height - 1), ImGui::GetColorU32(theme::Border));
    const ImVec2 c(origin.x + 34 * scale_, origin.y + height / 2);
    draw->AddCircleFilled(c, 17 * scale_, ImGui::GetColorU32(theme::GoldDeep), 48);
    draw->AddCircle(c, 17 * scale_, ImGui::GetColorU32(theme::Gold), 48, 2.2f * scale_);
    ImGui::PushFont(fonts_.strong);
    const ImVec2 qs = ImGui::CalcTextSize("Q");
    draw->AddText(ImVec2(c.x - qs.x / 2, c.y - qs.y / 2), ImGui::GetColorU32(theme::GoldBright), "Q");
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 62 * scale_, origin.y + 8 * scale_));
    ImGui::PushFont(fonts_.title);
    ImGui::TextColored(theme::Cream, "Q512");
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 9 * scale_);
    ImGui::TextColored(theme::Muted, "Wallet");
    if (DEVTEST) {
        ImGui::SameLine();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 3 * scale_);
        theme::Pill("DEVTEST CHAIN", theme::Amber, theme::AmberBg);
    }
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 62 * scale_, origin.y + 40 * scale_));
    ImGui::PushFont(fonts_.small);
    ImGui::TextColored(theme::Muted, "Built on CNSA 2.0 algorithms  \xE2\x80\xA2  ML-DSA-87  \xE2\x80\xA2  ML-KEM-1024  \xE2\x80\xA2  QuantumX CPU mining");
    ImGui::PopFont();

    float progress = 0; bool synced = false;
    SyncText(progress, synced);
    std::vector<std::tuple<std::string, ImVec4, ImVec4>> pills;
    const bool node_running = node_.Running();
    pills.emplace_back(status_.online ? "NODE ONLINE" : (node_running ? "NODE STARTING" : "NODE OFFLINE"),
                       status_.online ? theme::Green : theme::Amber, status_.online ? theme::GreenBg : theme::AmberBg);
    if (status_.online) {
        std::string label = synced ? "SYNCED" : "SYNCING";
        if (!synced && status_.sync_known && status_.behind > 0) label = "BEHIND " + std::to_string(status_.behind);
        pills.emplace_back(label, synced ? theme::Green : theme::Amber, synced ? theme::GreenBg : theme::AmberBg);
    }
    pills.emplace_back(std::to_string(status_.peers) + (status_.peers == 1 ? " PEER" : " PEERS"), status_.peers ? theme::Text : theme::Muted, theme::Card);
    pills.emplace_back(miner_.Running() ? "MINING " + FormatRate(miner_hs_) : "MINER OFF", miner_.Running() ? theme::GoldBright : theme::Muted, miner_.Running() ? theme::GoldBg : theme::Card);
    pills.emplace_back(ai_session_open_ ? "AI PORT OPEN" : "AI PORT CLOSED", ai_session_open_ ? theme::GoldBright : theme::Muted, theme::Card);
    float total = 0;
    for (auto& [text, fg, bg] : pills) total += theme::PillWidth(text.c_str()) + 8 * scale_;
    float x = origin.x + width - total - 12 * scale_;
    for (auto& [text, fg, bg] : pills) {
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y + (height - ImGui::GetFrameHeight()) / 2));
        theme::Pill(text.c_str(), fg, bg);
        x += theme::PillWidth(text.c_str()) + 8 * scale_;
    }
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + height));
}

void App::DrawSidebar()
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Panel);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * scale_, 14 * scale_));
    ImGui::BeginChild("##sidebar", ImVec2(208 * scale_, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
    struct Item { Page page; const char* label; const char* section; };
    const Item items[] = {
        {Page::Overview, "Overview", "WALLET"}, {Page::Send, "Send", nullptr}, {Page::Receive, "Receive", nullptr},
        {Page::History, "History", nullptr}, {Page::Cargo, "Cargo", nullptr},
        {Page::Mining, "Mining", "NODE"}, {Page::Network, "Network & peers", nullptr}, {Page::Console, "Console", nullptr},
        {Page::AiPort, "AI port", "AGENTS"},
        {Page::About, "About", "ABOUT"},
    };
    for (const auto& item : items) {
        if (item.section) {
            ImGui::Dummy(ImVec2(0, 6 * scale_));
            ImGui::PushFont(fonts_.small);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 8 * scale_);
            ImGui::TextColored(theme::Faint, "%s", item.section);
            ImGui::PopFont();
        }
        if (theme::NavButton(item.label, page_ == item.page)) page_ = item.page;
    }
    const float footer = 80 * scale_;
    if (ImGui::GetContentRegionAvail().y > footer) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetContentRegionAvail().y - footer);
    ImGui::Separator();
    ImGui::PushFont(fonts_.small);
    ImGui::TextColored(theme::Muted, "Height %llu", static_cast<unsigned long long>(status_.height));
    ImGui::TextColored(theme::Faint, "RPC 127.0.0.1:%u", conf_.rpcport);
    ImGui::TextColored(theme::Faint, "Q512 %s", q512::kVersionWithCommit);
    ImGui::PopFont();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void App::DrawWalletSetup()
{
    theme::PageTitle(fonts_, "Set up your wallet", "Create a new wallet file or open one you already have.");
    const float half = (ImGui::GetContentRegionAvail().x - 16 * scale_) / 2;
    theme::BeginCard("create", ImVec2(half, 340 * scale_));
    theme::Caption(fonts_, "CREATE A NEW WALLET");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::Muted, "Your keys are ML-DSA-87 (signing) and ML-KEM-1024 (cargo), stored encrypted in one file protected by your password.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImGui::TextColored(theme::Muted, "Wallet file");
    ImGui::SetNextItemWidth(-1);
    theme::InputText("##newpath", setup_path_, sizeof setup_path_);
    ImGui::TextColored(theme::Muted, "Password");
    ImGui::SetNextItemWidth(-1);
    theme::InputText("##pw1", new_pw_, sizeof new_pw_, ImGuiInputTextFlags_Password);
    ImGui::TextColored(theme::Muted, "Repeat password");
    ImGui::SetNextItemWidth(-1);
    theme::InputText("##pw2", new_pw2_, sizeof new_pw2_, ImGuiInputTextFlags_Password);
    ImGui::Spacing();
    const bool can = std::strlen(new_pw_) >= 8 && std::strcmp(new_pw_, new_pw2_) == 0;
    ImGui::BeginDisabled(!can || !tasks_.empty());
    if (theme::GoldButton("Create wallet", ImVec2(-1, 0))) {
        const std::string path = setup_path_;
        std::string password = new_pw_;
        Cleanse(new_pw_, sizeof new_pw_); Cleanse(new_pw2_, sizeof new_pw2_);
        if (FileExists(path)) { Toast("A file already exists at " + path + ". Open it instead, or pick a new name.", true); Cleanse(password); }
        else {
            Run([this, path, password]() mutable -> std::function<void()> {
                Wallet wallet;
                const bool ok = wallet.Create(path, password);
                Cleanse(password);
                return [this, ok, path] {
                    if (!ok) { Toast("Wallet creation failed.", true); return; }
                    OpenWallet(path);
                    Toast("Wallet created. Back up " + path + " now: there is no password recovery.");
                };
            });
        }
    }
    ImGui::EndDisabled();
    if (std::strlen(new_pw_) > 0 && std::strlen(new_pw_) < 8) ImGui::TextColored(theme::Amber, "Use at least 8 characters.");
    else if (std::strlen(new_pw2_) > 0 && std::strcmp(new_pw_, new_pw2_) != 0) ImGui::TextColored(theme::Amber, "The passwords do not match.");
    theme::EndCard();
    ImGui::SameLine(0, 16 * scale_);
    theme::BeginCard("open", ImVec2(half, 340 * scale_));
    theme::Caption(fonts_, "OPEN AN EXISTING WALLET");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::Muted, "Wallets made with q512-wallet (for example my.q5w) open here directly. Opening needs no password; sending and unloading cargo do.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImGui::TextColored(theme::Muted, "Wallet file");
    static char open_path[512] = "";
    if (open_path[0] == 0) std::snprintf(open_path, sizeof open_path, "%s", wallet_path_.c_str());
    ImGui::SetNextItemWidth(-1);
    theme::InputText("##openpath", open_path, sizeof open_path);
    ImGui::Spacing();
    if (theme::GoldButton("Open wallet", ImVec2(-1, 0))) OpenWallet(open_path);
    ImGui::Spacing();
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::Faint, "Back up your wallet file to a USB stick. If you lose the file or the password, coins cannot be recovered.");
    ImGui::PopTextWrapPos();
    theme::EndCard();
}

void App::DrawOverview()
{
    theme::PageTitle(fonts_, "Overview", "Your Q512 wallet, node and miner at a glance.");
    const float w = ImGui::GetContentRegionAvail().x;
    const float gap = 14 * scale_;
    const float card = (w - gap * 2) / 3;
    const float h = 132 * scale_;

    theme::BeginCard("bal", ImVec2(card, h));
    theme::Caption(fonts_, "BALANCE");
    ImGui::PushFont(fonts_.huge);
    ImGui::TextColored(theme::Cream, "%s", status_.wallet_ok ? FormatCoins(status_.confirmed).c_str() : "--");
    ImGui::PopFont();
    ImGui::TextColored(theme::Muted, "Q512 confirmed");
    theme::EndCard();
    ImGui::SameLine(0, gap);
    theme::BeginCard("spend", ImVec2(card, h));
    theme::Caption(fonts_, "SPENDABLE NOW");
    ImGui::PushFont(fonts_.huge);
    ImGui::TextColored(theme::GoldBright, "%s", status_.wallet_ok ? FormatCoins(status_.spendable).c_str() : "--");
    ImGui::PopFont();
    ImGui::TextColored(theme::Muted, "mined coins unlock after %llu blocks", static_cast<unsigned long long>(COINBASE_MATURITY));
    theme::EndCard();
    ImGui::SameLine(0, gap);
    theme::BeginCard("mine", ImVec2(card, h));
    theme::Caption(fonts_, "MINER");
    ImGui::PushFont(fonts_.huge);
    ImGui::TextColored(miner_.Running() ? theme::GoldBright : theme::Muted, "%s", miner_.Running() ? (miner_hs_ > 0 ? FormatRate(miner_hs_).c_str() : "Warming up") : "Off");
    ImGui::PopFont();
    if (miner_.Running()) ImGui::TextColored(theme::Muted, "%d threads, %s, %d block%s found", threads_, PRIORITY_LABELS[priority_], blocks_accepted_, blocks_accepted_ == 1 ? "" : "s");
    else if (ImGui::SmallButton("Set up mining")) page_ = Page::Mining;
    theme::EndCard();

    ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y * 2));
    const float left = (w - gap) * 0.56f;
    theme::BeginCard("node", ImVec2(left, 252 * scale_));
    theme::Caption(fonts_, "NETWORK");
    float progress = 0; bool synced = false;
    const std::string sync = SyncText(progress, synced);
    ImGui::PushFont(fonts_.strong);
    ImGui::TextColored(synced ? theme::Green : theme::Amber, "%s", sync.c_str());
    ImGui::PopFont();
    theme::ProgressBar(progress, ImVec2(-1, 6 * scale_));
    ImGui::Spacing();
    if (ImGui::BeginTable("nodekv", 2, ImGuiTableFlags_SizingStretchProp)) {
        auto row = [&](const char* k, const std::string& v, bool mono = false) {
            ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::TextColored(theme::Muted, "%s", k);
            ImGui::TableNextColumn(); if (mono) ImGui::PushFont(fonts_.mono); ImGui::TextUnformatted(v.c_str()); if (mono) ImGui::PopFont();
        };
        row("Height", status_.online ? std::to_string(status_.height) : "--");
        row("Tip", status_.online ? ShortHash(status_.tip, 16) : "--", true);
        row("Last block", status_.tiptime ? Ago(UnixNow() - static_cast<std::int64_t>(status_.tiptime)) + " ago" : "--");
        row("Peers", std::to_string(status_.peers));
        row("Mempool", std::to_string(status_.mempool) + " tx");
        ImGui::EndTable();
    }
    theme::EndCard();
    ImGui::SameLine(0, gap);
    theme::BeginCard("recent", ImVec2(0, 252 * scale_));
    theme::Caption(fonts_, "RECENT ACTIVITY");
    if (!status_.history_ready) ImGui::TextColored(theme::Muted, "%s", status_.online ? "Scanning the chain..." : "Waiting for the node.");
    else if (status_.history.empty()) ImGui::TextColored(theme::Muted, "No transactions yet.");
    int shown = 0;
    for (const auto& row : status_.history) {
        if (++shown > 6) break;
        const bool in = row.direction == WalletTransactionDirection::Incoming;
        const bool self = row.direction == WalletTransactionDirection::Self;
        ImGui::TextColored((in || self) ? theme::Green : theme::Text, "%s%s", (in || self) ? "+" : "-", FormatCoins(row.amount).c_str());
        ImGui::SameLine(150 * scale_);
        ImGui::TextColored(theme::Muted, "%s%s", row.coinbase ? "Mined" : (in ? "Received" : self ? "To self" : "Sent"), row.cargo ? " + cargo" : "");
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - 60 * scale_);
        ImGui::TextColored(theme::Faint, "#%llu", static_cast<unsigned long long>(row.height));
    }
    theme::EndCard();

    ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y * 2));
    theme::BeginCard("addr", ImVec2(0, 100 * scale_));
    theme::Caption(fonts_, "YOUR ADDRESS");
    ImGui::PushFont(fonts_.mono);
    ImGui::TextColored(theme::Cream, "%s", address_.c_str());
    ImGui::PopFont();
    theme::ReadOnlyTextContextMenu(address_.c_str(), "##overview_addr_menu");
    ImGui::SameLine();
    if (ImGui::SmallButton("Copy##addr")) { ImGui::SetClipboardText(address_.c_str()); Toast("Address copied."); }
    ImGui::TextColored(theme::Faint, "Wallet file: %s", wallet_path_.c_str());
    theme::EndCard();
}

void App::DrawSend()
{
    theme::PageTitle(fonts_, "Send", "Pay a q51 address. Loaded cargo can ride along, encrypted.");
    const float w = ImGui::GetContentRegionAvail().x;
    const float left = w * 0.58f;
    theme::BeginCard("sendform", ImVec2(left, 0));
    theme::Caption(fonts_, "PAYMENT");
    ImGui::TextColored(theme::Muted, "Recipient address");
    ImGui::SetNextItemWidth(-1);
    ImGui::PushFont(fonts_.mono);
    if (theme::InputTextWithHint("##to", "q51...", send_to_, sizeof send_to_)) have_prepared_ = false;
    ImGui::PopFont();
    Bytes dest;
    const bool to_ok = ParsePayout(send_to_, dest);
    if (send_to_[0] && !to_ok) ImGui::TextColored(theme::Amber, "Not a valid q51 address yet.");
    ImGui::Spacing();
    ImGui::TextColored(theme::Muted, "Amount (Q512)");
    ImGui::SetNextItemWidth(220 * scale_);
    if (theme::InputTextWithHint("##amt", "0.00", send_amount_, sizeof send_amount_, ImGuiInputTextFlags_CharsDecimal)) have_prepared_ = false;
    ImGui::SameLine();
    ImGui::TextColored(theme::Faint, "Spendable: %s", status_.wallet_ok ? FormatCoins(status_.spendable).c_str() : "--");
    Amount amount = 0;
    const bool amount_ok = ParseCoins(send_amount_, amount);
    ImGui::Spacing();
    ImGui::TextColored(theme::Muted, "Network fee");
    const char* fees[] = {"Slow", "Standard", "Fast"};
    for (int i = 0; i < 3; ++i) {
        if (i) ImGui::SameLine();
        if (theme::Segment(fees[i], fee_choice_ == i, ImVec2(110 * scale_, 0))) { fee_choice_ = i; have_prepared_ = false; }
    }
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::Faint, "Fees are per byte, so cargo and post-quantum signatures are paid for automatically.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    std::vector<CargoFile> files = cargo_files_;
    if (cargo_note_[0]) files.insert(files.begin(), CargoFile{"note.txt", Bytes(cargo_note_, cargo_note_ + std::strlen(cargo_note_))});
    const std::size_t cargo_bytes = PackedCargoSize(files);
    if (cargo_bytes) {
        if (ImGui::Checkbox("Attach loaded cargo", &attach_cargo_)) have_prepared_ = false;
        ImGui::SameLine();
        ImGui::TextColored(cargo_bytes > CARGO_CAPACITY ? theme::Red : theme::Gold, "%zu / 512 bytes, %zu item%s, to %s", cargo_bytes, files.size(),
                           files.size() == 1 ? "" : "s", cargo_target_ == 0 ? "my key" : "recipient key");
    }
    else {
        ImGui::TextColored(theme::Muted, "No cargo loaded.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Load cargo")) page_ = Page::Cargo;
    }
    ImGui::Spacing();
    const bool busy = !tasks_.empty();
    ImGui::BeginDisabled(!to_ok || !amount_ok || busy || !status_.online || have_prepared_);
    if (theme::GoldButton(busy ? "Working..." : "Review payment", ImVec2(-1, 40 * scale_))) {
        send_error_.clear();
        Bytes packed, key;
        std::string pack_error;
        bool ok = true;
        if (cargo_bytes && attach_cargo_) {
            ok = PackCargo(files, packed, pack_error);
            if (ok) {
                if (cargo_target_ == 0) key = wallet_->EncryptionPublicKey();
                else if (!ParseCargoKey(cargo_key_input_, key)) { ok = false; pack_error = "The recipient cargo key on the Cargo page is not valid."; }
            }
        }
        if (!ok) send_error_ = pack_error;
        else {
            const std::string to = send_to_;
            const WalletFeePolicy policy = fee_choice_ == 0 ? WalletFeePolicy::Slow() : fee_choice_ == 2 ? WalletFeePolicy::Fast() : WalletFeePolicy::Standard();
            AskPassword("Unlock the wallet to sign this payment. It is not sent until you confirm.", [this, to, amount, policy, packed, key](const std::string& pw) {
                std::string password = pw;
                Wallet* wallet = wallet_.get();
                auto mutex = wallet_mutex_;
                const std::uint16_t port = conf_.rpcport;
                Run([=, this]() mutable -> std::function<void()> {
                    std::lock_guard<std::mutex> lock(*mutex);
                    PreparedPayment payment; std::string error;
                    const bool ok = PreparePayment(*wallet, port, password, to, amount, policy, packed, key, payment, error);
                    return [this, ok, payment, error, password]() mutable {
                        if (!ok) { send_error_ = error; Cleanse(password); return; }
                        prepared_ = payment; prepared_password_ = password; Cleanse(password);
                        have_prepared_ = true; prepared_at_ = Now();
                    };
                });
            });
        }
    }
    ImGui::EndDisabled();
    if (!status_.online) ImGui::TextColored(theme::Amber, "The node is offline. Start it on the Network page.");
    if (!send_error_.empty()) { ImGui::PushTextWrapPos(0); ImGui::TextColored(theme::Red, "%s", send_error_.c_str()); ImGui::PopTextWrapPos(); }
    theme::EndCard();

    ImGui::SameLine(0, 14 * scale_);
    theme::BeginCard("review", ImVec2(0, 0));
    theme::Caption(fonts_, "REVIEW");
    if (!have_prepared_) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(theme::Muted, "Fill in the payment and press Review. Nothing is sent until you confirm here.");
        if (!last_txid_.empty()) {
            ImGui::Spacing();
            ImGui::TextColored(theme::Green, "Last payment sent:");
            ImGui::PushFont(fonts_.mono); ImGui::TextWrapped("%s", last_txid_.c_str()); ImGui::PopFont();
            if (ImGui::SmallButton("Copy txid")) ImGui::SetClipboardText(last_txid_.c_str());
        }
        ImGui::PopTextWrapPos();
    }
    else {
        auto kv = [&](const char* k, const std::string& v, ImVec4 color) {
            ImGui::TextColored(theme::Muted, "%s", k); ImGui::SameLine(130 * scale_); ImGui::TextColored(color, "%s", v.c_str());
        };
        ImGui::PushFont(fonts_.mono); ImGui::PushTextWrapPos(0); ImGui::TextWrapped("%s", prepared_.recipient.c_str()); ImGui::PopTextWrapPos(); ImGui::PopFont();
        ImGui::Spacing();
        kv("Amount", FormatCoins(prepared_.amount) + " Q512", theme::Cream);
        kv("Network fee", FormatCoins(static_cast<Amount>(prepared_.fee), 2) + " Q512", theme::Text);
        kv("Total", FormatCoins(prepared_.amount + static_cast<Amount>(prepared_.fee)) + " Q512", theme::GoldBright);
        kv("Size", std::to_string(prepared_.size) + " bytes", theme::Text);
        kv("Cargo", prepared_.cargo_bytes ? std::to_string(prepared_.cargo_bytes) + " bytes, encrypted" : "none", theme::Text);
        ImGui::Spacing();
        if (theme::GoldButton("Confirm and send", ImVec2(-1, 40 * scale_))) {
            Wallet* wallet = wallet_.get();
            auto mutex = wallet_mutex_;
            const std::uint16_t port = conf_.rpcport;
            PreparedPayment payment = prepared_;
            const bool sent_cargo = prepared_.cargo_bytes > 0;
            std::string password = prepared_password_;
            Cleanse(prepared_password_);
            have_prepared_ = false;
            Run([=, this]() mutable -> std::function<void()> {
                std::lock_guard<std::mutex> lock(*mutex);
                std::string txid, error;
                const bool ok = BroadcastPayment(*wallet, port, password, payment, txid, error);
                Cleanse(password);
                return [this, ok, txid, error, sent_cargo] {
                    if (!ok) { send_error_ = error; Toast(error, true); return; }
                    last_txid_ = txid;
                    if (sent_cargo) {
                        // Never resend the same cargo by accident with the next payment.
                        attach_cargo_ = false;
                        Toast("Payment sent with its cargo. The cargo is no longer attached.");
                    } else {
                        Toast("Payment sent.");
                    }
                    send_amount_[0] = 0;
                    poller_.Poke();
                };
            });
        }
        if (ImGui::Button("Cancel", ImVec2(-1, 0))) { have_prepared_ = false; Cleanse(prepared_password_); }
    }
    theme::EndCard();
}

void App::DrawReceive()
{
    theme::PageTitle(fonts_, "Receive", "Share your address to get paid. Share your cargo key to receive encrypted cargo.");
    const float gap = 4 * scale_;
    const float addr_h = 150 * scale_;
    const float cargo_h = 290 * scale_;
    const float received_h = ImMax(180 * scale_, ImGui::GetContentRegionAvail().y - addr_h - cargo_h - gap * 2);

    theme::BeginCard("received", ImVec2(0, received_h));
    theme::Caption(fonts_, "RECEIVED");
    ImGui::TextColored(theme::Muted, "Payments that arrived at this wallet, including payments you sent to yourself.");
    ImGui::Checkbox("Include mined blocks", &recv_show_mined_);
    ImGui::Spacing();
    std::vector<const HistoryRow*> received;
    for (const auto& row : status_.history) {
        const bool incoming = row.direction == WalletTransactionDirection::Incoming;
        const bool to_self = row.direction == WalletTransactionDirection::Self;
        if (!(incoming || to_self)) continue;
        if (row.coinbase && !recv_show_mined_) continue;
        received.push_back(&row);
    }
    if (!status_.history_ready) {
        ImGui::TextColored(theme::Muted, "%s", status_.online ? "Scanning the chain for your transactions..." : "Waiting for the node.");
    }
    else if (received.empty()) {
        ImGui::TextColored(theme::Muted, "Nothing received yet.");
    }
    else if (ImGui::BeginTable("recvtable", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Block", ImGuiTableColumnFlags_WidthFixed, 80 * scale_);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 100 * scale_);
        ImGui::TableSetupColumn("Amount", ImGuiTableColumnFlags_WidthFixed, 150 * scale_);
        ImGui::TableSetupColumn("Confirmations", ImGuiTableColumnFlags_WidthFixed, 150 * scale_);
        ImGui::TableSetupColumn("Cargo", ImGuiTableColumnFlags_WidthFixed, 60 * scale_);
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        for (const HistoryRow* row : received) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(row->height));
            ImGui::TableNextColumn();
            ImGui::TextColored(row->coinbase ? theme::Gold : theme::Green, "%s",
                               row->coinbase ? "Mined" : row->direction == WalletTransactionDirection::Self ? "To self" : "Received");
            ImGui::TableNextColumn();
            ImGui::TextColored(theme::Green, "+%s", FormatCoins(row->amount).c_str());
            ImGui::TableNextColumn();
            const std::uint64_t conf = status_.height >= row->height ? status_.height - row->height + 1 : 0;
            if (row->coinbase && conf < COINBASE_MATURITY) ImGui::TextColored(theme::Amber, "immature %llu/%llu", static_cast<unsigned long long>(conf), static_cast<unsigned long long>(COINBASE_MATURITY));
            else ImGui::TextColored(theme::Muted, "%llu conf", static_cast<unsigned long long>(conf));
            ImGui::TableNextColumn(); ImGui::TextColored(row->cargo ? theme::Gold : theme::Faint, "%s", row->cargo ? "yes" : "no");
            ImGui::TableNextColumn();
            if (row->cargo) {
                ImGui::PushID(HexOf(row->txid).c_str());
                if (ImGui::SmallButton("Unload this cargo")) {
                    unload_single_ = true;
                    unload_height_ = row->height;
                    unload_txid_ = row->txid;
                    unload_warning_ = true;
                }
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
    theme::EndCard();

    ImGui::Dummy(ImVec2(0, gap));
    theme::BeginCard("recv", ImVec2(0, addr_h));
    theme::Caption(fonts_, "YOUR Q512 ADDRESS");
    ImGui::PushFont(fonts_.title);
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::GoldBright, "%s", address_.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    theme::ReadOnlyTextContextMenu(address_.c_str(), "##receive_addr_menu");
    ImGui::Spacing();
    if (theme::GoldButton("Copy address", ImVec2(160 * scale_, 0))) { ImGui::SetClipboardText(address_.c_str()); Toast("Address copied."); }
    ImGui::SameLine();
    ImGui::TextColored(theme::Faint, "To mine to this wallet, paste it into the payout box on the Mining page.");
    theme::EndCard();

    ImGui::Dummy(ImVec2(0, gap));
    theme::BeginCard("ckey", ImVec2(0, 0));
    theme::Caption(fonts_, "YOUR CARGO KEY (ML-KEM-1024 PUBLIC KEY)");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::Muted, "Senders need this key, not just your address, to encrypt cargo that only you can open. It is public, so sharing it is safe.");
    ImGui::PopTextWrapPos();
    ImGui::PushFont(fonts_.mono);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Inset);
    ImGui::BeginChild("##ck", ImVec2(-1, 84 * scale_), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(cargo_key_.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopFont();
    theme::ReadOnlyTextContextMenu(cargo_key_.c_str(), "##cargo_key_menu");
    if (ImGui::Button("Copy cargo key")) { ImGui::SetClipboardText(cargo_key_.c_str()); Toast("Cargo key copied."); }
    ImGui::SameLine();
    if (ImGui::Button("Save as my-cargo-key.txt")) {
        const std::string path = JoinPath(dir_, "my-cargo-key.txt");
        const std::string text = cargo_key_ + "\n";
        if (WriteWholeFile(path, std::vector<std::uint8_t>(text.begin(), text.end()))) Toast("Saved " + path);
        else Toast("Could not write " + path, true);
    }
    ImGui::Spacing();
    ImGui::TextColored(theme::Faint, "Ownership commitment (what a block or payment pays to):");
    ImGui::PushFont(fonts_.mono); ImGui::TextColored(theme::Muted, "%s", commitment_hex_.c_str()); ImGui::PopFont();
    theme::ReadOnlyTextContextMenu(commitment_hex_.c_str(), "##commitment_menu");
    theme::EndCard();
}

void App::DrawHistory()
{
    theme::PageTitle(fonts_, "History", "Payments, mined blocks and cargo for this wallet, read live from your node.");
    theme::BeginCard("hist", ImVec2(0, 0));
    if (!status_.history_ready) {
        ImGui::TextColored(theme::Muted, "%s", status_.online ? "Scanning the chain for your transactions..." : "Waiting for the node.");
    }
    else if (status_.history.empty()) {
        ImGui::TextColored(theme::Muted, "No transactions yet. Mine a block or ask someone to pay your address.");
    }
    else if (ImGui::BeginTable("histtable", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Block", ImGuiTableColumnFlags_WidthFixed, 80 * scale_);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 100 * scale_);
        ImGui::TableSetupColumn("Amount", ImGuiTableColumnFlags_WidthFixed, 200 * scale_);
        ImGui::TableSetupColumn("Fee", ImGuiTableColumnFlags_WidthFixed, 110 * scale_);
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 150 * scale_);
        ImGui::TableSetupColumn("Cargo", ImGuiTableColumnFlags_WidthFixed, 60 * scale_);
        ImGui::TableSetupColumn("Transaction (click to copy)");
        ImGui::TableHeadersRow();
        for (const auto& row : status_.history) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(row.height));
            const bool in = row.direction == WalletTransactionDirection::Incoming;
            ImGui::TableNextColumn();
            ImGui::TextColored(row.coinbase ? theme::Gold : (in ? theme::Green : theme::Text), "%s",
                               row.coinbase ? "Mined" : in ? "Received" : row.direction == WalletTransactionDirection::Self ? "To self" : "Sent");
            ImGui::TableNextColumn();
            if (row.direction == WalletTransactionDirection::Self) {
                // Paid to ourselves: it is both received and sent; the fee is the only real cost.
                ImGui::TextColored(theme::Green, "+%s", FormatCoins(row.amount).c_str());
                ImGui::SameLine(0, 4 * scale_); ImGui::TextColored(theme::Faint, "/");
                ImGui::SameLine(0, 4 * scale_); ImGui::TextColored(theme::Text, "-%s", FormatCoins(row.amount).c_str());
            }
            else {
                ImGui::TextColored(in ? theme::Green : theme::Text, "%s%s", in ? "+" : "-", FormatCoins(row.amount).c_str());
            }
            ImGui::TableNextColumn();
            if (row.fee != 0 && !in) ImGui::TextColored(theme::Muted, "%s", FormatCoins(static_cast<Amount>(row.fee)).c_str());
            ImGui::TableNextColumn();
            const std::uint64_t conf = status_.height >= row.height ? status_.height - row.height + 1 : 0;
            if (row.coinbase && conf < COINBASE_MATURITY) ImGui::TextColored(theme::Amber, "immature %llu/%llu", static_cast<unsigned long long>(conf), static_cast<unsigned long long>(COINBASE_MATURITY));
            else ImGui::TextColored(theme::Muted, "%llu conf", static_cast<unsigned long long>(conf));
            ImGui::TableNextColumn(); ImGui::TextColored(theme::Gold, "%s", row.cargo ? "yes" : "");
            ImGui::TableNextColumn();
            const std::string txid = HexOf(row.txid);
            ImGui::PushFont(fonts_.mono);
            ImGui::PushID(txid.c_str());
            if (ImGui::Selectable(ShortHash(txid, 20).c_str())) { ImGui::SetClipboardText(txid.c_str()); Toast("Transaction id copied."); }
            ImGui::PopID();
            ImGui::PopFont();
        }
        ImGui::EndTable();
    }
    theme::EndCard();
}

void App::AddCargoFile(const std::string& path)
{
    std::vector<std::uint8_t> data;
    if (!ReadWholeFile(path, data, CARGO_CAPACITY)) { Toast("That file is too big for cargo (512 bytes in total) or cannot be read.", true); return; }
    CargoFile file{SafeCargoFileName(std::filesystem::path(path).filename().string()), data};
    std::vector<CargoFile> trial = cargo_files_;
    trial.push_back(file);
    if (cargo_note_[0]) trial.push_back({"note.txt", Bytes(cargo_note_, cargo_note_ + std::strlen(cargo_note_))});
    if (PackedCargoSize(trial) > CARGO_CAPACITY) { Toast(file.name + " does not fit: cargo would be " + std::to_string(PackedCargoSize(trial)) + " of 512 bytes.", true); return; }
    cargo_files_.push_back(std::move(file));
    have_prepared_ = false;
}

void App::OnFilesDropped(const std::string& path)
{
    page_ = Page::Cargo;
    AddCargoFile(path);
}

void App::DrawCargo()
{
    theme::PageTitle(fonts_, "Cargo", "Up to 512 bytes of encrypted cargo can ride along with any payment.");
    std::vector<CargoFile> files = cargo_files_;
    if (cargo_note_[0]) files.insert(files.begin(), CargoFile{"note.txt", Bytes(cargo_note_, cargo_note_ + std::strlen(cargo_note_))});
    const std::size_t used = PackedCargoSize(files);
    const float w = ImGui::GetContentRegionAvail().x;
    const float left = w * 0.6f;
    theme::BeginCard("hold", ImVec2(left, 0));
    ImGui::PushFont(fonts_.huge);
    ImGui::TextColored(used > CARGO_CAPACITY ? theme::Red : theme::GoldBright, "%zu", used);
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 14 * scale_);
    ImGui::TextColored(theme::Muted, "/ 512 bytes loaded");
    theme::ProgressBar(std::min(1.0f, used / 512.0f), ImVec2(-1, 8 * scale_), used > CARGO_CAPACITY ? theme::Red : theme::Gold);
    ImGui::TextColored(theme::Faint, "Packing uses 5 bytes, plus 3 bytes and the file name for each item.");
    ImGui::Spacing();
    theme::Caption(fonts_, "NOTE");
    ImGui::PushFont(fonts_.mono);
    if (theme::InputTextMultiline("##note", cargo_note_, sizeof cargo_note_, ImVec2(-1, 84 * scale_))) have_prepared_ = false;
    ImGui::PopFont();
    ImGui::Spacing();
    theme::Caption(fonts_, "FILES");
    int remove = -1;
    for (std::size_t i = 0; i < cargo_files_.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::TextColored(theme::Text, "%s", cargo_files_[i].name.c_str());
        ImGui::SameLine(left - 170 * scale_);
        ImGui::TextColored(theme::Muted, "%zu B", cargo_files_[i].data.size());
        ImGui::SameLine(left - 90 * scale_);
        if (ImGui::SmallButton("Remove")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) { cargo_files_.erase(cargo_files_.begin() + remove); have_prepared_ = false; }
    if (cargo_files_.empty()) ImGui::TextColored(theme::Muted, "No files yet. Press + or drop files onto this window.");
    ImGui::Spacing();
    if (theme::RoundPlus("addfile", 20 * scale_)) {
        std::vector<std::string> picked; bool native = false;
        if (NativeOpenFiles(picked, native)) { for (const auto& p : picked) AddCargoFile(p); }
        else if (!native) { browser_open_ = true; browser_selected_.clear(); }
    }
    ImGui::SameLine();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10 * scale_);
    ImGui::TextColored(theme::Muted, "Add files");
    if (!files.empty()) {
        ImGui::SameLine(0, 30 * scale_);
        if (ImGui::SmallButton("Clear all")) { cargo_files_.clear(); cargo_note_[0] = 0; have_prepared_ = false; }
    }
    ImGui::Spacing();
    ImGui::Separator();
    theme::Caption(fonts_, "ENCRYPT TO");
    if (ImGui::RadioButton("Me (my own cargo key)", cargo_target_ == 0)) { cargo_target_ = 0; have_prepared_ = false; }
    ImGui::SameLine();
    if (ImGui::RadioButton("The recipient's cargo key", cargo_target_ == 1)) { cargo_target_ = 1; have_prepared_ = false; }
    if (cargo_target_ == 1) {
        ImGui::PushFont(fonts_.mono);
        if (theme::InputTextMultiline("##rk", cargo_key_input_, sizeof cargo_key_input_, ImVec2(-1, 64 * scale_))) have_prepared_ = false;
        ImGui::PopFont();
        Bytes key;
        if (cargo_key_input_[0] == 0) ImGui::TextColored(theme::Muted, "Paste the q51k... key the recipient copied from their Receive page.");
        else if (ParseCargoKey(cargo_key_input_, key)) ImGui::TextColored(theme::Green, "Valid ML-KEM-1024 cargo key.");
        else ImGui::TextColored(theme::Red, "Not a valid cargo key.");
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(files.empty() || used > CARGO_CAPACITY);
    if (theme::GoldButton("Attach to a payment", ImVec2(-1, 36 * scale_))) { attach_cargo_ = true; page_ = Page::Send; }
    ImGui::EndDisabled();
    theme::EndCard();

    ImGui::SameLine(0, 14 * scale_);
    ImGui::BeginGroup();
    theme::BeginCard("locker", ImVec2(0, 250 * scale_), theme::GoldBg);
    theme::Caption(fonts_, "NOT A STORAGE LOCKER");
    ImGui::PushTextWrapPos(0);
    ImGui::TextWrapped("Cargo is for short encrypted notes and tiny files that travel with a payment: an invoice number, a receipt, a message. It is not a storage locker.");
    ImGui::Spacing();
    ImGui::TextColored(theme::Muted, "\xE2\x80\xA2 Encrypted-only: ML-KEM-1024 + AES-256-GCM. Only the matching wallet can read it.");
    ImGui::TextColored(theme::Muted, "\xE2\x80\xA2 512 bytes per payment, paid by the byte in the fee.");
    ImGui::TextColored(theme::Muted, "\xE2\x80\xA2 Permanent. It cannot be deleted, so keep your own copies.");
    ImGui::PopTextWrapPos();
    theme::EndCard();
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    theme::BeginCard("unload", ImVec2(0, 0));
    theme::Caption(fonts_, "UNLOAD CARGO");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::Muted, "Decrypt every cargo sent to this wallet and save it to a folder.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImGui::BeginDisabled(!status_.online || !tasks_.empty());
    if (theme::DangerButton("Unload cargo", ImVec2(-1, 36 * scale_))) { unload_single_ = false; unload_warning_ = true; }
    ImGui::EndDisabled();
    if (have_unload_) {
        ImGui::Spacing();
        ImGui::TextColored(theme::Green, "%zu cargo opened, %zu file%s written.", last_unload_.cargos_opened, last_unload_.files_written, last_unload_.files_written == 1 ? "" : "s");
        if (last_unload_.cargos_found > last_unload_.cargos_opened)
            ImGui::TextColored(theme::Muted, "%zu cargo for other keys skipped.", last_unload_.cargos_found - last_unload_.cargos_opened);
        if (ImGui::SmallButton("Open folder")) OpenInFileManager(last_unload_.folder);
    }
    theme::EndCard();
    ImGui::EndGroup();
}

void App::DrawMining()
{
    theme::PageTitle(fonts_, "Mining", "Built-in solo miner: QuantumX proof of work on your CPU, paid straight to your address.");
    const bool running = miner_.Running();
    const float w = ImGui::GetContentRegionAvail().x;
    const float left = w * 0.5f;
    theme::BeginCard("mset", ImVec2(left, 0));
    theme::Caption(fonts_, "PAYOUT ADDRESS (REQUIRED)");
    ImGui::PushFont(fonts_.mono);
    ImGui::SetNextItemWidth(-1);
    ImGui::BeginDisabled(running);
    theme::InputTextWithHint("##payout", "Paste your own q51 address", payout_, sizeof payout_);
    ImGui::EndDisabled();
    ImGui::PopFont();
    Bytes payout;
    ImGui::PushTextWrapPos(0);
    if (payout_[0] == 0) ImGui::TextColored(theme::Muted, "Mined blocks pay this address. It is never filled in for you: copy your own from the Receive page.");
    else if (ParsePayout(payout_, payout)) ImGui::TextColored(theme::Green, "Valid payout address.");
    else ImGui::TextColored(theme::Red, "Not a valid q51 address.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    theme::Caption(fonts_, "THREADS");
    ImGui::SetNextItemWidth(-1);
    ImGui::BeginDisabled(running);
    ImGui::SliderInt("##threads", &threads_, 1, static_cast<int>(LogicalCpuCount()), "%d threads");
    ImGui::TextColored(theme::Faint, "This computer has %u logical CPUs.", LogicalCpuCount());
    ImGui::Spacing();
    theme::Caption(fonts_, "CPU PRIORITY");
    for (int i = 0; i < 3; ++i) {
        if (i) ImGui::SameLine();
        if (theme::Segment(PRIORITY_LABELS[i], priority_ == i, ImVec2(128 * scale_, 0))) priority_ = i;
    }
    ImGui::EndDisabled();
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::Faint, "Low and Below normal keep the computer responsive: other programs get the CPU first.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing(); ImGui::Spacing();
    if (!running) {
        ImGui::BeginDisabled(payout_[0] == 0);
        if (theme::GoldButton("Start mining", ImVec2(-1, 46 * scale_))) StartMiner();
        ImGui::EndDisabled();
    }
    else if (theme::DangerButton("Stop mining", ImVec2(-1, 46 * scale_))) StopMiner();
    if (!miner_error_.empty()) { ImGui::PushTextWrapPos(0); ImGui::TextColored(theme::Red, "%s", miner_error_.c_str()); ImGui::PopTextWrapPos(); }
    theme::EndCard();

    ImGui::SameLine(0, 14 * scale_);
    theme::BeginCard("mstat", ImVec2(0, 0));
    theme::Caption(fonts_, "LIVE HASHRATE, ALL THREADS");
    ImGui::PushFont(fonts_.huge);
    ImGui::TextColored(running ? theme::GoldBright : theme::Muted, "%s", running ? (miner_hs_ > 0 ? FormatRate(miner_hs_).c_str() : "Warming up") : "Off");
    ImGui::PopFont();
    ImGui::PushTextWrapPos(0);
    if (running) {
        const int up = static_cast<int>(Now() - miner_started_at_);
        ImGui::TextColored(theme::Muted, "Up %d:%02d  \xE2\x80\xA2  %llu hashes  \xE2\x80\xA2  %d accepted  \xE2\x80\xA2  %d side-chain",
                           up / 60, up % 60, static_cast<unsigned long long>(miner_hashes_), blocks_accepted_, blocks_side_);
    }
    else ImGui::TextColored(theme::Muted, "Fast mode uses about 2.3 GB of RAM and takes 30-60 s to warm up.");
    ImGui::PopTextWrapPos();
    ImGui::PushStyleColor(ImGuiCol_PlotLines, theme::Gold);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::Inset);
    if (hs_history_.empty()) hs_history_.push_back(0);
    const float top = *std::max_element(hs_history_.begin(), hs_history_.end());
    ImGui::PlotLines("##hs", hs_history_.data(), static_cast<int>(hs_history_.size()), 0, nullptr, 0, top * 1.15f + 1, ImVec2(-1, 70 * scale_));
    ImGui::PopStyleColor(2);
    ImGui::Spacing();
    theme::Caption(fonts_, "MINER OUTPUT");
    ImGui::PushFont(fonts_.mono);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Inset);
    ImGui::BeginChild("##mlog", ImVec2(-1, -1), ImGuiChildFlags_Borders);
    if (miner_log_.empty()) ImGui::TextColored(theme::Faint, "(not started)");
    for (const auto& line : miner_log_) {
        const bool good = line.find("accepted") != std::string::npos;
        const bool standby = line.rfind("standby:", 0) == 0;
        ImGui::TextColored(good ? theme::GoldBright : (standby ? theme::Amber : theme::Muted), "%s", line.c_str());
    }
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopFont();
    theme::EndCard();
}

void App::DrawNetwork()
{
    theme::PageTitle(fonts_, "Network & peers", "Sync status, peers, and the q512d node this window runs or attaches to.");
    const float w = ImGui::GetContentRegionAvail().x;
    const float left = w * 0.5f;
    ImGui::BeginGroup();
    theme::BeginCard("sync", ImVec2(left, 176 * scale_));
    theme::Caption(fonts_, "SYNC");
    float progress = 0; bool synced = false;
    const std::string sync = SyncText(progress, synced);
    ImGui::PushFont(fonts_.title);
    ImGui::TextColored(synced ? theme::Green : theme::Amber, "%s", sync.c_str());
    ImGui::PopFont();
    theme::ProgressBar(progress, ImVec2(-1, 8 * scale_));
    ImGui::TextColored(theme::Muted, "Height %llu  \xE2\x80\xA2  %zu peer%s  \xE2\x80\xA2  bits 0x%08x",
                       static_cast<unsigned long long>(status_.height), status_.peers, status_.peers == 1 ? "" : "s", status_.bits);
    ImGui::PushFont(fonts_.small);
    ImGui::TextColored(theme::Faint, "tip      %s", status_.tip.empty() ? "--" : status_.tip.c_str());
    ImGui::TextColored(theme::Faint, "genesis  %s", status_.genesis.empty() ? "--" : status_.genesis.c_str());
    ImGui::PopFont();
    theme::EndCard();
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    theme::BeginCard("addpeer", ImVec2(left, 156 * scale_));
    theme::Caption(fonts_, "ADD PEER");
    ImGui::SetNextItemWidth(left - 170 * scale_);
    ImGui::PushFont(fonts_.mono);
    const bool enter = theme::InputTextWithHint("##peer", "IP:51212", peer_input_, sizeof peer_input_, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::BeginDisabled(peer_input_[0] == 0 || !status_.online);
    if (theme::GoldButton("Add peer", ImVec2(-1, 0)) || (enter && peer_input_[0] && status_.online)) {
        std::string endpoint = peer_input_;
        endpoint.erase(std::remove_if(endpoint.begin(), endpoint.end(), [](char c) { return c == ' '; }), endpoint.end());
        const bool bracketed = !endpoint.empty() && endpoint.front() == '[';
        if ((bracketed && endpoint.find("]:") == std::string::npos) || (!bracketed && endpoint.find(':') == std::string::npos))
            endpoint += ":" + std::to_string(conf_.port);
        const std::uint16_t port = conf_.rpcport;
        const bool save = peer_save_;
        const std::string conf_path = conf_.path;
        Run([=, this]() -> std::function<void()> {
            miner::RpcClient rpc("127.0.0.1", port, 15000);
            std::string response;
            const bool called = rpc.Call("{\"method\":\"addnode\",\"node\":\"" + endpoint + "\"}", response);
            const bool failed = !called || response.find("\"error\"") != std::string::npos;
            std::string message;
            if (!called) message = "The node did not answer.";
            else if (failed) {
                const std::string why = JsonField(response, "error");
                message = why == "method-not-found" ? "This node is too old for Add peer; add it to q512.conf instead."
                        : why == "invalid-node" ? "Use IP:PORT, for example IP:51212."
                        : "The node said: " + why;
            }
            else message = JsonField(response, "connected") == "true" ? "Connected to " + endpoint + "." : "Added " + endpoint + "; the node keeps retrying it.";
            std::string saved;
            if (save && !failed) AppendAddnode(conf_path, endpoint, saved);
            return [this, message, saved] {
                peer_message_ = message + (saved.empty() ? "" : " (" + saved + ")");
                conf_ = LoadNodeConf(conf_.path);
                poller_.Poke();
            };
        });
        peer_input_[0] = 0;
    }
    ImGui::EndDisabled();
    ImGui::Checkbox("Also save to q512.conf so it is used after a restart", &peer_save_);
    if (!peer_message_.empty()) { ImGui::PushTextWrapPos(0); ImGui::TextColored(theme::Muted, "%s", peer_message_.c_str()); ImGui::PopTextWrapPos(); }
    theme::EndCard();
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    theme::BeginCard("publicnode", ImVec2(left, 136 * scale_));
    theme::Caption(fonts_, "PUBLIC NODE (OPTIONAL)");
    if (ImGui::Checkbox("Ask my router to open port 51212 (UPnP)", &upnp_)) {
        SavePrefs();
        const std::uint16_t port = conf_.rpcport;
        const bool enable = upnp_;
        if (status_.online) {
            Run([=, this]() -> std::function<void()> {
                miner::RpcClient rpc("127.0.0.1", port, 15000);
                std::string response;
                const bool called = rpc.Call(std::string("{\"method\":\"setupnp\",\"enable\":") + (enable ? "true" : "false") + "}", response);
                std::string message;
                if (!called) message = "The node did not answer; the setting applies the next time the node starts.";
                else if (response.find("\"error\"") != std::string::npos)
                    message = JsonField(response, "error") == "method-not-found" ? "This node is too old for UPnP." : "The node said: " + JsonField(response, "error");
                else if (JsonField(response, "supported") == "false") message = "This build has no UPnP support; forward the port by hand (see README).";
                else message = enable ? "Asking the router..." : "Port mapping removed.";
                return [this, message] { upnp_message_ = message; poller_.Poke(); };
            });
        }
        else {
            upnp_message_ = "Saved; applies when the node starts.";
        }
    }
    ImGui::PushFont(fonts_.small);
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::Faint, "Off by default. Lets other nodes connect to you. Your IP becomes visible to the network.");
    if (!status_.upnp.empty()) ImGui::TextColored(theme::Muted, "Router: %s", status_.upnp.c_str());
    if (!upnp_message_.empty()) ImGui::TextColored(theme::Muted, "%s", upnp_message_.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    theme::EndCard();
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    theme::BeginCard("peers", ImVec2(left, 0));
    theme::Caption(fonts_, "CONNECTED PEERS");
    ImGui::PushFont(fonts_.mono);
    for (const auto& peer : status_.peer_addrs) ImGui::TextColored(theme::Text, "%s", peer.c_str());
    ImGui::PopFont();
    if (status_.peer_addrs.empty()) ImGui::TextColored(theme::Muted, "None yet.");
    ImGui::Spacing();
    theme::Caption(fonts_, "ADDNODE LINES IN Q512.CONF");
    ImGui::PushFont(fonts_.mono);
    for (const auto& peer : conf_.addnodes) ImGui::TextColored(theme::Muted, "%s", peer.c_str());
    ImGui::PopFont();
    if (conf_.addnodes.empty()) ImGui::TextColored(theme::Faint, "None. Add a peer above or edit q512.conf.");
    theme::EndCard();
    ImGui::EndGroup();

    ImGui::SameLine(0, 14 * scale_);
    theme::BeginCard("nodectl", ImVec2(0, 0));
    theme::Caption(fonts_, "NODE (q512d)");
    const bool running = node_.Running();
    ImGui::PushTextWrapPos(0);
    if (status_.online && !running) ImGui::TextColored(theme::Green, "Attached to a node that was already running on RPC port %u.", conf_.rpcport);
    else if (running) ImGui::TextColored(theme::Green, "Running from this window%s.", status_.online ? "" : ", starting up");
    else ImGui::TextColored(theme::Amber, "Not running.");
    ImGui::TextColored(theme::Faint, "Settings: %s%s", conf_.path.c_str(), conf_.exists ? "" : " (missing)");
    ImGui::TextColored(theme::Faint, "Data folder %s  \xE2\x80\xA2  P2P %u  \xE2\x80\xA2  RPC %u", conf_.datadir.c_str(), conf_.port, conf_.rpcport);
    if (DEVTEST) ImGui::TextColored(theme::Amber, "Devtest build: q512d is started with --development-allow-provisional-mainnet.");
    ImGui::PopTextWrapPos();
    if (!running && !status_.online) { if (theme::GoldButton("Start node", ImVec2(150 * scale_, 0))) StartNode(); ImGui::SameLine(); }
    else if (running) { if (theme::DangerButton("Stop node", ImVec2(150 * scale_, 0))) StopNode(); ImGui::SameLine(); }
    if (ImGui::Checkbox("Start the node when this window opens", &autostart_node_)) SavePrefs();
    if (!node_error_.empty()) ImGui::TextColored(theme::Red, "%s", node_error_.c_str());
    ImGui::Spacing();
    theme::Caption(fonts_, "NODE OUTPUT");
    ImGui::PushFont(fonts_.mono);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Inset);
    ImGui::BeginChild("##nlog", ImVec2(-1, -1), ImGuiChildFlags_Borders);
    if (node_log_.empty()) ImGui::TextColored(theme::Faint, "%s", status_.online ? "(attached: this node prints to its own window)" : "(no output)");
    for (const auto& line : node_log_) {
        const bool warn = line.find("ERROR") != std::string::npos || line.find("failed") != std::string::npos;
        ImGui::TextColored(warn ? theme::Amber : theme::Muted, "%s", line.c_str());
    }
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopFont();
    theme::EndCard();
}

void App::RunConsole(const std::string& line)
{
    console_lines_.push_back("> " + line);
    console_history_.push_back(line);
    console_history_pos_ = -1;
    console_scroll_ = true;
    if (line == "help") {
        for (const char* text : {
                 "getblockchaininfo                     height, tip, genesis, version, commit, connections",
                 "version                               node version and build commit",
                 "getpeerinfo                           connected peers",
                 "getmininginfo                         next height, difficulty, mempool",
                 "getblock hash=<64 hex>                one block",
                 "addnode node=IP:51212                 connect to a peer now",
                 "listwalletunspent ownershipcommitment=<64 hex>",
                 "scanwallettransactions ownershipcommitment=<64 hex> startheight=0 maxblocks=16",
                 "{\"method\":\"...\"}                      raw JSON is sent as-is",
                 "clear                                 clear this console",
                 "Up/Down arrows recall earlier commands."}) console_lines_.push_back(text);
        return;
    }
    if (line == "clear") { console_lines_.clear(); return; }
    std::string json, error;
    if (!ConsoleToJson(line, json, error)) { console_lines_.push_back("error: " + error); return; }
    const std::uint16_t port = conf_.rpcport;
    Run([=, this]() -> std::function<void()> {
        miner::RpcClient rpc("127.0.0.1", port, 15000);
        std::string response;
        const bool ok = rpc.Call(json, response);
        return [this, ok, response] {
            if (!ok) console_lines_.push_back("error: no answer from 127.0.0.1:" + std::to_string(conf_.rpcport));
            else {
                std::istringstream in(PrettyJson(response));
                std::string out;
                while (std::getline(in, out)) {
                    if (out.size() > 300) out = out.substr(0, 300) + "... (" + std::to_string(out.size()) + " chars)";
                    console_lines_.push_back(out);
                }
            }
            while (console_lines_.size() > 3000) console_lines_.erase(console_lines_.begin());
            console_scroll_ = true;
        };
    });
}

void App::DrawConsole()
{
    theme::PageTitle(fonts_, "Console", "Send RPC commands to your node. Type help for the list.");
    theme::BeginCard("console", ImVec2(0, 0));
    ImGui::PushFont(fonts_.mono);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Inset);
    ImGui::BeginChild("##cout", ImVec2(-1, -ImGui::GetFrameHeightWithSpacing() - 8 * scale_), ImGuiChildFlags_Borders);
    for (const auto& line : console_lines_) {
        const bool cmd = line.rfind("> ", 0) == 0, err = line.rfind("error", 0) == 0, note = line.rfind("#", 0) == 0;
        ImGui::TextColored(cmd ? theme::GoldBright : err ? theme::Red : note ? theme::Muted : theme::Text, "%s", line.c_str());
    }
    if (console_scroll_) { ImGui::SetScrollHereY(1.0f); console_scroll_ = false; }
    ImGui::EndChild();
    if (ImGui::BeginPopupContextItem("##console_out_menu")) {
        std::string all;
        for (const auto& line : console_lines_) { all += line; all += '\n'; }
        ImGui::MenuItem("Paste", "Ctrl+V", false, false);
        if (ImGui::MenuItem("Copy", "Ctrl+C", false, !all.empty())) ImGui::SetClipboardText(all.c_str());
        ImGui::MenuItem("Cut", "Ctrl+X", false, false);
        ImGui::MenuItem("Select all", "Ctrl+A", false, false);
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::SetNextItemWidth(-110 * scale_);
    auto callback = [](ImGuiInputTextCallbackData* data) -> int {
        App* app = static_cast<App*>(data->UserData);
        if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory && !app->console_history_.empty()) {
            int& pos = app->console_history_pos_;
            const int n = static_cast<int>(app->console_history_.size());
            if (data->EventKey == ImGuiKey_UpArrow) pos = pos < 0 ? n - 1 : std::max(0, pos - 1);
            else if (data->EventKey == ImGuiKey_DownArrow) pos = pos < 0 ? -1 : (pos + 1 >= n ? -1 : pos + 1);
            data->DeleteChars(0, data->BufTextLen);
            if (pos >= 0) data->InsertChars(0, app->console_history_[static_cast<std::size_t>(pos)].c_str());
        }
        return 0;
    };
    bool submit = theme::InputTextWithHint("##cin", "getblockchaininfo", console_input_, sizeof console_input_,
                                           ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory, callback, this);
    if (submit) ImGui::SetKeyboardFocusHere(-1); // keep typing after Enter
    ImGui::PopFont();
    ImGui::SameLine();
    if (theme::GoldButton("Run", ImVec2(-1, 0))) submit = true;
    if (submit && console_input_[0]) {
        RunConsole(console_input_);
        console_input_[0] = 0;
    }
    theme::EndCard();
}

void App::DrawAiPort()
{
    theme::PageTitle(fonts_, "AI port", "Let an AI agent work with this wallet only inside limits you approve, one session at a time.");
    const float w = ImGui::GetContentRegionAvail().x;
    if (ai_session_open_ && Now() - ai_opened_at_ > ai_minutes_ * 60.0) {
        ai_session_open_ = false;
        ai_log_.push_back("Session expired after " + std::to_string(ai_minutes_) + " min. All approvals revoked.");
    }
    theme::BeginCard("aisession", ImVec2(w * 0.56f, 0));
    theme::Caption(fonts_, "THIS SESSION MAY");
    ImGui::BeginDisabled(ai_session_open_);
    ImGui::Checkbox("Read my balance, address and history", &ai_allow_read_);
    ImGui::Checkbox("Propose payments (each one still needs my click and password)", &ai_allow_propose_);
    ImGui::Checkbox("Read cargo sent to me", &ai_allow_cargo_);
    ImGui::SetNextItemWidth(260 * scale_);
    ImGui::SliderInt("##aimin", &ai_minutes_, 5, 240, "end after %d minutes");
    ImGui::EndDisabled();
    ImGui::Spacing();
    if (!ai_session_open_) {
        ImGui::BeginDisabled(!ai_allow_read_ && !ai_allow_propose_ && !ai_allow_cargo_);
        if (theme::GoldButton("Open AI port for this session", ImVec2(-1, 40 * scale_))) {
            ai_session_open_ = true;
            ai_opened_at_ = Now();
            std::string scope;
            if (ai_allow_read_) scope += " read";
            if (ai_allow_propose_) scope += " propose";
            if (ai_allow_cargo_) scope += " cargo";
            ai_log_.push_back("Session opened (" + scope.substr(1) + ") for " + std::to_string(ai_minutes_) + " min.");
        }
        ImGui::EndDisabled();
    }
    else {
        const int remaining = std::max(0, static_cast<int>(ai_minutes_ * 60 - (Now() - ai_opened_at_)));
        ImGui::TextColored(theme::GoldBright, "Session open, %d:%02d left. Closing this window also ends it.", remaining / 60, remaining % 60);
        if (theme::DangerButton("Close session and revoke everything", ImVec2(-1, 40 * scale_))) {
            ai_session_open_ = false;
            ai_log_.push_back("Session closed by you. All approvals revoked.");
        }
    }
    ImGui::Spacing();
    theme::Caption(fonts_, "WAITING FOR YOUR APPROVAL");
    ImGui::TextColored(theme::Muted, "Nothing.");
    ImGui::Spacing();
    theme::Caption(fonts_, "SESSION LOG");
    if (ai_log_.empty()) ImGui::TextColored(theme::Faint, "No sessions yet.");
    for (const auto& line : ai_log_) ImGui::TextColored(theme::Muted, "%s", line.c_str());
    theme::EndCard();
    ImGui::SameLine(0, 14 * scale_);
    theme::BeginCard("aiinfo", ImVec2(0, 0), theme::GoldBg);
    theme::Caption(fonts_, "HOW IT WORKS");
    ImGui::PushTextWrapPos(0);
    ImGui::TextWrapped("Nothing is shared by default. Every session starts closed. You choose what an agent may do and for how long, and every payment it proposes waits here for your approval and password. Keys never leave the wallet.");
    ImGui::Spacing();
    ImGui::TextColored(theme::Amber, "Preview: this build has the approval controls but no agent link yet, so no agent can reach the wallet. The local agent link comes in a later release.");
    ImGui::PopTextWrapPos();
    theme::EndCard();
}

void App::DrawAbout()
{
    theme::PageTitle(fonts_, "About", "Version, build, and where this wallet keeps its files.");
    theme::BeginCard("about", ImVec2(0, 0));
    ImGui::PushFont(fonts_.title);
    ImGui::TextColored(theme::Cream, "Q512 %s", q512::kVersionLabel);
    ImGui::PopFont();
    ImGui::Spacing();
    if (ImGui::BeginTable("aboutkv", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, 130 * scale_);
        ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
        auto row = [&](const char* k, const std::string& v, bool mono = false) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(theme::Muted, "%s", k);
            ImGui::TableNextColumn();
            if (mono) ImGui::PushFont(fonts_.mono);
            ImGui::PushTextWrapPos(0);
            ImGui::TextUnformatted(v.c_str());
            ImGui::PopTextWrapPos();
            if (mono) ImGui::PopFont();
        };
        row("Build", q512::kGitCommit, true);
        if (!status_.online) {
            row("Node", "not connected");
        }
        else if (status_.node_version.empty()) {
            row("Node", "not reported");
        }
        else {
            std::string node = status_.node_version;
            if (node.empty() || (node.front() != 'v' && node.front() != 'V')) node = "v" + node;
            if (!status_.node_commit.empty()) node += " (" + status_.node_commit + ")";
            row("Node", node, true);
        }
        row("Network", DEVTEST ? "devtest" : "mainnet");
        std::string genesis = status_.genesis;
        if (genesis.empty()) genesis = HexOf(MainnetParams().genesis_hash);
        row("Genesis", genesis, true);
        row("Algorithms", "ML-DSA-87, ML-KEM-1024, QuantumX (fork)");
        row("Folder", dir_, true);
        const std::string wallet = wallet_path_.empty() ? JoinPath(dir_, "my.q5w") : wallet_path_;
        row("Wallet file", wallet, true);
        ImGui::EndTable();
    }
    if (status_.online && status_.node_version.empty()) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(theme::Amber, "This node did not report a version. It may be older than this wallet window (%s).", q512::kVersionLabel);
        ImGui::PopTextWrapPos();
    }
    else if (status_.online && !status_.node_version.empty()) {
        const std::string reported = status_.node_version;
        const bool same_version =
            reported == q512::kVersion ||
            reported == q512::kVersionLabel ||
            reported == std::string("v") + q512::kVersion;
        ImGui::Spacing();
        ImGui::PushTextWrapPos(0);
        if (!same_version) {
            ImGui::TextColored(theme::Amber, "This wallet window is %s but the node reports %s. Use matching builds.",
                               q512::kVersionLabel, reported.c_str());
        }
        else if (!status_.node_commit.empty() && status_.node_commit != q512::kGitCommit) {
            ImGui::TextColored(theme::Amber, "Same version, different build: this window is %s, the node is %s.",
                               q512::kGitCommit, status_.node_commit.c_str());
        }
        ImGui::PopTextWrapPos();
    }
    else if (!status_.online) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(theme::Muted, "Start or attach a node to see the node version.");
        ImGui::PopTextWrapPos();
    }
    if (!FileExists(wallet_path_.empty() ? JoinPath(dir_, "my.q5w") : wallet_path_)) {
        ImGui::PushFont(fonts_.small);
        ImGui::TextColored(theme::Faint, "No wallet file at that path yet.");
        ImGui::PopFont();
    }
    ImGui::Spacing();
    ImGui::TextColored(theme::Faint, "Links");
    auto link = [&](const char* url) {
        if (ImGui::TextLink(url)) OpenInFileManager(url);
    };
    link("https://q512.dev");
    link("https://explorer.q512.dev");
    link("https://github.com/Q512-Dev/Q512");
    ImGui::Spacing();
    ImGui::TextColored(theme::Faint, "MIT. See LICENSE.");
    theme::EndCard();
}

void App::DrawModals()
{
    if (pw_open_ && !ImGui::IsPopupOpen("Wallet password")) ImGui::OpenPopup("Wallet password");
    ImGui::SetNextWindowSize(ImVec2(440 * scale_, 0));
    if (ImGui::BeginPopupModal("Wallet password", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(theme::Text, "%s", pw_purpose_.c_str());
        ImGui::PopTextWrapPos();
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        const bool enter = theme::InputText("##pw", pw_buf_, sizeof pw_buf_, ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::Spacing();
        if (theme::GoldButton("Unlock", ImVec2(200 * scale_, 0)) || enter) {
            std::string password = pw_buf_;
            Cleanse(pw_buf_, sizeof pw_buf_);
            pw_open_ = false;
            ImGui::CloseCurrentPopup();
            auto then = std::move(pw_then_);
            pw_then_ = nullptr;
            if (then) then(password);
            Cleanse(password);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(-1, 0))) { Cleanse(pw_buf_, sizeof pw_buf_); pw_open_ = false; pw_then_ = nullptr; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    if (unload_warning_) { ImGui::OpenPopup("Unload cargo?"); unload_warning_ = false; }
    ImGui::SetNextWindowSize(ImVec2(540 * scale_, 0));
    if (ImGui::BeginPopupModal("Unload cargo?", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings)) {
        const std::string folder = JoinPath(dir_, "cargo-unloaded");
        ImGui::PushTextWrapPos(0);
        ImGui::PushFont(fonts_.strong);
        ImGui::TextColored(theme::Amber, "Warning");
        ImGui::PopFont();
        if (unload_single_) ImGui::TextWrapped("This decrypts the cargo in the selected transaction and writes it to:");
        else ImGui::TextWrapped("Unloading decrypts every cargo sent to this wallet and writes it to:");
        ImGui::PushFont(fonts_.mono); ImGui::TextColored(theme::Cream, "%s", folder.c_str()); ImGui::PopFont();
        ImGui::Spacing();
        ImGui::TextColored(theme::Muted, "\xE2\x80\xA2 The files are saved unencrypted. Anyone who can use this computer can read them.");
        ImGui::TextColored(theme::Muted, "\xE2\x80\xA2 Anyone with your cargo key can send you cargo. Do not open or run files you did not expect.");
        ImGui::TextColored(theme::Muted, "\xE2\x80\xA2 Files already unloaded with the same names are overwritten.");
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (theme::DangerButton("Unload cargo", ImVec2(220 * scale_, 0))) {
            ImGui::CloseCurrentPopup();
            const bool single = unload_single_;
            const std::uint64_t height = unload_height_;
            const TxId txid = unload_txid_;
            AskPassword("Unlock the wallet to decrypt your cargo.", [this, folder, single, height, txid](const std::string& pw) {
                std::string password = pw;
                Wallet* wallet = wallet_.get();
                auto mutex = wallet_mutex_;
                const std::uint16_t port = conf_.rpcport;
                Run([=, this]() mutable -> std::function<void()> {
                    std::lock_guard<std::mutex> lock(*mutex);
                    UnloadResult result; std::string error;
                    MakeDirs(folder);
                    const bool ok = single
                        ? UnloadCargoOf(*wallet, port, password, folder, height, txid, result, error)
                        : UnloadCargo(*wallet, port, password, folder, result, error);
                    Cleanse(password);
                    return [this, ok, result, error] {
                        if (!ok) { Toast(error, true); return; }
                        last_unload_ = result; have_unload_ = true;
                        Toast(result.cargos_opened ? "Cargo unloaded." : "No cargo addressed to this wallet yet.");
                    };
                });
            });
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(-1, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (quit_confirm_) { ImGui::OpenPopup("Close Q512?"); quit_confirm_ = false; }
    ImGui::SetNextWindowSize(ImVec2(460 * scale_, 0));
    if (ImGui::BeginPopupModal("Close Q512?", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings)) {
        std::string what;
        if (miner_.Running()) what = "the miner";
        if (node_started_by_us_ && node_.Running()) what += what.empty() ? "the node" : " and the node";
        ImGui::PushTextWrapPos(0);
        ImGui::TextWrapped("Closing this window stops %s it started.", what.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (theme::DangerButton("Stop and close", ImVec2(200 * scale_, 0))) { quit_approved_ = true; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Keep running", ImVec2(-1, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

bool App::WantsQuitConfirm()
{
    return miner_.Running() || (node_started_by_us_ && node_.Running());
}

void App::RequestQuit()
{
    if (WantsQuitConfirm()) quit_confirm_ = true;
    else quit_approved_ = true;
}

// In-window file browser for systems without a native picker we can call
// from a static binary (Linux).
void App::DrawFileBrowser()
{
    if (browser_open_) { ImGui::OpenPopup("Add files to cargo"); browser_open_ = false; }
    ImGui::SetNextWindowSize(ImVec2(640 * scale_, 470 * scale_), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Add files to cargo", nullptr, ImGuiWindowFlags_NoSavedSettings)) return;
    namespace fs = std::filesystem;
    std::error_code ec;
    ImGui::PushFont(fonts_.mono);
    ImGui::TextColored(theme::Cream, "%s", browser_dir_.c_str());
    ImGui::PopFont();
    if (ImGui::SmallButton("Up")) { browser_dir_ = fs::path(browser_dir_).parent_path().string(); if (browser_dir_.empty()) browser_dir_ = "/"; }
    ImGui::SameLine();
    if (ImGui::SmallButton("Home")) { if (const char* home = std::getenv("HOME")) browser_dir_ = home; }
    ImGui::SameLine();
    if (ImGui::SmallButton("Program folder")) browser_dir_ = dir_;
    std::vector<fs::directory_entry> dirs, files;
    for (fs::directory_iterator it(browser_dir_, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (!name.empty() && name[0] == '.') continue;
        std::error_code e2;
        if (it->is_directory(e2)) dirs.push_back(*it); else if (it->is_regular_file(e2)) files.push_back(*it);
    }
    auto by_name = [](const fs::directory_entry& a, const fs::directory_entry& b) { return a.path().filename() < b.path().filename(); };
    std::sort(dirs.begin(), dirs.end(), by_name);
    std::sort(files.begin(), files.end(), by_name);
    ImGui::BeginChild("##files", ImVec2(-1, -ImGui::GetFrameHeightWithSpacing() * 1.7f), ImGuiChildFlags_Borders);
    std::string enter;
    for (const auto& d : dirs) if (ImGui::Selectable(("[folder]  " + d.path().filename().string()).c_str())) enter = d.path().string();
    for (const auto& f : files) {
        const std::string path = f.path().string();
        std::error_code e3;
        const auto size = f.file_size(e3);
        const bool selected = std::find(browser_selected_.begin(), browser_selected_.end(), path) != browser_selected_.end();
        const std::string label = f.path().filename().string() + "   (" + std::to_string(size) + " B)";
        ImGui::BeginDisabled(size > CARGO_CAPACITY);
        if (ImGui::Selectable(label.c_str(), selected)) {
            if (selected) browser_selected_.erase(std::remove(browser_selected_.begin(), browser_selected_.end(), path), browser_selected_.end());
            else browser_selected_.push_back(path);
        }
        ImGui::EndDisabled();
    }
    ImGui::EndChild();
    if (!enter.empty()) browser_dir_ = enter;
    ImGui::TextColored(theme::Muted, "%zu selected. Files over 512 bytes are greyed out.", browser_selected_.size());
    ImGui::SameLine(ImGui::GetWindowWidth() - 250 * scale_);
    if (theme::GoldButton("Add", ImVec2(110 * scale_, 0))) {
        for (const auto& p : browser_selected_) AddCargoFile(p);
        browser_selected_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(110 * scale_, 0))) { browser_selected_.clear(); ImGui::CloseCurrentPopup(); }
    ImGui::EndPopup();
}

} // namespace q512::gui
