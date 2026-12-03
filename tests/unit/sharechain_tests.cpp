#include "test_require.hpp"

#include "chain/block.hpp"
#include "consensus/consensus.hpp"
#include "consensus/pow.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include "crypto/hash.hpp"
#include "pool/share_target.hpp"
#include "pool/sharechain.hpp"
#include "pool/sharechain_protocol.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace {
using namespace q512;
using namespace q512::pool;

Hash256 Tagged(std::uint64_t value)
{
    Bytes bytes;
    WriteU64(bytes, value);
    return Hash256Bytes(bytes);
}

Transaction Coinbase(
    std::uint64_t height, const Hash256& parent, const Hash256& base)
{
    Transaction transaction;
    transaction.version = TRANSACTION_VERSION;
    transaction.inputs.push_back(TxInput{});
    transaction.inputs.front().previous.index = 0xffffffffU;
    transaction.inputs.front().sequence = 0xffffffffU;
    const Hash256 owner = DeriveParentOwnershipCommitment(parent, base);
    transaction.outputs.push_back(
        TxOutput{1, Bytes(owner.begin(), owner.end())});
    transaction.fee = height;
    transaction.signature_algorithm = SignatureAlgorithm::ML_DSA_87;
    return transaction;
}

void MineShare(Share& share)
{
    for (std::uint64_t nonce = 0; nonce != std::numeric_limits<std::uint64_t>::max();
         ++nonce) {
        share.header.nonce = nonce;
        Hash256 hash{};
        Q512_REQUIRE(PowHash(share.header, hash));
        if (HashMeetsProofTarget(share.share_bits, hash)) return;
    }
    Q512_REQUIRE(false);
}

Share MakeShare(
    const Hash256& parent, std::uint64_t height, std::uint64_t tag,
    std::uint32_t network_bits = 0x207fffffU)
{
    Share share;
    share.previous_share = parent;
    share.block_height = height;
    share.base_ownership_commitment = Tagged(1000 + tag);
    share.coinbase = Coinbase(height, parent, share.base_ownership_commitment);
    share.header.version = BLOCK_VERSION;
    share.header.previous_block = Tagged(2000 + tag);
    share.header.timestamp = 1'800'000'000 + tag;
    share.header.bits = network_bits;
    share.header.merkle_root = TransactionAuthenticationHash(share.coinbase);
    Q512_REQUIRE(DeriveShareTargetBits(network_bits, share.share_bits));
    MineShare(share);
    Q512_REQUIRE(ValidateShare(share));
    return share;
}

void SelectInvalidNonce(Share& share)
{
    for (std::uint64_t nonce = 0; nonce != std::numeric_limits<std::uint64_t>::max();
         ++nonce) {
        share.header.nonce = nonce;
        Hash256 hash{};
        Q512_REQUIRE(PowHash(share.header, hash));
        if (!HashMeetsProofTarget(share.share_bits, hash)) return;
    }
    Q512_REQUIRE(false);
}

void TestCanonicalFormatAndCommitment()
{
    const Hash256 parent = Tagged(1);
    Share share = MakeShare(parent, 5, 10);
    const Bytes encoded = SerializeShare(share);
    Share decoded;
    Q512_REQUIRE(DeserializeShare(encoded, decoded));
    Q512_REQUIRE(SerializeShare(decoded) == encoded);
    Q512_REQUIRE(ShareHash(decoded) == ShareHash(share));

    Bytes raw_domainless = encoded;
    Q512_REQUIRE(ShareHash(share) != Hash256Bytes(raw_domainless));
    Q512_REQUIRE(ShareHash(share) != TransactionAuthenticationHash(share.coinbase));

    const Hash256 other_parent = Tagged(2);
    Share changed = MakeShare(other_parent, 5, 10);
    Q512_REQUIRE(share.coinbase.outputs.front().script !=
                   changed.coinbase.outputs.front().script);
    Q512_REQUIRE(share.header.merkle_root != changed.header.merkle_root);
    Q512_REQUIRE(SerializeBlockHeader(share.header) !=
                   SerializeBlockHeader(changed.header));
    Q512_REQUIRE(ShareHash(share) != ShareHash(changed));
}

