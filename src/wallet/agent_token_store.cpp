#include "wallet/agent_token_store.hpp"

#include <algorithm>
#include "wallet/agent_safe_fs.hpp"

namespace q512::agent_token {
namespace {

constexpr std::uint64_t SESSION_TTL = 86400;

void Cleanse(std::string& value)
{
    std::fill(value.begin(), value.end(), '\0');
    value.clear();
}

bool Write(
    const std::string& path,
    const std::string& token)
{
    return token.size() == 64 && agent_fs::CreatePrivateFile(path, token + "\n");
}

} // namespace

bool Read(
    const std::string& path,
    std::string& token)
{
    std::string data;
    bool missing = false;
    if (!agent_fs::ReadPrivateFile(path, data, 65, missing) || missing ||
        data.size() != 65 || data[64] != '\n') {
        Cleanse(data);
        return false;
    }
    token.assign(data, 0, 64);
    Cleanse(data);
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
    bool ok = false;
    const auto status = agent_fs::CheckPrivateFile(path);

    if (status == agent_fs::Status::Private || status == agent_fs::Status::Unsafe) {
        ok =
            Read(path, token) &&
            adapter.BootstrapSession(
                token,
                capabilities,
                SESSION_TTL);
    }
    else if (status == agent_fs::Status::Missing) {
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
                agent_fs::Remove(temporary);
            }

            cleanup_new_session();

            Cleanse(old_token);
            Cleanse(admin_token);
            Cleanse(new_token);

            return false;
        };

    if (agent_fs::CheckPrivateFile(temporary) != agent_fs::Status::Missing) {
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

    if (!agent_fs::Replace(temporary, path)) {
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
