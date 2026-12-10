"""Minimal Python wrapper for q512-wallet expert-mode cargo (send + unload)."""
import os, re, subprocess

_CARGO_LINE = re.compile(r"^cargo txid=(\w+) height=(\d+) files=(\d+) folder=(.*)$")


class Cargo:
    def __init__(self, wallet, wallet_bin="q512-wallet", rpc_port=51213, network="mainnet"):
        self.wallet = os.path.expanduser(wallet)
        self.bin = wallet_bin
        self.base = ["--wallet=" + self.wallet, "--rpc-port=%d" % rpc_port, "--network=" + network, "--expert"]

    def _run(self, args, password):
        r, w = os.pipe()
        os.write(w, password.encode() + b"\n")
        os.close(w)
        try:
            p = subprocess.run([self.bin] + args + self.base + ["--password-fd=%d" % r],
                               pass_fds=(r,), capture_output=True, text=True)
        finally:
            os.close(r)
        if p.returncode != 0:
            raise RuntimeError(p.stderr.strip())
        return p.stdout

    def send(self, recipient, amount, fee, files, cargo_key, password):
        args = ["send", "--recipient=" + recipient, "--amount=%d" % amount, "--fee=%d" % fee,
                "--cargo-key=" + cargo_key] + ["--cargo=" + f for f in files]
        out = self._run(args, password)
        m = re.search(r"^txid=(\w+)$", out, re.M)
        return m.group(1) if m else None

    def unload(self, out_dir, password, height=None, txid=None):
        args = ["unload", "--out=" + out_dir]
        if height is not None:
            args += ["--height=%d" % height, "--txid=" + txid]
        items = []
        for line in self._run(args, password).splitlines():
            m = _CARGO_LINE.match(line)
            if m:
                items.append({"txid": m.group(1), "height": int(m.group(2)),
                              "files": int(m.group(3)), "folder": m.group(4)})
        return items
