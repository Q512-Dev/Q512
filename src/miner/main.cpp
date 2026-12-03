#include "miner/miner.hpp"
#include "miner/rpc_client.hpp"

#include "consensus/pow.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {
std::atomic<bool> stopping{false};
void Stop(int) { stopping.store(true); }
}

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
                     "  --benchmark=SECONDS hash locally for SECONDS and print H/s (no node needed)\n";
        return 0;
    }
    std::signal(SIGINT, Stop); std::signal(SIGTERM, Stop);
    q512::miner::RpcClient rpc(config.rpc_host, config.rpc_port);
    q512::RandomXMiningContext randomx;
    {
        q512::RandomXMiningOptions options;
        options.force_light = config.light;
        options.large_pages = config.large_pages;
        const auto init_started = std::chrono::steady_clock::now();
        std::cout << "QuantumX (RandomX-based) starting"
                  << (config.light ? " (light mode requested)" : "; building fast-mode dataset if memory allows") << std::endl;
        if (!randomx.Initialize(options)) { std::cerr << "QuantumX (RandomX-based) initialization failed\n"; return 1; }
        const auto info = randomx.Info();
        const double init_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - init_started).count();
        std::cout << "mode=" << (info.fast_mode ? "fast" : "light")
                  << " large_pages=" << (info.large_pages ? "on" : "off")
                  << " init=" << std::fixed << std::setprecision(1) << init_seconds << "s threads=" << config.threads << '\n';
        if (info.fell_back_to_light)
            std::cout << "note: fast mode unavailable (free RAM "
                      << info.available_memory_bytes / (1024 * 1024) << " MiB, need about 2560); using light mode\n";
        if (info.large_pages_requested && !info.large_pages)
            std::cout << "note: large pages unavailable; using normal pages (see README for how to enable them)\n";
        std::cout << std::defaultfloat;
    }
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
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const auto now = std::chrono::steady_clock::now();
            if (now - begin >= std::chrono::seconds(config.benchmark_seconds)) break;
            if (now - last_time >= std::chrono::seconds(5)) { const auto c = hashes.load(); std::cout << "h/s=" << std::fixed << std::setprecision(1) << (c - last) / std::chrono::duration<double>(now - last_time).count() << std::endl; last = c; last_time = now; }
        }
        stop.store(true); for (auto& w : workers) w.join();
        const double total = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        std::cout << "benchmark threads=" << config.threads << " hashes=" << hashes.load() << " seconds=" << std::fixed << std::setprecision(1) << total << " H/s=" << hashes.load() / total << '\n';
        return 0;
    }
    while (!stopping.load()) {
        std::string response; q512::miner::Template job;
        if (!rpc.Call(q512::miner::BuildTemplateRequest(config.payout_commitment), response) || !q512::miner::ParseTemplateResponse(response, job)) { std::cerr << "template unavailable\n"; std::this_thread::sleep_for(std::chrono::seconds(2)); continue; }
        std::atomic<bool> cancelled{false}, solved{false}; std::atomic<std::uint64_t> hashes{0};
        q512::Block solved_block; std::mutex solution_mutex; std::vector<std::thread> workers;
        for (std::size_t i = 0; i < config.threads; ++i) workers.emplace_back([&, i] {
            std::unique_ptr<q512::RandomXMiningWorker> worker;
            if (!randomx.CreateWorker(worker)) { cancelled.store(true); return; }
            q512::BlockHeader header = job.block.header;
            for (std::uint64_t nonce = q512::miner::WorkerNonce(0, i, config.threads); !cancelled.load() && !stopping.load(); nonce += config.threads) {
                header.nonce = nonce; q512::Hash256 hash{};
                if (!worker->Hash(header, hash)) { cancelled.store(true); break; }
                hashes.fetch_add(1, std::memory_order_relaxed);
                if (q512::HashMeetsProofTarget(header.bits, hash) && !solved.exchange(true)) { std::lock_guard<std::mutex> lock(solution_mutex); solved_block = job.block; solved_block.header.nonce = nonce; cancelled.store(true); break; }
            }
        });
        const auto started = std::chrono::steady_clock::now();
        std::uint64_t last_hashes = 0; auto last_report = started;
        while (!cancelled.load() && !stopping.load()) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const auto now = std::chrono::steady_clock::now();
            if (now - last_report >= std::chrono::seconds(5)) {
                const std::uint64_t current = hashes.load(std::memory_order_relaxed);
                const double rate = (current - last_hashes) / std::chrono::duration<double>(now - last_report).count();
                std::cout << "height=" << job.height << " threads=" << config.threads << " hashes=" << current << " H/s=" << std::fixed << std::setprecision(1) << rate << std::defaultfloat << '\n';
                last_hashes = current; last_report = now;
            }
            if (now - started >= std::chrono::seconds(10)) cancelled.store(true);
        }
        cancelled.store(true); for (auto& worker : workers) worker.join();
        if (solved.load()) { std::string submission; const bool ok = rpc.Call(q512::miner::BuildSubmitRequest(solved_block), submission); std::cout << "height=" << job.height << " hashes=" << hashes << " submit=" << (ok ? submission : "rpc-error") << '\n'; }
    }
    return 0;
}
