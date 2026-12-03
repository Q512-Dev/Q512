#include "test_require.hpp"

#include "chain/block.hpp"
#include "chain/chain.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "consensus/transaction_validation.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"
#include "node/block_processor.hpp"
#include "node/block_template.hpp"
#include "node/db.hpp"
#include "node/p2p.hpp"
#include "node/rpc.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

namespace {

using namespace q512;

std::string TemporaryPath(const std::string& suffix)
{
    return "/tmp/q512-block-template-rpc-" +
        std::to_string(static_cast<long long>(getpid())) + "-" + suffix;
}

std::uint64_t CurrentTime()
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
}

std::string Hex(const Bytes& bytes)
{
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (const auto byte : bytes) {
        out << std::setw(2) << static_cast<unsigned int>(byte);
    }
    return out.str();
}

std::string JsonString(const std::string& json, const std::string& key)
{
    const std::string needle = "\"" + key + "\":\"";
    const std::size_t begin = json.find(needle);
    Q512_REQUIRE(begin != std::string::npos);
    const std::size_t value_begin = begin + needle.size();
    const std::size_t end = json.find('"', value_begin);
    Q512_REQUIRE(end != std::string::npos);
    return json.substr(value_begin, end - value_begin);
}

Bytes DecodeHex(const std::string& value)
{
    Q512_REQUIRE((value.size() & 1U) == 0);
    Bytes decoded;
    decoded.reserve(value.size() / 2);
    for (std::size_t i = 0; i < value.size(); i += 2) {
        decoded.push_back(static_cast<Byte>(
            std::stoul(value.substr(i, 2), nullptr, 16)));
    }
    return decoded;
}

Bytes Commitment(Byte value)
{
    return Bytes(LEGACY_OWNER_COMMITMENT_SIZE, value);
}

void Mine(Block& block)
{
    for (std::uint64_t nonce = 0; ; ++nonce) {
        block.header.nonce = nonce;
        if (CheckProofOfWork(block.header)) {
            return;
        }
        Q512_REQUIRE(nonce != std::numeric_limits<std::uint64_t>::max());
    }
}

/* df3b970: equal work prefers the lexicographically lower block hash.
 * Remine a same-height sibling until it loses that tie so the test can
 * assert a side-chain accept rather than an unexpected reorg. */
void MineLosingEqualWorkTie(Block& block, const BlockHash& incumbent_hash)
{
    for (std::uint64_t offset = 0; offset < 10000; ++offset) {
        if (offset != 0) {
            ++block.header.timestamp;
        }
        Mine(block);
        if (!(BlockHashOf(block) < incumbent_hash)) {
            return;
        }
    }
    Q512_REQUIRE(false);
}

void SelectInvalidNonce(Block& block)
{
    for (std::uint64_t nonce = 0; ; ++nonce) {
        block.header.nonce = nonce;
        if (!CheckProofOfWork(block.header)) {
            return;
        }
        Q512_REQUIRE(nonce != std::numeric_limits<std::uint64_t>::max());
    }
}

void Initialize(NodeDB& db, ChainState& chain, const std::string& path)
{
    std::filesystem::remove_all(path);
    Q512_REQUIRE(db.Open(path));
    const Block genesis = BuildGenesisBlock(chain.Params());
    Q512_REQUIRE(chain.InitializeGenesis(genesis));
    Bytes undo;
    Q512_REQUIRE(chain.GetUndoData(chain.Params().genesis_hash, undo));
    Q512_REQUIRE(db.PutBlockUndoAndTip(
        chain.Params().genesis_hash, SerializeBlock(genesis), undo));
}

CoinbaseOnlyBlockTemplate BuildTemplate(
    ChainState& chain,
    const Bytes& commitment,
    std::uint64_t time)
{
    NextBlockSnapshot snapshot;
    Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot));
    CoinbaseOnlyBlockTemplate block_template;
    Q512_REQUIRE(AssembleCoinbaseOnlyBlockTemplate(
        snapshot, commitment, time, block_template));
    return block_template;
}

std::string SubmitRequest(const Block& block)
{
    return "{\"method\":\"submitblock\",\"block\":\"" +
        Hex(SerializeBlock(block)) + "\"}";
}

std::string SendTransactionRequest(const Transaction& transaction)
{
    return "{\"method\":\"sendrawtransaction\",\"tx\":\"" +
        Hex(SerializeTransaction(transaction)) + "\"}";
}

Bytes OwnerScript(const KeyPair& keypair)
{
    const Hash256 owner = OwnerCommitment(keypair.public_key);
    return Bytes(owner.begin(), owner.end());
}

Transaction Spend(
    const OutPoint& previous,
    Amount input_value,
    Amount fee,
    const KeyPair& keypair)
{
    Q512_REQUIRE(input_value >= fee);
    Transaction transaction;
    transaction.version = TRANSACTION_VERSION;
    TxInput input;
    input.previous = previous;
    transaction.inputs.push_back(input);
    TxOutput output;
    output.value = input_value - fee;
    output.script = OwnerScript(keypair);
    transaction.outputs.push_back(std::move(output));
    transaction.fee = static_cast<std::uint64_t>(fee);
    transaction.public_key = keypair.public_key;
    Q512_REQUIRE(SignTransaction(transaction, keypair.secret_key));
    return transaction;
}

