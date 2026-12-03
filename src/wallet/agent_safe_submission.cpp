#include "wallet/agent_safe_submission.hpp"

#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "wallet_cli/wallet_cli.hpp"

#include <cctype>

namespace q512 {
namespace {

std::string Hex(const TxId& txid)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string encoded;
    encoded.reserve(txid.size() * 2);
    for (const Byte byte : txid) {
        encoded.push_back(digits[byte >> 4]);
        encoded.push_back(digits[byte & 0x0f]);
    }
    return encoded;
}

bool IsExplicitError(const std::string& response)
{
    constexpr char prefix[] = "{\"error\":\"";
    if (response.rfind(prefix, 0) != 0) {
        return false;
    }

    bool escaped = false;
    std::size_t position = sizeof(prefix) - 1;
    for (; position < response.size(); ++position) {
        const char value = response[position];
        if (static_cast<unsigned char>(value) < 0x20) {
            return false;
        }
        if (escaped) {
            if (value != '"' && value != '\\' && value != '/' &&
                value != 'b' && value != 'f' && value != 'n' &&
                value != 'r' && value != 't') {
                return false;
            }
            escaped = false;
            continue;
        }
        if (value == '\\') {
            escaped = true;
            continue;
        }
        if (value == '"') {
            ++position;
            break;
        }
    }
    if (position > response.size() || escaped) {
        return false;
    }
    if (position >= response.size() || response[position] != '}') {
        return false;
    }
    ++position;
    while (position < response.size() &&
           std::isspace(static_cast<unsigned char>(response[position]))) {
        ++position;
    }
    return position == response.size();
}

} // namespace

NodeSubmissionResult SubmitTransactionToNode(
    const miner::RpcClient& rpc,
    const Transaction& transaction)
{
    std::string response;
    const auto transport = rpc.CallDetailed(
        wallet_cli::BuildSendRawTransactionRequest(transaction),
        response);
    if (transport == miner::RpcCallResult::NotSent) {
        return NodeSubmissionResult::Rejected;
    }
    if (transport == miner::RpcCallResult::Uncertain) {
        return NodeSubmissionResult::Uncertain;
    }

    std::string status;
    std::string returned_txid;
    if (wallet_cli::ParseSendResponse(response, status, returned_txid) &&
        returned_txid == Hex(TransactionId(transaction))) {
        return NodeSubmissionResult::Accepted;
    }
    if (IsExplicitError(response)) {
        return NodeSubmissionResult::Rejected;
    }
    return NodeSubmissionResult::Uncertain;
}

} // namespace q512
