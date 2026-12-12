#!/usr/bin/env python3
"""Offline tests for explorer.py (standard library only):  python3 test_explorer.py

No node needed: a tiny fake q512d on 127.0.0.1 serves a canned chain, so the
RPC allowlist, parsing, the SQLite index (including a reorg) and the JSON API
are all exercised without touching a real node.
"""
import json
import sqlite3
import os
import sys
import socketserver
import tempfile
import time
import threading
import http.server
import urllib.error
import unittest

import explorer as E

A1 = "q51" + "q" * 60          # placeholder addresses (valid bech32 charset, not real)
A2 = "q51" + "p" * 60
A3 = "q51" + "z" * 60


def render_home_for(ex, st):
    return E.render_home(st, [ex._decorate_header(x) for x in ex.headers(50)])


def h(n, tag="a"):
    return ("%s%063x" % (tag, n))[:64]


class AllowlistTests(unittest.TestCase):
    def test_read_methods_pass(self):
        E.check_request("getblockchaininfo", {})
        E.check_request("getblock", {"height": 5, "verbosity": 1})
        E.check_request("getblock", {"hash": h(1), "verbosity": 0})
        E.check_request("gettransaction", {"txid": h(1), "height": 3})
        E.check_request("getaddressbalance", {"address": A1})
        E.check_request("listcargo", {"startheight": 1, "maxblocks": 1, "address": A1})
        E.check_request("getrichlist", {"count": 25})

    def test_state_changing_and_wallet_methods_refused(self):
        for m in ("sendrawtransaction", "submitblock", "getblocktemplate", "listwalletunspent",
                  "scanwallettransactions", "addnode", "setupnp", "stop", "setban", "generate",
                  "generatetoaddress", "walletpassphrase", "dumpprivkey", "sendtoaddress",
                  "signrawtransaction", "waitfornewblock", "", None, 5, "GETBLOCK", "getblock "):
            with self.assertRaises(E.RpcError, msg=repr(m)):
                E.check_request(m, {})

    def test_parameters_refused(self):
        bad = [("getblock", {"height": 5, "verbosity": 2}),             # verbosity 2 returns raw hex
               ("getblock", {"height": 5, "verbosity": True}),
               ("getblock", {"height": -1}), ("getblock", {"height": "5"}),
               ("getblock", {"hash": "xyz"}), ("getblock", {"hash": h(1).upper()}),
               ("getblock", {"height": 1, "method": "stop"}),           # cannot override the method
               ("listcargo", {"startheight": 1, "includehex": True}),   # raw tx hex
               ("listcargo", {"startheight": 1, "maxblocks": 65}),
               ("getaddressbalance", {"address": "q51'; DROP"}),
               ("getaddressbalance", {"address": A1, "listutxos": 1}),
               ("getrichlist", {"count": 251}), ("getblockchaininfo", {"x": 1})]
        for m, p in bad:
            with self.assertRaises(E.RpcError, msg=(m, p)):
                E.check_request(m, p)

    def test_rpc_checks_before_connecting(self):
        # Port 9 is not listening; an allowlist failure must come first and say so.
        with self.assertRaisesRegex(E.RpcError, "allowlist"):
            E.rpc(9, "sendrawtransaction", hex="00")
        with self.assertRaisesRegex(E.RpcError, "cannot reach"):
            E.rpc(9, "getblockchaininfo", timeout=1)


