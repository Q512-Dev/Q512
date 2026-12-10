#include "wallet/agent_safe_fs.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>

#ifdef _WIN32
#include "wallet/agent_safe_win.hpp"
#include <sddl.h>
#include <mutex>
#include <vector>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace q512::agent_fs {

std::string ParentOf(const std::string& path)
{
#ifdef _WIN32
    const auto slash = path.find_last_of("/\\");
    if (slash == std::string::npos) return ".";
    if (slash == 0) return path.substr(0, 1);
    if (slash == 2 && path.size() > 1 && path[1] == ':') return path.substr(0, 3);
    return path.substr(0, slash);
#else
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? "." : (slash == 0 ? "/" : path.substr(0, slash));
#endif
}

#ifndef _WIN32

namespace {
bool PrivateStat(const struct stat& s, bool directory)
{
    return (directory ? S_ISDIR(s.st_mode) : S_ISREG(s.st_mode)) &&
           s.st_uid == geteuid() && (s.st_mode & 0077) == 0;
}
Status Check(const std::string& path, bool directory)
{
    struct stat s{};
    errno = 0;
    if (lstat(path.c_str(), &s) != 0) return errno == ENOENT ? Status::Missing : Status::Error;
    return PrivateStat(s, directory) ? Status::Private : Status::Unsafe;
}
} // namespace

Status CheckPrivateFile(const std::string& path) { return Check(path, false); }
Status CheckPrivateDirectory(const std::string& path) { return Check(path, true); }

bool EnsurePrivateDirectory(const std::string& path)
{
    if (path.empty()) return false;
    Status status = CheckPrivateDirectory(path);
    if (status == Status::Missing) {
        if (mkdir(path.c_str(), 0700) != 0) return false;
        status = CheckPrivateDirectory(path);
    }
    return status == Status::Private;
}

bool CreatePrivateFile(const std::string& path, const std::string& data)
{
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    bool ok = true;
    std::size_t offset = 0;
    while (ok && offset < data.size()) {
        const ssize_t n = write(fd, data.data() + offset, data.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ok = false; else offset += static_cast<std::size_t>(n);
    }
    struct stat s{};
    ok = ok && fsync(fd) == 0 && fstat(fd, &s) == 0 && PrivateStat(s, false);
    if (close(fd) != 0) ok = false;
    if (!ok) unlink(path.c_str());
    return ok;
}

bool ReadPrivateFile(const std::string& path, std::string& data, std::size_t max_size, bool& missing)
{
    missing = false;
    const Status status = CheckPrivateFile(path);
    if (status == Status::Missing) { missing = true; return true; }
    if (status != Status::Private) return false;
    const int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat s{};
    bool ok = fstat(fd, &s) == 0 && PrivateStat(s, false) && s.st_size >= 0 &&
              static_cast<std::uint64_t>(s.st_size) <= max_size;
    if (ok) {
        data.assign(static_cast<std::size_t>(s.st_size), '\0');
        std::size_t offset = 0;
        while (offset < data.size()) {
            const ssize_t n = read(fd, data.data() + offset, data.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { ok = false; break; }
            offset += static_cast<std::size_t>(n);
        }
    }
    if (close(fd) != 0) ok = false;
    return ok;
}

bool Replace(const std::string& from, const std::string& to) { return rename(from.c_str(), to.c_str()) == 0; }
bool Remove(const std::string& path) { return unlink(path.c_str()) == 0; }

bool SyncDirectory(const std::string& directory)
{
    const int fd = open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0) return false;
    bool ok = fsync(fd) == 0;
    if (close(fd) != 0) ok = false;
    return ok;
}

#else // _WIN32

namespace {
using agent_win::Wide;

HANDLE OpenNoFollow(const std::wstring& path, DWORD access, DWORD share, DWORD& error)
{
    HANDLE h = CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    error = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    return h;
}

bool HandleKindOk(HANDLE h, bool directory)
{
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info)) return false;
    if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return false;
    const bool is_dir = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return is_dir == directory;
}

Status Check(const std::string& path, bool directory)
{
    const std::wstring wide = Wide(path);
    if (wide.empty()) return Status::Error;
    DWORD error = 0;
    HANDLE h = OpenNoFollow(wide, READ_CONTROL | FILE_READ_ATTRIBUTES,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, error);
    if (h == INVALID_HANDLE_VALUE)
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? Status::Missing : Status::Error;
    const bool ok = HandleKindOk(h, directory) && agent_win::HandleIsPrivate(h, SE_FILE_OBJECT);
    CloseHandle(h);
    return ok ? Status::Private : Status::Unsafe;
}
} // namespace

Status CheckPrivateFile(const std::string& path) { return Check(path, false); }
Status CheckPrivateDirectory(const std::string& path) { return Check(path, true); }

bool EnsurePrivateDirectory(const std::string& path)
{
    if (path.empty()) return false;
    Status status = CheckPrivateDirectory(path);
    if (status == Status::Missing) {
        agent_win::OwnerOnlySecurity security;
        const std::wstring wide = Wide(path);
        if (!security.Ok() || wide.empty() || !CreateDirectoryW(wide.c_str(), security.Attributes())) return false;
        status = CheckPrivateDirectory(path);
    }
    return status == Status::Private;
}

bool CreatePrivateFile(const std::string& path, const std::string& data)
{
    agent_win::OwnerOnlySecurity security;
    const std::wstring wide = Wide(path);
    if (!security.Ok() || wide.empty()) return false;
    HANDLE h = CreateFileW(wide.c_str(), GENERIC_WRITE | READ_CONTROL, 0, security.Attributes(), CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    std::size_t offset = 0;
    while (ok && offset < data.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - offset, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(h, data.data() + offset, chunk, &written, nullptr) || written == 0) ok = false;
        else offset += written;
    }
    ok = ok && FlushFileBuffers(h) && HandleKindOk(h, false) && agent_win::HandleIsPrivate(h, SE_FILE_OBJECT);
    CloseHandle(h);
    if (!ok) DeleteFileW(wide.c_str());
    return ok;
}

