#include "miner/miner.hpp"

#include "consensus/consensus.hpp"
#include "core/serialize.hpp"
#include "crypto/hash.hpp"
#include "core/address.hpp"

#include <algorithm>
#include <charconv>
#include <thread>

namespace q512::miner {
namespace {

bool JsonString(const std::string& json, const std::string& key, std::string& value)
{
    const std::string marker = "\"" + key + "\":\"";
    const std::size_t start = json.find(marker);
    if (start == std::string::npos) return false;
    const std::size_t value_start = start + marker.size();
    const std::size_t end = json.find('"', value_start);
    if (end == std::string::npos) return false;
    value = json.substr(value_start, end - value_start);
    return true;
}

bool JsonU64(const std::string& json, const std::string& key, std::uint64_t& value)
{
    const std::string marker = "\"" + key + "\":";
    const std::size_t start = json.find(marker);
    if (start == std::string::npos) return false;
    const char* first = json.data() + start + marker.size();
    const char* last = json.data() + json.size();
    const auto result = std::from_chars(first, last, value);
    return result.ec == std::errc{};
}

bool ParseUnsigned(const std::string& text, std::uint64_t& value)
{
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

Hash256 ToHash(const Bytes& bytes)
{
    Hash256 hash{};
    std::copy(bytes.begin(), bytes.end(), hash.begin());
    return hash;
}

bool DecodeHexValue(const std::string& text, std::size_t maximum, Bytes& bytes)
{
    if (text.size() % 2 != 0 || text.size() / 2 > maximum) return false;
    bytes.clear(); bytes.reserve(text.size() / 2);
    const auto digit = [](char c) -> int { if (c >= '0' && c <= '9') return c - '0'; if (c >= 'a' && c <= 'f') return c - 'a' + 10; if (c >= 'A' && c <= 'F') return c - 'A' + 10; return -1; };
    for (std::size_t i = 0; i < text.size(); i += 2) { const int high = digit(text[i]); const int low = digit(text[i + 1]); if (high < 0 || low < 0) { bytes.clear(); return false; } bytes.push_back(static_cast<Byte>((high << 4) | low)); }
    return true;
}

std::string Hex(const Bytes& bytes)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string text; text.reserve(bytes.size() * 2);
    for (const Byte byte : bytes) { text.push_back(digits[byte >> 4]); text.push_back(digits[byte & 15]); }
    return text;
}
} // namespace

bool ParseConfig(int argc, char** argv, Config& config, bool& help)
{
    help = false;
    config.threads = std::max<std::size_t>(1, std::thread::hardware_concurrency());
    config.threads = std::min(config.threads, MAX_MINER_THREADS);
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help") { help = true; return true; }
        if (arg == "--light") { config.light = true; continue; }
        if (arg == "--fast") { config.light = false; continue; }
        if (arg == "--no-large-pages") { config.large_pages = false; continue; }
        const auto take = [&](const char* prefix, std::string& out) {
            const std::string p(prefix);
            if (arg.rfind(p, 0) != 0) return false;
            out = arg.substr(p.size()); return true;
        };
        std::string value;
        if (take("--rpc-host=", value)) { if (value.empty() || value.size() > 255) return false; config.rpc_host = value; continue; }
        if (take("--rpc-port=", value)) { std::uint64_t port = 0; if (!ParseUnsigned(value, port) || port == 0 || port > 65535) return false; config.rpc_port = static_cast<std::uint16_t>(port); continue; }
        if (take("--threads=", value)) { std::uint64_t count = 0; if (!ParseUnsigned(value, count) || count == 0 || count > MAX_MINER_THREADS) return false; config.threads = static_cast<std::size_t>(count); continue; }
        if (take("--benchmark=", value)) { std::uint64_t seconds = 0; if (!ParseUnsigned(value, seconds) || seconds == 0 || seconds > 3600) return false; config.benchmark_seconds = seconds; continue; }
        if (take("--benchmark-switch=", value)) { std::uint64_t seconds = 0; if (!ParseUnsigned(value, seconds) || seconds == 0 || seconds > 60) return false; config.benchmark_switch_seconds = seconds; continue; }
        if (take("--priority=", value)) {
            if (value == "idle" || value == "low" || value == "belownormal" ||
                value == "normal" || value == "abovenormal" || value == "high") {
                config.priority = value; continue;
            }
            return false;
        }
        if (take("--payout-address=", value)) {
            Hash256 decoded{};
            if (!DecodeAddress(value, Network::Mainnet, decoded)) return false;
            config.payout_commitment.assign(decoded.begin(), decoded.end());
            continue;
        }
        if (take("--payout-commitment=", value)) { if (!DecodeHexValue(value, LEGACY_OWNER_COMMITMENT_SIZE, config.payout_commitment) || config.payout_commitment.size() != LEGACY_OWNER_COMMITMENT_SIZE) return false; continue; }
        return false;
    }
    return config.benchmark_seconds != 0 ||
        config.payout_commitment.size() == LEGACY_OWNER_COMMITMENT_SIZE;
}

