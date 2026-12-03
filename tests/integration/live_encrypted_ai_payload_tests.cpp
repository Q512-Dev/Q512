#include "../unit/test_require.hpp"

#include "chain/block.hpp"
#include "consensus/consensus.hpp"
#include "consensus/pow.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/encryption.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"
#include "miner/miner.hpp"
#include "miner/rpc_client.hpp"
#include "node/db.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <algorithm>
#include <csignal>
#include <filesystem>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <string>
#include <sys/socket.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <vector>
#include <unistd.h>

namespace {

using namespace q512;

constexpr std::size_t PAYLOAD_COUNT = 50;

Bytes StressPayload(std::size_t index)
{
    const std::string receipt =
        "Q5S1-" + std::to_string(index) + "-" +
        std::to_string((index + 1) * 104729ULL);

    const std::string prefix =
        "{\"type\":\"q512.payload.stress.v1\",\"sequence\":" +
        std::to_string(index) +
        ",\"receipt\":\"" + receipt +
        "\",\"body\":\"";

    const std::string suffix = "\"}";

    Q512_REQUIRE(
        prefix.size() + suffix.size() <=
        MAX_ENCRYPTED_PAYLOAD_SIZE);

    Bytes result(prefix.begin(), prefix.end());

    while (result.size() + suffix.size() <
           MAX_ENCRYPTED_PAYLOAD_SIZE) {
        result.push_back(static_cast<Byte>(
            'a' + ((index + result.size()) % 26)));
    }

    result.insert(result.end(), suffix.begin(), suffix.end());

    Q512_REQUIRE(
        result.size() == MAX_ENCRYPTED_PAYLOAD_SIZE);

    return result;
}

std::string Hex(const Bytes& bytes)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const Byte byte : bytes) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0x0f]);
    }
    return result;
}

std::string Hex(const Hash256& hash)
{
    return Hex(Bytes(hash.begin(), hash.end()));
}

