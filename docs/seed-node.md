# Running a seed or public node (v1.0.2+)

A seed node only listens on TCP 51212. New nodes dial it, download the
chain and learn about other peers. Every node dials the built-in launch seed
by default, so its inbound capacity matters.

## Limits

| Setting | Flag | Default | Seed profile |
|---|---|---|---|
| `maxinbound=` | `--maxinbound=N` | 125 | 200 |
| `maxinboundperip=` | `--maxinboundperip=N` | 8 | 4 |

Command-line flags win over the file. Values from 1 to 1000 are accepted.
The startup line `P2P listening on 51212 (maxinbound=..., maxinboundperip=...)`
shows what is in effect. v1.0.0 and v1.0.1 had a fixed 48 inbound slots,
8 per IP and no eviction, so a full seed silently dropped every new node
(the client printed `connected to ...` over and over and stayed at height 0).

## When the inbound slots are full

The newcomer is admitted and one existing inbound peer is dropped. Never
dropped:

- the 4 longest-connected peers,
- the 4 peers that most recently gave this node a new block,
- anyone connected in the last 60 seconds,
- a peer that is behind and asked for blocks in the last 60 seconds (still
  syncing).

Among the rest, the node drops a link from the IP with the most connections
first, then a peer that is already synced, then the one that has gone longest
without asking for blocks, then the youngest. The dropped peer simply
reconnects (to this node or another), and since it is synced it loses
nothing. If every peer is protected, the newcomer is refused instead. A
connection from an IP that already has `maxinboundperip` links is always
refused.

The node logs these, at most one line per 30 seconds of each kind:

```
P2P inbound: slots full (200/200); evicted A.B.C.D:port (one of 3 connections from its IP) to admit E.F.G.H:port
P2P inbound: refused A.B.C.D:port: 4 connections from that IP already (maxinboundperip=4)
```

## Client side

A node prints `connected to IP:51212 (handshake done, peer height N)` only
after the handshake. If a peer accepts the TCP connection and closes it
before the handshake (as a full v1.0.1 seed does), the node prints
`P2P: IP:51212 dropped us before the handshake (it may be full); retrying in 10 s`
and backs off 10, 20, 40, then 60 seconds between tries, until a handshake
succeeds.

## Sizing (the launch seed)

The launch seed is a 1 vCPU / 512 MB droplet with 2 GB swap. The node's
resident set is about 225 MB, most of it the proof-of-work cache.
Measured on v1.0.2: 350 idle handshaken peers added about 3.6 MB resident (about
10 KB each) and one thread each. A node that is syncing from the seed
holds at most one block batch in flight (16 blocks, 2 MB worst case; a few
KB at today's block sizes). `maxinbound=200` keeps file descriptors far
below the default 1024 limit and leaves room for many nodes syncing at once.
On a larger machine 500 or more is fine. Raise `LimitNOFILE` in the systemd
unit above about 900.

`contrib/seed/q512-seed.conf` is the seed profile.

## Peer discovery (v1.0.3)

- **Address hygiene.** Addresses learned from `addr` messages are accepted
  only as public IP literals. Hostnames, loopback, private (RFC 1918),
  link-local, CGNAT (100.64/10), multicast, reserved ranges and port 0 are
  ignored. A peer may send at most one `addr` message per 10 seconds; extra
  ones are ignored and the peer stays connected.
- **Two address tables.** *Tried* holds addresses this node completed an
  outbound handshake with, plus configured peers and seeds. *New* holds dial
  candidates learned from gossip and is never passed on. Only *tried*
  addresses are advertised, at most 4 chosen at random per `addr` reply
  (after the handshake and on `getaddr`).
- **Fewer outbound links from gossip.** After the handshake a node asks the
  peer for addresses (`getaddr`, understood since v1.0.0). Outbound links to
  gossip-learned addresses stop at 4; configured `addnode` peers and the
  built-in seed are still dialled. A node does not dial an IP that already
  has an inbound link to it.
- **Probe-back (default on).** When an inbound peer completes the handshake,
  the node dials that peer's source IP on its own P2P port, exchanges
  `hello`, and if the chain id and genesis match, records the address as
  *tried*. Limits: at most one probe every 5 seconds in total, and each IP is
  probed at most once per 6 hours. Non-public source IPs are never probed.
  Turn it off with `--no-probeback` or `probeback=0`.
- **Privacy.** A node that answers a probe on 51212 can end up in the *tried*
  table and be advertised to other nodes, so its public IP becomes known to
  nodes that ask the seed for addresses. The explorer Network page already
  lists connected peers' public IPs. Nodes behind NAT are never advertised,
  because they do not answer the probe.

Do not add `probeback=` to a shipped `q512.conf`: v1.0.0 to v1.0.2 refuse to
start on an unknown config key, so a rollback would fail.