class ParsingTests(unittest.TestCase):
    def test_difficulty_math(self):
        # Launch genesis bits: about 15,000,158 expected hashes (docs/LAUNCH_CONSENSUS.md).
        self.assertAlmostEqual(E.block_work(0x1E011E54), 15_000_158, delta=2)
        self.assertAlmostEqual(E.block_work(E.POW_LIMIT_BITS), 65_537, delta=2)
        self.assertAlmostEqual(E.difficulty(E.POW_LIMIT_BITS), 1.0)
        self.assertGreater(E.difficulty(0x1E011E54), 200)

    def test_hashrate_matches_public_explorer(self):
        # 12 blocks, newest first, heights 12..1. Window = newest 11 (10 intervals).
        hs = [{"height": 12 - i, "time": 100000 - 100 * i - (30 if i >= 6 else 0), "bits": 0x1F00FFFF}
              for i in range(12)]
        est, avg, n = E.hashrate(hs)
        win = hs[:11]
        span = win[0]["time"] - win[-1]["time"]
        self.assertEqual(n, 10)
        self.assertAlmostEqual(avg, span / 10)
        self.assertAlmostEqual(est, 10 * (2**256 / (E.compact_to_target(0x1F00FFFF) + 1)) / span, delta=1)
        self.assertEqual(E.hashrate(hs[:1]), (None, None, 0))
        # Genesis (height 0) is left out of the window.
        low = [{"height": h, "time": 1000 + 120 * h, "bits": 0x1F00FFFF} for h in (2, 1, 0)]
        self.assertEqual(E.hashrate(low)[2], 1)

    def test_difficulty_vs_genesis(self):
        self.assertAlmostEqual(E.difficulty_vs_genesis(E.GENESIS_BITS), 1.0)
        # Public explorer at block 5000: next-block bits 0x1d0edf95 -> 19.251
        self.assertAlmostEqual(E.difficulty_vs_genesis(0x1D0EDF95), 19.251, places=3)

    def test_ago_wording(self):
        now = int(time.time())
        self.assertEqual(E.ago(now - 30), "30s ago")
        self.assertEqual(E.ago(now - 300), "5 min ago")

    def test_amounts(self):
        self.assertEqual(E.q512(2_500_000_000), "25.00000000")
        self.assertEqual(E.q512(1), "0.00000001")
        self.assertEqual(E.q512(-150_000_000), "-1.50000000")

    def test_peer_versions(self):
        self.assertEqual(E.parse_subver("Q512:1.0.4"), "1.0.4")
        self.assertEqual(E.parse_subver("Q512:1.0.3"), "1.0.3")
        self.assertEqual(E.parse_subver("<=1.0.2"), "1.0.2 or older")
        self.assertEqual(E.parse_subver(""), "1.0.2 or older")
        self.assertEqual(E.parse_subver(None), "1.0.2 or older")

    def test_address_and_hash_checks(self):
        self.assertTrue(E._is_address(A1))
        for bad in ("", "q51", "Q51" + "q" * 60, "q51" + "b" * 60, "x51" + "q" * 60, "q51" + "q" * 60 + "\n<"):
            self.assertFalse(E._is_address(bad), bad)
        self.assertTrue(E._is_hex64(h(1)))
        self.assertFalse(E._is_hex64(h(1)[:-1]))

    def test_clamp(self):
        self.assertEqual(E.clamp(None, 20, 1, 500), 20)
        self.assertEqual(E.clamp("9999", 20, 1, 500), 500)
        with self.assertRaises(E.BadRequest):
            E.clamp("abc", 20, 1, 500)

    def test_mask_and_escape(self):
        self.assertEqual(E.mask_addr("192.0.2.77:51212"), "192.0.2.x:51212")
        self.assertNotIn("<script>", E.esc("<script>alert(1)</script>"))


# ---- a fake q512d -----------------------------------------------------------
def make_block(height, prev, tag, cargo_to=None, spend=None):
    """One coinbase paying A1, optionally a payment tx (spend) carrying cargo."""
    cb = {"txid": h(height * 1000 + 1, tag), "index": 0, "coinbase": True, "size": 100, "fee": 0, "vin": [],
          "vout": [{"n": 0, "value": 2_500_000_000, "address": A1}],
          "cargo": {"present": False, "format": 0, "ciphertextsize": 0, "kemsize": 0}}
    txs = [cb]
    if spend:
        txs.append({"txid": h(height * 1000 + 2, tag), "index": 1, "coinbase": False, "size": 400, "fee": 1000,
                    "vin": [{"txid": spend, "vout": 0}],
                    "vout": [{"n": 0, "value": 1_000_000_000, "address": A2},
                             {"n": 1, "value": 1_499_999_000, "address": A1}],
                    "cargo": {"present": cargo_to is not None, "format": 1, "ciphertextsize": 300, "kemsize": 1568}})
    return {"hash": h(height, tag), "height": height, "time": 1_796_400_000 + 120 * height, "bits": 0x1F00FFFF,
            "nonce": 2**64 - 1 - height, "merkleroot": h(height, "m"), "previousblockhash": prev, "txcount": len(txs), "txs": txs}


