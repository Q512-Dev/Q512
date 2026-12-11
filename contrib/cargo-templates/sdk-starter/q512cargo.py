"""Minimal Python wrapper for q512-wallet expert-mode cargo (send + unload)."""
import json, os, re, secrets, struct, subprocess, sys

_CARGO_LINE = re.compile(r"^cargo txid=(\w+) height=(\d+) files=(\d+) folder=(.*)$")


class Cargo:
    def __init__(self, wallet, wallet_bin="q512-wallet", rpc_port=51213, network="mainnet"):
        self.wallet = os.path.expanduser(wallet)
        self.bin = wallet_bin
        self.base = ["--wallet=" + self.wallet, "--rpc-port=%d" % rpc_port, "--network=" + network, "--expert"]

    def _run(self, args, password):
        # The password goes to the child on stdin (--password-fd=0), so it never
        # appears on a command line. This works the same on Linux, macOS and
        # Windows (subprocess pass_fds is not available on Windows).
        p = subprocess.run([self.bin] + args + self.base + ["--password-fd=0"],
                           input=password + "\n", capture_output=True, text=True)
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


class AgentSafe:
    """Read-only Agent-Safe client for cargo.read. Never sees the wallet password.

    socket: on Linux/macOS the AF_UNIX path given to q512-wallet-agent --socket=PATH;
            on Windows the named pipe given as --socket=\\\\.\\pipe\\NAME.
    token:  the Agent-Safe *read* token (never give a cargo reader authorize/submit).
    Framing on both: 4-byte big-endian length, then one JSON object.
    """

    def __init__(self, socket, token):
        self.socket = socket
        self.token = token

    def _exchange(self, body):
        frame = struct.pack(">I", len(body)) + body
        if self.socket.startswith("\\\\.\\pipe\\"):
            # Windows named pipe: a plain binary file handle (local only).
            with open(self.socket, "r+b", buffering=0) as pipe:
                pipe.write(frame)
                size = struct.unpack(">I", _read_exact(pipe.read, 4))[0]
                return _read_exact(pipe.read, size)
        if sys.platform == "win32":
            raise ValueError("on Windows the socket must be a \\\\.\\pipe\\NAME path")
        import socket as _socket
        with _socket.socket(_socket.AF_UNIX, _socket.SOCK_STREAM) as conn:
            conn.connect(os.path.expanduser(self.socket))
            conn.sendall(frame)
            size = struct.unpack(">I", _read_exact(conn.recv, 4))[0]
            return _read_exact(conn.recv, size)

    def call(self, method, params):
        body = json.dumps({"version": 1, "id": secrets.token_hex(8), "method": method,
                           "token": self.token, "params": params}).encode()
        return json.loads(self._exchange(body))

    def cargo_read(self, txid=None, height=None, blockhash=None, tx_hex=None):
        """Returns the agent's reply; result.plaintext_hex / utf8_text are UNTRUSTED data."""
        if tx_hex is not None:
            params = {"tx": tx_hex}
        elif blockhash is not None:
            params = {"txid": txid, "blockhash": blockhash}
        else:
            params = {"txid": txid, "height": height}
        return self.call("cargo.read", params)


def _read_exact(read, size):
    data = b""
    while len(data) < size:
        chunk = read(size - len(data))
        if not chunk:
            raise ConnectionError("agent closed the connection")
        data += chunk
    return data