Transaction LargeSpend(
    const OutPoint& previous,
    Amount input_value,
    Amount fee,
    const KeyPair& keypair)
{
    Q512_REQUIRE(input_value >= fee);
    Transaction transaction;
    transaction.version = TRANSACTION_VERSION;
    TxInput input;
    input.previous = previous;
    transaction.inputs.push_back(input);

    constexpr std::size_t OUTPUT_COUNT = MAX_TRANSACTION_OUTPUTS;
    const Amount available = input_value - fee;
    const Amount share = available / OUTPUT_COUNT;
    const Bytes owner = OwnerScript(keypair);
    for (std::size_t i = 0; i < OUTPUT_COUNT; ++i) {
        TxOutput output;
        output.value = i == 0
            ? available - share * (OUTPUT_COUNT - 1)
            : share;
        output.script = owner;
        transaction.outputs.push_back(std::move(output));
    }
    transaction.fee = static_cast<std::uint64_t>(fee);
    transaction.public_key = keypair.public_key;
    Q512_REQUIRE(SignTransaction(transaction, keypair.secret_key));
    return transaction;
}

void TestSnapshotAndTemplate()
{
    const std::string path = TemporaryPath("template");
    NodeDB db;
    ChainState chain(MainnetParams());
    Initialize(db, chain, path);

    NextBlockSnapshot snapshot;
    Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot));
    Q512_REQUIRE(snapshot.tip_hash == chain.Params().genesis_hash);
    Q512_REQUIRE(snapshot.current_height == 0);
    Q512_REQUIRE(snapshot.next_height == 1);
    Q512_REQUIRE(snapshot.tip_timestamp == chain.Params().genesis_timestamp);
    Q512_REQUIRE(snapshot.minimum_timestamp ==
        snapshot.median_time_past + 1);
    Q512_REQUIRE(snapshot.next_bits == chain.Params().genesis_bits);
    Q512_REQUIRE(snapshot.params.chain_id == chain.Params().chain_id);

    const Bytes owner = Commitment(0x42);
    const std::uint64_t candidate_time = snapshot.minimum_timestamp + 7;
    CoinbaseOnlyBlockTemplate first;
    CoinbaseOnlyBlockTemplate second;
    Q512_REQUIRE(AssembleCoinbaseOnlyBlockTemplate(
        snapshot, owner, candidate_time, first));
    Q512_REQUIRE(AssembleCoinbaseOnlyBlockTemplate(
        snapshot, owner, candidate_time, second));
    Q512_REQUIRE(SerializeBlock(first.block) == SerializeBlock(second.block));

    const Block& block = first.block;
    Q512_REQUIRE(first.height == 1);
    Q512_REQUIRE(first.minimum_timestamp == snapshot.minimum_timestamp);
    Q512_REQUIRE(first.coinbase_value == BlockSubsidy(1, snapshot.params));
    Q512_REQUIRE(first.total_fees == 0);
    Q512_REQUIRE(block.header.version == BLOCK_VERSION);
    Q512_REQUIRE(block.header.previous_block == snapshot.tip_hash);
    Q512_REQUIRE(block.header.timestamp == candidate_time);
    Q512_REQUIRE(block.header.bits == snapshot.next_bits);
    Q512_REQUIRE(block.header.nonce == 0);
    Q512_REQUIRE(block.header.merge_mining_format == MergeMiningFormat::None);
    Q512_REQUIRE(block.header.merge_mining_commitment == Hash256{});
    Q512_REQUIRE(block.transactions.size() == 1);
    const Transaction& coinbase = block.transactions.front();
    Q512_REQUIRE(coinbase.fee == 1);
    Q512_REQUIRE(coinbase.outputs.size() == 1);
    Q512_REQUIRE(coinbase.outputs.front().value == first.coinbase_value);
    Q512_REQUIRE(coinbase.outputs.front().script == owner);
    Q512_REQUIRE(ValidateCoinbaseTransaction(coinbase, 1));
    Q512_REQUIRE(block.header.merkle_root ==
        ComputeMerkleRoot(block.transactions));
    Q512_REQUIRE(!AssembleCoinbaseOnlyBlockTemplate(
        snapshot, Bytes(31, 0), candidate_time, second));

    Block decoded;
    const Bytes canonical = SerializeBlock(block);
    Q512_REQUIRE(DeserializeBlock(canonical, decoded));
    Q512_REQUIRE(SerializeBlock(decoded) == canonical);

    db.Close();
    std::filesystem::remove_all(path);
}

void TestSnapshotUsesAsertNextWork()
{
    ChainState chain(MainnetParams());
    Q512_REQUIRE(chain.InitializeGenesis(
        BuildGenesisBlock(chain.Params())));

    const std::uint64_t anchor_time = chain.Params().genesis_timestamp;
    for (std::uint64_t height = 1; height <= 3; ++height) {
        CoinbaseOnlyBlockTemplate block_template = BuildTemplate(
            chain,
            Commitment(static_cast<Byte>(0x70 + height)),
            anchor_time + height * 60);
        Mine(block_template.block);
        Q512_REQUIRE(chain.AddBlock(block_template.block));
    }

    NextBlockSnapshot snapshot;
    Q512_REQUIRE(chain.GetNextBlockSnapshot(snapshot));
    Q512_REQUIRE(snapshot.current_height == 3);
    Q512_REQUIRE(snapshot.next_height == 4);

    std::uint32_t independently_expected = 0;
    Q512_REQUIRE(chain.TipHeader().timestamp >= chain.Params().target_spacing);
    Q512_REQUIRE(CalculateASERTWorkRequired(
        chain.TipHeader().bits,
        chain.TipHeader().timestamp - chain.Params().target_spacing,
        anchor_time + 120,
        0,
        chain.Params(),
        independently_expected));
    Q512_REQUIRE(snapshot.next_bits == independently_expected);

    CoinbaseOnlyBlockTemplate next = BuildTemplate(
        chain, Commitment(0x79), anchor_time + 240);
    Q512_REQUIRE(next.block.header.bits == independently_expected);
    Q512_REQUIRE(next.block.header.timestamp >= snapshot.minimum_timestamp);
}

