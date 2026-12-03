// Small OS layer for the wallet GUI: where the program lives, child
// processes (q512d / q512-miner) with captured output, and file pickers.
#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <atomic>
#include <vector>

namespace q512::gui {

std::string ExecutableDir();
std::string JoinPath(const std::string& dir, const std::string& name);
bool FileExists(const std::string& path);
bool ReadWholeFile(const std::string& path, std::vector<std::uint8_t>& data, std::size_t limit);
bool WriteWholeFile(const std::string& path, const std::vector<std::uint8_t>& data);
bool MakeDirs(const std::string& path);
void OpenInFileManager(const std::string& path);
unsigned LogicalCpuCount();

// Native multi-file picker where the OS has one (Windows). Returns false
// when no native picker exists, so the caller shows its own browser.
bool NativeOpenFiles(std::vector<std::string>& paths, bool& available);

class ChildProcess
{
public:
    ChildProcess() = default;
    ~ChildProcess();
    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;

    bool Start(const std::string& program,
               const std::vector<std::string>& args,
               const std::string& working_dir,
               std::string& error);
    bool Running();
    // Ctrl+C / SIGINT first, then a hard stop after timeout_ms.
    void Stop(int timeout_ms = 6000);
    int ExitCode() const { return exit_code_; }
    std::vector<std::string> TakeLines();

private:
    void ReaderLoop();
    void PushText(const char* data, std::size_t size);
    std::mutex mutex_;
    std::deque<std::string> lines_;
    std::string partial_;
    std::thread reader_;
    std::atomic<bool> running_{false};
    int exit_code_{0};
#ifdef _WIN32
    void* process_{nullptr};
    void* read_pipe_{nullptr};
    void* job_{nullptr};
    unsigned long pid_{0};
#else
    int pid_{-1};
    int read_fd_{-1};
#endif
};

} // namespace q512::gui
