# Q512

**A post-quantum, CPU-mineable cryptocurrency**

The Q512 developers  
December 2026  
Version 1.0

This document describes the Q512 protocol as implemented in the public
source at commit `531e5c8` of [Q512-Dev/Q512](https://github.com/Q512-Dev/Q512).
It is a technical overview, not a security audit, and it makes no claims
about price or future adoption.

## 1. Abstract

Q512 is a cryptocurrency that authorizes spending with post-quantum
signatures, can carry a small post-quantum encrypted payload on a
transaction, and is mined on ordinary CPUs. Transactions are signed with
ML-DSA-87 (FIPS 204). Optional cargo is sealed with ML-KEM-1024 (FIPS 203)
and AES-256-GCM. Consensus uses QuantumX, a RandomX fork with a
Q512-specific key, so stock RandomX miners such as XMRig are incompatible.

Blocks are targeted every 120 seconds. Difficulty retargets every block
with ASERT (one-hour half-life), anchored after a three-block bootstrap on
the genesis compact bits `0x1e011e54`. The block reward is 25 Q512 from
height 1, reduced to four fifths — floored in base units — every 262,800
blocks, then a permanent 1 Q512 tail from height 3,942,000. Genesis claims
nothing. There is no premine, developer fund, or ICO. The chain was
launched on 4 December 2026.

## 2. Motivation

Most cryptocurrencies authorize spends with elliptic-curve signatures such
as ECDSA or Ed25519. Those schemes are expected to fall to a
cryptographically relevant quantum computer running Shor's algorithm.
Anyone who records today's chain can keep the public keys and try to forge
signatures later. Confidential data sent under classical public-key
encryption has the same exposure: it can be stored now and opened later.
This is often called harvest now, decrypt later.

Q512 does not use elliptic-curve signatures or classical key exchange for
spending or cargo. Transactions are authorized with ML-DSA-87. Optional
cargo is sealed with ML-KEM-1024 and AES-256-GCM. Those parameter sets are
NIST category 5 and match the algorithm levels in CNSA 2.0. That is an
alignment of algorithm choice, not a certification.

Block and transaction identifiers, merkle trees, and ownership commitments
still use SHA-256. CNSA 2.0 recommends SHA-384 or SHA-512 for general
hashing. A later hash suite is reserved in the protocol and is not active.

Proof of work is a separate question. QuantumX is not claimed to be
quantum-proof.

## 3. Design overview

Q512 is a UTXO chain. A spendable output holds a 32-byte ownership
commitment, not a raw public key. The full node, `q512d`, stores the chain
in LMDB. Peer connections use TCP port 51212. RPC listens on
`127.0.0.1:51213` by default. Software wallets keep an ML-DSA-87 spending
key and a separately generated ML-KEM-1024 cargo key. Solo mining is done
with `q512-miner` against a local node, or from the desktop wallet
`q512-gui`, which can start the node and miner itself.

One Q512 is 100,000,000 base units. The maximum block size is 2 MiB.
Timestamps use an 11-block median-time-past window, and a block may not be
more than two hours ahead of the node's local time.

The source, release binaries, and this description are public:

- Source and releases: [https://github.com/Q512-Dev/Q512](https://github.com/Q512-Dev/Q512)
- Site: [https://q512.dev](https://q512.dev)
- Block explorer: [https://explorer.q512.dev](https://explorer.q512.dev)

## 4. Consensus and proof of work

### 4.1 QuantumX (fork)

QuantumX is a RandomX-based proof of work. The node and miner run RandomX
with a Q512-specific initialization key. On mainnet that key is
`Q512-RandomX-Mainnet-v1`.

A valid proof is a QuantumX hash of the serialized block header that meets
the compact target in the header's bits field. The block's identity hash —
used for the genesis hash, previous-block pointers, and merkle nodes — is
SHA-256 of the serialized header, not the proof-of-work hash.

Because the RandomX cache is initialized with this key, XMRig and other
stock RandomX miners, which use a different key, will not produce valid
Q512 proofs.

Fast (full-memory) mining uses the usual RandomX 2,080 MiB dataset plus a
256 MiB cache. A light mode uses the cache only and is slower. Either mode
produces the same kind of proof.

### 4.2 Difficulty: ASERT

Difficulty is recalculated for every block after a three-block bootstrap.
Heights 1 through 3 keep the genesis bits. From height 4, ASERT is anchored
to the last bootstrap block on that branch (height 3): that block's bits
and timestamp, with the timestamp shifted back by one 120-second interval
so an on-schedule chain holds a constant target. The observation time is
the median of the parent and its two predecessors.

The half-life is 3,600 seconds (one hour). Roughly, each hour the chain
runs ahead of or behind the 120-second schedule, the target changes by a
factor of two, clipped at the proof-of-work limit `0x1f00ffff`.

Genesis compact bits are `0x1e011e54`, about 15,000,000 expected hashes per
block, or about 125 kH/s at the 120-second target.

The implementation is absolute-schedule ASERT in the aserti3 style, with
floor division of the exponent and a cubic approximation of the
exponential.

### 4.3 Genesis

The mainnet genesis hash, which is SHA-256 of the serialized header, is:

`442d0e84e0796b395871a6030b0fdc1a1f154103fa381bfa9751894da8b38338`

**Table 1. Mainnet genesis header.**

| Field | Value |
|---|---|
| Timestamp | 1796400133 (4 December 2026, 16:02:13 UTC) |
| Nonce | 8012189769 (64-bit) |
| Bits | `0x1e011e54` |
| Network magic / chain id | `0x5135314d` / `0x51354d31` |

The genesis coinbase has two zero-value outputs: an unspendable burn and a
data output with a dated headline. Nothing is issued at height 0.

## 5. Emission

The scheduled subsidy at height 0 is 25 Q512, but genesis leaves that
amount unclaimed. Block 1 pays the full 25 Q512. Every 262,800 blocks —
exactly 365 days at the 120-second target — the reward becomes
`floor(previous × 4/5)` in base units. Once that calculation would fall
below 1 Q512, the reward stays at 1 Q512 per block. The first tail block
is height 3,942,000, the start of epoch 15, about 15 years after genesis
at the target rate.

Coinbase outputs mature after 100 blocks, about 3 hours and 20 minutes at
the target rate. Transaction fees collected in a block are paid in
addition to the subsidy.

There is no hard cap on total supply. The permanent tail keeps a block
reward in place rather than moving to a fee-only regime. The constant
`MAX_MONEY` (21 million Q512) is an overflow bound on individual amounts
and arithmetic, not a supply ceiling. Five years of issuance already
exceed that figure.

The figures below are coins actually issued. They exclude the unclaimed
25 Q512 at height 0. The node's `CumulativeBlockSubsidy` helper includes
that unclaimed schedule entry, so its totals are 25 Q512 higher.

**Table 2. Block reward by epoch.** Epoch 0 includes height 0, which claims
nothing. From epoch 15 the reward is permanent.

| Epoch | First height | Block reward (Q512) |
| ---: | ---: | ---: |
| 0 | 0 | 25 |
| 1 | 262,800 | 20 |
| 2 | 525,600 | 16 |
| 3 | 788,400 | 12.8 |
| 4 | 1,051,200 | 10.24 |
| 5 | 1,314,000 | 8.192 |
| 6 | 1,576,800 | 6.5536 |
| 7 | 1,839,600 | 5.24288 |
| 8 | 2,102,400 | 4.194304 |
| 9 | 2,365,200 | 3.35544320 |
| 10 | 2,628,000 | 2.68435456 |
| 11 | 2,890,800 | 2.14748364 |
| 12 | 3,153,600 | 1.71798691 |
| 13 | 3,416,400 | 1.37438952 |
| 14 | 3,679,200 | 1.09951161 |
| 15+ | 3,942,000 | 1 |

**Table 3. Cumulative coins issued at the target rate,** excluding the unclaimed genesis subsidy. Amounts are exact.

| After nominal years | Height | Issued (Q512) |
| ---: | ---: | ---: |
| 1 | 262,799 | 6,569,975 |
| 5 | 1,313,999 | 22,085,687 |
| 10 | 2,627,999 | 29,322,733.10816 |
| 15 | 3,941,999 | 31,694,168.364032 |
| 20 | 5,255,999 | 33,008,168.364032 |
| 50 | 13,139,999 | 40,892,168.364032 |

From the tail onward, issuance adds 262,800 Q512 per nominal year.

## 6. Transactions and addresses

Mainnet addresses are Bech32 with human-readable part `q5`, so they start
with `q51`. The encoded payload is three version bytes — address format 1,
key type ML-DSA-87 (1), and commitment hash SHA-256 (1) — followed by a
32-byte ownership commitment:

```
SHA-256(ML-DSA-87 public key)
```

Spending an output requires presenting that public key, so the commitment
matches, and an ML-DSA-87 signature over the transaction. The signature is
domain-separated as `Q512/tx-sign/v1` followed by the chain identifier, so
a mainnet signature is not valid on another network.

ML-DSA-87 keys and signatures are large compared with elliptic-curve
schemes. That is the main size tradeoff of the chosen parameter set:

**Table 4. Key, signature, and typical transaction sizes.**

| Item | Size (bytes) |
|---|---:|
| ML-DSA-87 public key / secret key / signature | 2,592 / 4,896 / 4,627 |
| ML-KEM-1024 public key / secret key / ciphertext | 1,568 / 3,168 / 1,568 |
| Signed 1-input, 2-output transaction, no cargo | 7,367 |
| Same transaction with 512 bytes of cargo | 9,480 |

A 2 MiB block can hold on the order of 280 simple spends.

Fees are paid per serialized byte, so the larger keys, signatures, and
optional cargo are paid for automatically. The desktop and command-line
wallets use 1, 2, or 4 base units per byte for Slow, Standard, and Fast.
A standard simple spend costs 14,734 base units (0.00014734 Q512).
Consensus itself has no minimum fee: it only requires that the declared
fee equals the difference between inputs and outputs. Miners may include
zero-fee transactions.

## 7. Encrypted cargo

Each non-coinbase transaction may carry one optional encrypted payload.
Consensus treats the ciphertext as opaque and does not interpret the
plaintext. Coinbase transactions cannot carry cargo.

The payload is sealed to the recipient's ML-KEM-1024 public key. The
shared secret is expanded with HKDF-SHA256 using the domain
`Q512 ML-KEM-1024 encrypted note v1`, with the KEM ciphertext bound as
context, and the plaintext is encrypted with AES-256-GCM (96-bit nonce,
128-bit tag). There is no plaintext cargo mode.

The plaintext is limited to 512 bytes. AES-GCM ciphertext is the same
length, so the on-chain ciphertext field is also capped at 512 bytes. An
absent payload costs 5 bytes on the wire. A sealed payload with empty
plaintext costs 1,604 bytes. At the 512-byte cap the payload costs 2,118
bytes. Per-byte fees apply to that size.

Cargo is for a small item: a key, a seed phrase, a short note, or a
pointer or hash to something kept elsewhere. It is not a general-purpose
storage locker. The 512-byte cap and per-byte fees are there to keep the
chain lean.

One intended use is delivering a seed or key over a public chain with
post-quantum encryption, without a USB stick, email attachment, or
courier. Handing over a key this way does not transfer exclusive
ownership. Anyone who already knows the key can still use it, and the
sender still knows it after the transaction confirms. The receiver should
move funds or rotate the key if exclusivity matters. It fits cases where
that trust is already accepted: moving your own keys between machines, an
inheritance or estate handoff, or giving a seed to someone you already
trust.

### 7.1 A port in the storm

While the rest of the world migrates its cryptography to post-quantum
algorithms, cargo is meant to be a quiet, secure place for a short message
or a small transfer — a key, a seed, a note, or a pointer to a larger
file. In that narrow sense it is a port in the storm.

The contents are encrypted, but the transaction is not private. Sender and
recipient addresses, the time the transaction is mined, and the size of
the payload are public on the chain, and a confirmed transaction is
permanent. Anyone can see that a cargo payment happened. Only the
recipient's ML-KEM-1024 secret key can open the 512-byte plaintext.

## 8. Fair launch

Q512 was a ninja launch on 4 December 2026 at about 9:50 PM Eastern Time
(5 December 2026, 02:50 UTC). The genesis header timestamp is 4 December
2026, 16:02:13 UTC, earlier the same day.

- No premine. Genesis issues nothing.
- No developer fund, allocation, or ICO.
- No reward warm-up: block 1 pays the full 25 Q512.
- The developers mine on the same terms as everyone else.
- Source code and release binaries were public from block 0.
- The software contains no hard-coded seed nodes or DNS seeds. Operators
  add peers themselves.

The project is meant to be community-run. Pools, exchanges, translations,
and other infrastructure are welcome from anyone. The developers aim to
keep operating costs low so the chain can keep running without a treasury.

## 9. Limitations and future work

This paper describes the software as written. It is not a security audit,
and no independent audit is claimed.

- Transaction size is large compared with elliptic-curve coins. A more
  compact spending format would need a new, explicitly activated
  transaction version.
- Pool mining is not a production feature of the v1.0.0 release. Companion
  pool code exists in the tree, but payouts are disabled. Operators who
  want a pool will have to build or finish one.
- There is no light or SPV wallet yet. Users run a full node. The desktop
  wallet can start one.
- Network transport is neither encrypted nor peer-authenticated.
- QuantumX, like other proof-of-work functions, is not claimed to be
  quantum-secure.
- Consensus hashing remains SHA-256. A reserved HashSuiteV2 deployment has
  no activation height.
- Supply is not capped, because of the permanent tail.
- Encrypted cargo is limited to 512 bytes of plaintext, leaves the
  surrounding transaction public, and does not grant exclusive control of
  any key it may carry.

Work the community may want next includes production pools, light wallets,
and, if needed, a carefully specified path to larger or more compact
transactions. None of that is promised on a schedule.

## 10. References

1. National Institute of Standards and Technology. *FIPS 203: Module-Lattice-Based Key-Encapsulation Mechanism Standard.* August 2024. [https://csrc.nist.gov/pubs/fips/203/final](https://csrc.nist.gov/pubs/fips/203/final)
2. National Institute of Standards and Technology. *FIPS 204: Module-Lattice-Based Digital Signature Standard.* August 2024. [https://csrc.nist.gov/pubs/fips/204/final](https://csrc.nist.gov/pubs/fips/204/final)
3. National Security Agency. *The Commercial National Security Algorithm Suite 2.0 and Quantum Computing FAQ.* September 2022. [CNSA 2.0 FAQ (PDF)](https://media.defense.gov/2022/Sep/07/2003071836/-1/-1/0/CSI_CNSA_2.0_FAQ_.PDF)
4. tevador. *RandomX.* [https://github.com/tevador/RandomX](https://github.com/tevador/RandomX)
5. Lundeberg, M. *Absolutely Scheduled Exponentially Rising Targets (ASERT)*; aserti3-2d as used in Bitcoin Cash, 2020. [https://reference.cash/protocol/forks/2020-11-15-asert](https://reference.cash/protocol/forks/2020-11-15-asert)
6. Q512 developers. *Q512 source and parameters,* commit `531e5c8`. [https://github.com/Q512-Dev/Q512](https://github.com/Q512-Dev/Q512)

The software is released under the MIT License. Copyright (c) 2026 Q512
Developers.