void TestRpcTemplateAndMiningInfo()
{
    const std::string path = TemporaryPath("rpc-template");
    NodeDB db;
    ChainState chain(MainnetParams());
    Initialize(db, chain, path);
    std::mutex chain_mutex;
    P2PServer p2p(db, chain, chain_mutex,
        [&](const Block& block) {
            return AcceptAndPersistBlock(db, chain, block);
        });
    Mempool mempool;
    RPCServer rpc(db, chain, chain_mutex, p2p, mempool);

    const Bytes owner = Commitment(0x33);
    const std::string response = rpc.HandleRequest(
        "{\"method\":\"getblocktemplate\",\"payoutcommitment\":\"" +
        Hex(owner) + "\"}");
    Q512_REQUIRE(response.find("\"error\"") == std::string::npos);
    Q512_REQUIRE(response.find("\"height\":1") != std::string::npos);
    Q512_REQUIRE(response.find("\"fees\":0") != std::string::npos);
    Q512_REQUIRE(response.find("\"mempoolavailable\":true") !=
        std::string::npos);
    Q512_REQUIRE(response.find("\"transactions\":[]") !=
        std::string::npos);

    const Bytes serialized = DecodeHex(JsonString(response, "block"));
    Block block;
    Q512_REQUIRE(DeserializeBlock(serialized, block));
    Q512_REQUIRE(block.header.previous_block == chain.Params().genesis_hash);
    Q512_REQUIRE(block.transactions.front().outputs.front().script == owner);
    Q512_REQUIRE(JsonString(response, "header") ==
        Hex(SerializeBlockHeader(block.header)));
    Q512_REQUIRE(JsonString(response, "coinbasetxn") ==
        Hex(SerializeTransaction(block.transactions.front())));

    const std::string mining =
        rpc.HandleRequest("{\"method\":\"getmininginfo\"}");
    Q512_REQUIRE(mining.find("\"nextheight\":1") != std::string::npos);
    Q512_REQUIRE(mining.find("\"miningavailable\":true") !=
        std::string::npos);
    Q512_REQUIRE(mining.find("\"mempoolavailable\":true") !=
        std::string::npos);
    Q512_REQUIRE(mining.find("\"mempooltransactions\":0") !=
        std::string::npos);
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"getblocktemplate\"}") ==
        "{\"error\":\"missing-payoutcommitment\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"getblocktemplate\",\"payoutcommitment\":\"00\"}") ==
        "{\"error\":\"invalid-payoutcommitment\"}");

    db.Close();
    std::filesystem::remove_all(path);
}

