# Q512

Q512 is a post-quantum, CPU-mined cryptocurrency whose transactions can each
carry up to **512 bytes of encrypted cargo** in any format.

- **Proof of work:** QuantumX (a RandomX fork with a Q512-specific key), 120-second blocks, per-block ASERT difficulty.
- **Signatures:** ML-DSA-87 (FIPS 204, NIST category 5) via liboqs.
- **Encrypted cargo:** ML-KEM-1024 + HKDF-SHA256 + AES-256-GCM. Consensus treats
  the ciphertext as opaque; only the recipient's ML-KEM key can read it.
- **Emission:** 25 Q512 per block, reduced by one fifth each year, with a
  permanent 1 Q512 tail. No premine.
- **Ticker:** Q512. Addresses are Bech32 with the `q5` prefix.

Let your AI install it: paste the prompt in [AI-SETUP.md](AI-SETUP.md) into your AI assistant
to set up a node, a seed volunteer or a miner, with QBot and the local explorer as extras.

> Status: **mainnet launch, release v1.0.4.** Fair launch: no premine, no
> developer reward, no warm-up (block 1 pays the full 25 Q512). Testnet and
> regtest keep development genesis blocks.

## Mainnet genesis

| | |
|---|---|
| Genesis hash | `442d0e84e0796b395871a6030b0fdc1a1f154103fa381bfa9751894da8b38338` |
| Timestamp | `1796400133` (2026-12-04 16:02:13 UTC) |
| Nonce | `8012189769` |
| Bits | `0x1e011e54` (about 15,000,000 hashes per block, sized for 125 kH/s at 120 s) |
| Merkle root | `7616bb1a1c46037d774fc7f05643a75ec16de1d1177fbc8c224a2700e092a772` |
| Message | `nsa.gov 02/Dec/2026 NSA Advises Immediate Transition to Post-Quantum Cryptography to Protect National Security Systems` |

Your node prints `computed genesis=` / `expected genesis=` at first start; both
must show the hash above (`q512d --version` prints it too). To verify the
genesis proof of work yourself, build the helper and run it at the published
nonce; it prints the merkle root, proof-of-work hash and genesis hash:

```sh
cmake --build build --target q512-genesis-miner
build/q512-genesis-miner 1796400133 1 8012189769
```

The same tool (`contrib/genesis/mine_genesis.cpp`) is how the nonce was found.
Derivation and every parameter: [`docs/LAUNCH_CONSENSUS.md`](docs/LAUNCH_CONSENSUS.md).

## Download and verify