class FakeNode:
    def __init__(self):
        self.chain = []
        self.calls = []
        node = self

        class H(socketserver.StreamRequestHandler):
            def handle(self):
                data = b""
                while True:
                    c = self.request.recv(65536)
                    if not c:
                        break
                    data += c
                req = json.loads(data.decode())
                node.calls.append(req["method"])
                body = json.dumps(node.answer(req)).encode()
                self.request.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n" % len(body) + body)

        class S(socketserver.ThreadingTCPServer):
            allow_reuse_address = True
            daemon_threads = True

        self.srv = S(("127.0.0.1", 0), H)
        self.port = self.srv.server_address[1]
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def set_chain(self, blocks):
        self.chain = blocks

    def answer(self, req):
        m = req["method"]
        tip = self.chain[-1]
        if m == "getblockchaininfo":
            return {"result": {"chain": "main", "height": tip["height"], "bestblockhash": tip["hash"],
                               "bits": tip["bits"], "tiptime": tip["time"], "connections": 2, "synced": True,
                               "version": "1.0.4", "commit": "test"}}
        if m == "getmininginfo":
            return {"result": {"mempooltransactions": 3, "mempoolavailable": True, "difficulty_bits": tip["bits"]}}
        if m == "getpeerinfo":
            return {"result": [{"addr": "192.0.2.10:51212", "inbound": False, "handshaken": True, "height": 3,
                                "subver": "Q512:1.0.4"},
                               {"addr": "192.0.2.11:51212", "inbound": True, "handshaken": True, "height": 3,
                                "subver": "<=1.0.2"}]}
        if m == "getblock":
            blk = None
            if "height" in req and 0 <= req["height"] < len(self.chain):
                blk = self.chain[req["height"]]
            elif "hash" in req:
                blk = next((b for b in self.chain if b["hash"] == req["hash"]), None)
            if blk is None:
                return {"error": "block-not-found"}
            return {"result": {"hash": blk["hash"], "size": 1} if req.get("verbosity") == 0 else blk}
        if m == "gettransaction":
            for b in self.chain:
                for t in b["txs"]:
                    if t["txid"] == req["txid"]:
                        return {"result": dict(t, blockhash=b["hash"], height=b["height"],
                                               confirmations=tip["height"] - b["height"] + 1)}
            return {"error": "transaction-not-found"}
        if m == "listcargo":
            out = []
            for b in self.chain[req["startheight"]:req["startheight"] + req.get("maxblocks", 16)]:
                for t in b["txs"]:
                    if t["cargo"]["present"]:
                        out.append({"txid": t["txid"], "height": b["height"], "index": t["index"], "from": A1,
                                    "to": [A2], "cargo": t["cargo"]})
            return {"result": {"tipheight": tip["height"], "cargos": out}}
        if m == "getaddressbalance":
            return {"result": {"address": req["address"], "balance": 0, "utxocount": 0, "height": tip["height"]}}
        return {"error": "method-not-found"}


def build_chain(tag="a", length=4):
    chain, prev = [], "0" * 64
    cb1 = None
    for n in range(length):
        spend = cb1 if n == 2 else None            # block 2 spends block 1's coinbase and carries cargo
        b = make_block(n, prev, tag, cargo_to=A2 if spend else None, spend=spend)
        if n == 1:
            cb1 = b["txs"][0]["txid"]
        chain.append(b)
        prev = b["hash"]
    return chain


