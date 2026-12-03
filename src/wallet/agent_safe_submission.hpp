#pragma once

#include "miner/rpc_client.hpp"
#include "wallet/agent_safe_service.hpp"

namespace q512 {

NodeSubmissionResult SubmitTransactionToNode(
    const miner::RpcClient& rpc,
    const Transaction& transaction);

} // namespace q512
