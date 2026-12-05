#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "core/types.hpp"

namespace q512::miner {

inline constexpr std::size_t MAX_MINER_THREADS = 256;

struct Config {
    std::string rpc_host{"127.0.0.1"};
    std::uint16_t rpc_port{51213};
    std::size_t threads{1};
    Bytes payout_commitment{};
    bool light{false};            // --light: force QuantumX light mode (256 MiB)
    bool large_pages{true};       // --no-large-pages turns the attempt off
    std::uint64_t benchmark_seconds{0};  // --benchmark=N: hash locally, no node
    std::uint64_t benchmark_switch_seconds{0};  // --benchmark-switch=N: rotate job every N s
    // --priority=idle|low|belownormal|normal|abovenormal|high
    // idle and low are the same: lowest CPU priority (Windows IDLE, nice 19).
    std::string priority{"normal"};
};

struct Template {
    Block block{};
    std::uint64_t height{0};
};

bool ParseConfig(int argc, char** argv, Config& config, bool& help);
bool ParseTemplateResponse(const std::string& response, Template& block_template);
bool ParseChainTipResponse(
    const std::string& response,
    BlockHash& tip,
    std::uint64_t& height);
std::string BuildTemplateRequest(const Bytes& payout_commitment);
std::string BuildSubmitRequest(const Block& block);
std::string BuildBlockchainInfoRequest();
std::string BuildWaitForNewBlockRequest(
    const BlockHash& tip,
    std::uint64_t timeout_milliseconds);
std::uint64_t WorkerNonce(std::uint64_t start, std::size_t worker, std::size_t workers);

/* v1.0.1 nodes refuse getblocktemplate with "node-not-synced" while they
   are behind the network or cut off from peers. */
bool ParseNotSyncedResponse(const std::string& response, std::string& reason);
/* Reads "miningready" from waitfornewblock/getblockchaininfo; false when the
   field is absent (older node). */
bool ParseMiningReady(const std::string& response, bool& ready);

enum class SubmitResult { Accepted, Duplicate, SideChain, Rejected, Error };
SubmitResult ClassifySubmitResponse(const std::string& response);

} // namespace q512::miner