class IndexTests(unittest.TestCase):
    def setUp(self):
        self.node = FakeNode()
        self.node.set_chain(build_chain("a", 4))
        self.tmp = tempfile.mkdtemp()
        self.idx = E.Index(os.path.join(self.tmp, "t.sqlite3"))
        self.ix = E.Indexer(self.idx, self.node.port)

    def test_scan_balances_and_cargo(self):
        self.ix.sync_once()
        self.assertEqual(self.idx.tip()[0], 3)
        a2 = self.idx.address_summary(A2)
        self.assertEqual((a2["balance"], a2["received"], a2["sent"], a2["txcount"]), (1_000_000_000, 1_000_000_000, 0, 1))
        a1 = self.idx.address_summary(A1)
        # A1 mined 4 blocks (100 Q512), spent one 25 Q512 coinbase, got 14.99999 back.
        self.assertEqual(a1["received"], 4 * 2_500_000_000 + 1_499_999_000)
        self.assertEqual(a1["sent"], 2_500_000_000)
        self.assertEqual(a1["balance"], a1["received"] - a1["sent"])
        self.assertEqual(a1["cargo_count"], 1)
        self.assertEqual(self.idx.address_cargo(A2)[0]["direction"], "received")
        self.assertEqual(self.idx.address_cargo(A1)[0]["direction"], "sent")
        hist = self.idx.address_history(A1, 10, 0)
        self.assertEqual([x["height"] for x in hist], [3, 2, 2, 1, 0])   # newest first
        self.assertTrue(all("net" in x for x in hist))

    def test_incremental_and_reorg(self):
        self.ix.sync_once()
        before = self.idx.address_summary(A1)
        # Same height, different blocks from height 2 up: a reorg of two blocks, now longer.
        new = build_chain("b", 6)
        old = self.node.chain
        new[2]["previousblockhash"] = old[1]["hash"]             # relink onto the old block 1
        self.node.set_chain(old[:2] + new[2:])
        self.ix.sync_once()
        self.assertEqual(self.idx.tip(), (5, new[5]["hash"]))
        self.assertEqual(self.idx.meta("reorgs"), "1")
        self.assertEqual(self.idx.hash_at(1), self.node.chain[1]["hash"])
        self.assertEqual(self.idx.hash_at(2), new[2]["hash"])
        self.assertEqual(self.idx.address_summary(A1)["received"] - before["received"], 2 * 2_500_000_000)
        # No orphaned rows: every output belongs to a block that is in the index.
        orphans = self.idx.db().execute("SELECT COUNT(*) FROM outputs WHERE height NOT IN (SELECT height FROM blocks)").fetchone()[0]
        self.assertEqual(orphans, 0)
        self.assertEqual(self.idx.stats()["cargo_txs"], 1)

    def test_pure_rollback_unspends(self):
        self.ix.sync_once()
        self.idx.rollback_to(1)
        self.assertEqual(self.idx.tip()[0], 1)
        self.assertEqual(self.idx.address_summary(A1)["sent"], 0)
        self.assertEqual(self.idx.address_summary(A2)["received"], 0)


class MigrationTests(unittest.TestCase):
    def test_schema_1_index_is_upgraded_in_place(self):
        path = os.path.join(tempfile.mkdtemp(), "old.sqlite3")
        db = sqlite3.connect(path)
        db.executescript("""CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT);
        CREATE TABLE blocks(height INTEGER PRIMARY KEY, hash TEXT NOT NULL, prev TEXT, time INTEGER, bits INTEGER,
          nonce TEXT, ntx INTEGER, ncargo INTEGER, reward INTEGER, miner TEXT);
        INSERT INTO meta VALUES('schema','1');
        INSERT INTO blocks VALUES(0,'h',NULL,1,2,'3',1,0,0,NULL);""")
        db.commit()
        db.close()
        idx = E.Index(path)
        self.assertEqual(idx.meta("schema"), "2")
        self.assertIn("size", [r[1] for r in idx.db().execute("PRAGMA table_info(blocks)")])
        self.assertIsNone(idx.block_row(0)["size"])
        idx.set_block_size(0, 225)
        self.assertEqual(idx.block_row(0)["size"], 225)


