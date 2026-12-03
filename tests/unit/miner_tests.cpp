#include "test_require.hpp"

#include "chain/block.hpp"
#include "consensus/chain_params.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "miner/miner.hpp"

#include <memory>

using namespace q512;

namespace {
std::string Hex(const Bytes& bytes) { static constexpr char d[] = "0123456789abcdef"; std::string out; for (Byte b : bytes) { out += d[b >> 4]; out += d[b & 15]; } return out; }
Bytes BytesOf(const Hash256& hash) { return Bytes(hash.begin(), hash.end()); }
std::string TemplateResponse(const Block& block) {
    return "{\"result\":{\"previousblockhash\":\"" + Hex(BytesOf(block.header.previous_block)) + "\",\"height\":1,\"bits\":" + std::to_string(block.header.bits) + ",\"curtime\":" + std::to_string(block.header.timestamp) + ",\"merkleroot\":\"" + Hex(BytesOf(block.header.merkle_root)) + "\",\"mergeminingformat\":0,\"mergeminingcommitment\":\"" + Hex(BytesOf(block.header.merge_mining_commitment)) + "\",\"nonce\":" + std::to_string(block.header.nonce) + ",\"header\":\"" + Hex(SerializeBlockHeader(block.header)) + "\",\"block\":\"" + Hex(SerializeBlock(block)) + "\"}}";
}
}

int main()
{
    q512::miner::Config config; bool help = false;
    char program[] = "miner", payout[] = "--payout-commitment=0000000000000000000000000000000000000000000000000000000000000001", threads[] = "--threads=2";
    char* valid[] = {program, payout, threads};
    Q512_REQUIRE(q512::miner::ParseConfig(3, valid, config, help));
    Q512_REQUIRE(config.threads == 2 && config.payout_commitment.size() == 32);
    char zero[] = "--threads=0"; char* invalid[] = {program, payout, zero};
    Q512_REQUIRE(!q512::miner::ParseConfig(3, invalid, config, help));

    Block block = BuildGenesisBlock(MainnetParams());
    q512::miner::Template parsed;
    const std::string response = TemplateResponse(block);
    Q512_REQUIRE(q512::miner::ParseTemplateResponse(response, parsed));
    Q512_REQUIRE(SerializeBlock(parsed.block) == SerializeBlock(block));
    std::string mismatch = response; const std::size_t nonce = mismatch.find("\"nonce\":"); mismatch.replace(nonce + 8, 1, "9");
    Q512_REQUIRE(!q512::miner::ParseTemplateResponse(mismatch, parsed));
    Q512_REQUIRE(q512::miner::WorkerNonce(0, 0, 3) == 0);
    Q512_REQUIRE(q512::miner::WorkerNonce(0, 2, 3) == 2);
    Q512_REQUIRE(q512::miner::ClassifySubmitResponse("{\"result\":{\"status\":\"accepted\"}}") == q512::miner::SubmitResult::Accepted);
    Q512_REQUIRE(q512::miner::ClassifySubmitResponse("{\"error\":\"consensus-invalid\"}") == q512::miner::SubmitResult::Rejected);

    q512::BlockHash tip{};
    std::uint64_t height = 0;
    Q512_REQUIRE(q512::miner::ParseChainTipResponse(
        "{\"result\":{\"height\":12,\"bestblockhash\":\"" + Hex(BytesOf(block.header.previous_block)) + "\"}}",
        tip, height));
    Q512_REQUIRE(height == 12 && tip == block.header.previous_block);
    Q512_REQUIRE(!q512::miner::ParseChainTipResponse("{\"error\":\"method-not-found\"}", tip, height));
    const std::string wait_req = q512::miner::BuildWaitForNewBlockRequest(block.header.previous_block, 1000);
    Q512_REQUIRE(wait_req.find("waitfornewblock") != std::string::npos);
    Q512_REQUIRE(wait_req.find("\"timeout\":1000") != std::string::npos);

    RandomXMiningContext context; Q512_REQUIRE(context.Initialize());
    std::unique_ptr<RandomXMiningWorker> first, second; Q512_REQUIRE(context.CreateWorker(first)); Q512_REQUIRE(context.CreateWorker(second));
    Hash256 first_hash{}, second_hash{}, verifier_hash{};
    Q512_REQUIRE(first->Hash(block.header, first_hash));
    Q512_REQUIRE(second->Hash(block.header, second_hash));
    Q512_REQUIRE(PowHash(block.header, verifier_hash));
    Q512_REQUIRE(first_hash == second_hash && first_hash == verifier_hash);
    return 0;
}
