# Block checkpoints (v1.0.3)

Q512 nodes ship with a small table of hardcoded checkpoints for the launch
mainnet: the block hash at every 500th height, plus one block a couple of
hundred blocks below the tip at the time of the release. The table lives in
`src/chain/checkpoints.cpp` (heights, hashes and block times, with a note on
where each came from).

## What a checkpoint does

A checkpoint never changes what a valid block is. It only lets a node refuse
history that does not pass through the pinned blocks:

* A block, or a header received from a peer, at a checkpoint height must have
  the checkpoint hash. A peer that sends a conflicting header is dropped, the
  same way as for any other invalid header.
* Once your chain has reached a checkpoint, no reorganisation may disconnect a
  block at or below it. A side branch that leaves your chain below the last
  checkpoint you have reached is refused, even as a stored side block.
* Before your chain reaches a checkpoint, reorganisations behave exactly as
  before.
* On startup the stored chain is checked against the table; a stored chain
  that contradicts a checkpoint is not loaded. (A stale side block in your
  database at a checkpoint height is harmless and does not block startup.)

There are no P2P message changes. v1.0.0 to v1.0.2 peers interoperate with a
v1.0.3 node unchanged. Devtest and other chains have no checkpoints.

## Optional faster first sync (off by default)

Verifying every ML-DSA signature is the slow part of the first sync after
RandomX. If you trust the checkpoints in the release you downloaded, you can
skip signature verification for blocks at or below the **last** checkpoint:

    q512d --checkpoint-skip-sigs

or in `q512.conf`:

    checkpointskipsigs=1

Default: **off**. With it on, a node still checks, for every block: RandomX
proof of work, difficulty, timestamps, merkle root, block size, coinbase and
reward, and every transaction's inputs, owners, amounts and fees against the
UTXO set. Only the per-transaction ML-DSA signature check is skipped, and only
at heights up to the last built-in checkpoint. Blocks above it are verified in
full, and a node without the flag verifies everything.

The trade-off is that you rely on the checkpoint table being the real chain.
A block at the last checkpoint height must match the pinned hash, so a fork
cannot reach that height, but while your chain is still below the last
checkpoint it can briefly follow a low-height fork whose signatures were not
checked; it leaves that fork as soon as it sees the real, heavier chain. If
that does not suit you, leave the option off.

Note: v1.0.0 to v1.0.2 refuse to start on a `q512.conf` key they do not know.
The shipped `q512.conf` does not contain `checkpointskipsigs`. If you add it
and later roll back to an older version, remove the line first.

## Sync progress

`ChainState::Checkpoints().Last()` exposes the height and block time of the last
checkpoint. A front end can use these for progress estimates (the checkpoint
rate of blocks per time is known from the table). Cumulative transaction counts
are not included in this release.
