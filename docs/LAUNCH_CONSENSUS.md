# Launch consensus and early-block fairness

This is the freeze-time guidance for QuantumX ASERT, genesis difficulty, and
propagation. Provisional development genesis stays intentionally easy so
devtest and CI can mine. The numbers below apply when genesis is frozen for
public launch.

The 120-second target and the 25-coin block reward are unchanged. Nothing
here is a mid-launch admin knob. Changing half-life, genesis bits, or the
subsidy after nodes are already running would fork the network.

## What goes wrong at a typical CPU launch

RandomX is CPU-friendly. A Threadripper or EPYC box with 90+ threads often
measures about 30–60 kH/s. A laptop is closer to 2–10 kH/s. If genesis is
sized for a handful of laptops, or left at the trivial PoW limit
(`0x207fffff`, first-hash-wins), one or two big rigs that join at block 1
produce a burst of almost instant blocks and take most of the early coins
before ASERT can catch up.

The current development chain is a worked example: genesis is at the PoW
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
