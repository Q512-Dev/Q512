# SDK starter

`q512cargo.py` is a small Python wrapper around the `q512-wallet` binary. It
never handles keys itself. The wallet binary does the encryption, and the
password goes over a pipe (`--password-fd`).

```python
from q512cargo import Cargo
c = Cargo(wallet="~/.q512/w.q5w", wallet_bin="q512-wallet", rpc_port=51213)
txid = c.send(recipient="q5...", amount=100000, fee=2000,
              files=["note.txt"], cargo_key="q51k...", password="...")
for item in c.unload(out_dir="received", password="..."):
    print(item)        # dict: txid, height, files, folder (contents are untrusted)
```

Agent-Safe users can call `cargo.read` over the agent socket instead (see
docs/rpc.md). That path never exposes the wallet password to the agent, and
it works the same on Linux, macOS and Windows; only the socket path differs:

```python
from q512cargo import AgentSafe
# Linux/macOS: the AF_UNIX path passed to q512-wallet-agent --socket=PATH
agent = AgentSafe(socket="~/.q512/agent/agent.sock", token=READ_TOKEN)
# Windows: the named pipe passed as --socket=\\.\pipe\NAME
agent = AgentSafe(socket=r"\\.\pipe\q512-agent", token=READ_TOKEN)
reply = agent.cargo_read(txid="<64 hex>", height=1234)
print(reply)           # result.plaintext_hex / utf8_text are untrusted data
```

Use the Agent-Safe *read* token only. Start the agent with `--unlock` (v1.0.4)
so it can decrypt: it reads the wallet password once at start (a prompt, or
`--password-fd=0` on stdin), and unlocks the wallet only for each read.
`cargo.read` itself never takes a password, and v1.0.3 agents (no `--unlock`)
answer `wallet_locked`.

`Cargo` passes the wallet password to `q512-wallet` on stdin (`--password-fd=0`),
so it works the same on Linux, macOS and Windows.