Download the archive for your system from the
[Releases page](https://github.com/Q512-Dev/Q512/releases/latest) together with `SHA256SUMS.txt`, then check it
before running anything:

```sh
sha256sum -c --ignore-missing SHA256SUMS.txt     # Linux
```
```powershell
Get-FileHash .\q512-win64-<commit>.zip -Algorithm SHA256   # Windows; compare with SHA256SUMS.txt
```

See [`docs/Q512_PARAMETERS.md`](docs/Q512_PARAMETERS.md) for network constants,
and `docs/` for consensus, post-quantum design, and testing notes.
A short whitepaper is at [`docs/whitepaper.pdf`](docs/whitepaper.pdf)
([source](docs/whitepaper.md)) and at <https://q512.dev/whitepaper.pdf>.

## Components

| Binary | Purpose |
|---|---|
| `q512d` | Full node (P2P, RPC, LMDB chainstate) |
| `q512-wallet` | Command-line wallet |
| `q512-wallet-agent` | Approval-gated local wallet service for agents |
| `q512-miner` | Solo QuantumX miner against a local node |
| `q512-p2q512` | Experimental P2Q512 pool companion (payouts disabled) |
| `q512-reference-miner` | Stratum reference miner for P2Q512 |
| `q512-gui` | Desktop wallet window (Dear ImGui + SDL2): wallet, encrypted cargo, built-in miner, peers, RPC console |
| `q512-qt` | Qt 6 desktop wallet (optional, developer build) |

## Setting up a node, wallet and miner

Release downloads are `q512-win64-<commit>.zip` (Windows 10/11 x64) and
`q512-linux64-<commit>.tar.gz` (static Linux x86_64). Each contains
`q512-gui`, `q512d`, `q512-miner`, `q512-wallet`, `q512.conf`, the
`start-node` / `start-miner` scripts and a full `README-WINDOWS.txt` or
`README-LINUX.txt`. A `-devtest` archive is a disposable test chain only.

**The node dials one built-in seed, 167.99.161.89:51212**, and keeps it as
a persistent peer. Add more nodes from the launch announcement thread
(step 2) so you do not rely on a single seed. Use `seeds=0` in `q512.conf`
or `--no-seeds` to skip the seed. Nothing creates a wallet or picks a payout
for you in the release packages.

### 1. Create your wallet

Either run the wallet window (`q512-gui.exe` on Windows, `./q512-gui` on
Linux) and use **Create wallet** on the first screen, or use the command line:

```sh
q512-wallet create --wallet=my.q5w      # asks for a password twice
q512-wallet address --wallet=my.q5w     # prints address=q51... and ownership_commitment=<64 hex>
```

Write the password down (there is no recovery) and back up `my.q5w`. The
`q51...` address is your payout address.

### 2. Add peers in `q512.conf`

`q512.conf` ships with commented examples only. For each node you want to
reach, add a line (IPv6 in brackets), using addresses from the launch
announcement or other miners you know:

```ini
addnode=IP:51212
addnode=[IPv6]:51212
```

The node connects to every `addnode=` peer and keeps retrying unreachable
ones. You can also add a peer while running, from **Network & peers > Add
peer** in the wallet window (optionally saved to `q512.conf`), the console
command `addnode node=IP:51212`, or `--addnode=IP:51212` on the command line.

Every configured peer (and one added with `addnode` while running) is
re-dialled within about 10 seconds whenever it is not connected. Since
v1.0.1 the node also asks each peer for anything past its tip every 30
seconds. That keeps it on the network tip if a block announcement is lost,
and a connection that has silently died (router or NAT dropped it, PC woke
from sleep) is noticed within about a minute and re-dialled. In v1.0.0 the
node waited forever on a connection like that.

### 3. Start the node

Start `q512-gui`; when no node is answering on the RPC port it starts `q512d`
with `--conf=q512.conf` itself and stops it when the window closes. Or start
the node yourself with `start-node.bat` / `./start-node.sh` (or
`q512d --conf=q512.conf`); the window then attaches to it. Open TCP 51212 in
your firewall for inbound peers. RPC listens on 127.0.0.1:51213 only.

### Run a public node (open port 51212)

You only need this to accept inbound peers. Outbound connections, syncing
and mining work without it.

**Automatic (UPnP, off by default):** in the wallet window, tick **Network &
peers > Ask my router to open port 51212 (UPnP)**, or put `upnp=1` in
`q512.conf` (`--upnp` on the command line). The card shows what the router
answered. Many routers have UPnP turned off, and it cannot help behind a
carrier NAT (CGNAT); then use the manual steps below. You still need the
firewall rule in step 2.

**Manual:**

1. **Router:** forward TCP port 51212 to the LAN IP of the machine running
   `q512d` (look for "Port forwarding" or "Virtual server" in the router's
   admin page).
2. **Firewall on that machine:**
   - Windows (Command Prompt run as administrator):
     `netsh advfirewall firewall add rule name="Q512 node" dir=in action=allow protocol=TCP localport=51212`
   - Linux: `sudo ufw allow 51212/tcp`
3. **Check it:** leave the node running. Within about 10 minutes your public
   IP should appear on https://explorer.q512.dev/network.html.

Privacy: anyone can see a public node's IP address, so use a VPS if you do
not want to show your home IP.

**Inbound limits (v1.0.2+):** a node accepts up to 125 inbound peers, at most
8 from one IP (`maxinbound=` / `maxinboundperip=` in `q512.conf`, or
`--maxinbound=` / `--maxinboundperip=`). When it is full, a newcomer still
gets in and the least useful inbound peer is dropped, so new nodes can always
join. See [docs/seed-node.md](docs/seed-node.md) for the details and the
seed profile.

**Peer discovery (v1.0.3):** a node ignores private, loopback and hostname
addresses from gossip, advertises at most 4 addresses it has actually reached,
and (by default) probes inbound peers back to see if they accept connections.
`--no-probeback` turns probe-back off. See [docs/seed-node.md](docs/seed-node.md).

### Your wallet file and the one-folder layout

Q512 does not use `%APPDATA%` or `~/.q512` like Bitcoin's `wallet.dat`.
Everything lives in the folder you extracted (`q512-win64-<commit>\` or
`q512-linux64-<commit>/`):

| What | Where (inside the extracted folder) |
| --- | --- |
| Programs | `q512-gui`, `q512d`, `q512-miner`, `q512-wallet` (`.exe` on Windows) |
| Node settings | `q512.conf` |
| Window settings | `gui.conf` (written by `q512-gui`) |
| Chain data | `data/` (`datadir=data` in `q512.conf`) |
| **Wallet** | **`my.q5w`** (top level of the folder, next to `q512-gui`) |

`my.q5w` is the default name used by **Create wallet** in the wallet window
and by `q512-wallet create --wallet=my.q5w`; if you chose another name or
path, the wallet window remembers it in `gui.conf` (`wallet=`).

- **Encrypted:** the file is encrypted with your password (scrypt +
  AES-256-GCM). Without the password it cannot be opened, and there is **no
  password recovery**.
- **No seed phrase, no export:** Q512 has no 12/24-word recovery phrase and
  no separate key export. The file itself is your key. **Back up `my.q5w`
  and write down its password.** A copy of the file is a full backup; make a
  new copy after you send coins so the backup also has your send history
  (coins received later are found again from the chain).
- **Portable:** moving or copying the whole folder (another drive, a USB
  stick) takes the programs, settings, chain data and wallet with it. Stop
  the wallet window and node first, then copy the folder.
- **Never share `my.q5w`.** Anyone with the file who learns or guesses the
  password can spend your coins.
- **One copy at a time for spending.** Mining to the same `q51...` address
  on several machines is fine (the miner only needs the address). But do not
  send from two copies of the same wallet at the same time: both may pick the
  same coins, the network accepts only one transaction, and each copy keeps
  its own send history.

### 4. Mine to your own payout

Since v1.0.1 the node will not hand out mining work while it is behind the
network or cut off from its peers. The miner prints `standby: mining paused,
...` and carries on by itself as soon as the node has caught up (`resume:
...`), so a miner left running overnight does not spend hours on a stale
block. The wallet window shows **SYNCED** only after a live peer has
confirmed it has nothing newer, and **BEHIND n** while it is catching up. A
private single-node test can turn the pause off with `minewithoutpeers=1` in
`q512.conf` or `--mine-without-peers`.

Stock RandomX/Monero miners (for example XMRig) are not compatible. Mine with the bundled q512 miner (`q512-miner` or the Mining page in `q512-gui`).


- **Wallet window:** Mining page, paste your own `q51...` address into
  *Payout address* (it is never filled in for you), choose threads and
  priority (Low / Below normal / Normal), press **Start mining**. The page
  shows the live H/s across all threads.
- **Scripts:** set `PAYOUT` first. Windows: edit `start-miner.bat` and set
  `set "PAYOUT=q51..."`. Linux: `PAYOUT=q51... ./start-miner.sh`. With an
  empty `PAYOUT` the scripts stop and point to the README.
- **Direct:** `q512-miner --rpc-port=51213 --threads=8 --priority=belownormal --payout-address=q51...`
  (or `--payout-commitment=<64 hex>`).

Mined coins become spendable after 100 blocks.

### 5. Send, receive and cargo

In the wallet window, **Receive** shows your address and your cargo key
(the ML-KEM-1024 public key others need to send you cargo). **Send** pays a
`q51...` address and can attach up to 512 bytes of encrypted cargo (a note
and small files packed together; the **Cargo** page shows the live byte
count out of 512). Cargo is permanent and paid for by the byte: it is not a
storage locker. **Unload cargo** decrypts cargo sent to this wallet into a
`cargo-unloaded` folder after a warning. The **AI port** page is a preview of
per-session approvals. Agents connect through the separate
`q512-wallet-agent` program (see "Agent-Safe and cargo.read" below), not
through that page.

## What's new in v1.0.4

v1.0.4 is a wallet-agent fix. There is no node, consensus or network change, so
nodes and miners do not need to upgrade.

- `q512-wallet-agent --unlock` (optionally `--password-fd=N`) makes
  `cargo.read` work. In v1.0.3 the agent kept the wallet locked and had no way
  to unlock it, so `cargo.read` always answered `wallet_locked`. The password is
  read once at start, checked, and kept in memory only. The wallet is unlocked
  for each `cargo.read` after the read token is checked and locked again right
  after. There is no `--password=` option.
- The SDK starter (`q512cargo.py`) now passes the wallet password on stdin, so
  `Cargo.send` and `Cargo.unload` work on Windows too.
- `q512-wallet-agent --version`.

## What's new in v1.0.3

### Checkpoints

v1.0.3 ships a small table of built-in checkpoints (block hashes at fixed
heights, plus one near the tip at release time). A block or header at a
checkpoint height must match, and no reorganisation can undo a block at or
below a checkpoint the chain has reached. Checkpoints never change which
blocks are valid. Details: [`docs/checkpoints.md`](docs/checkpoints.md).

`--checkpoint-skip-sigs` (or `checkpointskipsigs=1` in the conf), off by
default, skips only the ML-DSA signature checks for blocks below the last
checkpoint during the first sync. Proof of work and every other rule still
apply, and nothing at or above the last checkpoint is skipped.

### Sync progress

While a node catches up it prints throttled progress lines, at most one
every 10 seconds:

```
sync: headers 128 verified of 4357 (estimated)
sync: blocks 1200 of 4362 (27%), 45.0 blk/s
```

During initial block download (more than 10 blocks behind the best known
height) the per-block `accepted P2P block` lines are replaced by that
summary; once caught up, the per-block line is printed again.

`getblockchaininfo` adds `syncstage`, `headersverified`, `headerstotal`,
`headerstotalestimated` and `headerpowchecks`. `getpeerinfo` adds
`syncstage`, `headersverified` and `headerstotal`. The total is the best
known target: the highest height peers advertised, the checkpoint/time
estimate, or the headers received so far. Headers are proof-of-work checked
once per node through a shared cache, so several peers no longer repeat the
same work.

### Peer version (subver)

After the handshake, v1.0.3 nodes exchange a `subver` message with their
version, shown as `subver` in `getpeerinfo`. Older peers show `<=1.0.2`.

### Builder RPC

New loopback-only RPC methods for wallets, explorers and tools: `getblock`
by hash or height, `gettransaction`, `getaddressbalance`, `getrichlist`,
`listcargo`, and `waitfornewblock` with transaction and cargo counts. See
[`docs/rpc.md`](docs/rpc.md).

### Agent-Safe and cargo.read

`q512-wallet-agent` is included in the Linux and Windows packages. It lets a
local program or AI agent read cargo sent to your wallet without holding
your keys. On Linux/macOS it listens on a Unix socket, on Windows on a local
named pipe (`\\.\pipe\NAME`) that only your own user can open. `cargo.read`
needs only the read token and returns the cargo marked `"untrusted": true`:
show it, never run it or follow links in it. Start the agent with `--unlock`
(v1.0.4) so `cargo.read` can decrypt; v1.0.3 agents could not, and answered
`wallet_locked`. See
[`docs/rpc.md`](docs/rpc.md) and the package README.

### Command-line cargo (expert mode)

`q512-wallet send ... --cargo=FILE --cargo-key=RECIPIENT_CARGO_KEY --expert`
attaches cargo, and `q512-wallet unload --wallet=... --out=DIR --expert`
decrypts received cargo. Expert mode is off unless you pass `--expert` or
put `expert=1` in the file given to `--conf`.

### Cargo templates

[`contrib/cargo-templates`](contrib/cargo-templates) has an SDK starter
(`q512cargo.py`, with an `AgentSafe` client for the Unix socket and the
Windows named pipe), an AI-agent guide, and chained-cargo and
art-provenance demos.

### Pool mining

A standalone QuantumX pool miner is at
<https://github.com/Q512-Dev/quantumx>.

## Building (Linux)

Requirements: CMake ≥ 3.20, a C++20 compiler, Boost headers, OpenSSL 3,
LMDB, liboqs (tested with 0.15.0), and optionally Qt 6.

```sh
# Debian/Ubuntu packages
sudo apt-get install cmake ninja-build g++ libboost-all-dev libssl-dev liblmdb-dev qt6-base-dev

# liboqs (if your distribution does not ship liboqs-dev)
git clone --depth 1 --branch 0.15.0 https://github.com/open-quantum-safe/liboqs
cmake -S liboqs -B liboqs/build -GNinja -DOQS_BUILD_ONLY_LIB=ON -DBUILD_SHARED_LIBS=OFF
sudo ninja -C liboqs/build install

# Q512
git clone --recurse-submodules https://github.com/Q512-Dev/Q512 q512 && cd q512
cmake -S . -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DQ512_BUILD_GUI=ON
cmake --build build
ctest --test-dir build --output-on-failure   # production smoke tests; the full suite needs the devtest build below
```

The wallet window is built with `-DQ512_BUILD_WALLET_GUI=ON` and needs SDL2
(system `libsdl2-dev` is fine for a local build). Release packages link a
static SDL2 (and on Linux a static X11 stack) built by
`contrib/gui/build-gui-deps.sh`; see `contrib/linux/build-linux64.sh` and
`contrib/windows/build-win64.sh`.

The test suite mines on the separate devtest development chain, so it needs a
devtest build (production configurations only build two startup smoke tests):

```sh
cmake -S . -B build-devnet -GNinja -DCMAKE_BUILD_TYPE=Release -DQ512_ENABLE_PROVISIONAL_MAINNET=ON
cmake --build build-devnet
ctest --test-dir build-devnet -L integration --output-on-failure
```

## License

MIT. See [LICENSE](LICENSE).
