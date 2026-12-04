// Non-UI logic used by q512-gui: cargo packing/sealing, coin parsing,
// console command translation and q512.conf editing.
#include "test_require.hpp"

#include "consensus/transaction_validation.hpp"
#include "core/address.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/encryption.hpp"
#include "crypto/hash.hpp"
#include "wallet/wallet.hpp"
#include "wallet_gui/backend.hpp"
#include "wallet_gui/cargo.hpp"
#include "wallet_gui/platform.hpp"
#include "wallet_gui/text_edit.hpp"

#include <cstdio>
#include <filesystem>
#include <string>

using namespace q512;
using namespace q512::gui;

namespace {

void CargoPacking()
{
    std::vector<CargoFile> files = {{"note.txt", Bytes{'h', 'i'}}, {"../../evil/receipt.json", Bytes(100, 'x')}};
    Q512_REQUIRE(PackedCargoSize(files) == 5 + (3 + 8 + 2) + (3 + 12 + 100));
    Bytes packed; std::string error;
    Q512_REQUIRE(PackCargo(files, packed, error));
    Q512_REQUIRE(packed.size() == PackedCargoSize(files));
    std::vector<CargoFile> back;
    Q512_REQUIRE(UnpackCargo(packed, back));
    Q512_REQUIRE(back.size() == 2);
    Q512_REQUIRE(back[0].name == "note.txt" && back[0].data == files[0].data);
    Q512_REQUIRE(back[1].name == "receipt.json" && back[1].data == files[1].data);

    // Over the limit is refused with the byte count.
    std::vector<CargoFile> big = {{"a.bin", Bytes(505, 1)}};
    Q512_REQUIRE(PackedCargoSize(big) == 518);
    Q512_REQUIRE(!PackCargo(big, packed, error));
    Q512_REQUIRE(error.find("518") != std::string::npos);
    // Exactly 512 fits.
    std::vector<CargoFile> full = {{"a.bin", Bytes(512 - 5 - 3 - 5, 2)}};
    Q512_REQUIRE(PackCargo(full, packed, error) && packed.size() == 512);

    // Raw (non-packed) cargo unpacks as one blob.
    Bytes raw{'r', 'a', 'w'};
    Q512_REQUIRE(UnpackCargo(raw, back) && back.size() == 1 && back[0].name == "cargo.bin" && back[0].data == raw);
    // Truncated packed cargo also falls back to a blob instead of failing.
    Bytes cut(packed.begin(), packed.begin() + 20);
    Q512_REQUIRE(UnpackCargo(cut, back) && back.size() == 1 && back[0].data == cut);

    Q512_REQUIRE(SafeCargoFileName("C:\\Users\\me\\a b.txt") == "a b.txt");
    Q512_REQUIRE(SafeCargoFileName("..") == "cargo.bin");
    Q512_REQUIRE(SafeCargoFileName("x/y/z:*?.txt") == "z___.txt");
    Q512_REQUIRE(SafeCargoFileName(std::string(80, 'n') + ".txt").size() == CARGO_MAX_NAME);
}

void CargoSealAndSpend()
{
    const std::string path = (std::filesystem::temp_directory_path() / "q512-gui-logic-test.q5w").string();
    std::filesystem::remove(path);
    Wallet wallet;
    Q512_REQUIRE(wallet.Create(path, "correct horse battery"));
    Q512_REQUIRE(wallet.IsOpen());

    const std::string key_text = FormatCargoKey(wallet.EncryptionPublicKey());
    Q512_REQUIRE(key_text.rfind("q51k", 0) == 0);
    Bytes key;
    Q512_REQUIRE(ParseCargoKey(key_text, key) && key == wallet.EncryptionPublicKey());
    Q512_REQUIRE(ParseCargoKey(" " + key_text.substr(4, 100) + "\n" + key_text.substr(104) + " ", key));
    Q512_REQUIRE(!ParseCargoKey("q51kdeadbeef", key));

    Bytes packed; std::string error;
    Q512_REQUIRE(PackCargo({{"note.txt", Bytes{'g', 'm'}}}, packed, error));
    EncryptedPayload payload;
    Q512_REQUIRE(SealCargo(packed, wallet.EncryptionPublicKey(), payload, error));
    Q512_REQUIRE(payload.ciphertext.size() == packed.size());

    // A spend carrying the cargo is signed over it and validates.
    Q512_REQUIRE(wallet.Unlock("correct horse battery"));
    const Hash256 owner = OwnerCommitment(wallet.PublicKey());
    WalletOutput coin;
    coin.outpoint.txid[0] = 7;
    coin.output.value = 50 * COIN;
    coin.output.script = Bytes(owner.begin(), owner.end());
    coin.confirmed = true;
    coin.spendable = true;
    Transaction plain, carried;
    WalletFeeResult plain_fee, carried_fee;
    const Bytes to(32, 0x42);
    Q512_REQUIRE(wallet.CreateSpendWithFeeRate({coin}, to, 1 * COIN, WalletFeePolicy::Standard(), plain, plain_fee));
    Q512_REQUIRE(wallet.CreateSpendWithFeeRate({coin}, to, 1 * COIN, WalletFeePolicy::Standard(), payload, carried, carried_fee));
    Q512_REQUIRE(!HasCargo(plain) && HasCargo(carried));
    Q512_REQUIRE(carried_fee.fee > plain_fee.fee);              // cargo pays by the byte
    Q512_REQUIRE(ValidateTransaction(carried));
    Q512_REQUIRE(ValidateTransaction(plain));
    // Tampering with the cargo breaks the signature.
    Transaction tampered = carried;
    tampered.payload.ciphertext[0] ^= 1;
    Q512_REQUIRE(VerifyTransactionSignature(tampered) == false);

    Bytes opened;
    Q512_REQUIRE(wallet.DecryptNote(CargoCiphertext(carried.payload), opened));
    Q512_REQUIRE(opened == packed);
    wallet.Lock();
    Q512_REQUIRE(!wallet.DecryptNote(CargoCiphertext(carried.payload), opened));
    wallet.Close();
    std::filesystem::remove(path);
}

void Coins()
{
    Amount units = 0;
    Q512_REQUIRE(ParseCoins("25", units) && units == 25 * COIN);
    Q512_REQUIRE(ParseCoins("0.00000001", units) && units == 1);
    Q512_REQUIRE(ParseCoins("1,234.5", units) && units == 123450000000LL);
    Q512_REQUIRE(!ParseCoins("0", units));
    Q512_REQUIRE(!ParseCoins("1.000000001", units));
    Q512_REQUIRE(!ParseCoins("-1", units));
    Q512_REQUIRE(!ParseCoins("abc", units));
    Q512_REQUIRE(FormatCoins(25 * COIN) == "25.00");
    Q512_REQUIRE(FormatCoins(123456789012345LL) == "1,234,567.89012345");
    Q512_REQUIRE(FormatCoins(1) == "0.00000001");
}

void Console()
{
    std::string json, error;
    Q512_REQUIRE(ConsoleToJson("getblockchaininfo", json, error) && json == "{\"method\":\"getblockchaininfo\"}");
    Q512_REQUIRE(ConsoleToJson("scanwallettransactions ownershipcommitment=ab startheight=5", json, error));
    Q512_REQUIRE(json == "{\"method\":\"scanwallettransactions\",\"ownershipcommitment\":\"ab\",\"startheight\":5}");
    Q512_REQUIRE(ConsoleToJson("addnode node=10.1.2.3:51212", json, error) && json == "{\"method\":\"addnode\",\"node\":\"10.1.2.3:51212\"}");
    Q512_REQUIRE(ConsoleToJson("{\"method\":\"getpeerinfo\"}", json, error) && json == "{\"method\":\"getpeerinfo\"}");
    Q512_REQUIRE(!ConsoleToJson("getblock hash", json, error));
    Q512_REQUIRE(!ConsoleToJson("get\"block", json, error));
    Q512_REQUIRE(JsonField("{\"result\":{\"height\":12,\"bestblockhash\":\"ff\"}}", "height") == "12");
    Q512_REQUIRE(JsonField("{\"result\":{\"height\":12,\"bestblockhash\":\"ff\"}}", "bestblockhash") == "ff");
}

void Conf()
{
    const std::string path = (std::filesystem::temp_directory_path() / "q512-gui-logic-test.conf").string();
    const std::string text = "datadir=data-devtest\r\nport=51212\r\nrpcport=51299\r\n# addnode=IP:51212\r\n";
    Q512_REQUIRE(WriteWholeFile(path, std::vector<std::uint8_t>(text.begin(), text.end())));
    NodeConf conf = LoadNodeConf(path);
    Q512_REQUIRE(conf.exists && conf.datadir == "data-devtest" && conf.rpcport == 51299 && conf.addnodes.empty());
    std::string message;
    Q512_REQUIRE(AppendAddnode(path, "10.0.0.5:51212", message));
    Q512_REQUIRE(AppendAddnode(path, "10.0.0.5:51212", message) && message.find("already") != std::string::npos);
    conf = LoadNodeConf(path);
    Q512_REQUIRE(conf.addnodes.size() == 1 && conf.addnodes[0] == "10.0.0.5:51212");
    std::vector<std::uint8_t> raw;
    Q512_REQUIRE(ReadWholeFile(path, raw, 4096));
    const std::string after(raw.begin(), raw.end());
    Q512_REQUIRE(after.find("addnode=10.0.0.5:51212\r\n") != std::string::npos);   // keeps CRLF files CRLF
    std::filesystem::remove(path);
}

void MinerLines()
{
    double hs = 0;
    std::uint64_t hashes = 0;
    bool have_hs = false, have_hashes = false;
    Q512_REQUIRE(ParseMinerLine(
        "threads=16 hashes=1708 H/s=1994.2 height=84", hs, hashes, have_hs, have_hashes));
    Q512_REQUIRE(have_hs && have_hashes && hs > 1994.1 && hs < 1994.3 && hashes == 1708);
    Q512_REQUIRE(ParseMinerLine(
        "height=84 hashes=1708 H/s=355.6 submit=accepted", hs, hashes, have_hs, have_hashes));
    Q512_REQUIRE(have_hs && have_hashes && hs > 355.5 && hs < 355.7 && hashes == 1708);
    Q512_REQUIRE(ParseMinerSubmit("height=84 hashes=1708 H/s=355.6 submit=accepted") ==
        MinerSubmitKind::Accepted);
    Q512_REQUIRE(ParseMinerSubmit("height=84 hashes=9 H/s=10.0 submit=side-chain") ==
        MinerSubmitKind::SideChain);
    Q512_REQUIRE(ParseMinerSubmit(
        "height=1 hashes=2 H/s=3.0 submit={\"result\":{\"status\":\"accepted\"}}") ==
        MinerSubmitKind::Accepted);
    Q512_REQUIRE(ParseMinerSubmit("threads=16 hashes=9 H/s=10.0") == MinerSubmitKind::None);
    Q512_REQUIRE(!ParseMinerLine("mode=fast large_pages=off init=3.2s threads=16",
                                  hs, hashes, have_hs, have_hashes));
}

void TextEdit()
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "hello world");
    TextRange all{0, 11};
    Q512_REQUIRE(CopyTextRange(buf, all) == "hello world");
    Q512_REQUIRE(CopyTextRange(buf, TextRange{0, 0}) == "hello world"); // no selection: whole field
    Q512_REQUIRE(CopyTextRange(buf, TextRange{6, 11}) == "world");

    TextRange range{6, 11};
    Q512_REQUIRE(CutTextRange(buf, sizeof buf, range) == "world");
    Q512_REQUIRE(std::string(buf) == "hello ");
    Q512_REQUIRE(range.start == 6 && range.end == 6);

    Q512_REQUIRE(PasteTextRange(buf, sizeof buf, range, "Q512", false));
    Q512_REQUIRE(std::string(buf) == "hello Q512");

    // Decimal paste strips letters and extra dots.
    std::snprintf(buf, sizeof buf, "1");
    range = TextRange{1, 1};
    Q512_REQUIRE(PasteTextRange(buf, sizeof buf, range, "2.5abc.7", true));
    Q512_REQUIRE(std::string(buf) == "12.57");

    // Paste replaces a selection and stays within the buffer.
    std::snprintf(buf, sizeof buf, "abcdef");
    range = TextRange{2, 4}; // "cd"
    Q512_REQUIRE(PasteTextRange(buf, sizeof buf, range, "XYZ", false));
    Q512_REQUIRE(std::string(buf) == "abXYZef");

    char small[8];
    std::snprintf(small, sizeof small, "ab");
    range = TextRange{2, 2};
    Q512_REQUIRE(PasteTextRange(small, sizeof small, range, "123456789", false));
    Q512_REQUIRE(std::string(small) == "ab12345"); // 7 chars + NUL

    std::snprintf(buf, sizeof buf, "pay me");
    Q512_REQUIRE(SelectAllText(buf, range) && range.start == 0 && range.end == 6);
}

void Payout()
{
    Bytes commitment;
    const Hash256 h{};
    Q512_REQUIRE(ParsePayout(EncodeAddress(Network::Mainnet, h), commitment) && commitment.size() == 32);
    Q512_REQUIRE(ParsePayout(std::string(64, 'a'), commitment));
    Q512_REQUIRE(!ParsePayout("", commitment));
    Q512_REQUIRE(!ParsePayout("q51notanaddress", commitment));
}

} // namespace

int main()
{
    CargoPacking();
    CargoSealAndSpend();
    Coins();
    Console();
    Conf();
    MinerLines();
    TextEdit();
    Payout();
    std::puts("wallet gui logic tests passed");
    return 0;
}
