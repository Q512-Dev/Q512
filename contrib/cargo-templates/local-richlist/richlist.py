#!/usr/bin/env python3
"""Local Q512 rich list from your own node (Python 3 standard library only).

Talks only to q512d on 127.0.0.1 (getrichlist, getaddressbalance,
getblockchaininfo). The node's RPC listens on 127.0.0.1 only and has no
password or cookie (docs/rpc.md). This script never opens a wallet and never
asks for keys or passwords.

    python3 richlist.py                          # top 25 as a table
    python3 richlist.py --count 100 --csv top.csv --json top.json
    python3 richlist.py --address q5...          # one address
    python3 richlist.py --serve                  # page on http://127.0.0.1:8512/
"""
import argparse
import csv
import http.server
import json
import os
import socket
import sys
import time
import urllib.parse

COIN = 100_000_000
# Consensus emission (src/consensus/consensus.hpp): 25 Q512 per block, x4/5
# every 262,800 blocks, floor 1 Q512. Genesis (height 0) claims nothing.
INITIAL_SUBSIDY = 25 * COIN
TAIL_SUBSIDY = COIN
EPOCH = 262_800
DEFAULT_RPC_PORT = 51213
DEFAULT_WEB_PORT = 8512
MAX_COUNT = 250


class RpcError(Exception):
    pass


def rpc(port, method, timeout=20, **params):
    """One JSON request over TCP to 127.0.0.1; the reply is HTTP + JSON."""
    body = json.dumps(dict(params, method=method)).encode()
    try:
        with socket.create_connection(("127.0.0.1", port), timeout) as s:
            s.sendall(body)
            s.shutdown(socket.SHUT_WR)
            data = b""
            while True:
                chunk = s.recv(65536)
                if not chunk:
                    break
                data += chunk
    except OSError as e:
        raise RpcError("cannot reach q512d on 127.0.0.1:%d (%s)" % (port, e))
    start = data.find(b"{")
    if start < 0:
        raise RpcError("no JSON in the node reply")
    reply = json.loads(data[start:].decode())
    if "error" in reply:
        raise RpcError("%s: %s" % (method, reply["error"]))
    return reply.get("result", reply)


def q512(units):
    return "%d.%08d" % divmod(int(units), COIN)


