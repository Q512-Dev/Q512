#include "test_require.hpp"

#include "consensus/consensus.hpp"
#include "core/serialize.hpp"
#include "core/types.hpp"
#include "crypto/hash.hpp"
#include "crypto/pq.hpp"

int main()
{
    Q512_REQUIRE(q512::CONSENSUS_VERSION == 1);
    Q512_REQUIRE(q512::BLOCK_VERSION == 1);
    Q512_REQUIRE(q512::TRANSACTION_VERSION == 1);

    Q512_REQUIRE(q512::TARGET_BLOCK_TIME_SECONDS == 120);
    Q512_REQUIRE(q512::MAX_BLOCK_SIZE == 2 * 1024 * 1024);
    Q512_REQUIRE(q512::MAX_ENCRYPTED_PAYLOAD_SIZE == 512);

    q512::Transaction tx;

    tx.version = 1;
    tx.fee = 100;

    q512::TxOutput output;
    output.value = 5000;
    output.script = {0x01, 0x02, 0x03};

    tx.outputs.push_back(output);

    const auto serialized =
        q512::SerializeTransaction(tx);

    Q512_REQUIRE(!serialized.empty());

    const auto hash =
        q512::Hash256Bytes(serialized);

    bool nonzero = false;

    for (const auto byte : hash) {
        if (byte != 0) {
            nonzero = true;
            break;
        }
    }

    Q512_REQUIRE(nonzero);

    const auto keypair =
        q512::GenerateKeyPair();

    Q512_REQUIRE(!keypair.public_key.empty());
    Q512_REQUIRE(!keypair.secret_key.empty());

    const q512::Bytes message{
        0x51,
        0x50,
        0x52,
        0x4f,
        0x4f,
        0x46
    };

    const auto signature =
        q512::Sign(
            message,
            keypair);

    Q512_REQUIRE(!signature.bytes.empty());

    Q512_REQUIRE(
        q512::Verify(
            message,
            signature,
            keypair.public_key)
    );

    q512::Bytes tampered =
        message;

    tampered[0] ^= 0xff;

    Q512_REQUIRE(
        !q512::Verify(
            tampered,
            signature,
            keypair.public_key)
    );

    auto wrong_keypair =
        q512::GenerateKeyPair();

    Q512_REQUIRE(!wrong_keypair.public_key.empty());

    Q512_REQUIRE(
        !q512::Verify(
            message,
            signature,
            wrong_keypair.public_key)
    );

    return 0;
}