bool ReadPrivateFile(const std::string& path, std::string& data, std::size_t max_size, bool& missing)
{
    missing = false;
    const Status status = CheckPrivateFile(path);
    if (status == Status::Missing) { missing = true; return true; }
    if (status != Status::Private) return false;
    const std::wstring wide = Wide(path);
    DWORD error = 0;
    HANDLE h = OpenNoFollow(wide, GENERIC_READ | READ_CONTROL, FILE_SHARE_READ, error);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = HandleKindOk(h, false) && agent_win::HandleIsPrivate(h, SE_FILE_OBJECT) &&
              GetFileSizeEx(h, &size) && size.QuadPart >= 0 &&
              static_cast<std::uint64_t>(size.QuadPart) <= max_size;
    if (ok) {
        data.assign(static_cast<std::size_t>(size.QuadPart), '\0');
        std::size_t offset = 0;
        while (offset < data.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - offset, 1u << 20));
            DWORD got = 0;
            if (!ReadFile(h, data.data() + offset, chunk, &got, nullptr) || got == 0) { ok = false; break; }
            offset += got;
        }
    }
    CloseHandle(h);
    return ok;
}

bool Replace(const std::string& from, const std::string& to)
{
    const std::wstring a = Wide(from), b = Wide(to);
    return !a.empty() && !b.empty() && MoveFileExW(a.c_str(), b.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

bool Remove(const std::string& path)
{
    const std::wstring wide = Wide(path);
    return !wide.empty() && DeleteFileW(wide.c_str());
}

bool SyncDirectory(const std::string&) { return true; }  // MOVEFILE_WRITE_THROUGH covers the rename

#endif

} // namespace q512::agent_fs

#ifdef _WIN32
namespace q512::agent_win {

std::wstring Wide(const std::string& utf8)
{
    if (utf8.empty() || utf8.find('\0') != std::string::npos) return {};
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

namespace {
std::vector<unsigned char> TokenUserBytes(HANDLE token)
{
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (size == 0) return {};
    std::vector<unsigned char> buffer(size);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) return {};
    return buffer;
}
bool WellKnown(PSID sid, WELL_KNOWN_SID_TYPE type)
{
    BYTE buffer[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(buffer);
    return CreateWellKnownSid(type, nullptr, buffer, &size) && EqualSid(sid, buffer);
}
} // namespace

PSID CurrentUserSid()
{
    static std::once_flag once;
    static std::vector<unsigned char> user;
    std::call_once(once, [] {
        HANDLE token = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
            user = TokenUserBytes(token);
            CloseHandle(token);
        }
    });
    if (user.empty()) return nullptr;
    return reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
}

bool IsTrustedSid(PSID sid)
{
    const PSID user = CurrentUserSid();
    if (!sid || !IsValidSid(sid)) return false;
    return (user && EqualSid(sid, user)) || WellKnown(sid, WinLocalSystemSid) ||
           WellKnown(sid, WinBuiltinAdministratorsSid) || WellKnown(sid, WinCreatorOwnerSid) ||
           WellKnown(sid, WinCreatorOwnerRightsSid);
}

bool HandleIsPrivate(HANDLE handle, SE_OBJECT_TYPE type)
{
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetSecurityInfo(handle, type, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &owner, nullptr, &dacl, nullptr, &descriptor) != ERROR_SUCCESS) return false;
    const PSID user = CurrentUserSid();
    bool ok = user && owner && EqualSid(owner, user) && dacl != nullptr;  // NULL DACL = everyone
    for (DWORD i = 0; ok && i < dacl->AceCount; ++i) {
        ACE_HEADER* header = nullptr;
        if (!GetAce(dacl, i, reinterpret_cast<void**>(&header))) { ok = false; break; }
        if (header->AceType == ACCESS_DENIED_ACE_TYPE || header->AceType == ACCESS_DENIED_OBJECT_ACE_TYPE) continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) { ok = false; break; }  // unknown allow forms: refuse
        auto* ace = reinterpret_cast<ACCESS_ALLOWED_ACE*>(header);
        if (!IsTrustedSid(reinterpret_cast<PSID>(&ace->SidStart))) ok = false;
    }
    LocalFree(descriptor);
    return ok;
}

bool TokenIsCurrentUser(HANDLE token)
{
    const auto bytes = TokenUserBytes(token);
    const PSID user = CurrentUserSid();
    return !bytes.empty() && user && EqualSid(reinterpret_cast<const TOKEN_USER*>(bytes.data())->User.Sid, user);
}

OwnerOnlySecurity::OwnerOnlySecurity()
{
    const PSID user = CurrentUserSid();
    if (!user) return;
    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = GENERIC_ALL;
    access.grfAccessMode = SET_ACCESS;
    access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(user);
    if (SetEntriesInAclW(1, &access, nullptr, &acl_) != ERROR_SUCCESS) return;
    if (!InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorOwner(&descriptor_, user, FALSE) ||
        !SetSecurityDescriptorDacl(&descriptor_, TRUE, acl_, FALSE) ||
        !SetSecurityDescriptorControl(&descriptor_, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) return;
    attributes_.nLength = sizeof(attributes_);
    attributes_.lpSecurityDescriptor = &descriptor_;
    attributes_.bInheritHandle = FALSE;
    ok_ = true;
}

OwnerOnlySecurity::~OwnerOnlySecurity()
{
    if (acl_) LocalFree(acl_);
}

} // namespace q512::agent_win
#endif