bool JsonUnsigned(
    const std::string& json,
    const std::string& key,
    std::uint64_t& value)
{
    const std::string marker = "\"" + key + "\":";
    const std::size_t begin = json.find(marker);
    if (begin == std::string::npos) return false;
    std::size_t position = begin + marker.size();
    if (position == json.size() || json[position] < '0' || json[position] > '9') return false;
    value = 0;
    while (position < json.size() && json[position] >= '0' && json[position] <= '9') {
        const std::uint64_t digit = static_cast<std::uint64_t>(json[position] - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return false;
        value = value * 10 + digit;
        ++position;
    }
    return true;
}

std::uint16_t UnusedLoopbackPort()
{
    const int descriptor = socket(AF_INET, SOCK_STREAM, 0);
    Q512_REQUIRE(descriptor >= 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    Q512_REQUIRE(bind(
        descriptor,
        reinterpret_cast<const sockaddr*>(&address),
        sizeof(address)) == 0);
    socklen_t size = sizeof(address);
    Q512_REQUIRE(getsockname(
        descriptor,
        reinterpret_cast<sockaddr*>(&address),
        &size) == 0);
    const std::uint16_t port = ntohs(address.sin_port);
    close(descriptor);
    Q512_REQUIRE(port != 51213 && port != 51215 && port != 51212 && port != 51214);
    return port;
}

class DisposableNode
{
public:
    ~DisposableNode() { Stop(); }

    bool Start(
        const std::string& executable,
        const std::string& data_directory,
        std::uint16_t p2p_port,
        std::uint16_t rpc_port,
        const std::string& log_path)
    {
        if (pid_ > 0) return false;
        const pid_t child = fork();
        if (child < 0) return false;
        if (child == 0) {
            if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 || getppid() == 1) _exit(126);
            const int log = open(log_path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
            if (log >= 0) {
                dup2(log, STDOUT_FILENO);
                dup2(log, STDERR_FILENO);
                close(log);
            }
            const std::string data_arg = "--data-dir=" + data_directory;
            const std::string p2p_arg = "--p2p-port=" + std::to_string(p2p_port);
            const std::string rpc_arg = "--rpc-port=" + std::to_string(rpc_port);
            execl(
                executable.c_str(),
                executable.c_str(),
                data_arg.c_str(),
                p2p_arg.c_str(),
                rpc_arg.c_str(),
                "--development-allow-provisional-mainnet",
                static_cast<char*>(nullptr));
            _exit(127);
        }
        pid_ = child;
        return true;
    }

    bool Stop()
    {
        if (pid_ <= 0) return true;
        if (kill(pid_, SIGTERM) != 0) return false;
        int status = 0;
        while (waitpid(pid_, &status, 0) < 0) {
            if (errno != EINTR) return false;
        }
        pid_ = -1;
        return WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM;
    }

private:
    pid_t pid_{-1};
};

bool WaitForRpc(const miner::RpcClient& rpc)
{
    for (int attempt = 0; attempt < 400; ++attempt) {
        std::string response;
        if (rpc.Call("{\"method\":\"getblockchaininfo\"}", response) &&
            response.find("\"result\"") != std::string::npos) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

Block MineBlock(const miner::RpcClient& rpc, const Bytes& payout)
{
    std::string response;
    Q512_REQUIRE(rpc.Call(miner::BuildTemplateRequest(payout), response));
    miner::Template block_template;
    Q512_REQUIRE(miner::ParseTemplateResponse(response, block_template));
    bool solved = false;
    for (std::uint64_t nonce = 0; nonce != std::numeric_limits<std::uint64_t>::max(); ++nonce) {
        block_template.block.header.nonce = nonce;
        if (CheckProofOfWork(block_template.block.header)) {
            solved = true;
            break;
        }
    }
    Q512_REQUIRE(solved);
    Q512_REQUIRE(rpc.Call(miner::BuildSubmitRequest(block_template.block), response));
    Q512_REQUIRE(miner::ClassifySubmitResponse(response) == miner::SubmitResult::Accepted);
    return block_template.block;
}

EncryptedPayload TransactionPayload(const EncryptedData& encrypted)
{
    return {
        encrypted.version,
        encrypted.kem_algorithm,
        encrypted.kem_ciphertext,
        encrypted.nonce,
        encrypted.tag,
        encrypted.ciphertext};
}

EncryptedData DecryptionPayload(const EncryptedPayload& payload)
{
    return {
        payload.version,
        payload.kem_algorithm,
        payload.kem_ciphertext,
        payload.nonce,
        payload.tag,
        payload.ciphertext};
}

Transaction ReadPersistedTransaction(
    const std::string& data_directory,
    const BlockHash& block_hash,
    const TxId& txid)
{
    NodeDB database;
    Q512_REQUIRE(database.Open(data_directory));
    BlockHash persisted_tip{};
    Q512_REQUIRE(database.GetTip(persisted_tip) == DbReadResult::Found);
    Q512_REQUIRE(persisted_tip == block_hash);
    Bytes serialized_block;
    Q512_REQUIRE(database.GetBlock(block_hash, serialized_block));
    Block recovered_block;
    Q512_REQUIRE(DeserializeBlock(serialized_block, recovered_block));
    Q512_REQUIRE(SerializeBlock(recovered_block) == serialized_block);
    for (const Transaction& transaction : recovered_block.transactions) {
        if (TransactionId(transaction) == txid) {
            database.Close();
            return transaction;
        }
    }
    database.Close();
    Q512_REQUIRE(false);
    return {};
}

}

int main(int argc, char** argv)
{
    Q512_REQUIRE(argc == 2);
    const std::string root =
        "/tmp/q512-live-encrypted-ai-payload-" +
        std::to_string(static_cast<long long>(getpid()));
    const std::string data_directory = root + "/node";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    Q512_REQUIRE(!error);
    Q512_REQUIRE(std::filesystem::create_directories(root));

    const std::uint16_t rpc_port = UnusedLoopbackPort();
    std::uint16_t p2p_port = UnusedLoopbackPort();
    while (p2p_port == rpc_port) p2p_port = UnusedLoopbackPort();

    const KeyPair sender = GenerateKeyPair();
    const EncryptionKeyPair recipient = GenerateEncryptionKeyPair();
    const EncryptionKeyPair unrelated_recipient = GenerateEncryptionKeyPair();
    Q512_REQUIRE(sender.public_key.size() == ML_DSA_87_PUBLIC_KEY_SIZE);
    Q512_REQUIRE(ValidateEncryptionKeyPair(recipient));
    Q512_REQUIRE(ValidateEncryptionKeyPair(unrelated_recipient));
    const Hash256 sender_commitment = OwnerCommitment(sender.public_key);
    const Bytes payout(sender_commitment.begin(), sender_commitment.end());

    DisposableNode node;
    Q512_REQUIRE(node.Start(
        argv[1], data_directory, p2p_port, rpc_port, root + "/node-first.log"));
    miner::RpcClient rpc("127.0.0.1", rpc_port, 500);
    Q512_REQUIRE(WaitForRpc(rpc));

    std::vector<Transaction> funding_transactions;
    funding_transactions.reserve(PAYLOAD_COUNT);

    for (std::size_t i = 0; i < PAYLOAD_COUNT; ++i) {
        const Block funding_block = MineBlock(rpc, payout);
        funding_transactions.push_back(
            funding_block.transactions.front());
    }

    const std::uint64_t maturity_height =
        COINBASE_MATURITY + PAYLOAD_COUNT - 1;

    for (std::uint64_t height = PAYLOAD_COUNT + 1;
         height <= maturity_height;
         ++height) {
        MineBlock(rpc, payout);
    }

    std::vector<Bytes> plaintexts;
    std::vector<Transaction> transactions;
    std::vector<TxId> txids;
    std::vector<Hash256> authentication_hashes;

    plaintexts.reserve(PAYLOAD_COUNT);
    transactions.reserve(PAYLOAD_COUNT);
    txids.reserve(PAYLOAD_COUNT);
    authentication_hashes.reserve(PAYLOAD_COUNT);

    for (std::size_t i = 0; i < PAYLOAD_COUNT; ++i) {
        Bytes plaintext = StressPayload(i);

        Q512_REQUIRE(
            plaintext.size() == MAX_ENCRYPTED_PAYLOAD_SIZE);

        Q512_REQUIRE(
            std::find(
                plaintexts.begin(),
                plaintexts.end(),
                plaintext) == plaintexts.end());

        EncryptedData encrypted;
        Q512_REQUIRE(
            EncryptPayload(
                plaintext,
                recipient.public_key,
                encrypted));

        Q512_REQUIRE(
            encrypted.ciphertext.size() ==
            MAX_ENCRYPTED_PAYLOAD_SIZE);

        Transaction transaction;
        transaction.version = TRANSACTION_VERSION;
        transaction.inputs.push_back(
            {{TransactionId(funding_transactions[i]), 0}});
        transaction.outputs.push_back(
            {funding_transactions[i].outputs.front().value - 100,
             payout});
        transaction.fee = 100;
        transaction.payload = TransactionPayload(encrypted);
        transaction.public_key = sender.public_key;

        Q512_REQUIRE(
            !SerializeTransactionForSigning(transaction).empty());
        Q512_REQUIRE(
            SignTransaction(transaction, sender.secret_key));
        Q512_REQUIRE(
            ValidateTransaction(transaction));

        plaintexts.push_back(std::move(plaintext));
        authentication_hashes.push_back(
            TransactionAuthenticationHash(transaction));
        txids.push_back(TransactionId(transaction));
        transactions.push_back(std::move(transaction));
    }

    /*
     * The public encryption API must reject a 513-byte plaintext.
     */
    Bytes oversized_plaintext(
        MAX_ENCRYPTED_PAYLOAD_SIZE + 1,
        static_cast<Byte>('X'));

    EncryptedData refused_encryption;
    Q512_REQUIRE(
        !EncryptPayload(
            oversized_plaintext,
            recipient.public_key,
            refused_encryption));

    /*
     * Also exercise the live RPC/consensus boundary with an otherwise
     * correctly formed and signed transaction whose ciphertext has
     * been extended from 512 to 513 bytes.
     */
    Transaction oversized_transaction = transactions.front();
    oversized_transaction.payload.ciphertext.push_back(
        static_cast<Byte>(0x42));
    oversized_transaction.signature.clear();

    Q512_REQUIRE(
        SignTransaction(
            oversized_transaction,
            sender.secret_key));

    const ValidationResult oversized_validation =
        ValidateTransactionDetailed(oversized_transaction);

    Q512_REQUIRE(
        oversized_validation.reason == RejectReason::Oversize);

    std::string response;

    const std::string oversized_submission =
        "{\"method\":\"sendrawtransaction\",\"tx\":\"" +
        Hex(SerializeTransaction(oversized_transaction)) + "\"}";

    Q512_REQUIRE(
        rpc.Call(oversized_submission, response));
    Q512_REQUIRE(
        response.find("malformed-transaction") !=
        std::string::npos);

    Q512_REQUIRE(
        rpc.Call(
            "{\"method\":\"getmininginfo\"}",
            response));
    Q512_REQUIRE(
        response.find("\"mempooltransactions\":0") !=
        std::string::npos);

    /*
     * Submit all twenty independent mature spends through the real RPC.
     */
    for (std::size_t i = 0; i < PAYLOAD_COUNT; ++i) {
        const std::string submission =
            "{\"method\":\"sendrawtransaction\",\"tx\":\"" +
            Hex(SerializeTransaction(transactions[i])) +
            "\"}";

        Q512_REQUIRE(
            rpc.Call(submission, response));
        Q512_REQUIRE(
            response.find("\"status\":\"accepted\"") !=
            std::string::npos);
        Q512_REQUIRE(
            response.find(Hex(txids[i])) !=
            std::string::npos);
    }

    Q512_REQUIRE(
        rpc.Call(
            "{\"method\":\"getmininginfo\"}",
            response));

    Q512_REQUIRE(
        response.find(
            "\"mempooltransactions\":" +
            std::to_string(PAYLOAD_COUNT)) !=
        std::string::npos);

    const Block containing_block = MineBlock(rpc, payout);

    Q512_REQUIRE(
        containing_block.transactions.size() ==
        PAYLOAD_COUNT + 1);

    for (const TxId& expected : txids) {
        bool found = false;

        for (std::size_t i = 1;
             i < containing_block.transactions.size();
             ++i) {
            if (TransactionId(
                    containing_block.transactions[i]) ==
                expected) {
                found = true;
                break;
            }
        }

        Q512_REQUIRE(found);
    }

    const BlockHash block_hash =
        BlockHashOf(containing_block);

    const std::uint64_t block_height =
        COINBASE_MATURITY + PAYLOAD_COUNT;

    Q512_REQUIRE(
        rpc.Call(
            "{\"method\":\"getmininginfo\"}",
            response));

    Q512_REQUIRE(
        response.find("\"mempooltransactions\":0") !=
        std::string::npos);

    Q512_REQUIRE(node.Stop());

    /*
     * Verify every payload directly from the persisted block.
     */
    for (std::size_t i = 0; i < PAYLOAD_COUNT; ++i) {
        Transaction recovered =
            ReadPersistedTransaction(
                data_directory,
                block_hash,
                txids[i]);

        Q512_REQUIRE(
            TransactionId(recovered) == txids[i]);

        Q512_REQUIRE(
            TransactionAuthenticationHash(recovered) ==
            authentication_hashes[i]);

        Q512_REQUIRE(
            SerializeTransaction(recovered) ==
            SerializeTransaction(transactions[i]));

        Bytes recovered_plaintext;

        Q512_REQUIRE(
            DecryptPayload(
                DecryptionPayload(recovered.payload),
                recipient.secret_key,
                recovered_plaintext));

        Q512_REQUIRE(
            recovered_plaintext == plaintexts[i]);

        if (i == 0) {
            Bytes wrong_plaintext;

            Q512_REQUIRE(
                !DecryptPayload(
                    DecryptionPayload(recovered.payload),
                    unrelated_recipient.secret_key,
                    wrong_plaintext));

            Q512_REQUIRE(wrong_plaintext.empty());
        }
    }

    Q512_REQUIRE(
        node.Start(
            argv[1],
            data_directory,
            p2p_port,
            rpc_port,
            root + "/node-restart.log"));

    Q512_REQUIRE(WaitForRpc(rpc));

    Q512_REQUIRE(
        rpc.Call(
            "{\"method\":\"getblockchaininfo\"}",
            response));

    std::uint64_t recovered_height = 0;

    Q512_REQUIRE(
        JsonUnsigned(
            response,
            "height",
            recovered_height));

    Q512_REQUIRE(
        recovered_height == block_height);

    Q512_REQUIRE(
        response.find(Hex(block_hash)) !=
        std::string::npos);

    Q512_REQUIRE(
        rpc.Call(
            "{\"method\":\"getblock\",\"hash\":\"" +
                Hex(block_hash) + "\"}",
            response));

    Q512_REQUIRE(
        response.find("\"error\"") ==
        std::string::npos);

    Q512_REQUIRE(
        rpc.Call(
            "{\"method\":\"scanwallettransactions\","
            "\"ownershipcommitment\":\"" +
                Hex(payout) +
                "\",\"startheight\":" +
                std::to_string(block_height) +
                ",\"maxblocks\":1}",
            response));

    for (const TxId& txid : txids) {
        Q512_REQUIRE(
            response.find(Hex(txid)) !=
            std::string::npos);
    }

    Q512_REQUIRE(node.Stop());

    /*
     * Repeat persisted decrypt verification after restart/recovery.
     */
    for (std::size_t i = 0; i < PAYLOAD_COUNT; ++i) {
        Transaction recovered =
            ReadPersistedTransaction(
                data_directory,
                block_hash,
                txids[i]);

        Bytes recovered_plaintext;

        Q512_REQUIRE(
            DecryptPayload(
                DecryptionPayload(recovered.payload),
                recipient.secret_key,
                recovered_plaintext));

        Q512_REQUIRE(
            recovered_plaintext == plaintexts[i]);
    }

    std::cout
        << "Q512 LIVE changing encrypted payload stress test\n"
        << "Payload transactions: " << PAYLOAD_COUNT << '\n'
        << "Plaintext bytes each: "
        << MAX_ENCRYPTED_PAYLOAD_SIZE << '\n'
        << "Distinct payloads: OK\n"
        << "512-byte encrypt/RPC/mine: OK\n"
        << "513-byte plaintext encryption: REJECTED\n"
        << "513-byte ciphertext RPC: REJECTED\n"
        << "Mempool acceptance: "
        << PAYLOAD_COUNT << "/" << PAYLOAD_COUNT << '\n'
        << "Block mined: OK\n"
        << "Block height: " << block_height << '\n'
        << "Block hash: " << Hex(block_hash) << '\n'
        << "Persisted decrypts: "
        << PAYLOAD_COUNT << "/" << PAYLOAD_COUNT << '\n'
        << "Wrong recipient decrypt: REJECTED\n"
        << "Node restart/recovery: OK\n";

    std::filesystem::remove_all(root, error);
    Q512_REQUIRE(!error);
}
