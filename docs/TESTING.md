# Q512 test workflow

Q512 uses CTest labels to keep ordinary feedback cheap without removing any
checkpoint coverage. A test can have more than one label; `normal` already
includes every `fast` test.

## Developer tiers

Run commands from the repository root after configuring the Release build:

```sh
cmake --build build --parallel
ctest --test-dir build -L fast --output-on-failure
ctest --test-dir build -L normal --output-on-failure
ctest --test-dir build -L integration --output-on-failure
ctest --test-dir build -L soak --output-on-failure
ctest --test-dir build -L crypto --output-on-failure
```

- `fast`: deterministic unit and format smoke tests; use after small edits.
- `normal`: fast plus ordinary chain, validation, wallet, and functional tests.
- `integration`: LMDB recovery and socket-based multi-component tests.
- `soak`: multi-node churn, propagation, restart, and lifecycle stress.
- `crypto`: tests whose intent or setup requires real PQ or RandomX work.

The long chainstate-scaling, coinbase-maturity, ASERT-branch, real-crypto, and
soak fixtures are intentionally retained. They are not shortened or mocked.

## Checkpoint validation

Every registered test has the `checkpoint` label. Before a release or
consensus/security checkpoint, run the full Release and assertion-enabled
Debug suites:

```sh
ctest --test-dir build -L checkpoint --output-on-failure
ctest --test-dir build-debug -L checkpoint --output-on-failure
```

For a cheap assertion-enabled smoke check during development, configure a
Debug tree normally and run only:

```sh
ctest --test-dir build-debug -L fast --output-on-failure
```

## Environment notes

Network integration and soak tests require IPv4 loopback sockets; IPv6 tests
also require IPv6 loopback. Sandboxes that deny socket creation cannot validate
those tests. Run the affected labels on a host with loopback access.

CTest's build directory must be writable because it records logs and some LMDB
tests use relative temporary database paths. If only the test binaries are
writable/executable, run the affected persistence binaries from a writable
temporary directory instead.
