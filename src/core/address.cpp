#include "core/address.hpp"

#include "consensus/algorithms.hpp"
#include "consensus/chain_params.hpp"
#include "crypto/crypto_constants.hpp"
#include "crypto/hash.hpp"

#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

namespace q512 {

namespace {

constexpr char BECH32_CHARSET[] =
    "qpzry9x8gf2tvdw0s3jn54khce6mua7l";

int CharsetValue(char c)
{
    const char* p = nullptr;

    for (std::size_t i = 0;
         BECH32_CHARSET[i] != '\0';
         ++i) {

        if (BECH32_CHARSET[i] == c) {
            p = &BECH32_CHARSET[i];
            break;
        }
    }

    if (p == nullptr) {
        return -1;
    }

    return static_cast<int>(
        p - BECH32_CHARSET);
}

std::string HRP(Network network)
{
    return std::string(
        AddressHrpForNetwork(network));
}

std::uint32_t Polymod(
    const std::vector<std::uint8_t>& values)
{
    constexpr std::uint32_t generators[] = {
        0x3b6a57b2,
        0x26508e6d,
        0x1ea119fa,
        0x3d4233dd,
        0x2a1462b3
    };

    std::uint32_t chk = 1;

    for (const auto value : values) {
        const std::uint8_t top =
            static_cast<std::uint8_t>(
                chk >> 25);

        chk =
            ((chk & 0x1ffffffU) << 5) ^
            value;

        for (int i = 0; i < 5; ++i) {
            if ((top >> i) & 1U) {
                chk ^= generators[i];
            }
        }
    }

    return chk;
}

std::vector<std::uint8_t> ExpandHRP(
    const std::string& hrp)
{
    std::vector<std::uint8_t> out;

    for (const unsigned char c : hrp) {
        out.push_back(
            static_cast<std::uint8_t>(c >> 5));
    }

    out.push_back(0);

    for (const unsigned char c : hrp) {
        out.push_back(
            static_cast<std::uint8_t>(c & 31));
    }

    return out;
}

std::vector<std::uint8_t> ConvertBits(
    const std::vector<std::uint8_t>& input,
    int from_bits,
    int to_bits,
    bool pad)
{
    std::uint32_t acc = 0;
    int bits = 0;

    const std::uint32_t maxv =
        (1U << to_bits) - 1U;

    std::vector<std::uint8_t> output;

    for (const auto value : input) {
        if ((value >> from_bits) != 0) {
            return {};
        }

        acc =
            (acc << from_bits) |
            value;

        bits += from_bits;

        while (bits >= to_bits) {
            bits -= to_bits;

            output.push_back(
                static_cast<std::uint8_t>(
                    (acc >> bits) & maxv));
        }
    }

    if (pad) {
        if (bits != 0) {
            output.push_back(
                static_cast<std::uint8_t>(
                    (acc << (to_bits - bits)) &
                    maxv));
        }
    } else {
        if (bits >= from_bits ||
            ((acc << (to_bits - bits)) &
             maxv) != 0) {
            return {};
        }
    }

    return output;
}

std::vector<std::uint8_t> Checksum(
    const std::string& hrp,
    const std::vector<std::uint8_t>& data)
{
    std::vector<std::uint8_t> values =
        ExpandHRP(hrp);

    values.insert(
        values.end(),
        data.begin(),
        data.end());

    values.insert(
        values.end(),
        6,
        0);

    const std::uint32_t mod =
        Polymod(values) ^ 1U;

    std::vector<std::uint8_t> checksum(6);

    for (int i = 0; i < 6; ++i) {
        checksum[i] =
            static_cast<std::uint8_t>(
                (mod >> (5 * (5 - i))) &
                31U);
    }

    return checksum;
}

} // namespace

std::string EncodeAddress(
    Network network,
    const AddressPayload& address_payload)
{
    const std::string hrp =
        HRP(network);

    if (hrp.empty()) {
        return {};
    }

    if (!IsKnownAddressFormat(address_payload.format) ||
        !IsKnownAddressKeyType(address_payload.key_type) ||
        !IsKnownHashAlgorithm(
            address_payload.commitment_hash)) {
        return {};
    }

    std::vector<std::uint8_t> payload;
    payload.reserve(35);
    payload.push_back(
        static_cast<std::uint8_t>(
            address_payload.format));
    payload.push_back(
        static_cast<std::uint8_t>(
            address_payload.key_type));
    payload.push_back(
        static_cast<std::uint8_t>(
            address_payload.commitment_hash));
    payload.insert(
        payload.end(),
        address_payload.owner_commitment.begin(),
        address_payload.owner_commitment.end());

    const auto data =
        ConvertBits(
            payload,
            8,
            5,
            true);

    if (data.empty()) {
        return {};
    }

    const auto checksum =
        Checksum(hrp, data);

    std::string result =
        hrp + "1";

    for (const auto value : data) {
        result +=
            BECH32_CHARSET[value];
    }

    for (const auto value : checksum) {
        result +=
            BECH32_CHARSET[value];
    }

    return result;
}

std::string EncodeAddress(
    Network network,
    const Hash256& owner_commitment)
{
    AddressPayload payload;
    payload.owner_commitment = owner_commitment;
    return EncodeAddress(network, payload);
}

std::string AddressFromPublicKey(
    Network network,
    const Bytes& public_key)
{
    if (public_key.size() !=
        ML_DSA_87_PUBLIC_KEY_SIZE) {
        return {};
    }

    return EncodeAddress(
        network,
        OwnerCommitment(public_key));
}

bool DecodeAddress(
    const std::string& address,
    Network expected_network,
    AddressPayload& payload)
{
    const std::string hrp =
        HRP(expected_network);

    if (hrp.empty() ||
        address.size() < hrp.size() + 1 + 6) {
        return false;
    }

    std::string lower =
        address;

    for (char& c : lower) {
        c = static_cast<char>(
            std::tolower(
                static_cast<unsigned char>(c)));
    }

    if (lower != address &&
        [&]() {
            std::string upper = address;

            for (char& c : upper) {
                c = static_cast<char>(
                    std::toupper(
                        static_cast<unsigned char>(c)));
            }

            return lower != upper;
        }()) {
        return false;
    }

    if (lower.rfind(hrp + "1", 0) != 0) {
        return false;
    }

    const std::size_t separator =
        lower.find_last_of('1');

    if (separator != hrp.size()) {
        return false;
    }

    std::vector<std::uint8_t> values;

    for (std::size_t i = separator + 1;
         i < lower.size();
         ++i) {

        const int value =
            CharsetValue(lower[i]);

        if (value < 0) {
            return false;
        }

        values.push_back(
            static_cast<std::uint8_t>(value));
    }

    if (values.size() < 6) {
        return false;
    }

    const std::uint32_t expected =
        Polymod(
            [&]() {
                std::vector<std::uint8_t> v =
                    ExpandHRP(hrp);

                v.insert(
                    v.end(),
                    values.begin(),
                    values.end());

                return v;
            }());

    if (expected != 1U) {
        return false;
    }

    values.resize(
        values.size() - 6);

    const auto decoded =
        ConvertBits(
            values,
            5,
            8,
            false);

    if (decoded.size() != 35) {
        return false;
    }

    AddressPayload parsed;
    parsed.format =
        static_cast<AddressFormat>(decoded[0]);
    parsed.key_type =
        static_cast<AddressKeyType>(decoded[1]);
    parsed.commitment_hash =
        static_cast<HashAlgorithm>(decoded[2]);

    std::copy(
        decoded.begin() + 3,
        decoded.end(),
        parsed.owner_commitment.begin());

    if (!IsKnownAddressFormat(parsed.format) ||
        !IsKnownAddressKeyType(parsed.key_type) ||
        !IsKnownHashAlgorithm(parsed.commitment_hash)) {
        return false;
    }

    payload = parsed;

    return true;
}

bool DecodeAddress(
    const std::string& address,
    Network expected_network,
    Hash256& owner_commitment)
{
    AddressPayload payload;

    if (!DecodeAddress(
            address,
            expected_network,
            payload)) {
        return false;
    }

    owner_commitment = payload.owner_commitment;
    return true;
}

bool IsValidAddress(
    const std::string& address,
    Network expected_network)
{
    Hash256 commitment{};

    return DecodeAddress(
        address,
        expected_network,
        commitment);
}

bool IsAddressForPublicKey(
    const std::string& address,
    Network expected_network,
    const Bytes& public_key)
{
    if (public_key.size() !=
        ML_DSA_87_PUBLIC_KEY_SIZE) {
        return false;
    }

    Hash256 decoded{};

    if (!DecodeAddress(
            address,
            expected_network,
            decoded)) {
        return false;
    }

    return decoded ==
        OwnerCommitment(public_key);
}

} // namespace q512