void TestSubmissionAndStaleTemplate()
{
    const std::string path = TemporaryPath("submission");
    NodeDB db;
    ChainState chain(MainnetParams());
    Initialize(db, chain, path);
    std::mutex chain_mutex;
    std::size_t broadcasts = 0;
    BlockHash broadcast_hash{};
    P2PServer p2p(db, chain, chain_mutex,
        [&](const Block& block) {
            return AcceptAndPersistBlock(db, chain, block);
        });
    Mempool mempool;
    RPCServer rpc(db, chain, chain_mutex, p2p, mempool,
        [&](const Block& block) {
            ++broadcasts;
            broadcast_hash = BlockHashOf(block);
        });

    const std::uint64_t time = CurrentTime();
    CoinbaseOnlyBlockTemplate active_template =
        BuildTemplate(chain, Commitment(0x51), time);
    CoinbaseOnlyBlockTemplate stale_template =
        BuildTemplate(chain, Commitment(0x52), time);

    Block invalid_pow = active_template.block;
    SelectInvalidNonce(invalid_pow);
    Q512_REQUIRE(rpc.HandleRequest(SubmitRequest(invalid_pow)) ==
        "{\"error\":\"consensus-invalid\"}");

    Block wrong_parent = active_template.block;
    wrong_parent.header.previous_block.fill(0x91);
    Q512_REQUIRE(rpc.HandleRequest(SubmitRequest(wrong_parent)) ==
        "{\"error\":\"unknown-parent\"}");

    Block wrong_bits = active_template.block;
    ++wrong_bits.header.bits;
    Q512_REQUIRE(rpc.HandleRequest(SubmitRequest(wrong_bits)) ==
        "{\"error\":\"consensus-invalid\"}");

    Block wrong_height = active_template.block;
    ++wrong_height.transactions.front().fee;
    wrong_height.header.merkle_root =
        ComputeMerkleRoot(wrong_height.transactions);
    Mine(wrong_height);
    Q512_REQUIRE(rpc.HandleRequest(SubmitRequest(wrong_height)) ==
        "{\"error\":\"consensus-invalid\"}");

    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"submitblock\",\"block\":\"0\"}") ==
        "{\"error\":\"malformed-block-hex\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"submitblock\",\"block\":\"zz\"}") ==
        "{\"error\":\"malformed-block-hex\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"submitblock\",\"block\":\"" +
        Hex(SerializeBlock(active_template.block)) + "00\"}") ==
        "{\"error\":\"malformed-block\"}");

    Mine(active_template.block);
    const BlockHash active_hash = BlockHashOf(active_template.block);
    const BlockHash tip_before_smuggled = chain.Tip();
    const std::string smuggled =
        "{\"decoy\":\"\"method\":\"submitblock\",\"block\":\"" +
        Hex(SerializeBlock(active_template.block)) + "\"\"}";
    Q512_REQUIRE(rpc.HandleRequest(smuggled) ==
        "{\"error\":\"malformed-request\"}");
    Q512_REQUIRE(chain.Tip() == tip_before_smuggled);
    Q512_REQUIRE(!chain.HasBlock(active_hash));
    Bytes absent;
    Q512_REQUIRE(!db.GetBlock(active_hash, absent));
    Q512_REQUIRE(broadcasts == 0);
    const std::string serialized_block =
        Hex(SerializeBlock(active_template.block));
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"decoy\":{\"method\":\"submitblock\",\"block\":\"" +
        serialized_block + "\"}}") ==
        "{\"error\":\"missing-method\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"decoy\":[{\"method\":\"submitblock\",\"block\":\"" +
        serialized_block + "\"}]}") ==
        "{\"error\":\"missing-method\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"submitblock\",\"decoy\":{\"block\":\"" +
        serialized_block + "\"}}") ==
        "{\"error\":\"missing-block\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"submitblock\",\"method\":\"submitblock\","
        "\"block\":\"" + serialized_block + "\"}") ==
        "{\"error\":\"missing-method\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"submitblock\",\"block\":\"" +
        serialized_block + "\",\"block\":\"" + serialized_block +
        "\"}") == "{\"error\":\"missing-block\"}");
    Q512_REQUIRE(chain.Tip() == tip_before_smuggled);
    Q512_REQUIRE(!chain.HasBlock(active_hash));
    Q512_REQUIRE(!db.GetBlock(active_hash, absent));
    Q512_REQUIRE(broadcasts == 0);

    const std::string accepted =
        rpc.HandleRequest(SubmitRequest(active_template.block));
    Q512_REQUIRE(accepted.find("\"status\":\"accepted\"") !=
        std::string::npos);
    Q512_REQUIRE(accepted.find("\"active\":true") != std::string::npos);
    Q512_REQUIRE(chain.Tip() == active_hash);
    Q512_REQUIRE(broadcasts == 1);
    Q512_REQUIRE(broadcast_hash == active_hash);
    Bytes persisted;
    Q512_REQUIRE(db.GetBlock(active_hash, persisted));
    Q512_REQUIRE(persisted == SerializeBlock(active_template.block));

    const std::string duplicate =
        rpc.HandleRequest(SubmitRequest(active_template.block));
    Q512_REQUIRE(duplicate.find("\"status\":\"duplicate\"") !=
        std::string::npos);
    Q512_REQUIRE(broadcasts == 1);

    MineLosingEqualWorkTie(stale_template.block, active_hash);
    const BlockHash stale_hash = BlockHashOf(stale_template.block);
    const std::string stale = rpc.HandleRequest(
        SubmitRequest(stale_template.block));
    Q512_REQUIRE(stale.find("\"status\":\"side-chain\"") !=
        std::string::npos);
    Q512_REQUIRE(stale.find("\"active\":false") != std::string::npos);
    Q512_REQUIRE(chain.Tip() == active_hash);
    Q512_REQUIRE(chain.HasBlock(stale_hash));
    Q512_REQUIRE(db.GetBlock(stale_hash, persisted));
    Q512_REQUIRE(broadcasts == 2);

    db.Close();
    std::filesystem::remove_all(path);
}

void TestPersistenceFailureRollback()
{
    const std::string path = TemporaryPath("persistence-failure");
    NodeDB db;
    ChainState chain(MainnetParams());
    Initialize(db, chain, path);
    std::mutex chain_mutex;
    std::size_t broadcasts = 0;
    P2PServer p2p(db, chain, chain_mutex,
        [&](const Block& block) {
            return AcceptAndPersistBlock(db, chain, block);
        });
    Mempool mempool;
    RPCServer rpc(db, chain, chain_mutex, p2p, mempool,
        [&](const Block&) { ++broadcasts; });

    CoinbaseOnlyBlockTemplate block_template =
        BuildTemplate(chain, Commitment(0x61), CurrentTime());
    Mine(block_template.block);
    const BlockHash hash = BlockHashOf(block_template.block);
    const BlockHash original_tip = chain.Tip();
    const std::size_t original_utxos = chain.ActiveUtxoCount();
    db.Close();

    Q512_REQUIRE(rpc.HandleRequest(SubmitRequest(block_template.block)) ==
        "{\"error\":\"persistence-failed\"}");
    Q512_REQUIRE(chain.Tip() == original_tip);
    Q512_REQUIRE(chain.Height() == 0);
    Q512_REQUIRE(!chain.HasBlock(hash));
    Q512_REQUIRE(chain.ActiveUtxoCount() == original_utxos);
    Q512_REQUIRE(broadcasts == 0);

    std::filesystem::remove_all(path);
}

