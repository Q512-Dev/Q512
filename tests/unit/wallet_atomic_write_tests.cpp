#include "test_require.hpp"

#include "wallet/wallet.hpp"

#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace {

using namespace q512;

unsigned long ProcessId()
{
#ifdef _WIN32
    return static_cast<unsigned long>(GetCurrentProcessId());
#else
    return static_cast<unsigned long>(getpid());
#endif
}

// Windows only lets elevated users or Developer Mode create symlinks. When
// that is not available the symlink cases are reported and skipped; the
// plain save/reopen path still runs.
bool TryCreateSymlink(
    const std::filesystem::path& target,
    const std::filesystem::path& link)
{
    std::error_code error;
    std::filesystem::create_symlink(target, link, error);
#ifdef _WIN32
    if (error) {
        std::cout << "symlink creation unavailable on this Windows account ("
                  << error.message() << "); skipping symlink case\n";
        return false;
    }
#endif
    Q512_REQUIRE(!error);
    return true;
}

std::string Read(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    Q512_REQUIRE(static_cast<bool>(input));
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

void Write(const std::filesystem::path& path, const std::string& value)
{
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    Q512_REQUIRE(static_cast<bool>(output));
    output.write(value.data(), static_cast<std::streamsize>(value.size()));
    Q512_REQUIRE(static_cast<bool>(output));
}

std::size_t TemporaryFileCount(
    const std::filesystem::path& directory,
    const std::string& wallet_name)
{
    std::size_t count = 0;
    const std::string prefix = wallet_name + ".tmp.";
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind(prefix, 0) == 0) {
            ++count;
        }
    }
    return count;
}

WalletTransactionRecord Record(Byte marker)
{
    WalletTransactionRecord record;
    record.txid.fill(marker);
    record.direction = WalletTransactionDirection::Incoming;
    record.state = WalletTransactionState::Confirmed;
    record.amount = 25;
    record.block_hash.fill(static_cast<Byte>(marker + 1));
    record.block_height = marker;
    return record;
}

void TestNormalSaveAndPredictableSymlink(
    const std::filesystem::path& root)
{
    const auto wallet_path = root / "normal.q5w";
    const auto sentinel_path = root / "predictable-sentinel";
    const auto predictable_temp =
        std::filesystem::path(wallet_path.string() + ".tmp");
    constexpr char sentinel[] = "sentinel-must-not-change";

    Wallet wallet;
    Q512_REQUIRE(wallet.Create(wallet_path.string(), "password"));
    Write(sentinel_path, sentinel);
    const bool linked = TryCreateSymlink(sentinel_path, predictable_temp);

    Q512_REQUIRE(wallet.ReplaceHistory({Record(1)}, "password"));
    Q512_REQUIRE(Read(sentinel_path) == sentinel);
    if (linked) {
        Q512_REQUIRE(std::filesystem::is_symlink(predictable_temp));
    }
    Q512_REQUIRE(TemporaryFileCount(
        root, wallet_path.filename().string()) == 0);

#ifdef _WIN32
    // POSIX mode bits do not exist on Windows; the wallet file's access is
    // governed by the profile directory ACL. Check it is a regular file.
    Q512_REQUIRE(std::filesystem::is_regular_file(
        std::filesystem::symlink_status(wallet_path)));
#else
    struct stat wallet_stat{};
    Q512_REQUIRE(lstat(wallet_path.c_str(), &wallet_stat) == 0);
    Q512_REQUIRE(S_ISREG(wallet_stat.st_mode));
    Q512_REQUIRE((wallet_stat.st_mode & 0777) == 0600);
#endif

    wallet.Close();
    Q512_REQUIRE(wallet.Open(wallet_path.string()));
    Q512_REQUIRE(wallet.Unlock("password"));
    Q512_REQUIRE(wallet.History().size() == 1);
    Q512_REQUIRE(wallet.History().front().txid == Record(1).txid);
}

void TestDestinationSymlink(const std::filesystem::path& root)
{
    const auto wallet_path = root / "destination.q5w";
    const auto sentinel_path = root / "destination-sentinel";
    constexpr char sentinel[] = "destination-sentinel-unchanged";

    Wallet wallet;
    Q512_REQUIRE(wallet.Create(wallet_path.string(), "password"));
    Write(sentinel_path, sentinel);
    Q512_REQUIRE(std::filesystem::remove(wallet_path));
    if (!TryCreateSymlink(sentinel_path, wallet_path)) {
        return;
    }

    Q512_REQUIRE(!wallet.ReplaceHistory({Record(2)}, "password"));
    Q512_REQUIRE(Read(sentinel_path) == sentinel);
    Q512_REQUIRE(std::filesystem::is_symlink(wallet_path));
    Q512_REQUIRE(wallet.History().empty());
    Q512_REQUIRE(TemporaryFileCount(
        root, wallet_path.filename().string()) == 0);
}

void TestPreRenameFailurePreservesOriginal(
    const std::filesystem::path& root)
{
    const auto wallet_path = root / "preserved.q5w";
    Wallet wallet;
    Q512_REQUIRE(wallet.Create(wallet_path.string(), "password"));
    const std::string original = Read(wallet_path);

#ifdef _WIN32
    // The failure is injected with RLIMIT_FSIZE, which Windows does not have.
    std::cout << "RLIMIT_FSIZE is POSIX-only; skipping pre-rename failure "
                 "injection on Windows\n";
    static_cast<void>(original);
#else
    rlimit previous_limit{};
    Q512_REQUIRE(getrlimit(RLIMIT_FSIZE, &previous_limit) == 0);
    struct sigaction previous_action{};
    struct sigaction ignored{};
    ignored.sa_handler = SIG_IGN;
    sigemptyset(&ignored.sa_mask);
    Q512_REQUIRE(sigaction(SIGXFSZ, &ignored, &previous_action) == 0);

    rlimit failing_limit = previous_limit;
    failing_limit.rlim_cur = 0;
    Q512_REQUIRE(setrlimit(RLIMIT_FSIZE, &failing_limit) == 0);
    const bool replaced = wallet.ReplaceHistory({Record(3)}, "password");
    Q512_REQUIRE(setrlimit(RLIMIT_FSIZE, &previous_limit) == 0);
    Q512_REQUIRE(sigaction(SIGXFSZ, &previous_action, nullptr) == 0);

    Q512_REQUIRE(!replaced);
    Q512_REQUIRE(Read(wallet_path) == original);
    Q512_REQUIRE(wallet.History().empty());
    Q512_REQUIRE(TemporaryFileCount(
        root, wallet_path.filename().string()) == 0);

    Wallet reopened;
    Q512_REQUIRE(reopened.Open(wallet_path.string()));
    Q512_REQUIRE(reopened.Unlock("password"));
    Q512_REQUIRE(reopened.History().empty());
#endif
}

} // namespace

int main()
{
    const auto root = std::filesystem::temp_directory_path() /
        ("q512-wallet-atomic-write-" +
         std::to_string(ProcessId()));
    std::error_code error;
    std::filesystem::remove_all(root, error);
    Q512_REQUIRE(std::filesystem::create_directories(root));

    TestNormalSaveAndPredictableSymlink(root);
    TestDestinationSymlink(root);
    TestPreRenameFailurePreservesOriginal(root);

    std::filesystem::remove_all(root, error);
    return 0;
}