void TestMerkleProofAndValidationFailures()
{
    Share share = MakeShare(Hash256{}, 1, 20);
    Transaction other;
    other.version = TRANSACTION_VERSION;
    other.outputs.push_back(TxOutput{2, Bytes(32, 0x55)});
    std::vector<Transaction> transactions{share.coinbase, other};
    Q512_REQUIRE(AssembleCoinbaseMerkleBranch(
        transactions, share.coinbase_merkle_branch));
    share.header.merkle_root = ComputeMerkleRoot(transactions);
    MineShare(share);
    Q512_REQUIRE(VerifyCoinbaseMerkleBranch(
        share.coinbase, share.coinbase_merkle_branch, share.header.merkle_root));
    Q512_REQUIRE(ValidateShare(share));

    Share bad_commitment = share;
    bad_commitment.coinbase.outputs.front().script[0] ^= 1;
    bad_commitment.header.merkle_root = Hash256Concat(
        TransactionAuthenticationHash(bad_commitment.coinbase),
        bad_commitment.coinbase_merkle_branch.front());
    MineShare(bad_commitment);
    Q512_REQUIRE(!ValidateShare(bad_commitment));

    Share bad_merkle = share;
    bad_merkle.coinbase_merkle_branch.front()[0] ^= 1;
    Q512_REQUIRE(!ValidateShare(bad_merkle));

    Share bad_target = share;
    bad_target.share_bits ^= 1;
    Q512_REQUIRE(!ValidateShare(bad_target));

    Share bad_pow = share;
    SelectInvalidNonce(bad_pow);
    Q512_REQUIRE(!ValidateShare(bad_pow));
}

void TestShareTargetPolicy()
{
    for (const std::uint32_t network_bits :
         {0x1d00ffffU, 0x1f00ffffU, 0x207fffffU}) {
        std::uint32_t first = 0, second = 0;
        Q512_REQUIRE(DeriveShareTargetBits(network_bits, first));
        Q512_REQUIRE(DeriveShareTargetBits(network_bits, second));
        Q512_REQUIRE(first == second);
        Hash256 network{}, share{};
        Q512_REQUIRE(CompactToTarget(network_bits, network));
        Q512_REQUIRE(CompactToTarget(first, share));
        Q512_REQUIRE(TargetToInteger(share) >= TargetToInteger(network));
    }
    std::uint32_t multiplied = 0;
    Q512_REQUIRE(DeriveShareTargetBits(0x1f7fffffU, multiplied));
    Q512_REQUIRE(multiplied == 0x207fffffU);
    Q512_REQUIRE(DeriveShareTargetBits(0x207fffffU, multiplied));
    Q512_REQUIRE(multiplied == 0x207fffffU);
    std::uint32_t invalid = 0;
    Q512_REQUIRE(!DeriveShareTargetBits(0, invalid));
}

