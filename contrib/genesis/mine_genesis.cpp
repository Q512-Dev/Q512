/*
 * Reproduces (or re-mines) the launch genesis block.
 *
 *   q512-genesis-miner TIMESTAMP [THREADS] [START_NONCE] [TEST_BITS_HEX]
 *
 * TEST_BITS_HEX (for example 207fffff) overrides the genesis bits for a
 * quick self-test only; omit it for the real search.
 *
 * Uses LaunchMainnetParams() for bits and the genesis message and searches
 * nonces from START_NONCE (default 0) until the QuantumX (RandomX) hash
 * meets the genesis target. Prints the values that go into chain_params.cpp.
 * Anyone can rerun it with the published timestamp and nonce to check them.
 */
#include "chain/block.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string Hex(const q512::Hash256& hash)
{
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (const auto byte : hash) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 15]);
    }
    return out;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: q512-genesis-miner TIMESTAMP [THREADS] [START_NONCE] [TEST_BITS_HEX]\n";
        return 2;
    }
    const std::uint64_t timestamp = std::stoull(argv[1]);
    const unsigned threads = argc > 2 ? static_cast<unsigned>(std::stoul(argv[2]))
                                      : std::max(1u, std::thread::hardware_concurrency());
    const std::uint64_t start = argc > 3 ? std::stoull(argv[3]) : 0;

    q512::ChainParams params = q512::LaunchMainnetParams();
    params.genesis_timestamp = timestamp;
    params.genesis_nonce = 0;
    if (argc > 4) params.genesis_bits = static_cast<std::uint32_t>(std::stoul(argv[4], nullptr, 16));
    q512::SetActivePowNetwork(params.network);
    const q512::Block base = q512::BuildGenesisBlock(params);

    q512::RandomXMiningContext randomx;
    q512::RandomXMiningOptions options;
    options.force_light = false;
    options.large_pages = true;
    if (!randomx.Initialize(options)) {
        std::cerr << "RandomX initialization failed\n";
        return 1;
    }
    std::cout << "mode=" << (randomx.Info().fast_mode ? "fast" : "light")
              << " threads=" << threads << " bits=0x" << std::hex << params.genesis_bits
              << std::dec << " timestamp=" << timestamp << std::endl;

    std::atomic<bool> found{false};
    std::atomic<std::uint64_t> hashes{0};
    std::mutex result_mutex;
    q512::BlockHeader winner{};
    const auto started = std::chrono::steady_clock::now();

    std::vector<std::thread> workers;
    for (unsigned t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            std::unique_ptr<q512::RandomXMiningWorker> worker;
            if (!randomx.CreateWorker(worker)) { found.store(true); return; }
            q512::BlockHeader header = base.header;
            q512::Hash256 hash{};
            std::uint64_t local = 0;
            for (std::uint64_t nonce = start + t; !found.load(std::memory_order_relaxed);
                 nonce += threads) {
                header.nonce = nonce;
                if (!worker->Hash(header, hash)) { found.store(true); return; }
                if (++local == 256) { hashes.fetch_add(local); local = 0; }
                if (q512::HashMeetsProofTarget(header.bits, hash)) {
                    std::lock_guard<std::mutex> lock(result_mutex);
                    if (!found.exchange(true)) winner = header;
                    return;
                }
            }
        });
    }
    std::thread reporter([&] {
        while (!found.load()) {
            for (int i = 0; i < 60 && !found.load(); ++i)
                std::this_thread::sleep_for(std::chrono::seconds(1));
            const double s = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - started).count();
            std::cout << "progress hashes=" << hashes.load() << " H/s="
                      << static_cast<std::uint64_t>(hashes.load() / (s > 0 ? s : 1)) << std::endl;
        }
    });
    for (auto& w : workers) w.join();
    reporter.join();

    q512::Block genesis = base;
    genesis.header = winner;
    q512::Hash256 pow{};
    if (!q512::CheckProofOfWork(genesis.header) || !q512::PowHash(genesis.header, pow)) {
        std::cerr << "no valid genesis found\n";
        return 1;
    }
    std::cout << "timestamp=" << genesis.header.timestamp << "\n"
              << "nonce=" << genesis.header.nonce << "\n"
              << "bits=0x" << std::hex << genesis.header.bits << std::dec << "\n"
              << "merkle_root=" << Hex(genesis.header.merkle_root) << "\n"
              << "pow_hash=" << Hex(pow) << "\n"
              << "genesis_hash=" << Hex(q512::BlockHashOf(genesis)) << "\n"
              << "hashes_tried=" << hashes.load() << std::endl;
    return 0;
}