class ApiTests(unittest.TestCase):
    def setUp(self):
        self.node = FakeNode()
        self.node.set_chain(build_chain("a", 4))
        self.idx = E.Index(os.path.join(tempfile.mkdtemp(), "t.sqlite3"))
        self.ix = E.Indexer(self.idx, self.node.port)
        self.ix.sync_once()
        self.ex = E.Explorer(self.node.port, self.idx, self.ix, mask_peers=True)
        self.app = E.App(self.ex, 51290)

    def test_status_block_tx(self):
        st = self.app.api("/api/status", {})
        self.assertEqual(st["height"], 3)
        self.assertTrue(st["explorer"]["read_only"])
        blk = self.app.api("/api/block/2", {})
        self.assertEqual(blk["txs"][1]["cargo"]["ciphertext_bytes"], 300)
        tx = self.app.api("/api/tx/" + blk["txs"][1]["txid"], {})
        self.assertTrue(tx["cargo"]["present"])
        self.assertEqual(tx["cargo"]["from"], A1)
        self.assertEqual(tx["inputs"][0]["address"], A1)
        self.assertNotIn("hex", json.dumps(tx))
        with self.assertRaises(E.NotFound):
            self.app.api("/api/tx/" + h(999), {})

    def test_address_and_cargo_feed(self):
        a = self.app.api("/api/address/" + A2, {})
        self.assertEqual(a["balance"], 1_000_000_000)
        self.assertEqual(a["cargo_count"], 1)
        feed = self.app.api("/api/cargo", {"address": [A2], "since_height": ["1"], "order": ["asc"]})
        self.assertEqual([c["height"] for c in feed["cargo"]], [2])
        self.assertEqual(self.app.api("/api/cargo", {"since_height": ["2"]})["cargo"], [])

    def test_peers_versions_masked(self):
        p = self.app.api("/api/peers", {})
        self.assertEqual(p["versions"], {"1.0.4": 1, "1.0.2 or older": 1})
        self.assertTrue(all(x["addr"].endswith(".x:51212") for x in p["peers"]))

    def test_search_and_errors(self):
        self.assertEqual(self.app.api("/api/search", {"q": ["2"]})["type"], "block")
        self.assertEqual(self.app.api("/api/search", {"q": [A1]})["type"], "address")
        with self.assertRaises(E.NotFound):
            self.app.api("/api/search", {"q": ["nonsense"]})
        with self.assertRaises(E.BadRequest):
            self.app.api("/api/address/not-an-address", {})
        with self.assertRaises(E.NotFound):
            self.app.api("/api/sendrawtransaction", {})

    def test_html_escapes_and_no_script(self):
        page = self.app.html_page("/block/2", {})
        self.assertNotIn("<script", page.lower())
        self.assertIn("Cargo", page)

    def test_status_public_fields(self):
        st = self.app.api("/api/status", {})
        for k in ("genesis_hash", "next_bits", "difficulty_vs_genesis", "avg_block_time_s",
                  "hashrate_window_intervals", "network_hashrate_hps"):
            self.assertIn(k, st)
        self.assertEqual(st["hashrate_window_intervals"], 2)      # heights 3,2,1 (genesis excluded)

    def test_home_cards_and_table(self):
        st = self.ex.status()
        page = render_home_for(self.ex, st)
        for label in ("Height", "Last block", "Est. network hashrate", "Avg block time", "Difficulty (vs genesis)",
                      "Next-block bits", "Node connections", "Mempool", "Best block hash", "Genesis hash"):
            self.assertIn(label, page)
        for col in ("Height", "Hash", "Age", "Time (UTC)", "Txs", "Size", "Reward", "Mined by"):
            self.assertIn("<th", page)
            self.assertIn(col, page)
        self.assertIn("/assets/logo-96.png", page)
        self.assertNotIn("<script", page.lower())
        self.assertNotIn("http://", page.replace("https://q512.dev", ""))

    def test_summary(self):
        s = self.app.api("/api/summary", {"blocks": ["4"]})
        self.assertEqual(s["blocks"], 4)
        self.assertEqual(s["cargo_transactions"], 1)

    def test_only_allowlisted_methods_were_called(self):
        for path in ("/api/status", "/api/block/2", "/api/peers", "/api/mempool", "/api/richlist"):
            try:
                self.app.api(path, {})
            except E.RpcError:
                pass
        self.assertTrue(set(self.node.calls) <= set(E.ALLOWED_RPC), set(self.node.calls) - set(E.ALLOWED_RPC))




# ---- add-ons ----------------------------------------------------------------
import contextlib
import io
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))