bool ParseTemplateResponse(const std::string& response, Template& block_template)
{
    std::string block_hex, header_hex, previous_hex, merkle_hex, commitment_hex;
    std::uint64_t height = 0, bits = 0, time = 0, nonce = 0, format = 0;
    if (response.size() > 2 * MAX_BLOCK_SIZE + 256 * 1024 || response.find("\"error\"") != std::string::npos ||
        !JsonString(response, "block", block_hex) || !JsonString(response, "header", header_hex) ||
        !JsonString(response, "previousblockhash", previous_hex) || !JsonString(response, "merkleroot", merkle_hex) ||
        !JsonString(response, "mergeminingcommitment", commitment_hex) ||
        !JsonU64(response, "height", height) || !JsonU64(response, "bits", bits) ||
        !JsonU64(response, "curtime", time) || !JsonU64(response, "nonce", nonce) || !JsonU64(response, "mergeminingformat", format) ||
        bits > UINT32_MAX || format > UINT8_MAX) return false;
    Bytes block_bytes, header_bytes, previous, merkle, commitment;
    if (!DecodeHexValue(block_hex, MAX_BLOCK_SIZE, block_bytes) || !DecodeHexValue(header_hex, 121, header_bytes) ||
        !DecodeHexValue(previous_hex, Hash256{}.size(), previous) || !DecodeHexValue(merkle_hex, Hash256{}.size(), merkle) || !DecodeHexValue(commitment_hex, Hash256{}.size(), commitment)) return false;
    Block decoded; std::size_t offset = 0; BlockHeader header;
    if (!DeserializeBlock(block_bytes, decoded) || SerializeBlock(decoded) != block_bytes ||
        !DeserializeBlockHeader(header_bytes, offset, header) || offset != header_bytes.size() ||
        SerializeBlockHeader(header) != header_bytes || decoded.header.version != header.version ||
        decoded.header.previous_block != header.previous_block || decoded.header.merkle_root != header.merkle_root ||
        decoded.header.timestamp != header.timestamp || decoded.header.bits != header.bits || decoded.header.nonce != header.nonce ||
        decoded.header.merge_mining_format != header.merge_mining_format || decoded.header.merge_mining_commitment != header.merge_mining_commitment ||
        header.previous_block != ToHash(previous) || header.merkle_root != ToHash(merkle) || header.timestamp != time || header.bits != bits || header.nonce != nonce ||
        static_cast<std::uint8_t>(header.merge_mining_format) != format || header.merge_mining_commitment != ToHash(commitment)) return false;
    block_template.block = std::move(decoded); block_template.height = height; return true;
}

std::string BuildTemplateRequest(const Bytes& payout_commitment) { return "{\"method\":\"getblocktemplate\",\"payoutcommitment\":\"" + Hex(payout_commitment) + "\"}"; }
std::string BuildSubmitRequest(const Block& block) { return "{\"method\":\"submitblock\",\"block\":\"" + Hex(SerializeBlock(block)) + "\"}"; }
bool ParseChainTipResponse(const std::string& response, BlockHash& tip, std::uint64_t& height)
{
    std::string hash_hex;
    if (response.find("\"error\"") != std::string::npos ||
        !JsonString(response, "bestblockhash", hash_hex) ||
        !JsonU64(response, "height", height)) {
        return false;
    }
    Bytes raw;
    if (!DecodeHexValue(hash_hex, Hash256{}.size(), raw) || raw.size() != Hash256{}.size()) {
        return false;
    }
    tip = ToHash(raw);
    return true;
}
std::string BuildBlockchainInfoRequest() { return "{\"method\":\"getblockchaininfo\"}"; }
std::string BuildWaitForNewBlockRequest(const BlockHash& tip, std::uint64_t timeout_milliseconds)
{
    Bytes raw(tip.begin(), tip.end());
    return "{\"method\":\"waitfornewblock\",\"tip\":\"" + Hex(raw) +
        "\",\"timeout\":" + std::to_string(timeout_milliseconds) + "}";
}
std::uint64_t WorkerNonce(std::uint64_t start, std::size_t worker, std::size_t workers) { return start + worker % workers; }
SubmitResult ClassifySubmitResponse(const std::string& response) { if (response.find("\"status\":\"accepted\"") != std::string::npos) return SubmitResult::Accepted; if (response.find("\"status\":\"duplicate\"") != std::string::npos) return SubmitResult::Duplicate; if (response.find("\"status\":\"side-chain\"") != std::string::npos) return SubmitResult::SideChain; return response.find("\"error\"") != std::string::npos ? SubmitResult::Rejected : SubmitResult::Error; }
bool ParseNotSyncedResponse(const std::string& response, std::string& reason)
{
    if (response.find("\"error\":\"node-not-synced\"") == std::string::npos) return false;
    if (!JsonString(response, "message", reason) || reason.empty()) reason = "node is not synced with the network";
    return true;
}

bool ParseMiningReady(const std::string& response, bool& ready)
{
    if (response.find("\"miningready\":false") != std::string::npos) { ready = false; return true; }
    if (response.find("\"miningready\":true") != std::string::npos) { ready = true; return true; }
    return false;   // node older than v1.0.1: no gate information
}

} // namespace q512::miner
