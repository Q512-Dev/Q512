# local-explorer

A local, read-only block explorer for your own `q512d`. One Python 3 file, standard
library only. It serves HTML pages and a JSON API on `127.0.0.1:51290` and talks to
the node only through a fixed allowlist of read-only RPC calls. It cannot spend, sign,
mine or decrypt cargo. The audience is people with skills, and bots.

Starting from scratch? [AI-SETUP.md](../../../AI-SETUP.md) is a prompt to give your AI
that installs the node (or a seed, or a miner) plus this explorer and QBot.

    python3 explorer.py                       # http://127.0.0.1:51290/  (node RPC 51213)
    python3 explorer.py --rpc-port 51213 --web-port 51290 --index ./q512-explorer.sqlite3
    python3 explorer.py --no-index            # layer 3 off
    python3 explorer.py --api-only            # layer 2 off
    python3 test_explorer.py                  # offline tests, fake node, no q512d needed

The node RPC has no password or cookie and listens on 127.0.0.1 only (`docs/rpc.md`),
so there are no credentials to configure. Defaults: `--rpc-port` / `Q512_RPC_PORT`
51213, `--web-port` / `Q512_EXPLORER_PORT` 51290, `--index` / `Q512_EXPLORER_INDEX`
`./q512-explorer.sqlite3`. The web server binds loopback only (`--bind` accepts only
loopback names), refuses requests whose `Host` is not `127.0.0.1`, `localhost` or `::1`,
and sends `Content-Security-Policy: default-src 'none'`: the pages have no scripts. To
use it from another machine, use an SSH tunnel; do not expose it.

## Windows quick start

Tested on Windows with PowerShell 5.1 and the Q512 wallet running (it is the node).
Windows uses `py` instead of `python3`, and `curl.exe` instead of `curl`.

1. Install Python once, if `py --version` doesn't print a version:

       winget install -e --id Python.Python.3.12

   Then close PowerShell and open a new window. If `python` still opens the Microsoft
   Store, use `py`; it skips that shortcut.

2. Download the explorer and the starter dashboard:

       mkdir $HOME\q512-explorer\addons -Force; cd $HOME\q512-explorer
       curl.exe -LO https://raw.githubusercontent.com/Q512-Dev/Q512/main/contrib/cargo-templates/local-explorer/explorer.py
       curl.exe -LO https://raw.githubusercontent.com/Q512-Dev/Q512/main/contrib/cargo-templates/local-explorer/logo-96.png
       curl.exe -Lo addons\dashboard.py https://raw.githubusercontent.com/Q512-Dev/Q512/main/contrib/cargo-templates/local-explorer/addons/dashboard.py

3. Run it and leave the window open:

       py explorer.py

4. Open http://127.0.0.1:51290/dashboard in your browser. It works while the wallet is
   still syncing and catches up with it.

## Layers

Built from the inside out. Each layer works without the ones around it.

| Layer | What | Switch |
|---|---|---|
| 1. core | RPC client with allowlist, the `Explorer` data methods, JSON API, `/llms.txt` | always on |
| 2. HTML | pages rendered from the same dicts as the API | `--api-only` turns off |
| 3. index | SQLite: txid lookup, address balance and history, cargo feed | `--no-index` turns off |

