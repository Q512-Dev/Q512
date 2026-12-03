# Q512 Pre-Freeze Economics and Activation Review

## Durability choice

Production retains a 120-second block target. The 60-second candidate would provide twice as many retarget observations in the same wall-clock period, but the current protocol relays full blocks, has no compact-block relay, and has not yet produced wide-area propagation measurements. At the 2 MiB consensus block limit, continuous full blocks represent about 2,880 MiB per peer-day at 60 seconds versus 1,440 MiB at 120 seconds. The longer target also gives more propagation margin against stale blocks and accidental short reorgs, and makes the 100-block coinbase maturity about 3 hours 20 minutes rather than 1 hour 40 minutes.

Difficulty adjusts every block with bootstrap-block-anchored ASERT after a three-block bootstrap. The 3,600-second (one-hour) half-life changes target by a factor of two for each hour of accumulated schedule error. Sized with a 100–150 kH/s genesis (docs/LAUNCH_CONSENSUS.md), this stays sane if a 50 kH/s-class CPU joins at block 1, and still eases a too-hard start within hours. A median of the parent and its two predecessors prevents one extreme timestamp from becoming the direct observation; under otherwise ideal timestamps, a single two-hour outlier has no immediate effect and leaves only a temporary 120-second schedule displacement while it crosses the three-sample window.

Deterministic expected-interval modeling with 120-second spacing, the three-block bootstrap, the median observation lag, and adequate target headroom gave these approximate times to come within 10% of the new equilibrium block rate: 2× gain 9.27 hours/380 blocks, 10× gain 12.65 hours/760 blocks, 2× loss 13.26 hours/294 blocks, 10× loss 25.81 hours/392 blocks, and 100× loss 39.43 hours/402 blocks. An adversarial alternating 2×/0.5× pattern converges to a 120-second average without boundary shocks (approximately 48/192-second alternating expected intervals at 0.8× baseline difficulty). A sustained coordinated timestamp offset can still bias an ASERT chain and is constrained, not eliminated, by branch MTP and the two-hour future-admission rule; that remains an operational consensus consideration.

RandomX work, cumulative-work chain selection, branch-specific median time past, and the two-hour future admission limit are unchanged. The block target is a scheduling and fork-rate tradeoff, not a claim that RandomX is quantum-proof.

## Subsidy

All amounts below are exact integer base units (`1 Q512 = 100,000,000` base units).

- Initial scheduled subsidy: 25 Q512.
- Epoch length: 262,800 blocks, nominally 365 days at 120 seconds.
- Epoch transition: `next = floor(previous * 4 / 5)`.
- Tail floor: 1 Q512 per block, permanent once reached.
- Fees: added separately to the maximum coinbase reward.
- Genesis claim: zero. There is no premine, founder allocation, or developer allocation.

The first tail epoch is epoch 15, beginning at height 3,942,000. Tail emission means theoretical cumulative issuance is unbounded over infinite time; `MAX_MONEY` remains an individual and aggregate transaction/reward arithmetic bound, not a finite supply cap.

The 25 Q512 starting subsidy and 1 Q512 tail remain simple deterministic development candidates. At the 120-second target, the first scheduled year is 6.57 million Q512, each annual epoch reduces the per-block amount by 20% until the tail, and the tail adds 262,800 Q512 per nominal year. The permanent tail avoids an eventual fee-only security cliff, but neither a unit-denominated subsidy nor a difficulty target can guarantee miner participation without market value, energy/hardware cost, fees, and observed hashrate. Those operational inputs must inform launch coordination; changing the simple schedule without them would create precision without evidence.

Theoretical scheduled issuance, including the unclaimed height-zero schedule entry, is:

| Nominal years | Base units | Q512 |
|---:|---:|---:|
| 1 | 657,000,000,000,000 | 6,570,000.00000000 |
| 5 | 2,208,571,200,000,000 | 22,085,712.00000000 |
| 10 | 2,932,275,810,816,000 | 29,322,758.10816000 |
| 20 | 3,300,819,336,403,200 | 33,008,193.36403200 |
| 50 | 4,089,219,336,403,200 | 40,892,193.36403200 |
| 100 | 5,403,219,336,403,200 | 54,032,193.36403200 |

Maximum spendable issuance is 25 Q512 lower at every nonzero checkpoint because canonical genesis claims zero.

## Launch genesis and initial difficulty

The pinned mainnet object in this tree is a **provisional development genesis** with the known trivial regtest-equivalent target. Normal mainnet startup refuses it unless the operator supplies the explicit development-only `--development-allow-provisional-mainnet` flag. Regtest intentionally retains the trivial target; testnet retains development-friendly provisional parameters. A final mainnet configuration must be marked `FinalLaunch` and must use both a genesis target and PoW limit distinct from the known trivial regtest value.

The final launch timestamp and initial target are deliberately not selected here. They are to be set near public launch using measured RandomX hashrate and launch coordination, then regenerated and mined through the canonical genesis builder and reviewed as new golden vectors. The launch target must be materially harder than the configured PoW limit so ASERT has enough downward-difficulty headroom for severe hashrate loss; starting at the limit would clip that recovery. The current hash is unchanged by the blocker repair and must not be advertised as an immutable launch genesis.

## Static activation

Each network owns a compile-time deployment table with a feature identifier, minimum consensus version, activation height, and optional sunset height. Evaluation produces unknown, inactive, or active state solely from static parameters and the candidate branch height. Production entries for merge-mining v1, SLH-DSA-SHA2-192s, and hash-suite v2 are recognized but have no activation height. There is no voting mechanism, wall-clock-only activation, remote key, developer override, RPC override, or GUI switch.

This is intentionally a pre-launch mechanism. Any future activation changes the static consensus parameters in a reviewed software release; historical objects retain the rules selected by their branch height and object format.
