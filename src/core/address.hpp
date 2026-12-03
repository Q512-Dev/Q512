#pragma once

#include "core/types.hpp"

#include <string>

namespace q512 {

struct AddressPayload
{
    AddressFormat format{AddressFormat::V1};
    AddressKeyType key_type{AddressKeyType::ML_DSA_87};
    HashAlgorithm commitment_hash{HashAlgorithm::SHA_256};
    Hash256 owner_commitment{};
};

std::string EncodeAddress(
    Network network,
    const AddressPayload& payload);

std::string EncodeAddress(
    Network network,
    const Hash256& owner_commitment);

std::string AddressFromPublicKey(
    Network network,
    const Bytes& public_key);

bool DecodeAddress(
    const std::string& address,
    Network expected_network,
    AddressPayload& payload);

bool DecodeAddress(
    const std::string& address,
    Network expected_network,
    Hash256& owner_commitment);

bool IsValidAddress(
    const std::string& address,
    Network expected_network);

bool IsAddressForPublicKey(
    const std::string& address,
    Network expected_network,
    const Bytes& public_key);

} // namespace q512
