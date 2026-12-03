#pragma once
#include "wallet/agent_safe_adapter.hpp"
#include <string>
namespace q512::agent_token {
bool Read(const std::string&,std::string&);
bool Bootstrap(AgentSafeWalletAdapter&,AdapterCapabilities,const std::string&);
bool Rotate(AgentSafeWalletAdapter&,AdapterCapabilities,const std::string&,const std::string&);
}
