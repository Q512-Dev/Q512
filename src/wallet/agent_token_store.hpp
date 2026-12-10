#pragma once
#include "wallet/agent_safe_adapter.hpp"
#include <filesystem>
#include <string>
namespace q512::agent_token {
bool Read(const std::string&,std::string&);
bool Bootstrap(AgentSafeWalletAdapter&,AdapterCapabilities,const std::string&);
bool Rotate(AgentSafeWalletAdapter&,AdapterCapabilities,const std::string&,const std::string&);
#ifdef _WIN32
/* On Windows std::filesystem::path does not convert to std::string; accept
   paths directly (UTF-8). */
inline std::string PathText(const std::filesystem::path& p){const auto t=p.u8string();return std::string(t.begin(),t.end());}
inline bool Read(const std::filesystem::path& p,std::string& t){return Read(PathText(p),t);}
inline bool Bootstrap(AgentSafeWalletAdapter& a,AdapterCapabilities c,const std::filesystem::path& p){return Bootstrap(a,c,PathText(p));}
inline bool Rotate(AgentSafeWalletAdapter& a,AdapterCapabilities c,const std::filesystem::path& p,const std::filesystem::path& admin){return Rotate(a,c,PathText(p),PathText(admin));}
#endif
}
