#include "test_require.hpp"
#include <string>
#include <vector>

#include "core/address.hpp"
#include "crypto/crypto_constants.hpp"
#include "crypto/hash.hpp"

static q512::Hash256 MakeCommitment()
{
    q512::Hash256 hash{};

    for (std::size_t i = 0; i < hash.size(); ++i) {
        hash[i] = static_cast<q512::Byte>(i);
    }

    return hash;
}

static q512::Bytes MakePublicKey()
{
    q512::Bytes key(
        q512::ML_DSA_87_PUBLIC_KEY_SIZE);

    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<q512::Byte>(0xa0 + i);
    }

    return key;
}

int main()
{
    const auto commitment = MakeCommitment();

    /*
     * Network prefixes.
     */
    const auto mainnet =
        q512::EncodeAddress(
            q512::Network::Mainnet,
            commitment);

    const auto testnet =
        q512::EncodeAddress(
            q512::Network::Testnet,
            commitment);

    const auto regtest =
        q512::EncodeAddress(
            q512::Network::Regtest,
            commitment);

    Q512_REQUIRE(mainnet.rfind("q51", 0) == 0);
    Q512_REQUIRE(testnet.rfind("tq51", 0) == 0);
    Q512_REQUIRE(regtest.rfind("rq51", 0) == 0);

    for (const char c : mainnet) {
        Q512_REQUIRE(c < 'A' || c > 'Z');
    }

    /*
     * Correct lengths:
     * HRP + separator + 56 data chars + 6 checksum chars.
     */
    Q512_REQUIRE(mainnet.size() == 2 + 1 + 56 + 6);
    Q512_REQUIRE(testnet.size() == 3 + 1 + 56 + 6);
    Q512_REQUIRE(regtest.size() == 3 + 1 + 56 + 6);

    Q512_REQUIRE(mainnet ==
        "q51qyqszqqpqgpsgpgxquyqjzstpsxsurcszyfpx9q4zct3sxg6rvwp68slkmrsp5");

    /*
     * Round-trip decode.
     */
    q512::Hash256 decoded{};

    Q512_REQUIRE(
        q512::DecodeAddress(
            mainnet,
            q512::Network::Mainnet,
            decoded));

    Q512_REQUIRE(decoded == commitment);

    q512::AddressPayload payload;
    Q512_REQUIRE(q512::DecodeAddress(
        mainnet,
        q512::Network::Mainnet,
        payload));
    Q512_REQUIRE(payload.format == q512::AddressFormat::V1);
    Q512_REQUIRE(payload.key_type == q512::AddressKeyType::ML_DSA_87);
    Q512_REQUIRE(payload.commitment_hash == q512::HashAlgorithm::SHA_256);
    Q512_REQUIRE(payload.owner_commitment == commitment);

    payload.format = static_cast<q512::AddressFormat>(99);
    Q512_REQUIRE(q512::EncodeAddress(
        q512::Network::Mainnet,
        payload).empty());

    payload = {};
    payload.key_type = static_cast<q512::AddressKeyType>(99);
    Q512_REQUIRE(q512::EncodeAddress(
        q512::Network::Mainnet,
        payload).empty());

    payload = {};
    payload.commitment_hash = static_cast<q512::HashAlgorithm>(99);
    Q512_REQUIRE(q512::EncodeAddress(
        q512::Network::Mainnet,
        payload).empty());

    Q512_REQUIRE(
        q512::DecodeAddress(
            testnet,
            q512::Network::Testnet,
            decoded));

    Q512_REQUIRE(decoded == commitment);

    Q512_REQUIRE(
        q512::DecodeAddress(
            regtest,
            q512::Network::Regtest,
            decoded));

    Q512_REQUIRE(decoded == commitment);

    /*
     * IsValidAddress().
     */
    Q512_REQUIRE(
        q512::IsValidAddress(
            mainnet,
            q512::Network::Mainnet));

    Q512_REQUIRE(
        q512::IsValidAddress(
            testnet,
            q512::Network::Testnet));

    Q512_REQUIRE(
        q512::IsValidAddress(
            regtest,
            q512::Network::Regtest));

    /*
     * Wrong-network addresses must never validate.
     */
    Q512_REQUIRE(
        !q512::IsValidAddress(
            mainnet,
            q512::Network::Testnet));

    Q512_REQUIRE(
        !q512::IsValidAddress(
            mainnet,
            q512::Network::Regtest));

    Q512_REQUIRE(
        !q512::IsValidAddress(
            testnet,
            q512::Network::Mainnet));

    Q512_REQUIRE(
        !q512::IsValidAddress(
            regtest,
            q512::Network::Mainnet));

    /*
     * Checksum corruption must fail.
     */
    auto corrupted = mainnet;

    corrupted.back() =
        corrupted.back() == 'q'
            ? 'p'
            : 'q';

    Q512_REQUIRE(
        !q512::IsValidAddress(
            corrupted,
            q512::Network::Mainnet));

    /*
     * Data corruption must fail.
     */
    corrupted = mainnet;

    corrupted[3] =
        corrupted[3] == 'q'
            ? 'p'
            : 'q';

    Q512_REQUIRE(
        !q512::IsValidAddress(
            corrupted,
            q512::Network::Mainnet));

    /*
     * Truncation must fail.
     */
    Q512_REQUIRE(
        !q512::IsValidAddress(
            mainnet.substr(
                0,
                mainnet.size() - 1),
            q512::Network::Mainnet));

    /*
     * Empty/malformed strings must fail.
     */
    Q512_REQUIRE(
        !q512::IsValidAddress(
            "",
            q512::Network::Mainnet));

    Q512_REQUIRE(
        !q512::IsValidAddress(
            "Q1",
            q512::Network::Mainnet));

    Q512_REQUIRE(
        !q512::IsValidAddress(
            "Q0abcdef",
            q512::Network::Mainnet));

    /*
     * Uppercase form is deliberately rejected.
     *
     * Q512 addresses are canonical lowercase Bech32 after
     * the network prefix.
     */
    auto uppercase = mainnet;

    for (char& c : uppercase) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }

    Q512_REQUIRE(
        !q512::IsValidAddress(
            uppercase,
            q512::Network::Mainnet));

    auto mixed_case = mainnet;
    mixed_case[0] = 'Q';

    Q512_REQUIRE(
        !q512::IsValidAddress(
            mixed_case,
            q512::Network::Mainnet));

    /*
     * Different commitments must produce different addresses.
     */
    auto other_commitment = commitment;
    other_commitment[0] ^= 0xff;

    const auto other =
        q512::EncodeAddress(
            q512::Network::Mainnet,
            other_commitment);

    Q512_REQUIRE(other != mainnet);

    /*
     * Public-key integration:
     * public key -> consensus owner commitment -> address.
     * The textual address remains outside transaction consensus data.
     */
    const auto public_key = MakePublicKey();
    const auto owner = q512::OwnerCommitment(public_key);

    const auto derived_mainnet =
        q512::AddressFromPublicKey(
            q512::Network::Mainnet,
            public_key);

    const auto derived_testnet =
        q512::AddressFromPublicKey(
            q512::Network::Testnet,
            public_key);

    const auto derived_regtest =
        q512::AddressFromPublicKey(
            q512::Network::Regtest,
            public_key);

    Q512_REQUIRE(
        derived_mainnet ==
        q512::EncodeAddress(
            q512::Network::Mainnet,
            owner));

    Q512_REQUIRE(
        derived_testnet ==
        q512::EncodeAddress(
            q512::Network::Testnet,
            owner));

    Q512_REQUIRE(
        derived_regtest ==
        q512::EncodeAddress(
            q512::Network::Regtest,
            owner));

    Q512_REQUIRE(
        q512::IsAddressForPublicKey(
            derived_mainnet,
            q512::Network::Mainnet,
            public_key));

    Q512_REQUIRE(
        q512::IsAddressForPublicKey(
            derived_testnet,
            q512::Network::Testnet,
            public_key));

    Q512_REQUIRE(
        q512::IsAddressForPublicKey(
            derived_regtest,
            q512::Network::Regtest,
            public_key));

    Q512_REQUIRE(
        !q512::IsAddressForPublicKey(
            derived_mainnet,
            q512::Network::Testnet,
            public_key));

    auto different_key = public_key;
    different_key[0] ^= 0xff;

    Q512_REQUIRE(
        !q512::IsAddressForPublicKey(
            derived_mainnet,
            q512::Network::Mainnet,
            different_key));

    Q512_REQUIRE(
        q512::AddressFromPublicKey(
            q512::Network::Mainnet,
            {})
        .empty());

    Q512_REQUIRE(
        !q512::IsAddressForPublicKey(
            derived_mainnet,
            q512::Network::Mainnet,
            {}));

    return 0;
}
