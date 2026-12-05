# Launch consensus and early-block fairness

This is the freeze-time guidance for QuantumX ASERT, genesis difficulty, and
propagation, followed by the frozen mainnet genesis that resulted from it.
The devtest chain stays intentionally easy so devtest and CI can mine.

The 120-second target and the 25-coin block reward are unchanged. Nothing
here is a mid-launch admin knob. Changing half-life, genesis bits, or the
subsidy after nodes are already running would fork the network.

## Frozen mainnet genesis

These values are final. They live in `LaunchMainnetParams()`
(`src/consensus/chain_params.cpp`). Any change is a different chain.

| Field | Value |
| --- | --- |
| Genesis block hash (SHA-256 of the serialized header) | `442d0e84e0796b395871a6030b0fdc1a1f154103fa381bfa9751894da8b38338` |
| Short hash (package names) | `442d0e8` |
| Timestamp | `1796400133` (2026-12-04 16:02:13 UTC, 2026-12-04 11:02:13 America/New_York) |
| Nonce | `8012189769` |
| Compact bits | `0x1e011e54` |
| PoW limit bits | `0x1f00ffff` |
| Merkle root | `7616bb1a1c46037d774fc7f05643a75ec16de1d1177fbc8c224a2700e092a772` |
| RandomX (QuantumX) proof-of-work hash | `f1883839c91a562f226e1d287d12f786c0a6e101d9e59bb9264fcac077000000` |
| Coinbase message | `nsa.gov 02/Dec/2026 NSA Advises Immediate Transition to Post-Quantum Cryptography to Protect National Security Systems` |
| Network magic / chain id | `0x5135314d` ("Q51M") / `0x51354d31` ("Q5M1") |
| Ports | P2P 51212, RPC 51213; addresses start `q51` |
| Seeds / DNS in code | none (`kMainnetSeeds` is empty) |
| Status | `FinalLaunch` |

Hash functions: the block hash and merkle tree are SHA-256 (unchanged,
see `docs/POST_QUANTUM_SECURITY.md`); proof of work is the QuantumX
RandomX hash under the mainnet key `Q512-RandomX-Mainnet-v1`.

Message and supply: the genesis coinbase has two zero-value outputs. The
first (script `0x51`) is the canonical unspendable burn. The second is a
data output, the byte `0x6a` followed by the ASCII headline above. Neither
can ever be spent (not 32-byte ownership commitments). There is no premine,
no developer reward and no warm-up: block 1 pays the full 25 coins, the
reward falls to four fifths every 262,800 blocks, and ends in a 1-coin tail.
The headline is NSA's press release of 2 December 2026, "NSA Advises
Immediate Transition to Post-Quantum Cryptography to Protect National
Security Systems" (nsa.gov).

### Difficulty math

Target block time 120 s, planned network hashrate 125 kH/s (middle of the
100 to 150 kH/s band above):

    expected hashes per block = 125,000 H/s x 120 s = 15,000,000
    target T = 2^256 / 15,000,000
    compact(T) = 0x1e011e54, i.e. T = 0x011e54 x 2^216
    work = 2^256 / (T + 1) = 15,000,158.6 hashes per block
    implied hashrate at 120 s = 125,001 H/s

Check against the planning anchors: 100 kH/s is 12,000,000 hashes
(`0x1e0165e9`), 150 kH/s is 18,000,000 (`0x1e00ee9b`); `0x1e011e54` sits
between them. The PoW limit `0x1f00ffff` is 65,537 hashes per block, so
genesis is 228.9x harder than the limit (the guardrail requires at least
128x). From genesis the chain can ease by 228x, about 7.8 ASERT half-lives
at one hour each, if hashrate collapses. The nonce was found by a
parallel search on a 16-thread desktop at about 3.7 kH/s, after 12,189,696
hashes in its range (expected 15,000,000; the nonce, 8,012,189,769, needs
more than 32 bits and the header nonce is a full 64-bit field). To verify
it, run the miner at that nonce; it prints the same merkle root, proof of
work hash and genesis hash:

    cmake --build <dir> --target q512-genesis-miner
    <dir>/q512-genesis-miner 1796400133 1 8012189769

(`contrib/genesis/mine_genesis.cpp`, prints nonce, merkle root and hash.)

### Devtest chain

Devtest builds (`-DQ512_ENABLE_PROVISIONAL_MAINNET=ON`) run a different
chain: the old trivial-target genesis (`4bdbaf25...c501`) with network magic
`0x51353132` and chain id `0x51354d4e`. A mainnet node refuses its
handshake (magic and chain id differ), its genesis and its blocks;
`consensus_freeze_blocker_tests` pins this.

## What goes wrong at a typical CPU launch (rationale)

RandomX is CPU-friendly. A Threadripper or EPYC box with 90+ threads often
measures about 30–60 kH/s. A laptop is closer to 2–10 kH/s. If genesis is
sized for a handful of laptops, or left at the trivial PoW limit
(`0x207fffff`, first-hash-wins), one or two big rigs that join at block 1
produce a burst of almost instant blocks and take most of the early coins
before ASERT can catch up.