void TestSendRawTransaction()
{
    const std::string path = TemporaryPath("sendrawtransaction");
    NodeDB db;
    ChainState chain(MainnetParams());
    Initialize(db, chain, path);
    std::mutex chain_mutex;
    const KeyPair keypair = GenerateKeyPair();
    Q512_REQUIRE(!keypair.public_key.empty());
    Q512_REQUIRE(!keypair.secret_key.empty());
    const Bytes owner = OwnerScript(keypair);

    Block funding_block;
    std::vector<Amount> funding_values;
    Block latest = BuildGenesisBlock(chain.Params());
    for (std::uint64_t height = 1;
         height <= COINBASE_MATURITY;
         ++height) {
        CoinbaseOnlyBlockTemplate block_template = BuildTemplate(
            chain,
            owner,
            latest.header.timestamp + chain.Params().target_spacing);
        if (height == 1) {
            constexpr std::size_t FUNDING_OUTPUTS = 24;
            const Amount subsidy =
                BlockSubsidy(height, chain.Params());
            const Amount share = subsidy / FUNDING_OUTPUTS;
            funding_values.assign(FUNDING_OUTPUTS, share);
            funding_values.front() =
                subsidy - share * (FUNDING_OUTPUTS - 1);
            block_template.block.transactions.front().outputs.clear();
            for (const Amount value : funding_values) {
                TxOutput output;
                output.value = value;
                output.script = owner;
                block_template.block.transactions.front().outputs.push_back(
                    std::move(output));
            }
            block_template.block.header.merkle_root =
                ComputeMerkleRoot(block_template.block.transactions);
        }
        Mine(block_template.block);
        Q512_REQUIRE(AcceptAndPersistBlock(
            db, chain, block_template.block) ==
            BlockProcessingResult::Accepted);
        latest = block_template.block;
        if (height == 1) {
            funding_block = block_template.block;
        }
    }

    OutPoint funding;
    funding.txid = TransactionId(funding_block.transactions.front());
    funding.index = 0;
    const Amount funding_value = funding_values.front();
    const Transaction valid = Spend(
        funding, funding_value, 100, keypair);
    const Bytes valid_serialized = SerializeTransaction(valid);
    const TxId valid_id = TransactionId(valid);

    P2PServer p2p(db, chain, chain_mutex,
        [&](const Block& block) {
            return AcceptAndPersistBlock(db, chain, block);
        });
    std::size_t block_broadcasts = 0;
    Mempool mempool;
    RPCServer rpc(db, chain, chain_mutex, p2p, mempool,
        [&](const Block&) { ++block_broadcasts; });

    const std::string smuggled =
        "{\"decoy\":\"\"method\":\"sendrawtransaction\",\"tx\":\"" +
        Hex(valid_serialized) + "\"\"}";
    Q512_REQUIRE(rpc.HandleRequest(smuggled) ==
        "{\"error\":\"malformed-request\"}");
    Q512_REQUIRE(!mempool.Contains(valid_id));
    const std::string nested =
        "[{\"method\":\"sendrawtransaction\",\"tx\":\"" +
        Hex(valid_serialized) + "\"}]";
    Q512_REQUIRE(rpc.HandleRequest(nested) ==
        "{\"error\":\"malformed-request\"}");
    Q512_REQUIRE(!mempool.Contains(valid_id));
    const std::string serialized_tx = Hex(valid_serialized);
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"decoy\":{\"method\":\"sendrawtransaction\",\"tx\":\"" +
        serialized_tx + "\"}}") == "{\"error\":\"missing-method\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"decoy\":[{\"method\":\"sendrawtransaction\",\"tx\":\"" +
        serialized_tx + "\"}]}") == "{\"error\":\"missing-method\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"sendrawtransaction\",\"decoy\":{\"tx\":\"" +
        serialized_tx + "\"}}") == "{\"error\":\"missing-tx\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"sendrawtransaction\","
        "\"method\":\"sendrawtransaction\",\"tx\":\"" +
        serialized_tx + "\"}") == "{\"error\":\"missing-method\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"sendrawtransaction\",\"tx\":\"" +
        serialized_tx + "\",\"tx\":\"" + serialized_tx +
        "\"}") == "{\"error\":\"missing-tx\"}");
    Q512_REQUIRE(!mempool.Contains(valid_id));

    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"sendrawtransaction\"}") ==
        "{\"error\":\"missing-tx\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"sendrawtransaction\",\"tx\":\"0\"}") ==
        "{\"error\":\"malformed-transaction-hex\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"sendrawtransaction\",\"tx\":\"zz\"}") ==
        "{\"error\":\"malformed-transaction-hex\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"sendrawtransaction\",\"tx\":\"00\"}") ==
        "{\"error\":\"malformed-transaction\"}");
    Q512_REQUIRE(rpc.HandleRequest(
        "{\"method\":\"sendrawtransaction\",\"tx\":\"" +
        Hex(valid_serialized) + "00\"}") ==
        "{\"error\":\"trailing-transaction-data\"}");
    Q512_REQUIRE(rpc.HandleRequest(SendTransactionRequest(
        funding_block.transactions.front())) ==
        "{\"error\":\"coinbase-rejected\"}");

    Transaction invalid_signature = valid;
    invalid_signature.signature.front() ^= 1;
    Q512_REQUIRE(rpc.HandleRequest(
        SendTransactionRequest(invalid_signature)) ==
        "{\"error\":\"invalid-signature\"}");

    OutPoint missing;
    missing.txid.fill(0xa5);
    missing.index = 7;
    const Transaction missing_input = Spend(missing, 1000, 1, keypair);
    Q512_REQUIRE(rpc.HandleRequest(
        SendTransactionRequest(missing_input)) ==
        "{\"error\":\"missing-or-spent-input\"}");

    OutPoint immature;
    immature.txid = TransactionId(latest.transactions.front());
    immature.index = 0;
    const Transaction immature_spend = Spend(
        immature,
        latest.transactions.front().outputs.front().value,
        1,
        keypair);
    Q512_REQUIRE(rpc.HandleRequest(
        SendTransactionRequest(immature_spend)) ==
        "{\"error\":\"immature-coinbase-input\"}");

    const std::string accepted =
        rpc.HandleRequest(SendTransactionRequest(valid));
    Q512_REQUIRE(accepted ==
        "{\"result\":{\"status\":\"accepted\",\"txid\":\"" +
        Hex(Bytes(valid_id.begin(), valid_id.end())) +
        "\",\"size\":" + std::to_string(valid_serialized.size()) + "}}");
    Q512_REQUIRE(mempool.Contains(valid_id));
    Q512_REQUIRE(block_broadcasts == 0);
    Q512_REQUIRE(rpc.HandleRequest(SendTransactionRequest(valid)) ==
        "{\"error\":\"duplicate-transaction\"}");

    const std::string template_request =
        "{\"method\":\"getblocktemplate\",\"payoutcommitment\":\"" +
        Hex(owner) + "\"}";
    const std::string one_response = rpc.HandleRequest(template_request);
    Block one_block;
    Q512_REQUIRE(DeserializeBlock(
        DecodeHex(JsonString(one_response, "block")), one_block));
    Q512_REQUIRE(one_block.transactions.size() == 2);
    Q512_REQUIRE(TransactionId(one_block.transactions[1]) == valid_id);
    Q512_REQUIRE(one_response.find("\"fees\":100") !=
        std::string::npos);

    const Transaction conflict = Spend(
        funding, funding_value, 101, keypair);
    Q512_REQUIRE(rpc.HandleRequest(SendTransactionRequest(conflict)) ==
        "{\"error\":\"mempool-conflict\"}");

    Mempool size_limited(MempoolLimits{
        10, 1'000'000, valid_serialized.size() - 1});
    RPCServer size_rpc(
        db, chain, chain_mutex, p2p, size_limited);
    Q512_REQUIRE(size_rpc.HandleRequest(SendTransactionRequest(valid)) ==
        "{\"error\":\"transaction-too-large\"}");

    Mempool count_limited(MempoolLimits{0, 1'000'000, 1'000'000});
    RPCServer count_rpc(
        db, chain, chain_mutex, p2p, count_limited);
    Q512_REQUIRE(count_rpc.HandleRequest(SendTransactionRequest(valid)) ==
        "{\"error\":\"mempool-full-count\"}");

    Mempool byte_limited(MempoolLimits{
        10, valid_serialized.size() - 1, 1'000'000});
    RPCServer byte_rpc(
        db, chain, chain_mutex, p2p, byte_limited);
    Q512_REQUIRE(byte_rpc.HandleRequest(SendTransactionRequest(valid)) ==
        "{\"error\":\"mempool-full-bytes\"}");

    auto funding_point = [&](std::uint32_t index) {
        OutPoint point;
        point.txid = TransactionId(funding_block.transactions.front());
        point.index = index;
        return point;
    };
    const Transaction high_rate = Spend(
        funding_point(1), funding_values[1], 1000, keypair);
    const Transaction tie_first = Spend(
        funding_point(2), funding_values[2], 500, keypair);
    const Transaction tie_second = Spend(
        funding_point(3), funding_values[3], 500, keypair);
    Q512_REQUIRE(SerializeTransaction(high_rate).size() ==
        SerializeTransaction(tie_first).size());
    Q512_REQUIRE(SerializeTransaction(tie_first).size() ==
        SerializeTransaction(tie_second).size());
    Q512_REQUIRE(mempool.Admit(
        high_rate, chain, chain_mutex) == MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(mempool.Admit(
        tie_first, chain, chain_mutex) == MempoolAdmissionResult::Accepted);
    Q512_REQUIRE(mempool.Admit(
        tie_second, chain, chain_mutex) == MempoolAdmissionResult::Accepted);

    const std::string populated_mining =
        rpc.HandleRequest("{\"method\":\"getmininginfo\"}");
    Q512_REQUIRE(populated_mining.find("\"mempoolavailable\":true") !=
        std::string::npos);
    Q512_REQUIRE(populated_mining.find("\"mempooltransactions\":4") !=
        std::string::npos);

    const TxId first_tie_id = std::min(
        TransactionId(tie_first), TransactionId(tie_second));
    const TxId second_tie_id = std::max(
        TransactionId(tie_first), TransactionId(tie_second));
    const std::vector<TxId> expected_order{
        TransactionId(high_rate), first_tie_id, second_tie_id, valid_id};

    const std::string multiple_response =
        rpc.HandleRequest(template_request);
    Q512_REQUIRE(multiple_response.find("\"error\"") ==
        std::string::npos);
    Block multiple_block;
    Q512_REQUIRE(DeserializeBlock(
        DecodeHex(JsonString(multiple_response, "block")), multiple_block));
    Q512_REQUIRE(multiple_block.transactions.size() ==
        expected_order.size() + 1);
    for (std::size_t i = 0; i < expected_order.size(); ++i) {
        Q512_REQUIRE(TransactionId(multiple_block.transactions[i + 1]) ==
            expected_order[i]);
    }

    constexpr std::uint64_t SELECTED_FEES = 2100;
    const Amount expected_coinbase =
        BlockSubsidy(chain.Height() + 1, chain.Params()) +
        static_cast<Amount>(SELECTED_FEES);
    Q512_REQUIRE(multiple_block.transactions.front().outputs.front().value ==
        expected_coinbase);
    Q512_REQUIRE(multiple_response.find("\"fees\":2100") !=
        std::string::npos);
    Q512_REQUIRE(multiple_response.find(
        "\"coinbasevalue\":" + std::to_string(expected_coinbase)) !=
        std::string::npos);
    Q512_REQUIRE(multiple_block.header.merkle_root ==
        ComputeMerkleRoot(multiple_block.transactions));
    Q512_REQUIRE(JsonString(multiple_response, "merkleroot") ==
        Hex(Bytes(multiple_block.header.merkle_root.begin(),
                  multiple_block.header.merkle_root.end())));
    Q512_REQUIRE(JsonString(multiple_response, "header") ==
        Hex(SerializeBlockHeader(multiple_block.header)));
    Q512_REQUIRE(SerializeBlock(multiple_block).size() <= MAX_BLOCK_SIZE);

    std::size_t previous_position = 0;
    for (const TxId& txid : expected_order) {
        const std::string encoded =
            Hex(Bytes(txid.begin(), txid.end()));
        const std::size_t position = multiple_response.find(
            "{\"txid\":\"" + encoded + "\"");
        Q512_REQUIRE(position != std::string::npos);
        Q512_REQUIRE(position >= previous_position);
        previous_position = position;
    }
    const TxId high_rate_id = TransactionId(high_rate);
    const std::string high_metadata =
        "{\"txid\":\"" +
        Hex(Bytes(high_rate_id.begin(), high_rate_id.end())) +
        "\",\"hex\":\"" + Hex(SerializeTransaction(high_rate)) +
        "\",\"fee\":1000,\"size\":" +
        std::to_string(SerializeTransaction(high_rate).size()) + "}";
    Q512_REQUIRE(multiple_response.find(high_metadata) !=
        std::string::npos);

    NextBlockSnapshot deterministic_snapshot;
    std::vector<MempoolEntry> deterministic_entries;
    {
        std::lock_guard<std::mutex> lock(chain_mutex);
        Q512_REQUIRE(chain.GetNextBlockSnapshot(deterministic_snapshot));
        Q512_REQUIRE(mempool.GetTemplateSnapshot(
            chain, deterministic_entries));
    }
    CoinbaseOnlyBlockTemplate deterministic_first;
    CoinbaseOnlyBlockTemplate deterministic_second;
    const std::uint64_t deterministic_time =
        deterministic_snapshot.minimum_timestamp + 1;
    Q512_REQUIRE(BuildMempoolAwareBlockTemplate(
        deterministic_snapshot,
        owner,
        deterministic_time,
        deterministic_entries,
        deterministic_first));
    Q512_REQUIRE(BuildMempoolAwareBlockTemplate(
        deterministic_snapshot,
        owner,
        deterministic_time,
        deterministic_entries,
        deterministic_second));
    Q512_REQUIRE(SerializeBlock(deterministic_first.block) ==
        SerializeBlock(deterministic_second.block));

    const Transaction stale = Spend(
        funding_point(4), funding_values[4], 400, keypair);
    const Transaction chain_winner = Spend(
        funding_point(4), funding_values[4], 401, keypair);
    Q512_REQUIRE(mempool.Admit(
        stale, chain, chain_mutex) == MempoolAdmissionResult::Accepted);
    CoinbaseOnlyBlockTemplate winner_template = BuildTemplate(
        chain,
        owner,
        latest.header.timestamp + chain.Params().target_spacing);
    winner_template.block.transactions.front().outputs.front().value +=
        static_cast<Amount>(chain_winner.fee);
    winner_template.block.transactions.push_back(chain_winner);
    winner_template.block.header.merkle_root =
        ComputeMerkleRoot(winner_template.block.transactions);
    Mine(winner_template.block);
    Q512_REQUIRE(AcceptAndPersistBlock(
        db, chain, winner_template.block) ==
        BlockProcessingResult::Accepted);
    Q512_REQUIRE(mempool.Contains(TransactionId(stale)));

    const std::string stale_response = rpc.HandleRequest(template_request);
    Block stale_block;
    Q512_REQUIRE(DeserializeBlock(
        DecodeHex(JsonString(stale_response, "block")), stale_block));
    for (std::size_t i = 1; i < stale_block.transactions.size(); ++i) {
        Q512_REQUIRE(TransactionId(stale_block.transactions[i]) !=
            TransactionId(stale));
    }

    std::vector<TxId> large_ids;
    for (std::uint32_t index = 6; index < funding_values.size(); ++index) {
        const Transaction large = LargeSpend(
            funding_point(index),
            funding_values[index],
            1,
            keypair);
        Q512_REQUIRE(SerializeTransaction(large).size() < 256 * 1024);
        Q512_REQUIRE(mempool.Admit(
            large, chain, chain_mutex) ==
            MempoolAdmissionResult::Accepted);
        large_ids.push_back(TransactionId(large));
    }

    NextBlockSnapshot size_snapshot;
    std::vector<MempoolEntry> size_entries;
    {
        std::lock_guard<std::mutex> lock(chain_mutex);
        Q512_REQUIRE(chain.GetNextBlockSnapshot(size_snapshot));
        Q512_REQUIRE(mempool.GetTemplateSnapshot(chain, size_entries));
    }
    CoinbaseOnlyBlockTemplate size_template;
    Q512_REQUIRE(BuildMempoolAwareBlockTemplate(
        size_snapshot,
        owner,
        size_snapshot.minimum_timestamp,
        std::move(size_entries),
        size_template));
    Q512_REQUIRE(SerializeBlock(size_template.block).size() <=
        MAX_BLOCK_SIZE);
    std::size_t selected_large = 0;
    for (const MempoolEntry& entry : size_template.selected_transactions) {
        if (std::find(large_ids.begin(), large_ids.end(), entry.txid) !=
            large_ids.end()) {
            ++selected_large;
        }
    }
    Q512_REQUIRE(selected_large > 0);
    Q512_REQUIRE(selected_large < large_ids.size());

    db.Close();
    std::filesystem::remove_all(path);
}

