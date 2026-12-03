#include "miner/miner.hpp"
#include "miner/rpc_client.hpp"

#include "consensus/pow.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <signal.h>
#endif

namespace {
std::atomic<bool> stopping{false};
// Until the mining/benchmark loop is running, Ctrl+C should abort immediately
// (dataset init cannot be cancelled mid-way). After that, just set the flag so
// workers can stop and the process exits cleanly.
std::atomic<bool> interruptible{false};
void Stop(int)
{
    stopping.store(true);
    if (!interruptible.load(std::memory_order_acquire)) {
        _exit(130);
    }
}

#ifdef _WIN32
BOOL WINAPI ConsoleHandler(DWORD type)
{
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT ||
        type == CTRL_CLOSE_EVENT) {
        stopping.store(true);
        if (!interruptible.load(std::memory_order_acquire)) {
            ExitProcess(130);
        }
        return TRUE;
    }
    return FALSE;
}
#endif

void InterruptibleSleep(std::chrono::milliseconds duration)
{
    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (!stopping.load(std::memory_order_acquire)) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return;
        auto slice = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        if (slice > std::chrono::milliseconds(100)) slice = std::chrono::milliseconds(100);
        if (slice.count() < 1) return;
        std::this_thread::sleep_for(slice);
    }
}

void InstallStopSignals()
{
#ifdef _WIN32
    std::signal(SIGINT, Stop);
    std::signal(SIGTERM, Stop);
    SetConsoleCtrlHandler(ConsoleHandler, TRUE);
#else
    // No SA_RESTART: blocking RPC poll/recv must return EINTR so Ctrl+C
    // is not absorbed by a restarted syscall.
    struct sigaction action {};
    action.sa_handler = Stop;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);
#endif
}

bool ApplyPriority(const std::string& priority)
{
    if (priority.empty() || priority == "normal") return true;
#ifdef _WIN32
    DWORD cls = NORMAL_PRIORITY_CLASS;
    if (priority == "idle" || priority == "low") cls = IDLE_PRIORITY_CLASS;
    else if (priority == "belownormal") cls = BELOW_NORMAL_PRIORITY_CLASS;
    else if (priority == "abovenormal") cls = ABOVE_NORMAL_PRIORITY_CLASS;
    else if (priority == "high") cls = HIGH_PRIORITY_CLASS;
    else return false;
    if (!SetPriorityClass(GetCurrentProcess(), cls)) {
        std::cerr << "note: could not set process priority to " << priority << "\n";
        return false;
    }
    return true;
#else
    int nice_value = 0;
    if (priority == "idle" || priority == "low") nice_value = 19;
    else if (priority == "belownormal") nice_value = 10;
    else if (priority == "abovenormal") nice_value = -5;
    else if (priority == "high") nice_value = -10;
    else return false;
    if (setpriority(PRIO_PROCESS, 0, nice_value) != 0) {
        std::cerr << "note: could not set nice " << nice_value
                  << " (" << std::strerror(errno)
                  << "); continuing at the current priority\n";
        return false;
    }
    return true;
#endif
}
} // namespace