class AddonTests(unittest.TestCase):
    def setUp(self):
        self.node = FakeNode()
        self.node.set_chain(build_chain("a", 4))
        self.idx = E.Index(os.path.join(tempfile.mkdtemp(), "t.sqlite3"))
        ix = E.Indexer(self.idx, self.node.port)
        ix.sync_once()
        self.ex = E.Explorer(self.node.port, self.idx, ix)
        self.dir = tempfile.mkdtemp()
        self.servers = []

    def tearDown(self):
        for s, t in self.servers:
            s.shutdown()
            s.server_close()
        E.ADDON_NAV.clear()

    def write(self, name, text):
        with open(os.path.join(self.dir, name), "w") as f:
            f.write(text)

    def serve(self, addons=True, html=True, options=None, directory=None):
        E.ADDON_NAV.clear()
        app = E.App(self.ex, 0, html)
        app.addon_options = options or {}
        if addons:
            with contextlib.redirect_stderr(io.StringIO()):
                E.load_addons(app, directory or self.dir)
        srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), E.make_handler(app))
        t = threading.Thread(target=srv.serve_forever, daemon=True)
        t.start()
        self.servers.append((srv, t))
        return app, "http://127.0.0.1:%d" % srv.server_address[1]

    def get(self, url, host=None):
        req = urllib.request.Request(url, headers={"Host": host} if host else {})
        try:
            with urllib.request.urlopen(req, timeout=10) as r:
                return r.status, r.read().decode(), dict(r.headers)
        except urllib.error.HTTPError as e:
            return e.code, e.read().decode(), dict(e.headers)

    GOOD = '''
def register(app):
    def body(q):
        return "<h1>Hello %s</h1><p>%s</p>" % (app.esc("<b>"), app.explorer.status()["height"])
    app.add_page("/hello", body, nav_label="Hello")
    app.add_api("", lambda q, parts: {"addon": app.name, "rpc_height": app.rpc("getblockchaininfo")["height"]}, "hello json")
    app.add_api("/echo", lambda q, parts: {"parts": parts, "q": q.get("x", [None])[0]}, "echo")
'''

    def test_loading_pages_api_nav_and_llms(self):
        self.write("hello.py", self.GOOD)
        self.write("_skipped.py", "raise RuntimeError('must not be loaded')")
        self.write("notes.txt", "ignored")
        app, base = self.serve()
        self.assertEqual([(e["file"], e["status"]) for e in app.addon_status], [("hello.py", "loaded")])
        code, body, hdr = self.get(base + "/hello")
        self.assertEqual(code, 200)
        self.assertIn("Hello &lt;b&gt;", body)             # escaped by the add-on
        self.assertIn('>Hello</a>', body)  # nav link
        self.assertIn("default-src 'none'", hdr.get("Content-Security-Policy", ""))
        self.assertNotIn("<script", body.lower())
        code, body, _ = self.get(base + "/api/addon/hello")
        self.assertEqual((code, json.loads(body)["rpc_height"]), (200, 3))
        code, body, _ = self.get(base + "/api/addon/hello/echo?x=1")
        self.assertEqual(json.loads(body), {"parts": [], "q": "1"})
        code, body, _ = self.get(base + "/api/addons")
        self.assertEqual(json.loads(body)["addons"][0]["status"], "loaded")
        code, body, _ = self.get(base + "/addons")
        self.assertEqual(code, 200)
        self.assertIn("hello.py", body)
        code, body, _ = self.get(base + "/llms.txt")
        self.assertIn("/api/addon/hello", body)
        self.assertIn("hello json", body)
        self.assertEqual(self.get(base + "/hello", host="evil.example")[0], 403)
        self.assertEqual(self.get(base + "/api/addon/hello/nope")[0], 404)

    def test_failure_isolation(self):
        self.write("a_broken.py", "def register(app):\n    raise RuntimeError('boom')\n")
        self.write("b_syntax.py", "def register(app:\n")
        self.write("c_noregister.py", "x = 1\n")
        self.write("d_exit.py", "import sys\nsys.exit(3)\n")
        self.write("e_reserved.py", "def register(app):\n    app.add_page('/blocks', lambda q: 'x')\n")
        self.write("f_rpc.py", "def register(app):\n    app.add_api('', lambda q, p: app.rpc('sendrawtransaction', hex='00'))\n")
        self.write("z_good.py", self.GOOD)
        app, base = self.serve()
        st = {e["file"]: e for e in app.addon_status}
        for f in ("a_broken.py", "b_syntax.py", "c_noregister.py", "d_exit.py", "e_reserved.py"):
            self.assertEqual(st[f]["status"], "failed", f)
        self.assertIn("boom", st["a_broken.py"]["error"])
        self.assertEqual(st["z_good.py"]["status"], "loaded")
        self.assertEqual(self.get(base + "/hello")[0], 200)          # explorer still serves
        self.assertEqual(self.get(base + "/")[0], 200)
        self.assertEqual(self.get(base + "/blocks")[0], 200)         # reserved route untouched
        code, body, _ = self.get(base + "/addons")
        self.assertIn("failed", body)
        self.assertIn("boom", body)
        code, body, _ = self.get(base + "/api/addon/f_rpc")          # allowlist still enforced for add-ons
        self.assertEqual(code, 502)
        self.assertIn("allowlist", body)
        code, body, _ = self.get(base + "/llms.txt")
        self.assertIn("a_broken: failed to load", body)

    def test_runtime_error_in_handler_is_contained(self):
        self.write("bad.py", "def register(app):\n    app.add_page('/bad', lambda q: 1 / 0)\n"
                             "    app.add_api('', lambda q, p: 1 / 0)\n")
        app, base = self.serve()
        self.assertEqual(self.get(base + "/bad")[0], 502)
        self.assertEqual(self.get(base + "/api/addon/bad")[0], 502)
        self.assertEqual(self.get(base + "/")[0], 200)

    def test_no_addons(self):
        self.write("hello.py", self.GOOD)
        app, base = self.serve(addons=False)
        self.assertEqual(app.addon_status, [])
        self.assertEqual(self.get(base + "/hello")[0], 404)
        self.assertEqual(self.get(base + "/api/addon/hello")[0], 404)
        code, body, _ = self.get(base + "/")
        self.assertNotIn("/hello", body)
        code, body, _ = self.get(base + "/llms.txt")
        self.assertNotIn("## Add-ons", body)

    def test_api_only_mode(self):
        self.write("hello.py", self.GOOD)
        app, base = self.serve(html=False)
        self.assertEqual(self.get(base + "/api/addon/hello")[0], 200)
        self.assertEqual(self.get(base + "/hello")[0], 404)
        self.assertEqual(self.get(base + "/addons")[0], 404)
        self.assertNotIn(("/addons", "Add-ons"), E.ADDON_NAV)

    def test_missing_addons_dir_is_fine(self):
        app, base = self.serve(directory=os.path.join(self.dir, "does-not-exist"))
        self.assertEqual(app.addon_status, [])
        self.assertEqual(self.get(base + "/")[0], 200)

    def test_dashboard_route(self):
        app, base = self.serve(directory=os.path.join(HERE, "addons"), options={"watch": A2})
        st = {e["file"]: e["status"] for e in app.addon_status}
        self.assertEqual(st.get("dashboard.py"), "loaded")
        code, body, _ = self.get(base + "/dashboard")
        self.assertEqual(code, 200)
        self.assertIn('http-equiv="refresh" content="30"', body)
        for label in ("Height", "Est. network hashrate", "Avg block time", "Difficulty (vs genesis)",
                      "Peers", "Mempool", "Last 10 blocks", "Watched address"):
            self.assertIn(label, body)
        self.assertIn(">Dashboard</a>", body)
        self.assertNotIn("<script", body.lower())
        code, body, _ = self.get(base + "/api/addon/dashboard")
        d = json.loads(body)
        s = self.ex.status()
        self.assertEqual(d["height"], s["height"])
        self.assertEqual(d["network_hashrate_hps"], s["network_hashrate_hps"])
        self.assertEqual(d["avg_block_time_s"], s["avg_block_time_s"])
        self.assertEqual(d["difficulty_vs_genesis"], s["difficulty_vs_genesis"])
        self.assertEqual(d["watch"]["address"], A2)
        self.assertEqual(d["watch"]["balance"], 1_000_000_000)
        self.assertLessEqual(len(d["last_blocks"]), 10)

    def test_dashboard_without_index(self):
        saved = self.ex.index
        self.ex.index = None
        try:
            app, base = self.serve(directory=os.path.join(HERE, "addons"), options={"watch": A2})
            d = json.loads(self.get(base + "/api/addon/dashboard")[1])
            self.assertIn("index is off", d["watch"]["note"])
            self.assertEqual(self.get(base + "/dashboard")[0], 200)
        finally:
            self.ex.index = saved

