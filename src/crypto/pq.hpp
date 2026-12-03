#pragma once

#include "core/types.hpp"
#include "crypto/crypto_constants.hpp"

namespace q512 {

struct KeyPair {
    Bytes public_key;
    Bytes secret_key;
};

struct Signature {
    SignatureAlgorithm algorithm{
        SignatureAlgorithm::ML_DSA_87
    };

    Bytes bytes;
};

KeyPair GenerateKeyPair();

Signature Sign(
    const Bytes& message,
    const KeyPair& keypair
);

bool Verify(
    const Bytes& message,
    const Signature& signature,
    const Bytes& public_key
);

} // namespace q512
