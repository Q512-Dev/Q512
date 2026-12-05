# Q512 Consensus Invariants

## Identity and serialization

- Consensus serialization is deterministic, integer-only, and little-endian for fixed-width integers.
- The version-1 mainnet genesis is **frozen** (`LaunchMainnetParams()`, see `docs/LAUNCH_CONSENSUS.md`). Its coinbase has a zero-value unspendable `0x51` output and a zero-value data output (`0x6a` followed by the dated headline). The devtest development chain keeps the earlier trivial genesis under its own magic and chain id; tests pin both.
- CompactSize uses exactly one minimal encoding: direct bytes through 252, `0xfd` plus little-endian `uint16` through 65,535, `0xfe` plus `uint32` through `UINT32_MAX`, and `0xff` plus `uint64` above that. Counts and byte vectors are bounded before allocation.
- Mainnet, Testnet, and Regtest have distinct network magic, chain identifiers, fixed genesis blocks, default ports, and address prefixes. Protocol-v2 peers must match both message magic and hello identity before synchronization.

## Blocks and chain selection

- A block must have the supported version, a recognized and active merge-mining format, valid RandomX proof of work, correct merkle root, canonical coinbase, bounded serialized size, expected branch-specific difficulty, and a known parent.
- Chain selection uses cumulative work. Side branches retain independent UTXO snapshots and may become active only through the normal chain-selection path.
- A new timestamp must be greater than the median of up to the previous 11 blocks on its own branch.
- The two-hour future-time limit is an admission policy evaluated with caller-supplied time. Historical reconstruction never consults wall-clock time; it still enforces MTP and every other consensus rule.
- Production targets 120 seconds per block. Heights 1–3 use the genesis anchor bits. Beginning at height 4, each branch derives difficulty from an ASERT calculation anchored at the last bootstrap block (height 3) on that branch — that block’s bits and timestamp, shifted back by one target interval so the three-sample MTP stays on schedule — using the median of the parent and its two predecessors. Replay, recovery, side-chain validation, and reorgs derive the same target.
- ASERT computes `error = observed_timestamp - (anchor_time + observed_height * 120)` and `target = anchor_target * 2^(error / 3,600)`, where `anchor_time` is the height-3 timestamp minus 120 seconds and `observed_height` is `parent_height - 3`. The exponent is floored to signed 16.16 fixed point. Its fractional power of two is the integer polynomial `65536 + ((195766423245049*f + 971821376*f^2 + 5127*f^3 + 2^47) >> 48)`, where `f` is the unsigned 16-bit fractional part. The integral shift is clamped to ±256 and the target to `[1, pow_limit]` before canonical compact encoding. No floating point or local time enters this calculation.

## Monetary safety and UTXOs

- `MAX_MONEY` bounds every individual output and every aggregate input, output, fee, subsidy-plus-fee, and coinbase calculation.
- Scheduled subsidy begins at 25 Q512, changes every 262,800 blocks by `floor(previous * 4 / 5)`, and is clamped permanently to a 1 Q512 tail. Consensus uses base-unit integer arithmetic only. Fees are added separately to the maximum coinbase reward.
- Genesis deliberately claims zero of its scheduled height-zero subsidy. Premine, founder allocation, and developer allocation are all zero. Tail emission means cumulative supply is not finitely capped.
- Amount arithmetic is checked before addition. Negative spendable outputs and signed/unsigned wraparound are invalid.
- Each UTXO records its originating height and whether it came from coinbase.
- A coinbase created at height `H` is spendable only in a block at height `H + 100` or later. There is no genesis maturity exception; the fixed genesis output is independently non-spendable because its fixed `{0x51}` script is not an ownership commitment.
- Transaction version 1 assigns the unsigned coinbase `fee` field to the exact block-height commitment. Coinbase uses signature algorithm identifier 1, empty public key and signature, and the canonical empty legacy note. Height zero therefore retains fee zero and the existing genesis bytes; coinbases at distinct non-genesis heights have distinct stable transaction IDs.
- Reorg and recovery rebuild UTXO metadata from blocks, so maturity is evaluated against the selected parent branch rather than global active-chain state.

## Authorization and encrypted notes

- ML-DSA-87 is the sole accepted signature algorithm. Identifier 2 is reserved for SLH-DSA-SHA2-192s but is inactive and unusable.
- A normal input must exist, appear only once in its transaction, be mature if coinbase, and commit to the spending transaction's ML-DSA public key.
- Declared fees must exactly equal checked inputs minus checked outputs.
- Note-bearing transactions use encrypted-note version 2 and ML-KEM-1024. The fixed genesis carries the canonical empty version-1 note encoding; note-bearing version 1 is invalid.
- Received network blocks enter through `AcceptAndPersistBlock` and `ChainState`; networking never writes a tip directly.
- A transaction ID is `SHA-256(canonical transaction serialization with the signature byte vector empty)`. Inputs, outputs, fee, encrypted-note fields, signature algorithm, and public signing key remain part of that identity. `TransactionAuthenticationHash` is SHA-256 of the complete signed serialization and is used for merkle leaves, so authorization bytes remain block-committed even when ML-DSA signing is randomized. The signing preimage is `Q512/tx-sign/v1\0 || chain_id || stable-identity serialization`.

## Formats and activation

- Block headers serialize an explicit merge-mining format byte before the 32-byte commitment. Native format 0 requires a zero commitment and forbids auxiliary data, preserving native/genesis serialization. Non-native format 1 conditionally serializes a versioned, 256 KiB-bounded auxiliary container holding parent chain/version identity, bounded parent header and proof bytes, a child pre-commitment, a bounded commitment branch and index, and bounded parent-PoW proof bytes. Unknown versions and oversize or non-minimal encodings fail closed; format 1 remains inactive in production.
- The non-circular binding is `SHA-256("Q512/merge-mining/child-precommitment/v1\0" || child header with its auxiliary commitment zeroed)`, carried into the auxiliary proof, followed by `SHA-256("Q512/merge-mining/v1\0" || canonical auxiliary proof)` in the child header. Parent-chain-specific inclusion and PoW semantics remain deliberately unimplemented, so even a test deployment cannot accept format 1 yet.
- Future consensus features are controlled only by static per-network deployments containing a feature identifier, minimum consensus version, activation height, and optional sunset height. State is derived from the candidate branch height; there is no wall-clock, RPC, GUI, remote-key, or administrator override.
- Addresses are canonical lowercase Bech32 and encode network in the HRP plus payload bytes `address-format || signing-key-type || commitment-hash || 32-byte-owner-commitment`. Version 1 means ML-DSA-87 ownership with SHA-256. Unknown fields fail closed.
- Transaction version 1 output scripts of exactly 32 bytes permanently mean `SHA-256(serialized ML-DSA-87 public key)`. A future ownership algorithm must introduce an explicit new output/script version; address metadata or a future hash deployment can never reinterpret an existing 32-byte UTXO.
- Transaction signatures bind the `Q512/tx-sign/v1\0` domain and the selected network's static chain identifier before the canonical transaction preimage. A signature valid on one Q512 network is invalid on another.

Structured rejection codes improve diagnostics but do not create alternate validation paths. Bool wrappers call the same detailed validators.

Current `data/`, `node1-data/`, and `node2-data/` directories are disposable development-chain state. Non-genesis data predating the height-committed coinbase, stable transaction ID, canonical CompactSize rules, or ASERT rules is not migrated and must not be treated as launch-compatible.
