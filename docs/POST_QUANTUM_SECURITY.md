# Q512 Post-Quantum Security Design

Q512 is **post-quantum secure by design**. This is an architectural claim, not a claim of mathematical certainty, implementation perfection, or completed independent review.

## Security level

Q512 uses the highest NIST parameter sets, matching the CNSA 2.0 algorithm levels: ML-DSA-87 (FIPS 204, category 5) for signatures and ML-KEM-1024 (FIPS 203, category 5) for encrypted-note key establishment, both via liboqs. AES-256-GCM and SHA-256/HKDF-SHA256 complete the suite. (CNSA 2.0 lists SHA-384/512 for general hashing; Q512 consensus hashing remains SHA-256, see below.)

| Primitive | Public key | Secret key | Signature / ciphertext |
|---|---:|---:|---:|
| ML-DSA-87 | 2,592 B | 4,896 B | 4,627 B signature |
| ML-KEM-1024 | 1,568 B | 3,168 B | 1,568 B ciphertext, 32 B shared secret |

## Cryptographic roles

- Transaction authorization uses ML-DSA-87 only. Signature identifier 2 is structurally reserved for SLH-DSA-SHA2-192s, but no runtime implementation is present and consensus rejects it as inactive. Unknown identifiers are rejected.
- Encrypted-note key establishment uses ML-KEM-1024 only. Version-2 notes carry an explicit KEM identifier; unknown identifiers are rejected.
- Encrypted-note payloads use AES-256-GCM with a 96-bit nonce and 128-bit authentication tag.
- The ML-KEM shared secret is expanded with HKDF-SHA256 using the domain `Q512 ML-KEM-1024 encrypted note v1` and the KEM ciphertext as context.
- Spend ownership is the existing SHA-256 commitment to the serialized ML-DSA public key. Input validation requires the spending public key to reproduce the UTXO commitment before accepting its ML-DSA signature.

The source tree contains no runtime X25519, Curve25519, Ed25519, ECDSA, secp256k1, RSA, ECDH, or classical Diffie-Hellman dependency for ownership, spending, authorization, encrypted notes, or wallet keys. OpenSSL remains in use for SHA-256, HKDF, AES-GCM, cryptographic randomness, scrypt, constant-time comparison, and secure cleansing.

## Keys and wallet format

Software wallets store an ML-DSA-87 signing keypair and an independently generated ML-KEM-1024 note keypair in authenticated encrypted format version 2. Signing and KEM secret material is never reused. Ownership commitments derive only from the signing public key; note recipient metadata uses the separate KEM public key. Format version 1 is rejected; it is never interpreted as ML-KEM and there is no X25519 compatibility fallback. Wallet unlock validates the signing pair by sign/verify and the KEM pair by encapsulate/decapsulate followed by constant-time shared-secret comparison. The two key classes can therefore be rotated or migrated independently; Q512 does not currently implement deterministic HD derivation.

Passwords are processed with scrypt. Salt and AES-GCM nonces come from `RAND_bytes`; liboqs supplies ML-DSA and ML-KEM randomness. Shared secrets, derived AES keys, password-derived keys, plaintext private-key buffers, and in-memory wallet secret keys are cleansed where their lifetime ends.

## Domain separation and compatibility

Transaction signing uses the explicit `Q512/tx-sign/v1\0` domain followed by the selected chain identifier, preventing cross-network signature replay. Encrypted-note HKDF uses its own versioned `Q512 ML-KEM-1024 encrypted note v1` domain and binds the ML-KEM ciphertext as context. Merge-mining format 1 uses the separate `Q512/merge-mining/v1\0` domain.

Stable transaction IDs, full transaction-authentication hashes, merkle nodes, block hashes, and ownership commitments remain SHA-256 based. A stable transaction ID excludes only the randomized signature bytes; the full authentication hash used as a merkle leaf commits to the complete signed serialization. Ownership commitments intentionally retain `SHA-256(serialized ML-DSA public key)` for transaction version 1 and are distinguished in code by a dedicated function. Exactly 32 script bytes retain that meaning permanently. Addresses explicitly carry address-format, signing-key-type, and commitment-hash identifiers, but those off-chain fields cannot reinterpret an existing output. Transaction and block object versions plus the inactive `HashSuiteV2` deployment reserve a future migration boundary. A future hash or ownership change requires an explicit new format/version and static consensus activation; there is no runtime negotiation or reinterpretation of historical objects.

## Boundaries of the claim

RandomX is the proof-of-work function. Its presence does not itself establish post-quantum transaction confidentiality or authorization, and this document makes no claim that proof-of-work has an absolute quantum-security property. Network transport is not confidential or peer-authenticated. Side channels, dependency defects, compiler behavior, platform entropy, and operational key handling remain part of the threat model.

A defensible production claim requires independent cryptographic review, consensus review, implementation audit, reproducible-build analysis, dependency review (including liboqs/OpenSSL/RandomX), fuzzing, side-channel assessment, and long-running heterogeneous network testing.
