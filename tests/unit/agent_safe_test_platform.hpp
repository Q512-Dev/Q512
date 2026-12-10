// Test-only helpers: the per-platform meaning of "make private" / "make
// shared" for Agent-Safe file checks (chmod on Unix, DACLs on Windows).
#pragma once
#include "wallet/agent_safe_fs.hpp"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#ifdef _WIN32
#include "wallet/agent_safe_win.hpp"
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace q512::agent_test {

inline long long Pid()
{
#ifdef _WIN32
    return static_cast<long long>(GetCurrentProcessId());
#else
    return static_cast<long long>(getpid());
#endif
}

// A scratch root path that works on both platforms ("/tmp/<name>" on Unix).
inline std::string TempRoot(const std::string& name)
{
#ifdef _WIN32
    const auto p = (std::filesystem::temp_directory_path() / name).u8string();
    return std::string(p.begin(), p.end());
#else
    return "/tmp/" + name;
#endif
}

inline std::string U8(const std::filesystem::path& path)
{
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

#ifdef _WIN32
// mode: 0 private, 1 shared (Everyone read), 2 owner read/execute only.
inline bool SetDacl(const std::string& path, int mode)
{
    const PSID user = agent_win::CurrentUserSid();
    BYTE everyone[SECURITY_MAX_SID_SIZE]; DWORD size = sizeof(everyone);
    if (!user || !CreateWellKnownSid(WinWorldSid, nullptr, everyone, &size)) return false;
    EXPLICIT_ACCESSW access[2]{};
    access[0].grfAccessPermissions = mode == 2 ? (FILE_GENERIC_READ | FILE_GENERIC_EXECUTE) : GENERIC_ALL; access[0].grfAccessMode = SET_ACCESS;
    access[0].Trustee.TrusteeForm = TRUSTEE_IS_SID; access[0].Trustee.ptstrName = reinterpret_cast<LPWSTR>(user);
    access[1].grfAccessPermissions = GENERIC_READ; access[1].grfAccessMode = SET_ACCESS;
    access[1].Trustee.TrusteeForm = TRUSTEE_IS_SID; access[1].Trustee.ptstrName = reinterpret_cast<LPWSTR>(everyone);
    PACL acl = nullptr;
    if (SetEntriesInAclW(mode == 1 ? 2 : 1, access, nullptr, &acl) != ERROR_SUCCESS) return false;
    std::wstring wide = agent_win::Wide(path);
    const DWORD r = SetNamedSecurityInfoW(wide.data(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        user, nullptr, acl, nullptr);
    LocalFree(acl);
    return r == ERROR_SUCCESS;
}
#endif

// chmod 0700 / 0600 equivalent.
#ifdef _WIN32
// True under Wine (ntdll exports wine_get_version).
inline bool UnderWine()
{
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version") != nullptr;
}
#endif

inline bool MakePrivate(const std::filesystem::path& path)
{
#ifdef _WIN32
    const std::string text = U8(path);
    if (!SetDacl(text, 0)) return false;
    const bool directory = std::filesystem::is_directory(path);
    const auto status = directory ? agent_fs::CheckPrivateDirectory(text) : agent_fs::CheckPrivateFile(text);
    if (status == agent_fs::Status::Private) return true;
    /* Wine limitation: SetNamedSecurityInfo succeeds but never removes access
       from an existing object (its Unix mode bits stay as they were). Objects
       created with an owner-only DACL are private, so recreate this one. */
    if (!UnderWine()) return false;
    if (directory) {
        if (!std::filesystem::is_empty(path)) return false;
        std::filesystem::remove(path);
        return agent_fs::EnsurePrivateDirectory(text);
    }
    std::ifstream in(path, std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::filesystem::remove(path);
    return agent_fs::CreatePrivateFile(text, data);
#else
    return ::chmod(path.c_str(), std::filesystem::is_directory(path) ? 0700 : 0600) == 0;
#endif
}

// chmod 0500 equivalent for a directory: owner may list but not create.
// Under Wine this cannot take effect (see MakePrivate); callers check
// ReadOnlyDirEnforced() and skip the dependent assertions there.
inline bool MakeReadOnlyDir(const std::filesystem::path& path)
{
#ifdef _WIN32
    return SetDacl(U8(path), 2);
#else
    return ::chmod(path.c_str(), 0500) == 0;
#endif
}

// chmod 0644 equivalent: readable by everyone.
inline bool MakeShared(const std::filesystem::path& path)
{
#ifdef _WIN32
    return SetDacl(U8(path), 1);
#else
    return ::chmod(path.c_str(), std::filesystem::is_directory(path) ? 0755 : 0644) == 0;
#endif
}

// True when a directory made read-only really refuses new files.
inline bool ReadOnlyDirEnforced(const std::filesystem::path& path)
{
    const auto probe = path / "q512-write-probe";
    std::error_code ec;
    { std::ofstream out(probe); if (!out) return true; }
    std::filesystem::remove(probe, ec);
#ifdef _WIN32
    std::fprintf(stderr, "note: read-only directory not enforced%s; skipping dependent checks\n", UnderWine() ? " (Wine limitation)" : "");
#endif
    return false;
}

} // namespace q512::agent_test
