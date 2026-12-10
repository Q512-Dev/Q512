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
docs/rpc.md). That path never exposes the wallet password to the agent.
