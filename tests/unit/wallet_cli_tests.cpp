#include "test_require.hpp"

#include "consensus/consensus.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "wallet/wallet.hpp"
#include "wallet_cli/wallet_cli.hpp"

#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <limits>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#include <iostream>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace q512;

namespace {
std::string Hex(const Bytes& bytes) { static constexpr char digits[] = "0123456789abcdef"; std::string result; for (Byte byte : bytes) { result.push_back(digits[byte >> 4]); result.push_back(digits[byte & 15]); } return result; }
bool ReadPasswordValue(const std::string& input, std::string& password, bool& fd_open)
{
#ifdef _WIN32
    int descriptors[2];Q512_REQUIRE(_pipe(descriptors,4096,_O_BINARY)==0);std::size_t offset=0;while(offset<input.size()){const auto count=_write(descriptors[1],input.data()+offset,static_cast<unsigned>(input.size()-offset));Q512_REQUIRE(count>0);offset+=static_cast<std::size_t>(count);}Q512_REQUIRE(_close(descriptors[1])==0);const bool result=wallet_cli::ReadPasswordFromFd(descriptors[0],password);fd_open=_get_osfhandle(descriptors[0])!=-1;Q512_REQUIRE(_close(descriptors[0])==0);return result;
#else
    int descriptors[2];Q512_REQUIRE(pipe(descriptors)==0);std::size_t offset=0;while(offset<input.size()){const auto count=write(descriptors[1],input.data()+offset,input.size()-offset);Q512_REQUIRE(count>0);offset+=static_cast<std::size_t>(count);}Q512_REQUIRE(close(descriptors[1])==0);const bool result=wallet_cli::ReadPasswordFromFd(descriptors[0],password);fd_open=fcntl(descriptors[0],F_GETFD)!=-1;Q512_REQUIRE(close(descriptors[0])==0);return result;
#endif
}
void TestPasswordAbsentFromArgv()
{
#ifdef _WIN32
    // This check forks the wallet binary and reads /proc/<pid>/cmdline, which
    // Windows does not have. ParseArguments rejecting --password= (checked in
    // main) covers the same rule on every platform.
    std::cout << "argv inspection uses fork and /proc; skipping on Windows\n";
#else
    char executable_buffer[4096];const auto executable_size=readlink("/proc/self/exe",executable_buffer,sizeof(executable_buffer)-1);Q512_REQUIRE(executable_size>0);executable_buffer[executable_size]='\0';const std::filesystem::path wallet_program=std::filesystem::path(executable_buffer).parent_path()/"q512-wallet";Q512_REQUIRE(std::filesystem::exists(wallet_program));
    const std::string root="/tmp/q512-wallet-cli-argv-"+std::to_string(static_cast<long long>(getpid()));std::filesystem::remove_all(root);std::filesystem::create_directories(root);int descriptors[2];Q512_REQUIRE(pipe(descriptors)==0);const pid_t child=fork();Q512_REQUIRE(child>=0);if(child==0){close(descriptors[1]);const std::string wallet_argument="--wallet="+root+"/wallet.q5w";const std::string fd_argument="--password-fd="+std::to_string(descriptors[0]);const int null_fd=open("/dev/null",O_WRONLY);if(null_fd>=0){dup2(null_fd,STDOUT_FILENO);dup2(null_fd,STDERR_FILENO);close(null_fd);}execl(wallet_program.c_str(),wallet_program.c_str(),"create",wallet_argument.c_str(),fd_argument.c_str(),"--network=regtest",static_cast<char*>(nullptr));_exit(127);}close(descriptors[0]);
    std::string command_line;for(unsigned attempt=0;attempt<100;++attempt){std::ifstream input("/proc/"+std::to_string(static_cast<long long>(child))+"/cmdline",std::ios::binary);command_line.assign(std::istreambuf_iterator<char>(input),{});if(command_line.find("--password-fd=")!=std::string::npos)break;usleep(10000);}static constexpr char password[]="subprocess-only-value\n";Q512_REQUIRE(command_line.find("--password-fd=")!=std::string::npos);Q512_REQUIRE(command_line.find("subprocess-only-value")==std::string::npos);Q512_REQUIRE(write(descriptors[1],password,sizeof(password)-1)==static_cast<ssize_t>(sizeof(password)-1));Q512_REQUIRE(close(descriptors[1])==0);int status=0;Q512_REQUIRE(waitpid(child,&status,0)==child);Q512_REQUIRE(WIFEXITED(status)&&WEXITSTATUS(status)==0);std::filesystem::remove_all(root);
#endif
}
}

