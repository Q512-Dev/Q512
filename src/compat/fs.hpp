// Portable file helpers for Q512.
//
// On POSIX each helper is the exact system call the code used before, so
// Linux behaviour is unchanged. On Windows they map onto the MSVCRT/Win32
// equivalents. Files are always opened in binary mode on Windows.
#pragma once

#include <cerrno>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#ifndef LOCK_SH
#define LOCK_SH 1
#endif
#ifndef LOCK_EX
#define LOCK_EX 2
#endif
#ifndef LOCK_NB
#define LOCK_NB 4
#endif
#ifndef LOCK_UN
#define LOCK_UN 8
#endif
#endif

namespace q512::fs {

inline int MakeDirectory(const char* path) noexcept
{
#ifdef _WIN32
    if (::_mkdir(path) == 0) return 0;
    // Drive roots ("C:") and existing folders report EACCES or ENOENT on
    // Windows; normalise to EEXIST when a directory is already there.
    const DWORD attributes = ::GetFileAttributesA(path);
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        errno = EEXIST;
    }
    return -1;
#else
    return ::mkdir(path, 0777);
#endif
}

// Opens (creating if needed) a file used only to hold an advisory lock.
inline int OpenLockFile(const char* path) noexcept
{
#ifdef _WIN32
    return ::_open(path, _O_CREAT | _O_RDWR | _O_BINARY | _O_NOINHERIT,
        _S_IREAD | _S_IWRITE);
#else
    return ::open(path, O_CREAT | O_RDWR, 0644);
#endif
}

inline int CloseFile(int fd) noexcept
{
#ifdef _WIN32
    return ::_close(fd);
#else
    return ::close(fd);
#endif
}

// flock() semantics: LOCK_SH / LOCK_EX, optionally | LOCK_NB, or LOCK_UN.
inline int Flock(int fd, int operation) noexcept
{
#ifdef _WIN32
    const HANDLE handle = reinterpret_cast<HANDLE>(::_get_osfhandle(fd));
    if (handle == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    OVERLAPPED overlapped{};
    if ((operation & LOCK_UN) != 0) {
        if (::UnlockFileEx(handle, 0, MAXDWORD, MAXDWORD, &overlapped)) return 0;
        errno = EINVAL;
        return -1;
    }
    DWORD flags = 0;
    if ((operation & LOCK_EX) != 0) flags |= LOCKFILE_EXCLUSIVE_LOCK;
    if ((operation & LOCK_NB) != 0) flags |= LOCKFILE_FAIL_IMMEDIATELY;
    if (::LockFileEx(handle, flags, 0, MAXDWORD, MAXDWORD, &overlapped)) return 0;
    errno = EWOULDBLOCK;
    return -1;
#else
    return ::flock(fd, operation);
#endif
}

} // namespace q512::fs
