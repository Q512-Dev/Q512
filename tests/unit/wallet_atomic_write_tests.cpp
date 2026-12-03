#include "test_require.hpp"

#include "wallet/wallet.hpp"

#include <csignal>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using namespace q512;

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
    std::error_code error;
    std::filesystem::create_symlink(
        sentinel_path, predictable_temp, error);
    Q512_REQUIRE(!error);

    Q512_REQUIRE(wallet.ReplaceHistory({Record(1)}, "password"));
    Q512_REQUIRE(Read(sentinel_path) == sentinel);
    Q512_REQUIRE(std::filesystem::is_symlink(predictable_temp));
    Q512_REQUIRE(TemporaryFileCount(
        root, wallet_path.filename().string()) == 0);

    struct stat wallet_stat{};
    Q512_REQUIRE(lstat(wallet_path.c_str(), &wallet_stat) == 0);
    Q512_REQUIRE(S_ISREG(wallet_stat.st_mode));
    Q512_REQUIRE((wallet_stat.st_mode & 0777) == 0600);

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
    std::error_code error;
    std::filesystem::create_symlink(
        sentinel_path, wallet_path, error);
    Q512_REQUIRE(!error);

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
}

} // namespace

int main()
{
    const auto root = std::filesystem::temp_directory_path() /
        ("q512-wallet-atomic-write-" +
         std::to_string(static_cast<long long>(getpid())));
    std::error_code error;
    std::filesystem::remove_all(root, error);
    Q512_REQUIRE(std::filesystem::create_directories(root));

    TestNormalSaveAndPredictableSymlink(root);
    TestDestinationSymlink(root);
    TestPreRenameFailurePreservesOriginal(root);

    std::filesystem::remove_all(root, error);
    return 0;
}