def scheduled_issued(height):
    """Subsidy scheduled for heights 1..height (an upper bound on issuance)."""
    total, h = 0, 1
    while h <= height:
        subsidy = INITIAL_SUBSIDY
        for _ in range(h // EPOCH):
            subsidy = max(TAIL_SUBSIDY, subsidy * 4 // 5)
        last = min(height, (h // EPOCH + 1) * EPOCH - 1)
        total += subsidy * (last - h + 1)
        h = last + 1
    return total


def supply_info(port, rich):
    """(supply in base units, how it was found). Exact when every address fits
    in one getrichlist reply (max 250); otherwise the scheduled issuance."""
    total_addresses = int(rich["totaladdresses"])
    if total_addresses <= len(rich["entries"]) or total_addresses <= MAX_COUNT:
        full = rich if total_addresses <= len(rich["entries"]) else rpc(port, "getrichlist", count=MAX_COUNT)
        if int(full["totaladdresses"]) <= len(full["entries"]):
            return sum(int(e["balance"]) for e in full["entries"]), "sum of all address balances"
    return scheduled_issued(int(rich["height"])), "scheduled issuance (upper bound)"


def rich_list(port, count):
    if not 1 <= count <= MAX_COUNT:
        raise RpcError("count must be 1..%d" % MAX_COUNT)
    rich = rpc(port, "getrichlist", count=count)
    info = rpc(port, "getblockchaininfo")
    supply, how = supply_info(port, rich)
    entries = []
    for e in rich["entries"]:
        bal = int(e["balance"])
        entries.append({
            "rank": int(e["rank"]),
            "address": e["address"],
            "balance": bal,
            "balance_q512": q512(bal),
            "utxocount": int(e["utxocount"]),
            "percent_of_supply": round(bal * 100.0 / supply, 6) if supply else None,
        })
    return {
        "height": int(rich["height"]),
        "chain": info.get("chain"),
        "node_version": info.get("version"),
        "totaladdresses": int(rich["totaladdresses"]),
        "totalutxos": int(rich["totalutxos"]),
        "supply": supply,
        "supply_q512": q512(supply),
        "supply_source": how,
        "generated": int(time.time()),
        "entries": entries,
    }


def address_info(port, address):
    r = rpc(port, "getaddressbalance", address=address)
    out = {"address": r["address"], "balance": int(r["balance"]),
           "balance_q512": q512(r["balance"]), "utxocount": int(r["utxocount"]),
           "height": int(r["height"])}
    rich = rpc(port, "getrichlist", count=1)
    supply, how = supply_info(port, rich)
    out["percent_of_supply"] = round(out["balance"] * 100.0 / supply, 6) if supply else None
    out["supply_q512"], out["supply_source"] = q512(supply), how
    return out


def pct(v):
    return "-" if v is None else "%.4f" % v


def print_table(data):
    print("Q512 rich list from your local node: height %d, %d addresses, %d UTXOs"
          % (data["height"], data["totaladdresses"], data["totalutxos"]))
    print("supply %s Q512 (%s)" % (data["supply_q512"], data["supply_source"]))
    rows = data["entries"]
    width = max([len(e["address"] or "(non-standard)") for e in rows] + [7])
    print("%4s  %-*s  %20s  %6s  %9s" % ("rank", width, "address", "balance (Q512)", "utxos", "% supply"))
    for e in rows:
        print("%4d  %-*s  %20s  %6d  %9s" % (e["rank"], width, e["address"] or "(non-standard)",
                                           e["balance_q512"], e["utxocount"], pct(e["percent_of_supply"])))


def write_csv(path, data):
    with open(path, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["rank", "address", "balance_q512", "balance_base_units", "utxocount", "percent_of_supply"])
        for e in data["entries"]:
            w.writerow([e["rank"], e["address"] or "", e["balance_q512"], e["balance"],
                        e["utxocount"], pct(e["percent_of_supply"]) if e["percent_of_supply"] is not None else ""])


PAGE = r"""<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Q512 local rich list</title>
<style>
:root{--bg:#070605;--raised:#12100c;--inset:#0c0b09;--gold:#c9a44a;--bright:#e8c878;--deep:#8a6d2e;
--text:#e8e0d0;--muted:#a89878;--line:#2a2418}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);
font:15px/1.45 Georgia,"Times New Roman",serif}
header{padding:22px 28px 12px;border-bottom:1px solid var(--deep)}
h1{margin:0;font-weight:normal;letter-spacing:.04em;color:var(--bright);font-size:26px}
h1 small{color:var(--muted);font-size:14px;margin-left:10px;letter-spacing:0}
main{padding:18px 28px 40px}.stats{display:flex;flex-wrap:wrap;gap:12px;margin-bottom:16px}
.stat{background:var(--raised);border:1px solid var(--line);padding:8px 14px;min-width:150px}
.stat b{display:block;color:var(--gold);font-weight:normal;font-size:12px;text-transform:uppercase;letter-spacing:.08em}
.stat span{font-family:Consolas,"DejaVu Sans Mono",monospace;color:#fff4d0}
.bar{display:flex;flex-wrap:wrap;gap:10px;align-items:center;margin-bottom:14px;color:var(--muted)}
input,select,button{background:var(--inset);color:var(--text);border:1px solid var(--deep);padding:6px 8px;font:inherit}
button{color:var(--bright);cursor:pointer}input.addr{width:min(640px,100%);font-family:Consolas,monospace}
table{width:100%;border-collapse:collapse;background:var(--raised)}
th{color:var(--gold);font-weight:normal;text-align:left;border-bottom:1px solid var(--deep);padding:8px 10px}
td{padding:6px 10px;border-bottom:1px solid var(--line);font-family:Consolas,"DejaVu Sans Mono",monospace;font-size:13px}
td.n,th.n{text-align:right}td.rank{color:var(--bright)}tr:hover td{background:#1a1710}
.share{display:inline-block;height:8px;background:var(--gold);vertical-align:middle;margin-right:6px}
#msg{color:#e0a060;min-height:1.2em}footer{color:var(--muted);font-size:13px;margin-top:14px}
#lookup{margin-top:10px;font-family:Consolas,monospace}
</style></head><body>
<header><h1>Q512 local rich list <small>from your own node, 127.0.0.1 only</small></h1></header>
<main>
<div class="stats">
<div class="stat"><b>Height</b><span id="s-height">-</span></div>
<div class="stat"><b>Addresses</b><span id="s-addr">-</span></div>
<div class="stat"><b>UTXOs</b><span id="s-utxo">-</span></div>
<div class="stat"><b>Supply (Q512)</b><span id="s-supply">-</span></div>
<div class="stat"><b>Updated</b><span id="s-time">-</span></div>
</div>
<div class="bar">
<label>Show <select id="count"><option>10</option><option selected>25</option><option>50</option><option>100</option><option>250</option></select></label>
<label>Refresh every <select id="every"><option value="5">5 s</option><option value="15" selected>15 s</option><option value="60">60 s</option><option value="0">never</option></select></label>
<button id="now" type="button">Refresh now</button>
<input class="addr" id="addr" placeholder="Look up one address (q5...)">
<button id="look" type="button">Look up</button>
</div>
<div id="msg"></div><div id="lookup"></div>
<table><thead><tr><th class="n">Rank</th><th>Address</th><th class="n">Balance (Q512)</th><th class="n">UTXOs</th><th class="n">% of supply</th><th>Share</th></tr></thead>
<tbody id="rows"></tbody></table>
<footer id="foot">Data comes only from the q512d on this computer. Nothing is sent anywhere else.</footer>
</main>
<script>
"use strict";
var timer=null;
function el(id){return document.getElementById(id);}
function cell(tr,text,cls){var td=document.createElement("td");td.textContent=text;if(cls)td.className=cls;tr.appendChild(td);return td;}
function pct(v){return v===null||v===undefined?"-":v.toFixed(4);}
function load(){
  fetch("/api/richlist?count="+encodeURIComponent(el("count").value),{cache:"no-store"}).then(function(r){return r.json();}).then(function(d){
    if(d.error){el("msg").textContent=d.error;return;}
    el("msg").textContent="";
    el("s-height").textContent=d.height;el("s-addr").textContent=d.totaladdresses;el("s-utxo").textContent=d.totalutxos;
    el("s-supply").textContent=d.supply_q512;
    el("s-time").textContent=new Date(d.generated*1000).toLocaleTimeString();
    el("foot").textContent="Supply: "+d.supply_source+". Data comes only from the q512d on this computer. Nothing is sent anywhere else.";
    var tb=el("rows");tb.textContent="";
    var top=d.entries.length?d.entries[0].balance:1;
    d.entries.forEach(function(e){
      var tr=document.createElement("tr");
      cell(tr,e.rank,"n rank");cell(tr,e.address||"(non-standard)");
      cell(tr,e.balance_q512,"n");cell(tr,e.utxocount,"n");cell(tr,pct(e.percent_of_supply),"n");
      var td=cell(tr,"");var bar=document.createElement("span");bar.className="share";
      bar.style.width=Math.max(1,Math.round(140*e.balance/top))+"px";td.appendChild(bar);
      tb.appendChild(tr);
    });
  }).catch(function(e){el("msg").textContent="page cannot reach the local server: "+e;});
}
function schedule(){if(timer)clearInterval(timer);var s=parseInt(el("every").value,10);if(s>0)timer=setInterval(load,s*1000);}
function lookup(){
  var a=el("addr").value.trim();if(!a){el("lookup").textContent="";return;}
  fetch("/api/address?address="+encodeURIComponent(a),{cache:"no-store"}).then(function(r){return r.json();}).then(function(d){
    el("lookup").textContent=d.error?d.error:(d.address+": "+d.balance_q512+" Q512, "+d.utxocount+" UTXOs, "+pct(d.percent_of_supply)+"% of supply");
  }).catch(function(e){el("lookup").textContent=String(e);});
}
el("now").onclick=load;el("count").onchange=load;el("every").onchange=schedule;el("look").onclick=lookup;
el("addr").onkeydown=function(ev){if(ev.key==="Enter")lookup();};
load();schedule();
</script></body></html>
"""


class Handler(http.server.BaseHTTPRequestHandler):
    server_version = "q512-local-richlist"
    rpc_port = DEFAULT_RPC_PORT

    def log_message(self, fmt, *args):
        pass

    def _host_ok(self):
        # Refuse DNS-rebinding requests that arrive with some other Host name.
        host = (self.headers.get("Host") or "").rsplit(":", 1)[0].strip("[]").lower()
        return host in ("127.0.0.1", "localhost")

    def _send(self, code, body, ctype):
        data = body.encode() if isinstance(body, str) else body
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Security-Policy", "default-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if not self._host_ok():
            return self._send(403, "forbidden host", "text/plain; charset=utf-8")
        url = urllib.parse.urlsplit(self.path)
        q = urllib.parse.parse_qs(url.query)
        try:
            if url.path in ("/", "/index.html"):
                return self._send(200, PAGE, "text/html; charset=utf-8")
            if url.path == "/api/richlist":
                count = int(q.get("count", ["25"])[0])
                return self._send(200, json.dumps(rich_list(self.rpc_port, count)), "application/json")
            if url.path == "/api/address":
                addr = q.get("address", [""])[0].strip()
                return self._send(200, json.dumps(address_info(self.rpc_port, addr)), "application/json")
            return self._send(404, "not found", "text/plain; charset=utf-8")
        except (RpcError, ValueError) as e:
            return self._send(200, json.dumps({"error": str(e)}), "application/json")


def serve(rpc_port, web_port):
    Handler.rpc_port = rpc_port
    httpd = http.server.ThreadingHTTPServer(("127.0.0.1", web_port), Handler)
    print("local rich list: http://127.0.0.1:%d/  (node RPC 127.0.0.1:%d, Ctrl+C to stop)" % (web_port, rpc_port))
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()


def main(argv=None):
    p = argparse.ArgumentParser(description="Local Q512 rich list from your own node (127.0.0.1 only).")
    p.add_argument("--rpc-port", type=int, default=int(os.environ.get("Q512_RPC_PORT", DEFAULT_RPC_PORT)),
                   help="q512d RPC port (default 51213, or Q512_RPC_PORT)")
    p.add_argument("--count", type=int, default=25, help="rows, 1..250 (default 25)")
    p.add_argument("--address", help="show one address instead of the list (getaddressbalance)")
    p.add_argument("--csv", metavar="FILE", help="also write the list as CSV")
    p.add_argument("--json", metavar="FILE", help="also write the list (or the address) as JSON")
    p.add_argument("--serve", action="store_true", help="serve the HTML view on 127.0.0.1")
    p.add_argument("--web-port", type=int, default=DEFAULT_WEB_PORT, help="port for --serve (default 8512)")
    a = p.parse_args(argv)
    try:
        if a.serve:
            serve(a.rpc_port, a.web_port)
            return 0
        if a.address:
            d = address_info(a.rpc_port, a.address)
            print("%s\n  balance %s Q512 (%d base units)\n  utxos   %d\n  height  %d\n  share   %s%% of supply (%s)"
                  % (d["address"], d["balance_q512"], d["balance"], d["utxocount"], d["height"],
                     pct(d["percent_of_supply"]), d["supply_source"]))
        else:
            d = rich_list(a.rpc_port, a.count)
            print_table(d)
            if a.csv:
                write_csv(a.csv, d)
                print("wrote %s" % a.csv)
        if a.json:
            with open(a.json, "w") as f:
                json.dump(d, f, indent=2)
                f.write("\n")
            print("wrote %s" % a.json)
    except (RpcError, ValueError) as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
