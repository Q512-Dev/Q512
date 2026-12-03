#include "wallet/agent_token_store.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace q512::agent_token {
namespace {

constexpr std::uint64_t SESSION_TTL = 86400;

void Cleanse(std::string& value)
{
    std::fill(value.begin(), value.end(), '\0');
    value.clear();
}

bool WriteAll(int fd, const std::string& value)
{
    std::size_t offset = 0;

    while (offset < value.size()) {
        const ssize_t written =
            write(
                fd,
                value.data() + offset,
                value.size() - offset);

        if (written < 0 && errno == EINTR) {
            continue;
        }

        if (written <= 0) {
            return false;
        }

        offset += static_cast<std::size_t>(written);
    }

    return true;
}

bool Write(
    const std::string& path,
    const std::string& token)
{
    if (token.size() != 64) {
        return false;
    }

    const int fd =
        open(
            path.c_str(),
            O_WRONLY |
            O_CREAT |
            O_EXCL |
            O_NOFOLLOW,
            0600);

    if (fd < 0) {
        return false;
    }

    struct stat status{};

    const bool ok =
        WriteAll(fd, token + "\n") &&
        fsync(fd) == 0 &&
        fstat(fd, &status) == 0 &&
        S_ISREG(status.st_mode) &&
        status.st_uid == geteuid() &&
        (status.st_mode & 0077) == 0;

    close(fd);

    if (!ok) {
        unlink(path.c_str());
    }

    return ok;
}

} // namespace

bool Read(
    const std::string& path,
    std::string& token)
{
    struct stat status{};

    if (lstat(path.c_str(), &status) != 0 ||
        !S_ISREG(status.st_mode) ||
        status.st_uid != geteuid() ||
        (status.st_mode & 0077) != 0) {
        return false;
    }

    const int fd =
        open(
            path.c_str(),
            O_RDONLY | O_NOFOLLOW);

    if (fd < 0) {
        return false;
    }

    char buffer[66]{};

    const ssize_t count =
        read(fd, buffer, sizeof(buffer));

    close(fd);

    if (count != 65 ||
        buffer[64] != '\n') {
        return false;
    }

    token.assign(buffer, 64);

    for (const char c : token) {
        if (!((c >= '0' && c <= '9') ||
              (c >= 'a' && c <= 'f'))) {
            Cleanse(token);
            return false;
        }
    }

    return true;
}

bool Bootstrap(
    AgentSafeWalletAdapter& adapter,
    AdapterCapabilities capabilities,
    const std::string& path)
{
    std::string token;
    struct stat status{};
    bool ok = false;

    if (lstat(path.c_str(), &status) == 0) {
        ok =
            Read(path, token) &&
            adapter.BootstrapSession(
                token,
                capabilities,
                SESSION_TTL);
    }
    else if (errno == ENOENT) {
        ok =
            adapter.CreateSession(
                capabilities,
                SESSION_TTL,
                token) &&
            Write(path, token);
    }

    Cleanse(token);
    return ok;
}

bool Rotate(
    AgentSafeWalletAdapter& adapter,
    AdapterCapabilities capabilities,
    const std::string& path,
    const std::string& admin_path)
{
    std::string old_token;
    std::string admin_token;
    std::string new_token;

    if (!Read(path, old_token)) {
        return false;
    }

    if (!Read(admin_path, admin_token)) {
        Cleanse(old_token);
        return false;
    }

    if (!adapter.CreateSession(
            capabilities,
            SESSION_TTL,
            new_token)) {
        Cleanse(old_token);
        Cleanse(admin_token);
        return false;
    }

    const auto temporary =
        std::string(
            path + ".rotate.tmp");

    auto cleanup_new_session = [&]() {
        /*
         * The old ADMIN session remains authoritative until
         * replacement succeeds, so it can safely revoke the
         * newly-created session on any pre-replacement failure.
         */
        (void)adapter.RevokeSession(
            admin_token,
            new_token);
    };

    auto fail_before_replace =
        [&](bool remove_temporary) {
            if (remove_temporary) {
                unlink(temporary.c_str());
            }

            cleanup_new_session();

            Cleanse(old_token);
            Cleanse(admin_token);
            Cleanse(new_token);

            return false;
        };

    struct stat temporary_status{};

    if (lstat(
            temporary.c_str(),
            &temporary_status) == 0) {
        return fail_before_replace(false);
    }

    if (errno != ENOENT) {
        return fail_before_replace(false);
    }

    if (!Write(temporary, new_token)) {
        return fail_before_replace(false);
    }

    /*
     * Re-check the target immediately before replacement.
     * Refuse to rotate if it changed or became unsafe.
     */
    std::string current_token;

    if (!Read(path, current_token) ||
        current_token != old_token) {
        Cleanse(current_token);
        return fail_before_replace(true);
    }

    Cleanse(current_token);

    if (rename(
            temporary.c_str(),
            path.c_str()) != 0) {
        return fail_before_replace(true);
    }

    /*
     * The new file/session is now authoritative.
     * Only now revoke the old session.
     */
    const bool revoked =
        adapter.RevokeSession(
            admin_token,
            old_token);

    Cleanse(old_token);
    Cleanse(admin_token);
    Cleanse(new_token);

    return revoked;
}

} // namespace q512::agent_token
