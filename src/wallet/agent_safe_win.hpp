// Internal Windows security helpers for Agent-Safe. Include only from .cpp.
#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <aclapi.h>
#include <string>

namespace q512::agent_win {

std::wstring Wide(const std::string& utf8);
// The process token's user SID (cached for the process lifetime).
PSID CurrentUserSid();
// Current user, SYSTEM, BUILTIN\Administrators, CREATOR OWNER, OWNER RIGHTS.
bool IsTrustedSid(PSID sid);
// Owner is the current user and every allow ACE is trusted.
bool HandleIsPrivate(HANDLE handle, SE_OBJECT_TYPE type);
bool TokenIsCurrentUser(HANDLE token);

// Security attributes: owner = current user, protected DACL granting only the
// current user full access.
class OwnerOnlySecurity {
public:
    OwnerOnlySecurity();
    ~OwnerOnlySecurity();
    OwnerOnlySecurity(const OwnerOnlySecurity&) = delete;
    OwnerOnlySecurity& operator=(const OwnerOnlySecurity&) = delete;
    bool Ok() const { return ok_; }
    SECURITY_ATTRIBUTES* Attributes() { return ok_ ? &attributes_ : nullptr; }
private:
    PACL acl_{nullptr};
    SECURITY_DESCRIPTOR descriptor_{};
    SECURITY_ATTRIBUTES attributes_{};
    bool ok_{false};
};

} // namespace q512::agent_win
#endif