void TestWaitForNewBlock()
{
    const std::string path = TemporaryPath("waitfornewblock");
    NodeDB db;
    ChainState chain(MainnetParams());
    Initialize(db, chain, path);
    std::mutex chain_mutex;
    P2PServer p2p(db, chain, chain_mutex,
        [&](const Block& block) {
            return AcceptAndPersistBlock(db, chain, block);
        });
    Mempool mempool;
    RPCServer rpc(db, chain, chain_mutex, p2p, mempool);

    const std::string info = rpc.HandleRequest("{\"method\":\"getblockchaininfo\"}");
    Q512_REQUIRE(info.find("\"bestblockhash\"") != std::string::npos);

    const std::string immediate = rpc.HandleRequest("{\"method\":\"waitfornewblock\"}");
    Q512_REQUIRE(immediate.find("\"bestblockhash\"") != std::string::npos);
    Q512_REQUIRE(immediate.find("\"height\"") != std::string::npos);

    const std::string bad = rpc.HandleRequest(
        "{\"method\":\"waitfornewblock\",\"tip\":\"zz\"}");
    Q512_REQUIRE(bad == "{\"error\":\"invalid-tip\"}");

    const std::string genesis_hex = Hex(Bytes(chain.Tip().begin(), chain.Tip().end()));
    const auto t0 = std::chrono::steady_clock::now();
    const std::string timed_out = rpc.HandleRequest(
        "{\"method\":\"waitfornewblock\",\"tip\":\"" + genesis_hex +
        "\",\"timeout\":250}");
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    Q512_REQUIRE(timed_out.find(genesis_hex) != std::string::npos);
    Q512_REQUIRE(elapsed_ms >= 200);
    Q512_REQUIRE(elapsed_ms < 2000);

    const std::string stale = rpc.HandleRequest(
        "{\"method\":\"waitfornewblock\",\"tip\":\"" +
        std::string(64, 'a') + "\",\"timeout\":5000}");
    Q512_REQUIRE(stale.find(genesis_hex) != std::string::npos);
    Q512_REQUIRE(stale.find("\"height\":0") != std::string::npos ||
        stale.find("\"height\": 0") != std::string::npos);

    std::string waited;
    std::thread waiter([&] {
        waited = rpc.HandleRequest(
            "{\"method\":\"waitfornewblock\",\"tip\":\"" + genesis_hex +
            "\",\"timeout\":4000}");
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    CoinbaseOnlyBlockTemplate block_template =
        BuildTemplate(chain, Commitment(0x61), CurrentTime());
    Mine(block_template.block);
    const std::string submit = rpc.HandleRequest(SubmitRequest(block_template.block));
    Q512_REQUIRE(submit.find("\"status\":\"accepted\"") != std::string::npos);
    waiter.join();

    const std::string new_hex = Hex(Bytes(chain.Tip().begin(), chain.Tip().end()));
    Q512_REQUIRE(new_hex != genesis_hex);
    Q512_REQUIRE(waited.find(new_hex) != std::string::npos);
    Q512_REQUIRE(waited.find("\"height\":1") != std::string::npos);

    db.Close();
    std::filesystem::remove_all(path);
}


} // namespace

int main()
{
    TestSnapshotAndTemplate();
    TestSnapshotUsesAsertNextWork();
    TestRpcTemplateAndMiningInfo();
    TestSubmissionAndStaleTemplate();
    TestPersistenceFailureRollback();
    TestSendRawTransaction();
    TestWaitForNewBlock();
    return 0;
}
