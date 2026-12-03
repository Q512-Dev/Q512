#include "wallet_gui/platform.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#else
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace q512::gui {

namespace fs = std::filesystem;

#ifdef _WIN32
namespace {
std::wstring Widen(const std::string& text)
{
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}
std::string Narrow(const std::wstring& text)
{
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}
std::wstring QuoteArg(const std::wstring& arg)
{
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') { ++slashes; continue; }
        if (c == L'"') out.append(slashes * 2 + 1, L'\\');
        else out.append(slashes, L'\\');
        slashes = 0;
        out.push_back(c);
    }
    out.append(slashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}
} // namespace
#endif

std::string ExecutableDir()
{
#ifdef _WIN32
    wchar_t buffer[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return Narrow(fs::path(std::wstring(buffer, n)).parent_path().wstring());
#else
    std::error_code ec;
    const fs::path self = fs::read_symlink("/proc/self/exe", ec);
    if (ec) return fs::current_path().string();
    return self.parent_path().string();
#endif
}

std::string JoinPath(const std::string& dir, const std::string& name)
{
#ifdef _WIN32
    return Narrow((fs::path(Widen(dir)) / fs::path(Widen(name))).wstring());
#else
    return (fs::path(dir) / name).string();
#endif
}

namespace {
fs::path P(const std::string& path)
{
#ifdef _WIN32
    return fs::path(Widen(path));
#else
    return fs::path(path);
#endif
}
}

bool FileExists(const std::string& path)
{
    std::error_code ec;
    return fs::is_regular_file(P(path), ec);
}

bool ReadWholeFile(const std::string& path, std::vector<std::uint8_t>& data, std::size_t limit)
{
    std::ifstream in(P(path), std::ios::binary);
    if (!in) return false;
    data.clear();
    char buffer[4096];
    while (in) {
        in.read(buffer, sizeof buffer);
        const std::streamsize got = in.gcount();
        if (got <= 0) break;
        if (data.size() + static_cast<std::size_t>(got) > limit) return false;
        data.insert(data.end(), buffer, buffer + got);
    }
    return true;
}

bool WriteWholeFile(const std::string& path, const std::vector<std::uint8_t>& data)
{
    std::ofstream out(P(path), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

bool MakeDirs(const std::string& path)
{
    std::error_code ec;
    fs::create_directories(P(path), ec);
    return fs::is_directory(P(path), ec);
}

void OpenInFileManager(const std::string& path)
{
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", Widen(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
    const pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execlp("xdg-open", "xdg-open", path.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    if (pid > 0) {
        std::thread([pid] { int status = 0; waitpid(pid, &status, 0); }).detach();
    }
#endif
}

unsigned LogicalCpuCount()
{
    const unsigned n = std::thread::hardware_concurrency();
    return n == 0 ? 1 : n;
}

bool NativeOpenFiles(std::vector<std::string>& paths, bool& available)
{
    paths.clear();
#ifdef _WIN32
    available = true;
    std::vector<wchar_t> buffer(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof ofn;
    ofn.lpstrFile = buffer.data();
    ofn.nMaxFile = static_cast<DWORD>(buffer.size());
    ofn.lpstrFilter = L"All files\0*.*\0";
    ofn.lpstrTitle = L"Add files to cargo";
    ofn.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return false;
    const std::wstring first(buffer.data());
    const wchar_t* next = buffer.data() + first.size() + 1;
    if (*next == L'\0') {
        paths.push_back(Narrow(first));
        return true;
    }
    while (*next != L'\0') {
        const std::wstring name(next);
        paths.push_back(Narrow((fs::path(first) / name).wstring()));
        next += name.size() + 1;
    }
    return true;
#else
    available = false;
    return false;
#endif
}

ChildProcess::~ChildProcess()
{
    Stop(3000);
}

void ChildProcess::PushText(const char* data, std::size_t size)
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t i = 0; i < size; ++i) {
        const char c = data[i];
        if (c == '\r') continue;
        if (c == '\n') {
            lines_.push_back(std::move(partial_));
            partial_.clear();
            while (lines_.size() > 4000) lines_.pop_front();
        }
        else if (partial_.size() < 16384) {
            partial_.push_back(c);
        }
    }
}

std::vector<std::string> ChildProcess::TakeLines()
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out(lines_.begin(), lines_.end());
    lines_.clear();
    return out;
}

#ifdef _WIN32

bool ChildProcess::Start(const std::string& program, const std::vector<std::string>& args,
                         const std::string& working_dir, std::string& error)
{
    if (Running()) { error = "already running"; return false; }
    if (reader_.joinable()) reader_.join();
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE read_end = nullptr, write_end = nullptr;
    if (!CreatePipe(&read_end, &write_end, &sa, 1 << 16)) { error = "CreatePipe failed"; return false; }
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_end;
    si.hStdError = write_end;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    std::wstring command = QuoteArg(Widen(program));
    for (const auto& arg : args) { command += L' '; command += QuoteArg(Widen(arg)); }
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(Widen(program).c_str(), command.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr,
                                   Widen(working_dir).c_str(), &si, &pi);
    CloseHandle(write_end);
    if (!ok) {
        CloseHandle(read_end);
        error = "could not start " + program + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    // Children die with the GUI even if it crashes.
    if (!job_) {
        job_ = CreateJobObjectW(nullptr, nullptr);
        if (job_) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
            info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &info, sizeof info);
        }
    }
    if (job_) AssignProcessToJobObject(job_, pi.hProcess);
    CloseHandle(pi.hThread);
    process_ = pi.hProcess;
    pid_ = pi.dwProcessId;
    read_pipe_ = read_end;
    running_ = true;
    reader_ = std::thread([this] { ReaderLoop(); });
    return true;
}

void ChildProcess::ReaderLoop()
{
    char buffer[4096];
    DWORD got = 0;
    while (ReadFile(read_pipe_, buffer, sizeof buffer, &got, nullptr) && got > 0) {
        PushText(buffer, got);
    }
}

bool ChildProcess::Running()
{
    if (!process_) return false;
    if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
        DWORD code = 0;
        GetExitCodeProcess(process_, &code);
        exit_code_ = static_cast<int>(code);
        CloseHandle(process_);
        process_ = nullptr;
        running_ = false;
        if (reader_.joinable()) reader_.join();
        if (read_pipe_) { CloseHandle(read_pipe_); read_pipe_ = nullptr; }
        return false;
    }
    return true;
}

void ChildProcess::Stop(int timeout_ms)
{
    if (!Running()) return;
    // Deliver Ctrl+C through the child's hidden console, exactly like
    // pressing Ctrl+C in its window. Our own process ignores it meanwhile.
    if (AttachConsole(pid_)) {
        SetConsoleCtrlHandler(nullptr, TRUE);
        GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
        FreeConsole();
        const DWORD waited = WaitForSingleObject(process_, static_cast<DWORD>(timeout_ms));
        SetConsoleCtrlHandler(nullptr, FALSE);
        if (waited == WAIT_OBJECT_0) { Running(); return; }
    }
    TerminateProcess(process_, 1);
    WaitForSingleObject(process_, 3000);
    Running();
}

#else

bool ChildProcess::Start(const std::string& program, const std::vector<std::string>& args,
                         const std::string& working_dir, std::string& error)
{
    if (Running()) { error = "already running"; return false; }
    if (reader_.joinable()) reader_.join();
    int fds[2];
    if (pipe(fds) != 0) { error = "pipe failed"; return false; }
    const pid_t parent = getpid();
    const pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); error = "fork failed"; return false; }
    if (pid == 0) {
        // Die with the GUI; Ctrl+C semantics come from SIGINT below.
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent) _exit(1);
        setpgid(0, 0);
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]); close(fds[1]);
        const int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) { dup2(devnull, STDIN_FILENO); close(devnull); }
        if (chdir(working_dir.c_str()) != 0) _exit(126);
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(program.c_str()));
        for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr);
        execv(program.c_str(), argv.data());
        _exit(127);
    }
    close(fds[1]);
    pid_ = pid;
    read_fd_ = fds[0];
    running_ = true;
    reader_ = std::thread([this] { ReaderLoop(); });
    return true;
}

void ChildProcess::ReaderLoop()
{
    char buffer[4096];
    for (;;) {
        const ssize_t got = read(read_fd_, buffer, sizeof buffer);
        if (got > 0) { PushText(buffer, static_cast<std::size_t>(got)); continue; }
        if (got < 0 && errno == EINTR) continue;
        break;
    }
}

bool ChildProcess::Running()
{
    if (pid_ <= 0) return false;
    int status = 0;
    const pid_t r = waitpid(pid_, &status, WNOHANG);
    if (r == pid_ || (r < 0 && errno == ECHILD)) {
        exit_code_ = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
        pid_ = -1;
        running_ = false;
        if (reader_.joinable()) reader_.join();
        if (read_fd_ >= 0) { close(read_fd_); read_fd_ = -1; }
        return false;
    }
    return true;
}

void ChildProcess::Stop(int timeout_ms)
{
    if (!Running()) return;
    kill(pid_, SIGINT);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!Running()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    kill(pid_, SIGKILL);
    for (int i = 0; i < 60 && Running(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

#endif

} // namespace q512::gui
