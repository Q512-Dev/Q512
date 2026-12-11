# Running a seed or public node

A seed node only listens on TCP 51212. New nodes dial it, download the
chain and learn about other peers. Every node dials the built-in launch seed
by default, so a seed's inbound capacity matters, and every extra seed makes
the network less dependent on one machine.

## Set up a seed on a Linux VPS

### What you need

- A small Linux VPS (x86_64) that stays on, or any always-on Linux x86_64
  box with a public IP. The launch seed is a 1 vCPU / 512 MB droplet with
  2 GB swap (see [Sizing](#sizing-the-launch-seed)); 1 vCPU and 1-2 GB RAM
  is comfortable.
- Root or `sudo` access, and a firewall you control (the provider's
  firewall, `ufw` or `firewall-cmd`).
- `curl` and `tar`.

The release binary is statically linked, so no extra libraries are needed.
A seed does not need a wallet and does not mine. It only stores and relays
the chain and peer addresses, so never put a wallet file on a seed.

### 1. Download and verify the release

Download the Linux archive and `SHA256SUMS.txt` from the
[latest release](https://github.com/Q512-Dev/Q512/releases/latest). For
v1.0.4 the archive is `q512-linux64-694af82.tar.gz`; use the file name of
the release you download. Do not use a `-devtest` archive: it runs a
separate test chain.

```sh
sha256sum -c --ignore-missing SHA256SUMS.txt
tar xzf q512-linux64-694af82.tar.gz
./q512-linux64-694af82/q512d --version     # prints the version, commit and chain=mainnet
```

The checksum line must end in `OK`. Stop if it does not.

### 2. Dedicated user and folders

```sh
sudo useradd --system --home-dir /var/lib/q512 --shell /usr/sbin/nologin q512
sudo install -d -o q512 -g q512 -m 750 /var/lib/q512
sudo install -d -m 755 /opt/q512 /etc/q512
sudo install -m 755 -o root -g root q512-linux64-694af82/q512d /opt/q512/q512d
```

The `q512` user owns only the data folder. The binary and the config are
owned by root, so the node cannot rewrite its own program or settings.

### 3. Minimal q512.conf

Save this as `/etc/q512/q512.conf`. It is the seed profile from
[`contrib/seed/q512-seed.conf`](../contrib/seed/q512-seed.conf):

```ini
datadir=/var/lib/q512
port=51212
rpcport=51213

# Dials the built-in launch seed to sync, then serves inbound peers.
maxinbound=200
maxinboundperip=4
```

```sh
sudo chown root:q512 /etc/q512/q512.conf
sudo chmod 640 /etc/q512/q512.conf
```

`datadir=` is only used when the file is loaded with `--conf=`, as the
systemd unit below does. Do not add keys that older versions do not know
(for example `probeback=`): a rollback to an older release would then
refuse to start.

### 4. systemd unit

Save this as `/etc/systemd/system/q512d.service`:

```ini
[Unit]
Description=Q512 seed node
After=network-online.target
Wants=network-online.target

[Service]
User=q512
Group=q512
ExecStart=/opt/q512/q512d --conf=/etc/q512/q512.conf
Restart=on-failure
RestartSec=10
LimitNOFILE=4096

# Hardening
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=true
PrivateTmp=true
ReadWritePaths=/var/lib/q512

[Install]
WantedBy=multi-user.target
```

```sh
sudo systemctl daemon-reload
sudo systemctl enable --now q512d
sudo systemctl status q512d --no-pager
sudo journalctl -u q512d -n 30 --no-pager
```

The log should show `P2P listening on 51212 (maxinbound=200, maxinboundperip=4)`
and `RPC listening on 51213`. `systemctl stop q512d` stops the node.

### 5. Firewall: open the P2P port only

Open TCP 51212 for inbound peers. Never open 51213: RPC listens on
127.0.0.1 only and has no authentication, so it must never be reachable
from outside. Keep any provider firewall (cloud firewall) in line with
this too.

```sh
sudo ufw allow 22/tcp            # SSH, if ufw is not enabled yet
sudo ufw allow 51212/tcp
sudo ufw enable
```

or with firewalld:

```sh
sudo firewall-cmd --add-port=51212/tcp --permanent && sudo firewall-cmd --reload
```

Check what is listening:

```sh
sudo ss -ltnp | grep -E '51212|51213'
```

51212 should listen on `0.0.0.0` (and `::` or `*` if IPv6 is on); 51213
must show `127.0.0.1` only.

### 6. Check sync and peers

RPC takes one JSON object per request. From the VPS:

```sh
curl -s -d '{"method":"getblockchaininfo"}' http://127.0.0.1:51213/
curl -s -d '{"method":"getpeerinfo"}' http://127.0.0.1:51213/
```

`getblockchaininfo` reports `height`, `connections`, `peerheight`,
`synced` and `version`. The node is synced when `synced` is `true` and
`height` matches the tip on the
[explorer](https://explorer.q512.dev/). `getpeerinfo` lists each peer with
`inbound`, `handshaken`, `height` and `subver` (its version). A working
seed shows inbound peers once other nodes find it.

Within about 10 minutes of opening 51212, the node should appear on the
[Network page](https://explorer.q512.dev/network.html), which lists public
peers and their versions.

### 7. Upgrade with a backup

1. Download and verify the new release (step 1).
2. Make a backup folder and stop the node:

```sh
B=/root/q512-backup-$(date -u +%Y%m%d-%H%M)
sudo mkdir -p $B
sudo systemctl stop q512d
sudo cp -p /opt/q512/q512d /etc/q512/q512.conf /etc/systemd/system/q512d.service $B/
sudo cp -a /var/lib/q512 $B/datadir
```

Copy the data folder only while the node is stopped.

3. Install the new binary and start:

```sh
sudo install -m 755 -o root -g root q512-linux64-<commit>/q512d /opt/q512/q512d
/opt/q512/q512d --version
sudo systemctl start q512d
```

4. Check with `getblockchaininfo` (step 6) that the node answers and
   catches up to the network tip.

To roll back, stop the node, put the saved `q512d`, `q512.conf` and data
folder back from `$B`, and start it again.

## Limits (v1.0.2+)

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
