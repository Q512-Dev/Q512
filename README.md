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

> Status: pre-launch development. Mainnet and testnet genesis blocks are
> provisional; do not use Q512 for value yet.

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
| `q512-qt` | Qt 6 desktop wallet (optional) |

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

The multi-process integration tests need a development build that permits the
provisional mainnet genesis:

```sh
cmake -S . -B build-devnet -GNinja -DCMAKE_BUILD_TYPE=Release -DQ512_ENABLE_PROVISIONAL_MAINNET=ON
cmake --build build-devnet
ctest --test-dir build-devnet -L integration --output-on-failure
```

## License

TODO: license not yet chosen.