void TestForksOrphansAndTieBreak()
{
    ShareChain chain;
    Share root = MakeShare(Hash256{}, 1, 30);
    const Hash256 root_hash = ShareHash(root);
    Share child = MakeShare(root_hash, 2, 31);
    const Hash256 child_hash = ShareHash(child);
    Q512_REQUIRE(chain.Add(child).result == ShareAddResult::Orphan);
    const ShareAddOutcome root_result = chain.Add(root);
    Q512_REQUIRE(root_result.result == ShareAddResult::Accepted);
    Q512_REQUIRE(chain.Contains(child_hash));
    Q512_REQUIRE(chain.OrphanCount() == 0);
    Q512_REQUIRE(chain.BestTip() == child_hash);
    Q512_REQUIRE(chain.Add(child).result == ShareAddResult::Duplicate);

    Share left = MakeShare(child_hash, 3, 32);
    Share right = MakeShare(child_hash, 3, 33);
    const Hash256 left_hash = ShareHash(left);
    const Hash256 right_hash = ShareHash(right);
    Q512_REQUIRE(chain.Add(left).result == ShareAddResult::Accepted);
    Q512_REQUIRE(chain.Add(right).result == ShareAddResult::Accepted);
    Q512_REQUIRE(chain.BestTip() == std::min(left_hash, right_hash));

    const Hash256 weaker_tip = chain.BestTip();
    Share extension = MakeShare(left_hash, 4, 34);
    const Hash256 extension_hash = ShareHash(extension);
    Q512_REQUIRE(chain.Add(extension).result == ShareAddResult::Accepted);
    Q512_REQUIRE(chain.BestTip() == extension_hash);
    Q512_REQUIRE(chain.BestTip() != weaker_tip);

    const std::vector<Hash256> locator = chain.Locator(32);
    Q512_REQUIRE(!locator.empty() && locator.front() == chain.BestTip());
    const std::vector<Share> after_root = chain.SharesAfterLocator({root_hash}, 8);
    Q512_REQUIRE(!after_root.empty());
    Q512_REQUIRE(after_root.front().previous_share == root_hash);
}

void TestBoundsAndPeerWire()
{
    ShareChain chain;
    for (std::size_t i = 0; i < MAX_SHARECHAIN_ORPHANS; ++i) {
        Share orphan = MakeShare(Tagged(10'000 + i), 2, 20'000 + i);
        Q512_REQUIRE(chain.Add(orphan).result == ShareAddResult::Orphan);
    }
    Share excess = MakeShare(Tagged(99'999), 2, 99'999);
    Q512_REQUIRE(chain.Add(excess).result == ShareAddResult::Capacity);
    Q512_REQUIRE(chain.OrphanCount() == MAX_SHARECHAIN_ORPHANS);

    Bytes oversized(MAX_SERIALIZED_SHARE_SIZE + 1);
    Share decoded;
    Q512_REQUIRE(!DeserializeShare(oversized, decoded));
    Bytes truncated = SerializeShare(MakeShare(Hash256{}, 1, 40));
    truncated.pop_back();
    Q512_REQUIRE(!DeserializeShare(truncated, decoded));
    Bytes trailing = SerializeShare(MakeShare(Hash256{}, 1, 41));
    trailing.push_back(0);
    Q512_REQUIRE(!DeserializeShare(trailing, decoded));

    peer::Message handshake;
    handshake.type = peer::MessageType::Handshake;
    handshake.identity = SharechainIdentity(Tagged(42));
    Bytes frame;
    Q512_REQUIRE(peer::SerializeFrame(handshake, frame));
    peer::Message recovered;
    Q512_REQUIRE(peer::DeserializeFrame(frame, recovered));
    Q512_REQUIRE(recovered.identity == handshake.identity);
    frame.push_back(0);
    Q512_REQUIRE(!peer::DeserializeFrame(frame, recovered));

    const Bytes noncanonical_locator{
        'Q', '5', 'S', '1', static_cast<Byte>(peer::MessageType::Locator),
        3, 0, 0, 0, 0xfd, 0, 0};
    Q512_REQUIRE(!peer::DeserializeFrame(noncanonical_locator, recovered));

    const Bytes oversized_batch_count{
        'Q', '5', 'S', '1', static_cast<Byte>(peer::MessageType::Batch),
        1, 0, 0, 0, static_cast<Byte>(peer::MAX_SHARES_PER_BATCH + 1)};
    Q512_REQUIRE(!peer::DeserializeFrame(oversized_batch_count, recovered));

    peer::Message batch;
    batch.type = peer::MessageType::Batch;
    batch.shares.resize(peer::MAX_SHARES_PER_BATCH + 1);
    Q512_REQUIRE(!peer::SerializeFrame(batch, frame));
}

} // namespace

int main()
{
    TestCanonicalFormatAndCommitment();
    TestMerkleProofAndValidationFailures();
    TestShareTargetPolicy();
    TestForksOrphansAndTieBreak();
    TestBoundsAndPeerWire();
    return 0;
}
