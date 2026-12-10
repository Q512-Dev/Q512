// q512-wallet expert-mode cargo: argument rules, conf flag, and the shared
// open/write cargo helpers.
#include "wallet_cli/wallet_cli.hpp"
#include "wallet/cargo.hpp"
#include "test_require.hpp"
#include <filesystem>
#include <fstream>
#include <unistd.h>
using namespace q512;

namespace {
bool Parse(std::vector<std::string> args, wallet_cli::Config& c) {
    std::vector<char*> argv; std::string name = "q512-wallet"; argv.push_back(name.data());
    for (auto& a : args) argv.push_back(a.data());
    return wallet_cli::ParseArguments(static_cast<int>(argv.size()), argv.data(), c);
}
}

int main() {
    const std::string root = "/tmp/q512-cli-cargo-" + std::to_string((long long)getpid());
    std::filesystem::create_directories(root);
    wallet_cli::Config c;
    const std::string send = "send", w = "--wallet=" + root + "/w.q5w", r = "--recipient=" + std::string(64, 'a');

    // Plain send: no expert features.
    Q512_REQUIRE(Parse({send, w, r, "--amount=5", "--fee=1"}, c) && !c.expert && !wallet_cli::UsesExpertFeatures(c));
    // Cargo needs both file and key; parses without --expert (main refuses later).
    Q512_REQUIRE(!Parse({send, w, r, "--amount=5", "--cargo=a.txt"}, c));
    Q512_REQUIRE(!Parse({send, w, r, "--amount=5", "--cargo-key=q51k00"}, c));
    Q512_REQUIRE(Parse({send, w, r, "--amount=5", "--cargo=a.txt", "--cargo-key=q51k00"}, c));
    Q512_REQUIRE(wallet_cli::UsesExpertFeatures(c) && !c.expert);
    Q512_REQUIRE(Parse({send, w, r, "--amount=5", "--cargo=a.txt", "--cargo-key=q51k00", "--expert"}, c) && c.expert);
    // Cargo options only on send; unload options only on unload.
    Q512_REQUIRE(!Parse({"balance", w, "--cargo=a", "--cargo-key=k"}, c));
    Q512_REQUIRE(!Parse({"balance", w, "--out=" + root}, c));
    Q512_REQUIRE(!Parse({"unload", w}, c));
    Q512_REQUIRE(Parse({"unload", w, "--out=" + root}, c) && wallet_cli::UsesExpertFeatures(c));
    Q512_REQUIRE(!Parse({"unload", w, "--out=" + root, "--height=3"}, c));
    Q512_REQUIRE(Parse({"unload", w, "--out=" + root, "--height=3", "--txid=" + std::string(64, 'b')}, c));
    Q512_REQUIRE(!Parse({"unload", w, "--out=" + root, "--height=3", "--txid=zz"}, c));

    // Conf file flag.
    const std::string conf = root + "/q512.conf";
    { std::ofstream f(conf); f << "# test\nrpcport=1\nexpert = 1 # on\n"; }
    Q512_REQUIRE(wallet_cli::ConfEnablesExpert(conf));
    Q512_REQUIRE(Parse({"unload", w, "--out=" + root, "--conf=" + conf}, c) && c.expert);
    { std::ofstream f(conf); f << "expert=1\nexpert=0\n"; }
    Q512_REQUIRE(!wallet_cli::ConfEnablesExpert(conf));
    Q512_REQUIRE(!wallet_cli::ConfEnablesExpert(root + "/missing.conf"));
    Q512_REQUIRE(std::string(wallet_cli::ExpertWarning()).find("untrusted") != std::string::npos);

    // Shared cargo helpers: pack, seal, open, write.
    Wallet mine; Q512_REQUIRE(mine.Create(root + "/m.q5w", "pw"));
    Wallet other; Q512_REQUIRE(other.Create(root + "/o.q5w", "pw"));
    std::vector<cargo::CargoFile> files{{"note.txt", Bytes{'h', 'i'}}, {"../evil.sh", Bytes{'x'}}};
    Bytes packed, key; std::string error;
    Q512_REQUIRE(cargo::PackCargo(files, packed, error));
    Q512_REQUIRE(cargo::ParseCargoKey(cargo::FormatCargoKey(mine.EncryptionPublicKey()), key));
    Transaction tx; Q512_REQUIRE(cargo::SealCargo(packed, key, tx.payload, error));
    std::vector<cargo::CargoFile> opened;
    Q512_REQUIRE(cargo::OpenCargo(mine, tx, opened) == cargo::CargoOpenStatus::Opened && opened.size() == 2);
    Q512_REQUIRE(cargo::OpenCargo(other, tx, opened) == cargo::CargoOpenStatus::NotForThisWallet);
    Q512_REQUIRE(cargo::OpenCargo(mine, Transaction{}, opened) == cargo::CargoOpenStatus::NoCargo);
    Q512_REQUIRE(cargo::OpenCargo(mine, tx, opened) == cargo::CargoOpenStatus::Opened);
    std::size_t written = 0;
    Q512_REQUIRE(cargo::WriteCargoFiles(root + "/out/1-abc", opened, written, error) && written == 2);
    Q512_REQUIRE(std::filesystem::exists(root + "/out/1-abc/note.txt"));
    Q512_REQUIRE(!std::filesystem::exists(root + "/out/evil.sh"));  // no path escape
    mine.Lock();
    Q512_REQUIRE(cargo::OpenCargo(mine, tx, opened) == cargo::CargoOpenStatus::NotForThisWallet);

    std::filesystem::remove_all(root);
    return 0;
}
