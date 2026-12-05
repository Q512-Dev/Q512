# Q512 network parameters

Mainnet genesis is frozen: see `docs/LAUNCH_CONSENSUS.md` for the hash,
timestamp, nonce, bits, merkle root and the difficulty derivation. Testnet
and regtest keep development genesis blocks, and devtest builds run a
separate development chain (below).

## Network identity

| | Mainnet | Testnet | Regtest | Devtest chain |
|---|---|---|---|---|
| Network magic | `0x5135314d` ("Q51M") | `0x51355432` ("Q5T2") | `0x51355232` ("Q5R2") | `0x51353132` ("Q512") |
| Chain ID (signed) | `0x51354d31` ("Q5M1") | `0x5135544e` ("Q5TN") | `0x51355247` ("Q5RG") | `0x51354d4e` ("Q5MN") |
| P2P port | 51212 | 52212 | 53212 | 51212 |
| RPC port | 51213 | 52213 | 53213 | 51213 |
| Bech32 HRP | `q5` (addresses start `q51…`) | `tq5` | `rq5` | `q5` |
| RandomX key | `Q512-RandomX-Mainnet-v1` | `Q512-RandomX-Testnet-v1` | `Q512-RandomX-Regtest-v1` | `Q512-RandomX-Mainnet-v1` |
| Genesis timestamp | 1796400133 | 1767225601 | 1767225602 | 1767225600 |
| Genesis nonce | 8012189769 | 26 | 8 | 26 |
| Genesis bits | `0x1e011e54` | `0x207fffff` | `0x207fffff` | `0x207fffff` |
| Genesis status | FinalLaunch | ProvisionalDevelopment | RegressionTest | ProvisionalDevelopment |

Genesis hashes:

- Mainnet: `442d0e84e0796b395871a6030b0fdc1a1f154103fa381bfa9751894da8b38338`
- Testnet: `afd8ec858ef92238272876136f58627d86f54215cc6da9122b60bfe400038aea`
- Regtest: `a260b7192c40149c4b4891d1424418ce0f9e027a579181031fb5f6a56451f0f2`
- Devtest chain: `4bdbaf2526f327df5aa66785e1ee537faf188a8ae3d0530500f740aac863c501`

A devtest build and a production build can never sync with each other: the
network magic, chain id and genesis all differ.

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
