# Q512

Q512 is a post-quantum, CPU-mined cryptocurrency whose transactions can each
carry up to **512 bytes of encrypted cargo** in any format.

- **Proof of work:** RandomX (CPU), 120-second blocks, per-block ASERT difficulty.
- **Signatures:** ML-DSA-87 (FIPS 204, NIST category 5) via liboqs.
- **Encrypted cargo:** ML-KEM-1024 + HKDF-SHA256 + AES-256-GCM. Consensus treats
  the ciphertext as opaque; only the recipient's ML-KEM key can read it.
- **Emission:** 25 Q512 per block, reduced by one fifth each year, with a
  permanent 1 Q512 tail. No premine.
- **Ticker:** Q512. Addresses are Bech32 with the `q5` prefix.

> Status: pre-launch. The mainnet genesis is frozen (see
> [`docs/LAUNCH_CONSENSUS.md`](docs/LAUNCH_CONSENSUS.md)); the network has not
> launched yet. Testnet and regtest keep development genesis blocks.

See [`docs/Q512_PARAMETERS.md`](docs/Q512_PARAMETERS.md) for network constants,
and `docs/` for consensus, post-quantum design, and testing notes.

## Components

| Binary | Purpose |
|---|---|
| `q512d` | Full node (P2P, RPC, LMDB chainstate) |
| `q512-wallet` | Command-line wallet |
| `q512-wallet-agent` | Approval-gated local wallet service for agents |
| `q512-miner` | Solo RandomX miner against a local node |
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

**The repository and the packages contain no peer addresses.** The public
node addresses are published only in the launch announcement thread. Nothing
creates a wallet or picks a payout for you in the release packages.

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

### 3. Start the node

Start `q512-gui`; when no node is answering on the RPC port it starts `q512d`
with `--conf=q512.conf` itself and stops it when the window closes. Or start
the node yourself with `start-node.bat` / `./start-node.sh` (or
`q512d --conf=q512.conf`); the window then attaches to it. Open TCP 51212 in
your firewall for inbound peers. RPC listens on 127.0.0.1:51213 only.

### 4. Mine to your own payout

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
per-session approvals; no agent can connect yet.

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
git clone --recurse-submodules <repository-url> q512 && cd q512
cmake -S . -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DQ512_BUILD_GUI=ON
cmake --build build
ctest --test-dir build -L normal --output-on-failure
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