class BannerTests(unittest.TestCase):
    def setUp(self):
        self.saved = dict(E.BANNER_SETTINGS)
        self.saved_file = E.BANNER_FILE
        self.dir = tempfile.mkdtemp()
        E.BANNER_SETTINGS.update(enabled=True, file=None)
        E.BANNER_FILE = os.path.join(self.dir, "banners.json")   # does not exist: built-in list

    def tearDown(self):
        E.BANNER_SETTINGS.clear()
        E.BANNER_SETTINGS.update(self.saved)
        E.BANNER_FILE = self.saved_file

    def write(self, data, name="banners.json"):
        path = os.path.join(self.dir, name)
        with open(path, "w") as f:
            f.write(data if isinstance(data, str) else json.dumps(data))
        return path

    def test_builtin_list_when_no_file(self):
        items = E.load_banners()
        self.assertEqual(len(items), 8)
        self.assertEqual(items[4][0], "Questions? The announcement thread.")
        self.assertIn(("Follow @Q512coin on X.", "https://x.com/Q512coin"), items)
        self.assertTrue(all(u.startswith("https://") for _, u in items))
        self.assertIn('class="rotbanner"', E.page("t", "<p>x</p>"))

    def test_rotation_by_time(self):
        seen = [E.rotbanner_html(60 * m) for m in range(9)]
        texts = [E.load_banners()[m % 8][0] for m in range(9)]
        for html_out, text in zip(seen, texts):
            self.assertIn(">" + text + "</a>", html_out)
        self.assertEqual(seen[0], seen[8])
        self.assertEqual(len(set(seen)), 8)

    def test_custom_file_replaces_and_is_escaped(self):
        self.write([{"text": "<b>Mine</b> & yours", "url": "https://example.com/?a=1&b=2"},
                    {"text": "plain", "url": "http://example.com/"},
                    {"text": "js", "url": "javascript:alert(1)"},
                    {"text": "quote", "url": 'https://example.com/"onmouseover="x'}])
        self.assertEqual(E.load_banners(), [("<b>Mine</b> & yours", "https://example.com/?a=1&b=2")])
        out = E.rotbanner_html(0)
        self.assertIn("&lt;b&gt;Mine&lt;/b&gt; &amp; yours", out)
        self.assertIn('href="https://example.com/?a=1&amp;b=2"', out)
        self.assertNotIn("<b>", out)
        other = self.write([{"text": "Other file", "url": "https://example.org/"}], "other.json")
        E.BANNER_SETTINGS["file"] = other
        self.assertIn("Other file", E.rotbanner_html(0))

    def test_empty_invalid_or_disabled_shows_nothing(self):
        self.write([])
        self.assertEqual(E.rotbanner_html(0), "")
        self.assertNotIn('class="rotbanner"', E.page("t", "<p>x</p>"))
        self.write("{not json")
        self.assertEqual(E.rotbanner_html(0), "")
        os.remove(E.BANNER_FILE)
        E.BANNER_SETTINGS["file"] = os.path.join(self.dir, "missing.json")   # explicit path missing
        self.assertEqual(E.rotbanner_html(0), "")
        E.BANNER_SETTINGS.update(file=None, enabled=False)
        self.assertEqual(E.rotbanner_html(0), "")

    def test_flags_and_env(self):
        import subprocess
        env = dict(os.environ)
        env.pop("Q512_NO_BANNER", None)
        env.pop("Q512_BANNERS", None)
        out = subprocess.run([sys.executable, os.path.join(HERE, "explorer.py"), "--help"],
                             capture_output=True, text=True, env=env)
        self.assertEqual(out.returncode, 0)
        self.assertIn("--no-banner", out.stdout)
        self.assertIn("--banners", out.stdout)
        with open(os.path.join(HERE, "explorer.py")) as f:
            src = f.read()
        self.assertIn('BANNER_SETTINGS["file"] = a.banners', src)
        self.assertIn('os.environ.get("Q512_NO_BANNER"', src)


