#include "miner/miner.hpp"
#include "miner/rpc_client.hpp"

#include "consensus/pow.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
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
    if (help) { std::cout << "Q512 solo miner (QuantumX proof of work, RandomX-based)\nq512-miner --rpc-host=127.0.0.1 --rpc-port=51213 --threads=N --payout-commitment=<64 hex>\n"; return 0; }
    std::signal(SIGINT, Stop); std::signal(SIGTERM, Stop);
    q512::miner::RpcClient rpc(config.rpc_host, config.rpc_port);
    q512::RandomXMiningContext randomx;
    if (!randomx.Initialize()) { std::cerr << "QuantumX (RandomX-based) initialization failed\n"; return 1; }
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
        std::uint64_t last_hashes = 0;
        while (!cancelled.load() && !stopping.load()) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const auto elapsed = std::chrono::steady_clock::now() - started;
            if (std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() % 5 == 0) {
                const std::uint64_t current = hashes.load(std::memory_order_relaxed);
                std::cout << "height=" << job.height << " threads=" << config.threads << " hashes=" << current << " h/s=" << (current - last_hashes) / 5 << '\n';
                last_hashes = current;
            }
            if (elapsed >= std::chrono::seconds(10)) cancelled.store(true);
        }
        cancelled.store(true); for (auto& worker : workers) worker.join();
        if (solved.load()) { std::string submission; const bool ok = rpc.Call(q512::miner::BuildSubmitRequest(solved_block), submission); std::cout << "height=" << job.height << " hashes=" << hashes << " submit=" << (ok ? submission : "rpc-error") << '\n'; }
    }
    return 0;
}
