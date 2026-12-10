// Owner-only file helpers for Agent-Safe (tokens, audit, state).
// Unix: lstat/O_NOFOLLOW/0600 with euid checks (unchanged semantics).
// Windows (v1.0.3): owner SID == current user, no reparse points, and every
// allow ACE is for the current user, SYSTEM, Administrators or the owner
// aliases; files and directories are created with a protected owner-only DACL.
#pragma once

#include <cstddef>
#include <string>

namespace q512::agent_fs {

enum class Status { Missing, Private, Unsafe, Error };

std::string ParentOf(const std::string& path);
Status CheckPrivateFile(const std::string& path);
Status CheckPrivateDirectory(const std::string& path);
// Creates the directory owner-only when missing; true when it is private.
bool EnsurePrivateDirectory(const std::string& path);
// Exclusive create (fails if anything exists at path), write, flush, verify.
// Removes the file on any failure.
bool CreatePrivateFile(const std::string& path, const std::string& data);
// Reads a private file of at most max_size bytes. missing=true (and returns
// true) when nothing is at path.
bool ReadPrivateFile(const std::string& path, std::string& data, std::size_t max_size, bool& missing);
bool Replace(const std::string& from, const std::string& to);
bool Remove(const std::string& path);
bool SyncDirectory(const std::string& directory);

} // namespace q512::agent_fs