class BannerServerTests(unittest.TestCase):
    def setUp(self):
        self.saved = dict(E.BANNER_SETTINGS)
        self.node = FakeNode()
        self.node.set_chain(build_chain("a", 3))
        self.ex = E.Explorer(self.node.port, None, None)
        E.ADDON_NAV.clear()
        self.app = E.App(self.ex, 0, True)
        self.app.addon_options = {}
        d = tempfile.mkdtemp()
        with open(os.path.join(d, "hello.py"), "w") as f:
            f.write("def register(app):\n    app.add_page('/hello', lambda q: '<h1>Hi</h1>')\n")
        with contextlib.redirect_stderr(io.StringIO()):
            E.load_addons(self.app, d)
        self.srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), E.make_handler(self.app))
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        self.base = "http://127.0.0.1:%d" % self.srv.server_address[1]

    def tearDown(self):
        self.srv.shutdown()
        self.srv.server_close()
        self.node.srv.shutdown()
        self.node.srv.server_close()
        E.ADDON_NAV.clear()
        E.BANNER_SETTINGS.clear()
        E.BANNER_SETTINGS.update(self.saved)

    def get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=10) as r:
            return r.read().decode(), dict(r.headers)

    def test_banner_on_pages_and_addons_under_csp(self):
        E.BANNER_SETTINGS.update(enabled=True, file=None)
        for path in ("/", "/blocks", "/peers", "/hello"):
            body, hdr = self.get(path)
            self.assertIn('class="rotbanner"', body, path)
            self.assertLess(body.index('class="search"'), body.index('class="rotbanner"'), path)
            self.assertNotIn("<script", body.lower(), path)
            self.assertIn("default-src 'none'", hdr.get("Content-Security-Policy", ""))
        E.BANNER_SETTINGS["enabled"] = False
        self.assertNotIn('class="rotbanner"', self.get("/")[0])


if __name__ == "__main__":
    unittest.main(verbosity=2)