int main(int argc, char** argv)
{
    q512::miner::Config config;
    bool help = false;
    if (!q512::miner::ParseConfig(argc, argv, config, help)) {
        std::cerr << "invalid arguments; use --help\n"; return 1;
    }
    if (help) {
        std::cout << "Q512 solo miner (QuantumX proof of work, RandomX-based)\n"
                     "q512-miner --rpc-host=127.0.0.1 --rpc-port=51213 --threads=N --payout-commitment=<64 hex>\n"
                     "  --light             force light mode (256 MiB); default is fast mode (about 2.3 GiB)\n"
                     "                      when at least 2.5 GiB of RAM is free\n"
                     "  --no-large-pages    do not try large/huge pages\n"
                     "  --priority=LEVEL    idle|low|belownormal|normal|abovenormal|high\n"
                     "                      low/idle = nicest to other programs (nice 19 / Windows idle)\n"
                     "  --benchmark=SECONDS hash locally for SECONDS and print H/s (no node needed)\n";
        return 0;
    }
    InstallStopSignals();
    ApplyPriority(config.priority);
    if (config.priority != "normal") {
        std::cout << "priority=" << config.priority << '\n';
    }

    q512::miner::RpcClient rpc(config.rpc_host, config.rpc_port);
    rpc.SetCancelFlag(&stopping);
    q512::RandomXMiningContext randomx;
    {
        q512::RandomXMiningOptions options;
        options.force_light = config.light;
        options.large_pages = config.large_pages;
        const auto init_started = std::chrono::steady_clock::now();
        std::cout << "QuantumX (RandomX-based) starting"
                  << (config.light ? " (light mode requested)" : "; building fast-mode dataset if memory allows")
                  << std::endl;
        if (!randomx.Initialize(options)) {
            std::cerr << "QuantumX (RandomX-based) initialization failed\n";
            return 1;
        }
        const auto info = randomx.Info();
        const double init_seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - init_started).count();
        std::cout << "mode=" << (info.fast_mode ? "fast" : "light")
                  << " large_pages=" << (info.large_pages ? "on" : "off")
                  << " init=" << std::fixed << std::setprecision(1) << init_seconds << "s threads="
                  << config.threads << '\n';
        if (info.fell_back_to_light)
            std::cout << "note: fast mode unavailable (free RAM "
                      << info.available_memory_bytes / (1024 * 1024)
                      << " MiB, need about 2560); using light mode\n";
        if (info.large_pages_requested && !info.large_pages)
            std::cout << "note: large pages unavailable; using normal pages (see README for how to enable them)\n";
        std::cout << std::defaultfloat;
    }
    interruptible.store(true, std::memory_order_release);
    if (config.benchmark_seconds != 0) {
        std::atomic<std::uint64_t> hashes{0}; std::atomic<bool> stop{false}; std::vector<std::thread> workers;
        for (std::size_t i = 0; i < config.threads; ++i) workers.emplace_back([&, i] {
            std::unique_ptr<q512::RandomXMiningWorker> worker;
            if (!randomx.CreateWorker(worker)) { stop.store(true); return; }
            q512::BlockHeader header{}; header.bits = 0x1d00ffff;
            std::uint64_t local = 0;
            for (std::uint64_t nonce = i; !stop.load() && !stopping.load(); nonce += config.threads) {
                header.nonce = nonce; q512::Hash256 hash{};
                if (!worker->Hash(header, hash)) { stop.store(true); break; }
                if (++local == 16) { hashes.fetch_add(local, std::memory_order_relaxed); local = 0; }
            }
            hashes.fetch_add(local, std::memory_order_relaxed);
        });
        const auto begin = std::chrono::steady_clock::now(); std::uint64_t last = 0; auto last_time = begin;
        while (!stop.load() && !stopping.load()) {
            InterruptibleSleep(std::chrono::seconds(1));
            const auto now = std::chrono::steady_clock::now();
            if (now - begin >= std::chrono::seconds(config.benchmark_seconds)) break;
            if (now - last_time >= std::chrono::seconds(5)) {
                const auto c = hashes.load();
                std::cout << "H/s=" << std::fixed << std::setprecision(1)
                          << (c - last) / std::chrono::duration<double>(now - last_time).count()
                          << std::endl;
                last = c; last_time = now;
            }
        }
        stop.store(true); for (auto& w : workers) w.join();
        const double total = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        std::cout << "benchmark threads=" << config.threads << " hashes=" << hashes.load()
                  << " seconds=" << std::fixed << std::setprecision(1) << total
                  << " H/s=" << hashes.load() / total << '\n';
        if (stopping.load()) {
            std::cerr << "stopped\n";
            return 130;
        }
        return 0;
    }

    // Session hashrate: keep counting across short jobs so an H/s line still
    // appears every 5 seconds when blocks are found faster than that.
    std::atomic<std::uint64_t> total_hashes{0};
    std::atomic<std::uint64_t> hash_ns{0};
    std::uint64_t last_hashes = 0;
    std::uint64_t last_hash_ns = 0;
    auto last_report = std::chrono::steady_clock::now();
    std::uint64_t last_height = 0;
    // H/s is hashes divided by time spent actually hashing, not RPC or
    // template-wait time, so the number stays meaningful on easy devtest
    // difficulty where a block can be found in a handful of hashes.
    auto report_rate = [&](bool force) {
        const auto now = std::chrono::steady_clock::now();
        const double wall =
            std::chrono::duration<double>(now - last_report).count();
        if ((!force && wall < 5.0) || wall < 0.2) return;
        const std::uint64_t current = total_hashes.load(std::memory_order_relaxed);
        const std::uint64_t ns = hash_ns.load(std::memory_order_relaxed);
        const double hashed = static_cast<double>(ns - last_hash_ns) / 1e9;
        const double rate = hashed >= 0.0001
            ? (current - last_hashes) / hashed
            : 0.0;
        std::cout << "threads=" << config.threads
                  << " hashes=" << current
                  << " H/s=" << std::fixed << std::setprecision(1) << rate
                  << std::defaultfloat;
        if (last_height != 0) std::cout << " height=" << last_height;
        std::cout << std::endl;
        last_hashes = current;
        last_hash_ns = ns;
        last_report = now;
    };

    // Create RandomX workers once and reuse them across templates. Creating a
    // VM per job hid the real H/s on easy (devtest) difficulty.
    std::vector<std::unique_ptr<q512::RandomXMiningWorker>> pool(config.threads);
    for (std::size_t i = 0; i < config.threads; ++i) {
        if (!randomx.CreateWorker(pool[i])) {
            std::cerr << "QuantumX worker setup failed\n";
            return 1;
        }
    }

    while (!stopping.load()) {
        std::string response; q512::miner::Template job;
        if (!rpc.Call(q512::miner::BuildTemplateRequest(config.payout_commitment), response) ||
            !q512::miner::ParseTemplateResponse(response, job)) {
            if (stopping.load()) break;
            std::cerr << "template unavailable\n";
            report_rate(false);
            InterruptibleSleep(std::chrono::seconds(2));
            continue;
        }
        last_height = job.height;
        std::atomic<bool> cancelled{false}, solved{false};
        q512::Block solved_block; std::mutex solution_mutex; std::vector<std::thread> workers;
        for (std::size_t i = 0; i < config.threads; ++i) workers.emplace_back([&, i] {
            q512::RandomXMiningWorker* worker = pool[i].get();
            q512::BlockHeader header = job.block.header;
            std::uint64_t local = 0;
            const auto hash_started = std::chrono::steady_clock::now();
            for (std::uint64_t nonce = q512::miner::WorkerNonce(0, i, config.threads);
                 !cancelled.load() && !stopping.load();
                 nonce += config.threads) {
                header.nonce = nonce; q512::Hash256 hash{};
                if (!worker->Hash(header, hash)) { cancelled.store(true); break; }
                if (++local == 16) {
                    total_hashes.fetch_add(local, std::memory_order_relaxed);
                    local = 0;
                }
                if (q512::HashMeetsProofTarget(header.bits, hash) && !solved.exchange(true)) {
                    std::lock_guard<std::mutex> lock(solution_mutex);
                    solved_block = job.block;
                    solved_block.header.nonce = nonce;
                    cancelled.store(true);
                    break;
                }
            }
            if (local != 0) total_hashes.fetch_add(local, std::memory_order_relaxed);
            hash_ns.fetch_add(
                static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - hash_started)
                        .count()),
                std::memory_order_relaxed);
        });
        const auto started = std::chrono::steady_clock::now();
        while (!cancelled.load() && !stopping.load()) {
            InterruptibleSleep(std::chrono::seconds(1));
            if (stopping.load()) break;
            report_rate(false);
            if (std::chrono::steady_clock::now() - started >= std::chrono::seconds(10))
                cancelled.store(true);
        }
        cancelled.store(true);
        for (auto& worker : workers) worker.join();
        report_rate(false);
        // Skip a new RPC if the user already asked us to stop; a found
        // block can be submitted on the next run.
        if (solved.load() && !stopping.load()) {
            std::string submission;
            const bool ok = rpc.Call(q512::miner::BuildSubmitRequest(solved_block), submission);
            const std::uint64_t current = total_hashes.load(std::memory_order_relaxed);
            const std::uint64_t ns = hash_ns.load(std::memory_order_relaxed);
            const double hashed = static_cast<double>(ns - last_hash_ns) / 1e9;
            std::cout << "height=" << job.height
                      << " hashes=" << current;
            if (hashed >= 0.0001) {
                std::cout << " H/s=" << std::fixed << std::setprecision(1)
                          << (current - last_hashes) / hashed
                          << std::defaultfloat;
            }
            std::cout << " submit=" << (ok ? submission : "rpc-error") << '\n';
        }
    }
    report_rate(true);
    if (stopping.load()) {
        std::cerr << "stopped\n";
        return 130;
    }
    return 0;
}