Everything past layer 3 (alerts, cargo watchers, dashboards, bots) is left to you; see
[Extending](#extending).

## Layer 1: allowlist and API

`ALLOWED_RPC` in `explorer.py` maps each permitted method to the parameters it may carry,
each with a validator. Anything else raises `RpcError` before a socket is opened.
Allowed: `getblockchaininfo`, `getmininginfo`, `getpeerinfo`, `version`, `getblock`
(`hash` or `height`, `verbosity` 0 or 1), `gettransaction`, `getaddressbalance`, `getrichlist`, `listcargo` (no `includehex`). Not allowed, among others:
every wallet call, `sendrawtransaction`, `submitblock`, `getblocktemplate`, `addnode`,
`setupnp`, `waitfornewblock`, `getblock` verbosity 2 (raw hex), and a parameter named
`method` (so a parameter can never replace the method). `test_explorer.py` pins this.

The node has no mempool listing and no txid index. So `/api/mempool` is a count only, and
`/api/tx/<txid>` needs layer 3 (or `?height=N` / `?blockhash=H`).

Amounts are base units (1 Q512 = 100,000,000) with a `*_q512` decimal string beside them.
Errors are `{"error": "...", "status": N}` with the matching HTTP status. `/llms.txt`
(same text at `/api/help`) is the plain-text description an AI should read first.

| Endpoint | Returns |
|---|---|
| `/api/status` | height, tip hash, difficulty, estimated hashrate, mempool count, node sync, index state |
| `/api/blocks?limit=20&before=H` | newest-first block summaries (limit 1..500) |
| `/api/block/<height or hash>` | block with all txs: inputs, outputs, cargo present/size |
| `/api/tx/<txid>` | tx, confirmations, resolved input addresses, spent-by per output, cargo from/to |
| `/api/address/<addr>?limit=25&offset=0` | balance, received, sent, tx history, cargo txs, `matches_node` |
| `/api/cargo?address=A&since_height=H&order=asc&limit=50` | cargo txs, sizes only |
| `/api/peers` | peers with software version; v1.0.3+ report it, older show `1.0.2 or older` |
| `/api/mempool` | unconfirmed tx count |
| `/api/richlist?count=25` | node's `getrichlist` |
| `/api/summary?blocks=100` | interval, hashrate, tx and cargo counts, top miners over the last N blocks |
| `/api/search?q=` | classifies a height, hash or address and returns its URL |
| `/api/wait?height=H&timeout=25` | long poll (max 30 s) until the tip is above H |

`/api/status` uses the public explorer's estimate, so the numbers match at the same height:
take the newest up to 11 blocks with height >= 1 (up to 10 intervals); `avg_block_time_s` =
time span / intervals; `network_hashrate_hps` = sum of expected hashes per block
(`2^256 / (target + 1)`) of the newer block of each interval, divided by the span.
`difficulty_vs_genesis` = expected hashes per block at the next-block bits / the same at
genesis bits `0x1e011e54`. `/api/status` also reports `next_bits`, `genesis_hash`,
`avg_block_time_s`. `difficulty` (relative to the PoW limit `0x1f00ffff`) is kept for
compatibility. `/api/summary` averages over its own `blocks` window instead.
Node connections and mempool count are this node's own values, so they differ from the
public explorer's. Miner is the first
coinbase output address; coinbase total includes fees.

## Layer 2: pages

`/` home, `/blocks`, `/block/<id>`, `/tx/<txid>`, `/address/<addr>`, `/cargo`, `/peers`,
`/mempool`, `/richlist`, `/search?q=`. Server-side rendered, no external fonts or CDNs, all
dynamic text HTML-escaped. A cargo tx shows ciphertext and KEM sizes, never content.

## Layer 3: the index

A SQLite file (WAL mode) built by one thread. First start scans the chain with `getblock`
(verbosity 1) and, for blocks that carry cargo, `listcargo` for that one block (sender and
recipients). After that it polls every 3 s. Tables: `blocks`, `txs`, `outputs` (with
`spent_txid`), `cargo`, `cargo_to`, `meta`.

Reorgs: each pass finds the newest height where the index's block hash equals the node's,
deletes everything above it (including un-marking spends), and re-scans forward. A block
whose parent does not match the stored parent triggers the same rollback mid-scan.
`reorgs_seen` in `/api/status` counts them. The address page's `matches_node` compares
the index balance with the node's `getaddressbalance` when both are at the same height.

The index is a cache of public chain data. Delete the file any time and it rebuilds. A
schema change is refused with a message rather than migrated. Address-less outputs are
stored but belong to no address.

## Extending

Add an endpoint: write a method on `Explorer` that returns a dict (use `self.call(...)`
for RPC, `self.index` for SQLite), add one `if name == ...` branch in `App.api`, and, if
you want a page, a `render_*` function and a branch in `App.html_page`. If you need another
RPC method, add it to `ALLOWED_RPC` with validators and a test; keep it read-only.

Ideas for outer layers (not built here):

- cargo watcher: poll `/api/cargo?address=A&since_height=LAST&order=asc`, or loop on `/api/wait`
- alerts: tip age (`tip_age_seconds`), peer count, a reorg (`index.reorgs_seen` changes)
- dashboards: any static page can read the API (see `--allow-origin` below)
- exports: address history to CSV, rich list snapshots over time
- many bots: the API is stateless GET; run one explorer per node and share it on loopback

Cargo content never passes through the explorer. A bot that also holds a wallet reads cargo
with Agent-Safe `cargo.read` (`../AI-AGENT-GUIDE.md`) and treats it as untrusted data.

## QBot and other local AI

[QBot](https://github.com/Q512-Dev/qbot) is a read-only local AI beside your node. It reads
the node over JSON-RPC on `127.0.0.1:51213` and serves its own dashboard and `tools/`
pages from `127.0.0.1:51280`. The explorer is a second local, read-only service that
adds what QBot's tools do not have: history of any address, tx lookup, cargo feed, block
summaries. Both stay on loopback and neither can move coins.

Ways to point them at each other:

1. **Any local AI with a fetch or shell tool.** Give it `http://127.0.0.1:51290/llms.txt`.
   Example prompt: *"Read /llms.txt from the explorer. Then fetch /api/summary?blocks=100
   and /api/blocks?limit=20 and summarize the last 100 blocks: block interval, hashrate
   trend, how many transactions carried cargo, and whether one miner dominates."*
2. **HTML tools built with QBot.** QBot's pages can only `fetch()` QBot's own origin, and the
   explorer sends no CORS headers by default. Start the explorer with
   `--allow-origin http://127.0.0.1:51280` (one loopback origin, `/api/` only), then a page
   saved in QBot's `tools/` folder can `fetch("http://127.0.0.1:51290/api/cargo?...")`. A
   starter prompt for QBot's model (untested; QBot's README notes the 7B model usually needs
   one correction round):

       Write one HTML file with inline CSS and JS, no libraries. Every 15 seconds fetch
       http://127.0.0.1:51290/api/status and http://127.0.0.1:51290/api/blocks?limit=10 and
       show height, difficulty, hashrate, and a table of the 10 blocks (height, age in
       minutes, tx count, cargo count). Show an error line if a fetch fails. Fields:
       status.height, status.difficulty, status.network_hashrate, blocks[].height,
       blocks[].time (unix seconds), blocks[].ntx, blocks[].ncargo.

3. **Agents polling for cargo.** *"Watch my address and tell me when cargo arrives"* becomes:
   keep `LAST` (start with the current `height` from `/api/status`), then every minute fetch
   `/api/cargo?address=ADDR&since_height=LAST&order=asc`. For each item report txid, height
   and `ciphertext_bytes`, set `LAST` to the highest height seen. Do not try to read it: only
   the owner's wallet can decrypt cargo. The agent says that cargo arrived, nothing more.

`/api/status` has `node` and `index` blocks so a bot can tell "node still syncing" from "index
still building" before it trusts a number.

## Limits

- No mempool contents or unconfirmed-tx lookup: `q512d` exposes only a count.
- The index follows the node's active chain. While the node is still syncing, the explorer
  shows what the node has.
- Immature coinbase outputs count in an address balance; the node's own `getaddressbalance`
  is the cross-check.
- Peers shown are your node's own connections, including their IP addresses. Use
  `--mask-peer-ips` before sharing a screenshot.
- Single-process `ThreadingHTTPServer`: fine for you and your bots, not for the public internet.

## Banner

Every HTML page that uses the explorer's layout, add-on pages included, shows one slim banner line
under the search box. It rotates through a list, changing once a minute. There is no JavaScript.

- **Default:** if there is no `banners.json` next to `explorer.py`, a built-in list of 8 links is
  shown (the AI installer, the local explorer, q512.dev, @Q512coin on X, the GitHub repo and the
  announcement thread).
- **Replace it:** create `banners.json` next to `explorer.py`, or pass `--banners FILE` (or set
  `Q512_BANNERS=FILE`). The file is a JSON list of `{"text": "...", "url": "https://..."}`:

```json
[
  {"text": "My project page.", "url": "https://example.com/"},
  {"text": "My node's status.", "url": "https://example.com/status"}
]
```

  The text is HTML-escaped, and entries whose URL does not start with `https://` are skipped. Changes
  to the file show up on the next page load; no restart is needed.
- **Remove it:** start with `--no-banner` (or `Q512_NO_BANNER=1`), or put an empty list (`[]`) in
  `banners.json`. A `--banners` file that does not exist also shows nothing.

## Add-ons

Add-ons are single `.py` files in `addons/` next to `explorer.py` (override with `--addons-dir DIR`,
disable with `--no-addons`). At startup every `*.py` not starting with `_` is loaded, sorted by name,
and its `register(app)` is called. Restart the explorer after adding or changing a file.

`app` gives an add-on:

| Call | Effect |
|---|---|
| `app.add_page(path, handler, nav_label=None, refresh=None)` | HTML page at `path`; `handler(query)` returns the body, wrapped in the explorer's layout. `nav_label` adds a nav link. `refresh` sets a meta refresh in seconds |
| `app.add_api(path, handler, description="")` | JSON endpoint at `/api/addon/<name><path>` (`path=""` is the add-on root); `handler(query, parts)` returns a dict |
| `app.rpc(method, **params)` | read-only node RPC, same allowlist as the explorer |
| `app.explorer`, `app.index` | the data layer (`status()`, `blocks()`, `block()`, ...) and the SQLite index (`None` with `--no-index`) |
| `app.options` | `{"watch": address or None}` from `--watch` / `Q512_WATCH` |
| `app.esc`, `app.q512`, `app.ago`, `app.short` | formatting helpers |

Rules: built-in paths (`/blocks`, `/peers`, ...) are reserved; page paths must be unique. A failing
add-on is logged to stderr and listed on `/addons` (JSON: `/api/addons`); the explorer keeps running.
With `--api-only` the JSON endpoints of add-ons still work and their HTML pages are off. Loaded add-on
endpoints are listed at the end of `/llms.txt`. Add-on pages get the same strict CSP (no scripts) and
Host check as the rest. Only install add-ons you trust: they run inside the explorer process.

Minimal add-on, save as `addons/tip_age.py`:

```python
def register(app):
    def data(q, parts):
        st = app.explorer.status()
        return {"height": st["height"], "tip_age_seconds": st["tip_age_seconds"]}

    def body(q):
        d = data(None, None)
        return "<h1>Tip age</h1><p>Height %s, last block %s s ago.</p>" % (d["height"], d["tip_age_seconds"])

    app.add_api("", data, "tip height and age of the last block")
    app.add_page("/tip-age", body, nav_label="Tip age", refresh=30)
```

Then open `/tip-age` and `/api/addon/tip_age`.

Starter dashboard: `addons/dashboard.py` adds `/dashboard` (refreshes every 30 s) and
`/api/addon/dashboard`. It ships in `addons/`. To install or update it:

    mkdir -p addons && curl -Lo addons/dashboard.py https://raw.githubusercontent.com/Q512-Dev/Q512/main/contrib/cargo-templates/local-explorer/addons/dashboard.py

Watch one address on the dashboard with `--watch q5EXAMPLE...` or `Q512_WATCH=q5EXAMPLE...`. Its
balance comes from the index; with `--no-index` the node's `getaddressbalance` is used and the page
says the index is off.

### Your first add-on, built with AI

Running the v1.0.4 wallet (or `q512d`), the explorer, and QBot or any AI assistant?
Congratulations, you're a builder. Paste this prompt into your AI, change the last line to
what you want, and save the file it gives you into `addons/`:

    You are writing one add-on file for the Q512 local explorer. Read the "Add-ons" section
    of this README first:
    https://raw.githubusercontent.com/Q512-Dev/Q512/main/contrib/cargo-templates/local-explorer/README.md
    and use addons/dashboard.py from the same folder as a working example.
    Rules:
    - One Python 3 file, standard library only. It defines register(app).
    - Pages are built in Python and returned as HTML strings. No JavaScript, no external
      CSS, fonts or images: the explorer's security policy blocks them.
    - Escape every value from the chain with app.esc() before putting it in HTML.
    - Read data only through app.explorer, app.index or app.rpc(). Never ask for, read or
      store wallet keys, passwords, seed phrases or cargo plaintext. Never send data off
      this computer.
    - Add a JSON endpoint with app.add_api() for every page, so bots can use it too.
    - Keep it under 150 lines and explain at the top what it does.
    Build me: a page that shows the last 50 blocks as a simple bar chart of block times.

Restart the explorer and your page shows up in the nav. If it breaks, the explorer keeps
running and `/addons` shows the error: paste that back to your AI and ask it to fix it.
Built something good? Show it in the forum thread; the best add-ons get featured here.

That was beginner mode. Expert mode is still in the box. 512 bytes, sealed, and only the right key opens it.