int main()
{
    char program[] = "q512-wallet", command[] = "send", wallet_arg[] = "--wallet=/tmp/example.q5w";
    char recipient_arg[] = "--recipient=0000000000000000000000000000000000000000000000000000000000000001";
    char amount_arg[] = "--amount=100", fee_arg[] = "--fee=2", port_arg[] = "--rpc-port=51213";
    char* valid[] = {program, command, wallet_arg, recipient_arg, amount_arg, fee_arg, port_arg};
    wallet_cli::Config config;
    Q512_REQUIRE(wallet_cli::ParseArguments(7, valid, config));
    Q512_REQUIRE(config.command == wallet_cli::Command::Send && config.amount == 100 && config.fee == 2);
    char old_password[]="--password=removed";char* rejected_password[]={program,command,wallet_arg,recipient_arg,amount_arg,fee_arg,old_password};
    Q512_REQUIRE(!wallet_cli::ParseArguments(7,rejected_password,config));
    char fd_arg[]="--password-fd=7";char* valid_fd[]={program,command,wallet_arg,recipient_arg,amount_arg,fee_arg,fd_arg};
    Q512_REQUIRE(wallet_cli::ParseArguments(7,valid_fd,config)&&config.password_fd&&*config.password_fd==7);
    char negative_fd[]="--password-fd=-1";char malformed_fd[]="--password-fd=abc";std::string overflow_text="--password-fd="+std::to_string(static_cast<unsigned long long>(std::numeric_limits<int>::max())+1ULL);std::vector<char> overflow_storage(overflow_text.begin(),overflow_text.end());overflow_storage.push_back('\0');
    char* invalid_negative[]={program,command,wallet_arg,recipient_arg,amount_arg,fee_arg,negative_fd};char* invalid_malformed[]={program,command,wallet_arg,recipient_arg,amount_arg,fee_arg,malformed_fd};char* invalid_overflow[]={program,command,wallet_arg,recipient_arg,amount_arg,fee_arg,overflow_storage.data()};
    Q512_REQUIRE(!wallet_cli::ParseArguments(7,invalid_negative,config));Q512_REQUIRE(!wallet_cli::ParseArguments(7,invalid_malformed,config));Q512_REQUIRE(!wallet_cli::ParseArguments(7,invalid_overflow,config));
    const std::string usage=wallet_cli::UsageText();Q512_REQUIRE(usage.find("--password=")==std::string::npos);Q512_REQUIRE(usage.find("--password-fd=N")!=std::string::npos);
    Q512_REQUIRE(wallet_cli::RequiresPassword(wallet_cli::Command::Create));Q512_REQUIRE(wallet_cli::RequiresPassword(wallet_cli::Command::Send));Q512_REQUIRE(wallet_cli::RequiresPassword(wallet_cli::Command::History));Q512_REQUIRE(wallet_cli::RequiresPassword(wallet_cli::Command::Rescan));Q512_REQUIRE(!wallet_cli::RequiresPassword(wallet_cli::Command::Address));Q512_REQUIRE(!wallet_cli::RequiresPassword(wallet_cli::Command::Balance));Q512_REQUIRE(!wallet_cli::RequiresPassword(wallet_cli::Command::ListUnspent));
    std::string password;bool fd_open=false;Q512_REQUIRE(ReadPasswordValue("one value",password,fd_open)&&password=="one value"&&fd_open);wallet_cli::CleansePassword(password);Q512_REQUIRE(ReadPasswordValue("one value\n",password,fd_open)&&password=="one value"&&fd_open);wallet_cli::CleansePassword(password);Q512_REQUIRE(!ReadPasswordValue("",password,fd_open)&&fd_open);Q512_REQUIRE(!ReadPasswordValue("one\nextra",password,fd_open)&&fd_open);Q512_REQUIRE(!ReadPasswordValue("one\n\n",password,fd_open)&&fd_open);Q512_REQUIRE(!ReadPasswordValue(std::string(wallet_cli::MAX_PASSWORD_LENGTH+1,'x'),password,fd_open)&&fd_open);Q512_REQUIRE(ReadPasswordValue(std::string(wallet_cli::MAX_PASSWORD_LENGTH,'x')+"\n",password,fd_open)&&password.size()==wallet_cli::MAX_PASSWORD_LENGTH&&fd_open);wallet_cli::CleansePassword(password);
    TestPasswordAbsentFromArgv();
    char bad_port[] = "--rpc-port=0"; char* invalid_port[] = {program, command, wallet_arg, recipient_arg, amount_arg, bad_port};
    Q512_REQUIRE(!wallet_cli::ParseArguments(6, invalid_port, config));
    char missing[] = "balance"; char* missing_wallet[] = {program, missing};
    Q512_REQUIRE(!wallet_cli::ParseArguments(2, missing_wallet, config));
    Bytes commitment;
    Q512_REQUIRE(wallet_cli::ParseOwnership(std::string(64, 'a'), Network::Mainnet, commitment));
    Q512_REQUIRE(commitment.size() == 32);
    Q512_REQUIRE(!wallet_cli::ParseOwnership("bad", Network::Mainnet, commitment));

    const std::string response = "{\"result\":{\"height\":105,\"outputs\":[{\"txid\":\"" + std::string(64, '1') + "\",\"vout\":2,\"value\":900,\"originatingheight\":100,\"coinbase\":false,\"confirmed\":true,\"spendable\":true},{\"txid\":\"" + std::string(64, '2') + "\",\"vout\":0,\"value\":500,\"originatingheight\":105,\"coinbase\":true,\"confirmed\":true,\"spendable\":false}]}}";
    commitment.assign(32, 0xaa); std::vector<wallet_cli::UnspentOutput> outputs; WalletBalance balance;
    Q512_REQUIRE(wallet_cli::ParseListUnspentResponse(response, commitment, outputs, balance));
    Q512_REQUIRE(outputs.size() == 2 && outputs[0].confirmations == 6 && balance.confirmed == 1400 && balance.spendable == 900);
    Q512_REQUIRE(!wallet_cli::ParseListUnspentResponse("{\"error\":\"failed\"}", commitment, outputs, balance));

    #ifdef _WIN32
    const std::string root = (std::filesystem::temp_directory_path() / ("q512-wallet-cli-" + std::to_string(static_cast<unsigned long long>(GetCurrentProcessId())))).string();
#else
    const std::string root = "/tmp/q512-wallet-cli-" + std::to_string(static_cast<long long>(getpid()));
#endif
    std::filesystem::create_directories(root);
    Wallet wallet; Q512_REQUIRE(wallet.Create(root + "/wallet.q5w", "correct password"));
    wallet.Lock(); Q512_REQUIRE(!wallet.Unlock("wrong password"));
    Transaction transaction; Q512_REQUIRE(!wallet.CreateSpend({}, commitment, 10, 1, transaction));
    Q512_REQUIRE(wallet.Unlock("correct password"));
    const Hash256 owner_hash = OwnerCommitment(wallet.PublicKey()); const Bytes owner(owner_hash.begin(), owner_hash.end());
    WalletOutput available; available.outpoint.txid.fill(0x42); available.output.value = 1000; available.output.script = owner; available.confirmed = true; available.spendable = true;
    Q512_REQUIRE(wallet.CreateSpend({available}, commitment, 500, 10, transaction));
    Q512_REQUIRE(VerifyTransactionSignature(transaction));
    const std::string request = wallet_cli::BuildSendRawTransactionRequest(transaction);
    Q512_REQUIRE(request.find("\"method\":\"sendrawtransaction\"") != std::string::npos);
    KeyPair keys; Q512_REQUIRE(wallet.GetKeyPair(keys));
    Q512_REQUIRE(request.find(Hex(keys.secret_key)) == std::string::npos);
    std::string status, txid;
    Q512_REQUIRE(wallet_cli::ParseSendResponse("{\"result\":{\"status\":\"accepted\",\"txid\":\"" + std::string(64, '3') + "\"}}", status, txid));
    Q512_REQUIRE(status == "accepted");
    Q512_REQUIRE(wallet.RecordPendingOutgoing(transaction, "correct password"));
    const auto history_before_rejection = wallet.History();
    Q512_REQUIRE(!wallet_cli::ParseSendResponse("{\"error\":\"mempool-conflict\"}", status, txid));
    Q512_REQUIRE(wallet.History().size() == history_before_rejection.size() && wallet.History()[0].txid == history_before_rejection[0].txid);

    /* A wallet-owned change output does not make an external payment a
     * self-transfer. Direction depends on whether any value leaves the
     * authenticated sender wallet. */
    Q512_REQUIRE(wallet_cli::ClassifyScannedTransactionDirection(true, 500) ==
        WalletTransactionDirection::Outgoing); // external payment with change
    Q512_REQUIRE(wallet_cli::ClassifyScannedTransactionDirection(true, 1000) ==
        WalletTransactionDirection::Outgoing); // external payment without change
    Q512_REQUIRE(wallet_cli::ClassifyScannedTransactionDirection(true, 0) ==
        WalletTransactionDirection::Self);
    Q512_REQUIRE(wallet_cli::ClassifyScannedTransactionDirection(false, 500) ==
        WalletTransactionDirection::Incoming);
    Q512_REQUIRE(history_before_rejection[0].direction ==
        WalletTransactionDirection::Outgoing);
    Q512_REQUIRE(wallet_cli::ClassifyScannedTransactionDirection(
        true, history_before_rejection[0].amount) ==
        WalletTransactionDirection::Outgoing);

    Wallet correction;
    Q512_REQUIRE(correction.Create(root + "/correction.q5w", "correct password"));
    WalletTransactionRecord misclassified = history_before_rejection[0];
    misclassified.direction = WalletTransactionDirection::Self;
    Q512_REQUIRE(correction.ReplaceHistory({misclassified}, "correct password"));
    correction.Close();
    Q512_REQUIRE(correction.Open(root + "/correction.q5w"));
    Q512_REQUIRE(correction.Unlock("correct password"));
    Q512_REQUIRE(correction.History()[0].direction ==
        WalletTransactionDirection::Self);
    misclassified.direction = wallet_cli::ClassifyScannedTransactionDirection(
        true, misclassified.amount);
    Q512_REQUIRE(correction.ReplaceHistory({misclassified}, "correct password"));
    correction.Close();
    Q512_REQUIRE(correction.Open(root + "/correction.q5w"));
    Q512_REQUIRE(correction.Unlock("correct password"));
    Q512_REQUIRE(correction.History()[0].direction ==
        WalletTransactionDirection::Outgoing);

    const TxId scan_txid = TransactionId(transaction);
    const std::string scan_prefix = "{\"result\":{\"tipheight\":1,\"tiphash\":\"" + std::string(64, '0') + "\",\"nextheight\":2,\"transactions\":[{\"txid\":\"" + Hex(Bytes(scan_txid.begin(), scan_txid.end())) + "\",\"blockhash\":\"" + std::string(64, '1') + "\",\"height\":1,\"index\":1,\"coinbase\":false,\"hex\":\"";
    std::uint64_t tip = 0, next = 0; std::vector<wallet_cli::ScannedTransaction> scanned;
    const std::string canonical = Hex(SerializeTransaction(transaction));
    Q512_REQUIRE(canonical.size() > 4096);
    Q512_REQUIRE(wallet_cli::ParseScanWalletTransactionsResponse(
        scan_prefix + canonical + "\"}]}}", tip, next, scanned));
    Q512_REQUIRE(tip == 1 && next == 2 && scanned.size() == 1);
    Q512_REQUIRE(scanned[0].txid == scan_txid);
    BlockHash expected_block{}; expected_block.fill(0x11);
    Q512_REQUIRE(scanned[0].block_hash == expected_block);
    Q512_REQUIRE(scanned[0].height == 1 && scanned[0].index == 1);
    Q512_REQUIRE(SerializeTransaction(scanned[0].transaction) ==
        SerializeTransaction(transaction));

    Q512_REQUIRE(!wallet_cli::ParseScanWalletTransactionsResponse(scan_prefix + "zz\"}]}}", tip, next, scanned));
    Q512_REQUIRE(!wallet_cli::ParseScanWalletTransactionsResponse(
        scan_prefix + canonical + "0\"}]}}", tip, next, scanned));
    Q512_REQUIRE(!wallet_cli::ParseScanWalletTransactionsResponse(scan_prefix + canonical + "00\"}]}}", tip, next, scanned));
    Q512_REQUIRE(!wallet_cli::ParseScanWalletTransactionsResponse(scan_prefix + canonical.substr(0, canonical.size() - 2) + "\"}]}}", tip, next, scanned));
    Q512_REQUIRE(!wallet_cli::ParseScanWalletTransactionsResponse(
        "{\"result\":{\"tipheight\":1,\"nextheight\":2,\"transactions\":[{\"txid\":\"" +
        std::string(64, '2') + "\",\"blockhash\":\"" + std::string(64, '1') +
        "\",\"height\":1,\"index\":1,\"hex\":\"" + canonical + "\"}]}}",
        tip, next, scanned));
    Q512_REQUIRE(!wallet_cli::ParseScanWalletTransactionsResponse(
        scan_prefix + std::string(2 * MAX_BLOCK_SIZE + 2, '0') + "\"}]}}",
        tip, next, scanned));
    Q512_REQUIRE(!wallet_cli::ParseScanWalletTransactionsResponse("{\"result\":{\"tipheight\":1,\"nextheight\":3,\"transactions\":[]}}", tip, next, scanned));
    Q512_REQUIRE(wallet.History().size() == history_before_rejection.size() && wallet.History()[0].txid == history_before_rejection[0].txid);
    Q512_REQUIRE(wallet_cli::OwnershipHex(wallet).size() == 64);
    std::error_code ec; std::filesystem::remove_all(root, ec);
    return 0;
}
