#include "test_require.hpp"

#include <atomic>
#include <iostream>
#include <thread>
#include <vector>

#include "chain/block.hpp"
#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"
#include "node/header_cache.hpp"
#include "core/serialize.hpp"
#include "crypto/hash.hpp"

using namespace q512;

static BlockHash HeaderHash(const BlockHeader& header)
{
    return Hash256Bytes(SerializeBlockHeader(header));
}

static std::atomic<int> checks{0};

static bool CountingCheck(const BlockHeader& header)
{
    ++checks;
    return CheckProofOfWork(header);
}

static BlockHeader MakeHeader(std::uint64_t nonce)
{
    BlockHeader header = BuildGenesisBlock(MainnetParams()).header;
    header.nonce = nonce;
    return header;
}

int main()
{
    /* 1. A header is hashed once; repeats are cache hits. */
    {
        VerifiedHeaderCache cache;
        const BlockHeader good = BuildGenesisBlock(MainnetParams()).header;
        const BlockHash hash = HeaderHash(good);
        Q512_REQUIRE(CheckProofOfWork(good));
        checks = 0;
        Q512_REQUIRE(cache.Check(hash, good, &CountingCheck));
        Q512_REQUIRE(cache.Check(hash, good, &CountingCheck));
        Q512_REQUIRE(cache.Check(hash, good, &CountingCheck));
        Q512_REQUIRE(checks == 1);
        Q512_REQUIRE(cache.PowChecks() == 1);
        Q512_REQUIRE(cache.Contains(hash));

        /* Failures are never remembered. */
        BlockHeader bad = good;
        do { ++bad.nonce; } while (CheckProofOfWork(bad));
        const BlockHash bad_hash = HeaderHash(bad);
        Q512_REQUIRE(!cache.Check(bad_hash, bad, &CountingCheck));
        Q512_REQUIRE(!cache.Check(bad_hash, bad, &CountingCheck));
        Q512_REQUIRE(checks == 3);
        Q512_REQUIRE(!cache.Contains(bad_hash));
    }

    /* 2. Bounded FIFO. */
    {
        VerifiedHeaderCache cache(3);
        std::vector<BlockHash> hashes;
        for (std::uint64_t i = 1; i <= 5; ++i) {
            const BlockHeader header = MakeHeader(i);
            hashes.push_back(HeaderHash(header));
            cache.Remember(hashes.back());
        }
        Q512_REQUIRE(cache.Size() == 3);
        Q512_REQUIRE(!cache.Contains(hashes[0]) && !cache.Contains(hashes[1]));
        Q512_REQUIRE(cache.Contains(hashes[2]) && cache.Contains(hashes[4]));
    }

    /* 3. Concurrent peers presenting the same headers: each header hashed once. */
    {
        VerifiedHeaderCache cache;
        std::vector<BlockHeader> headers;
        for (std::uint64_t i = 1; i <= 20; ++i) headers.push_back(MakeHeader(i));
        /* Use a check that accepts everything so the test does not depend on
           mining; it counts how often the (expensive) check would run. */
        static auto accept_all = +[](const BlockHeader&) { ++checks; return true; };
        checks = 0;
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&]() {
                for (const auto& header : headers) {
                    Q512_REQUIRE(cache.Check(HeaderHash(header), header, accept_all));
                }
            });
        }
        for (auto& thread : threads) thread.join();
        Q512_REQUIRE(checks == 20);
        Q512_REQUIRE(cache.PowChecks() == 20);
    }

    std::cout << "header_cache_tests: ok\n";
    return 0;
}
