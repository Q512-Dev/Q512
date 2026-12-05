#include "compat/build_info.hpp"
#include "miner/miner.hpp"
#include "miner/rpc_client.hpp"

#include "consensus/pow.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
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
    // Flush every line so a GUI reading our stdout through a pipe sees it live.
    std::cout << std::unitbuf;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--version") {
            std::cout << "Q512 miner " << q512::kVersionWithCommit << '\n';
            return 0;
        }
    }
    q512::miner::Config config;
    bool help = false;
    if (!q512::miner::ParseConfig(argc, argv, config, help)) {
        std::cerr << "invalid arguments; use --help\n"; return 1;
    }
    if (help) {
        std::cout << "Q512 solo miner (QuantumX (fork))\n"
                     "q512-miner --rpc-host=127.0.0.1 --rpc-port=51213 --threads=N --payout-commitment=<64 hex>\n"
                     "  --payout-address=q51...   pay blocks to this q51 address\n"
                     "  --payout-commitment=HEX   or to this 64-hex ownership_commitment\n"
                     "  --light             force light mode (256 MiB); default is fast mode (about 2.3 GiB)\n"
                     "                      when at least 2.5 GiB of RAM is free\n"
                     "  --no-large-pages    do not try large/huge pages\n"
                     "  --priority=LEVEL    idle|low|belownormal|normal|abovenormal|high\n"
                     "                      low/idle = nicest to other programs (nice 19 / Windows idle)\n"
                     "  --version            print version and build commit\n"
                     "  --benchmark=SECONDS hash locally for SECONDS and print H/s (no node needed)\n"                     "  --benchmark-switch=SECONDS  during --benchmark, rotate the header every SECONDS\n"                     "                      (keeps VMs/threads; models a 1-2 s live tip change)\n";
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
        std::cout << "QuantumX (fork) starting"
                  << (config.light ? " (light mode requested)" : "; building fast-mode dataset if memory allows")
                  << std::endl;
        if (!randomx.Initialize(options)) {
            std::cerr << "QuantumX (fork) initialization failed\n";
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
        std::atomic<std::uint64_t> hashes{0}; std::atomic<bool> stop{false};
        std::atomic<std::uint64_t> job_generation{1};
        std::vector<std::thread> workers;
        for (std::size_t i = 0; i < config.threads; ++i) workers.emplace_back([&, i] {
            std::unique_ptr<q512::RandomXMiningWorker> worker;
            if (!randomx.CreateWorker(worker)) { stop.store(true); return; }
            q512::BlockHeader header{}; header.bits = 0x1d00ffff;
            std::uint64_t seen = 0;
            std::uint64_t local = 0;
            for (std::uint64_t nonce = i; !stop.load() && !stopping.load(); nonce += config.threads) {
                const std::uint64_t gen = job_generation.load(std::memory_order_relaxed);
                if (gen != seen) {
                    seen = gen;
                    header.timestamp = gen;
                    header.nonce = nonce = i;
                }
                header.nonce = nonce; q512::Hash256 hash{};
                if (!worker->Hash(header, hash)) { stop.store(true); break; }
                if (++local == 16) { hashes.fetch_add(local, std::memory_order_relaxed); local = 0; }
            }
            hashes.fetch_add(local, std::memory_order_relaxed);
        });
        const auto begin = std::chrono::steady_clock::now(); std::uint64_t last = 0; auto last_time = begin;
        auto last_switch = begin;
        while (!stop.load() && !stopping.load()) {
            InterruptibleSleep(std::chrono::milliseconds(100));
            const auto now = std::chrono::steady_clock::now();
            if (now - begin >= std::chrono::seconds(config.benchmark_seconds)) break;
            if (config.benchmark_switch_seconds != 0 &&
                now - last_switch >= std::chrono::seconds(config.benchmark_switch_seconds)) {
                job_generation.fetch_add(1, std::memory_order_relaxed);
                last_switch = now;
            }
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

    // Live hashrate is hashes divided by wall time since the first job,
    // including brief template swaps but not the initial dataset build.
    // (Summing per-thread durations used to report ~1/N of the real rate.)
    std::atomic<std::uint64_t> total_hashes{0};
    auto session_start = std::chrono::steady_clock::now();
    bool session_started = false;
    std::uint64_t last_hashes = 0;
    auto last_report = std::chrono::steady_clock::now();
    std::uint64_t last_height = 0;
    auto report_rate = [&](bool force) {
        if (!session_started) return;
        const auto now = std::chrono::steady_clock::now();
        const double wall =
            std::chrono::duration<double>(now - last_report).count();
        if ((!force && wall < 5.0) || wall < 0.2) return;
        const std::uint64_t current = total_hashes.load(std::memory_order_relaxed);
        const double rate = wall >= 0.0001
            ? (current - last_hashes) / wall
            : 0.0;
        std::cout << "threads=" << config.threads
                  << " hashes=" << current
                  << " H/s=" << std::fixed << std::setprecision(1) << rate
                  << std::defaultfloat;
        if (last_height != 0) std::cout << " height=" << last_height;
        std::cout << std::endl;
        last_hashes = current;
        last_report = now;
    };

    std::vector<std::unique_ptr<q512::RandomXMiningWorker>> pool(config.threads);
    for (std::size_t i = 0; i < config.threads; ++i) {
        if (!randomx.CreateWorker(pool[i])) {
            std::cerr << "QuantumX worker setup failed\n";
            return 1;
        }
    }

    std::mutex job_mutex;
    std::condition_variable job_cv;
    q512::miner::Template current_job;
    std::atomic<std::uint64_t> job_generation{0};
    std::atomic<bool> solved{false};
    q512::Block solved_block;
    std::mutex solution_mutex;
    std::mutex event_mutex;
    std::condition_variable event_cv;
    std::atomic<bool> tip_moved{false};
    std::atomic<bool> paused{false};

    std::vector<std::thread> workers;
    workers.reserve(config.threads);
    for (std::size_t i = 0; i < config.threads; ++i) {
        workers.emplace_back([&, i] {
            q512::RandomXMiningWorker* worker = pool[i].get();
            std::uint64_t seen = 0;
            while (!stopping.load(std::memory_order_acquire)) {
                const std::uint64_t gen = job_generation.load(std::memory_order_acquire);
                if (gen == 0 || gen == seen || paused.load(std::memory_order_acquire)) {
                    std::unique_lock<std::mutex> lock(job_mutex);
                    job_cv.wait_for(lock, std::chrono::milliseconds(100), [&] {
                        return stopping.load(std::memory_order_acquire) ||
                            job_generation.load(std::memory_order_acquire) != seen;
                    });
                    continue;
                }
                seen = gen;
                q512::miner::Template job;
                {
                    std::lock_guard<std::mutex> lock(job_mutex);
                    job = current_job;
                }
                q512::BlockHeader header = job.block.header;
                std::uint64_t local = 0;
                for (std::uint64_t nonce = q512::miner::WorkerNonce(0, i, config.threads);
                     !stopping.load(std::memory_order_relaxed) &&
                     !paused.load(std::memory_order_relaxed) &&
                     job_generation.load(std::memory_order_relaxed) == seen;
                     nonce += config.threads) {
                    header.nonce = nonce;
                    q512::Hash256 hash{};
                    if (!worker->Hash(header, hash)) {
                        solved.store(true, std::memory_order_release);
                        break;
                    }
                    if (++local == 16) {
                        total_hashes.fetch_add(local, std::memory_order_relaxed);
                        local = 0;
                    }
                    if (q512::HashMeetsProofTarget(header.bits, hash) &&
                        !solved.exchange(true, std::memory_order_acq_rel)) {
                        std::lock_guard<std::mutex> lock(solution_mutex);
                        solved_block = job.block;
                        solved_block.header.nonce = nonce;
                        job_cv.notify_all();
                        event_cv.notify_all();
                        break;
                    }
                }
                if (local != 0) {
                    total_hashes.fetch_add(local, std::memory_order_relaxed);
                }
            }
        });
    }

    const auto publish_job = [&](q512::miner::Template job) {
        {
            std::lock_guard<std::mutex> lock(job_mutex);
            current_job = std::move(job);
            last_height = current_job.height;
            solved.store(false, std::memory_order_release);
            paused.store(false, std::memory_order_release);
            job_generation.fetch_add(1, std::memory_order_release);
        }
        job_cv.notify_all();
        if (!session_started) {
            session_start = std::chrono::steady_clock::now();
            last_report = session_start;
            session_started = true;
        }
    };

    std::string not_synced_reason;
    auto fetch_template = [&](q512::miner::Template& job) -> bool {
        std::string response;
        not_synced_reason.clear();
        if (!rpc.Call(
                q512::miner::BuildTemplateRequest(config.payout_commitment),
                response)) {
            return false;
        }
        if (q512::miner::ParseNotSyncedResponse(response, not_synced_reason)) {
            return false;
        }
        return q512::miner::ParseTemplateResponse(response, job);
    };

    std::thread tip_watcher([&] {
        q512::miner::RpcClient watcher(config.rpc_host, config.rpc_port, 15000);
        watcher.SetCancelFlag(&stopping);
        bool longpoll_ok = true;
        std::uint64_t seen = 0;
        q512::BlockHash watch{};
        while (!stopping.load(std::memory_order_acquire)) {
            const std::uint64_t gen = job_generation.load(std::memory_order_acquire);
            if (gen == 0) {
                InterruptibleSleep(std::chrono::milliseconds(50));
                continue;
            }
            if (gen != seen) {
                std::lock_guard<std::mutex> lock(job_mutex);
                watch = current_job.block.header.previous_block;
                seen = gen;
            }
            std::string response;
            q512::BlockHash tip{};
            std::uint64_t height = 0;
            bool changed = false;
            if (longpoll_ok) {
                if (watcher.Call(
                        q512::miner::BuildWaitForNewBlockRequest(watch, 1000),
                        response) &&
                    q512::miner::ParseChainTipResponse(response, tip, height)) {
                    changed = tip != watch;
                    bool ready = true;
                    if (q512::miner::ParseMiningReady(response, ready) && !ready) {
                        // Node fell behind (or lost its peers): drop the
                        // job now instead of hashing a stale tip.
                        changed = true;
                    }
                }
                else if (!stopping.load(std::memory_order_acquire)) {
                    longpoll_ok = false;
                }
            }
            if (!longpoll_ok) {
                response.clear();
                if (watcher.Call(q512::miner::BuildBlockchainInfoRequest(), response) &&
                    q512::miner::ParseChainTipResponse(response, tip, height)) {
                    changed = tip != watch;
                    bool ready = true;
                    if (q512::miner::ParseMiningReady(response, ready) && !ready) {
                        changed = true;
                    }
                }
                if (!changed && !stopping.load(std::memory_order_acquire)) {
                    InterruptibleSleep(std::chrono::milliseconds(150));
                }
            }
            if (changed &&
                job_generation.load(std::memory_order_acquire) == seen) {
                tip_moved.store(true, std::memory_order_release);
                event_cv.notify_all();
            }
        }
    });

    bool standing_by = false;
    auto standby_since = std::chrono::steady_clock::now();
    auto standby_logged = standby_since;
    while (!stopping.load()) {
        q512::miner::Template job;
        if (!fetch_template(job)) {
            if (stopping.load()) break;
            if (!not_synced_reason.empty()) {
                // Stop hashing the old job: it builds on a stale tip.
                paused.store(true, std::memory_order_release);
                job_generation.fetch_add(1, std::memory_order_release);
                job_cv.notify_all();
                const auto now = std::chrono::steady_clock::now();
                if (!standing_by) {
                    standing_by = true;
                    standby_since = now;
                    standby_logged = now;
                    std::cout << "standby: mining paused, " << not_synced_reason
                              << "; will resume automatically once the node catches up"
                              << std::endl;
                }
                else if (now - standby_logged >= std::chrono::seconds(30)) {
                    standby_logged = now;
                    std::cout << "standby: still paused after "
                              << std::chrono::duration_cast<std::chrono::seconds>(now - standby_since).count()
                              << " s, " << not_synced_reason << std::endl;
                }
                InterruptibleSleep(std::chrono::milliseconds(1000));
                continue;
            }
            std::cerr << "template unavailable\n";
            report_rate(false);
            InterruptibleSleep(std::chrono::milliseconds(200));
            continue;
        }
        if (standing_by) {
            standing_by = false;
            std::cout << "resume: node synced again after "
                      << std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::steady_clock::now() - standby_since).count()
                      << " s; mining height " << job.height << std::endl;
        }
        tip_moved.store(false, std::memory_order_release);
        publish_job(std::move(job));

        while (!stopping.load()) {
            if (solved.load(std::memory_order_acquire)) {
                q512::Block found;
                {
                    std::lock_guard<std::mutex> lock(solution_mutex);
                    found = solved_block;
                }
                // Leave workers hashing this job until the next template is
                // published. Retiring the job first used to idle every thread
                // for the whole submit + getblocktemplate round trip, which
                // crushed live H/s whenever blocks came in faster than a few
                // seconds (easy launch / devtest difficulty, or a slow pipe).
                event_cv.notify_all();
                if (!stopping.load()) {
                    std::string submission;
                    const bool ok = rpc.Call(
                        q512::miner::BuildSubmitRequest(found), submission);
                    const auto now = std::chrono::steady_clock::now();
                    const std::uint64_t current =
                        total_hashes.load(std::memory_order_relaxed);
                    const double wall = session_started
                        ? std::chrono::duration<double>(now - last_report).count()
                        : 0.0;
                    std::cout << "height=" << last_height
                              << " hashes=" << current;
                    if (wall >= 0.0001) {
                        std::cout << " H/s=" << std::fixed << std::setprecision(1)
                                  << (current - last_hashes) / wall
                                  << std::defaultfloat;
                        if (wall >= 0.2) {
                            last_hashes = current;
                            last_report = now;
                        }
                    }
                    // Short status only: dumping the full RPC body used to
                    // stall a piped GUI on every block (and hid the H/s line).
                    const auto kind = ok
                        ? q512::miner::ClassifySubmitResponse(submission)
                        : q512::miner::SubmitResult::Error;
                    const char* label = "rpc-error";
                    if (ok) {
                        switch (kind) {
                        case q512::miner::SubmitResult::Accepted: label = "accepted"; break;
                        case q512::miner::SubmitResult::SideChain: label = "side-chain"; break;
                        case q512::miner::SubmitResult::Duplicate: label = "duplicate"; break;
                        case q512::miner::SubmitResult::Rejected: label = "rejected"; break;
                        case q512::miner::SubmitResult::Error: label = "rpc-error"; break;
                        }
                    }
                    std::cout << " submit=" << label << std::endl;
                }
                break;
            }
            if (tip_moved.exchange(false, std::memory_order_acq_rel)) {
                break;
            }
            report_rate(false);
            std::unique_lock<std::mutex> lock(event_mutex);
            event_cv.wait_for(lock, std::chrono::milliseconds(200), [&] {
                return stopping.load(std::memory_order_acquire) ||
                    solved.load(std::memory_order_acquire) ||
                    tip_moved.load(std::memory_order_acquire);
            });
        }
    }

    event_cv.notify_all();
    job_cv.notify_all();
    if (tip_watcher.joinable()) tip_watcher.join();
    for (auto& worker : workers) worker.join();
    report_rate(true);
    if (stopping.load()) {
        std::cerr << "stopped\n";
        return 130;
    }
    return 0;
}
