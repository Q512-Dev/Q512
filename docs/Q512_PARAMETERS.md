# Q512 network parameters

These values define the Q512 networks. The genesis blocks are still
**provisional development** genesis blocks (trivial `0x207fffff` target); the
final mainnet launch genesis, timestamp, and difficulty are a later decision.

## Network identity

| | Mainnet | Testnet | Regtest |
|---|---|---|---|
| Network magic | `0x51353132` ("Q512") | `0x51355432` ("Q5T2") | `0x51355232` ("Q5R2") |
| Chain ID (signed) | `0x51354d4e` ("Q5MN") | `0x5135544e` ("Q5TN") | `0x51355247` ("Q5RG") |
| P2P port | 51212 | 52212 | 53212 |
| RPC port | 51213 | 52213 | 53213 |
| Bech32 HRP | `q5` (addresses start `q51…`) | `tq5` | `rq5` |
| RandomX key | `Q512-RandomX-Mainnet-v1` | `Q512-RandomX-Testnet-v1` | `Q512-RandomX-Regtest-v1` |
| Genesis timestamp | 1767225600 | 1767225601 | 1767225602 |
| Genesis nonce | 26 | 26 | 8 |
| Genesis status | ProvisionalDevelopment | ProvisionalDevelopment | RegressionTest |

Genesis hashes:

- Mainnet: `4bdbaf2526f327df5aa66785e1ee537faf188a8ae3d0530500f740aac863c501`
- Testnet: `afd8ec858ef92238272876136f58627d86f54215cc6da9122b60bfe400038aea`
- Regtest: `a260b7192c40149c4b4891d1424418ce0f9e027a579181031fb5f6a56451f0f2`

The provisional genesis nonces were chosen so each genesis header meets the
trivial development target under all three RandomX keys.

## Domain strings

| Purpose | Value |
|---|---|
| Transaction signing | `Q512/tx-sign/v1\0` followed by little-endian chain ID |
| Encrypted-note HKDF | `Q512 ML-KEM-1024 encrypted note v1` |
| Merge mining | `Q512/merge-mining/v1\0`, `Q512/merge-mining/child-precommitment/v1\0` |
| P2Q512 shares | `Q512-P2Q512-Share-v1`, `Q512-P2Q512-Parent-v1`, `Q512-P2Q512-Sharechain-v1` |
| P2Q512 Stratum | `q512-stratum/1` |
| Wallet key check | `Q512 wallet key check v1` |

## Cryptography and sizes

| Item | Size |
|---|---:|
| ML-DSA-87 public key / secret key / signature | 2,592 / 4,896 / 4,627 B |
| ML-KEM-1024 public key / secret key / ciphertext | 1,568 / 3,168 / 1,568 B |
| Encrypted cargo (plaintext = AES-GCM ciphertext) | 0–512 B per transaction |
| Encrypted-payload wire size, max cargo | 2,118 B |
| Encrypted-payload wire size, empty encrypted cargo | 1,604 B |
| Absent payload (empty version-1 encoding) | 5 B |
| Signed 1-input / 2-output transaction, no cargo | 7,367 B |
| Same transaction with 512 B cargo | 9,480 B |

Wallet fees are priced per serialized byte (Slow 1, Standard 2, Fast 4 base
units/byte), so cargo and larger keys are paid for automatically.

## Economics (unchanged, open for review)

- 120-second block target, 2 MiB maximum block, per-block ASERT difficulty
  (3,600 s / one-hour half-life after a three-block bootstrap; see docs/LAUNCH_CONSENSUS.md).
- 1 Q512 = 100,000,000 base units.
- Subsidy 25 Q512, multiplied by 4/5 (floor) every 262,800 blocks, with a
  permanent 1 Q512 tail from height 3,942,000.
- No premine: the genesis output is zero and unspendable.
- Coinbase maturity 100 blocks.