The devtest development chain is a worked example: genesis is at the PoW
limit, and if ASERT is anchored to a months-old genesis timestamp the
scheduler thinks the chain is years behind, so difficulty never rises.
That combination is not acceptable for launch.

## Recommended freeze parameters

1. **Genesis difficulty sized for 100–150 kH/s at 120 seconds.**
   That is one to three 50 kH/s-class machines, or one such machine plus a
   small crowd of desktops.
   - 100 kH/s → about 12,000,000 hashes/block, compact bits `0x1e0165e9`
   - 150 kH/s → about 18,000,000 hashes/block, compact bits `0x1e00ee9b`
   Operators should recompute from a publicly committed hashrate sample
   shortly before freeze; these are the planning anchors, not a substitute
   for that measurement.

2. **ASERT half-life of 1 hour (3,600 seconds), permanent.**
   Anchor at the last bootstrap block (height 3) on each branch, using that
   block’s bits and timestamp, with the one-interval MTP lag applied so an
   on-schedule chain keeps the same target. Do not leave the anchor on a
   compiled genesis date that is months earlier than launch.

3. **Do not start at the trivial PoW limit.** A short half-life cannot
   save a first-hash-wins genesis: the first hundred blocks are still
   issued in seconds.

4. **Optional subsidy ramp at freeze only**, if you want extra insurance
   against a hashrate surprise. Example: 25% of the 25-coin reward for
   heights 1–360 (about 12 hours at target), 50% for 361–720, then the
   full 25 coins. This is a predetermined schedule, not a live switch.
   It is not required if genesis is sized as above. It does reduce early
   income for honest small miners too, so it is a tradeoff, not the
   primary control.

## Model: a 50 kH/s-class rig at block 1

These are deterministic ASERT walks (bootstrap of three blocks at genesis
bits, then the one-hour or comparison half-life). “Coins” use the full
25-coin reward and assume the listed hashrate is the whole network.

| Genesis | Network after block 1 | Half-life | Block 1 | First hour | vs 30-block ideal (750 coins) |
| --- | --- | --- | --- | --- | --- |
| Trivial (~2 H/s) | 50 kH/s | 4 hours | ~0 s | 1,468 blocks / 36,700 coins | 49× over-issuance |
| Trivial (~2 H/s) | 50 kH/s | 1 hour | ~0 s | 441 blocks / 11,025 coins | 15× over-issuance |
| Trivial (~2 H/s) | 50 kH/s | 20 min | ~0 s | 177 blocks / 4,425 coins | 6× over-issuance, still a stampede |
| 10 kH/s | 50 kH/s (5×) | 1 hour | 24 s | 79 blocks / 1,975 coins | 2.6× over-issuance |
| 10 kH/s | 3×50 kH/s (15×) | 1 hour | 8 s | 122 blocks / 3,050 coins | 4× over-issuance |
| **100 kH/s** | **3×50 kH/s (1.5×)** | **1 hour** | **80 s** | **40 blocks / 1,000 coins** | **250 extra coins, blocks already 80–100 s** |
| 100 kH/s | one 50 kH/s | 1 hour | 4 min | 16 blocks / 400 coins | under-issuance, then eases |
| 100 kH/s | 10 kH/s laptops only | 1 hour | 20 min | 3 blocks / 75 coins | slow start; ~63 blocks in 6 hours |
| 100 kH/s | 10 kH/s laptops only | 20 min | 20 min | 3 blocks / 75 coins | recovers faster (~119 blocks in 6 h) |
| 150 kH/s | 10 kH/s laptops only | 1 hour | 30 min | 2 blocks / 50 coins | slower empty-room start |

A 20-minute half-life chases a 5–15× shock faster, but it also eases a
too-hard genesis very quickly and is twitchier if hashrate flaps. A
four-hour half-life leaves a soft genesis in a stampede for hours. One
hour, with genesis already in the 100–150 kH/s band, keeps block times
sane when big CPUs show up and still eases a quiet launch within a few
hours.

## Tradeoffs and things not to do

- **Higher starting difficulty is the primary fairness control.** It
  does not change the 25-coin reward, does not require a later fork, and
  caps how many blocks a 50 kH/s rig can win in the first hour.
- **The cost** is a slower start if launch-day hashrate is only laptops:
  first blocks may take 10–30 minutes until ASERT eases. That is
  preferable to handing a single workstation tens of thousands of coins
  in an hour.
- **A freeze-time subsidy ramp** caps the *value* of a remaining
  stampede. It is fair only if it is in the released genesis rules
  everyone already has. Do not announce a mid-launch reward cut.
- **Do not** raise difficulty by operator decree, add late checkpoints,
  or change the half-life after launch. Those are the consensus hacks
  that split a launch.

Related protocol work that must ship with these parameters: most-work
reorg with a deterministic lower-hash tie-break (so equal-work races do
not partition the network), immediate tip relay, miner `waitfornewblock`
notifications, an orphan cache under rapid blocks, headers-first IBD,
and addr gossip with inbound/outbound limits so the seed plus LAN nodes
form a mesh.
