"""Dashboard add-on for the Q512 local explorer: /dashboard and /api/addon/dashboard.

One page with height, hashrate, average block time, difficulty vs genesis, peers,
mempool, the last 10 blocks and (optionally) a watched address. Numbers come from
the explorer's own stats, the same formula as the public explorer. No JavaScript:
the page refreshes itself every 30 s with a meta tag.

    python3 explorer.py --watch q5EXAMPLE...      (or env Q512_WATCH)
"""
import os


def watched(app):
    return app.options.get("watch") or os.environ.get("Q512_WATCH") or None


def rpc_balance(app, addr):
    try:
        return int(app.rpc("getaddressbalance", address=addr)["balance"])
    except Exception:
        return None


def data(app):
    ex = app.explorer
    st = ex.status()
    out = {
        "height": st["height"],
        "network_hashrate": st["network_hashrate"],
        "network_hashrate_hps": st["network_hashrate_hps"],
        "avg_block_time_s": st["avg_block_time_s"],
        "difficulty_vs_genesis": st["difficulty_vs_genesis"],
        "next_bits": st["next_bits"],
        "peers": st["node"]["connections"],
        "mempool": st["mempool_transactions"],
        "tip_age_seconds": st["tip_age_seconds"],
        "last_blocks": ex.blocks(10)["blocks"],
        "watch": None,
    }
    addr = watched(app)
    if addr:
        w = {"address": addr}
        if app.index is None:
            w["note"] = "The address index is off. Start the explorer without --no-index to see balances."
            bal = rpc_balance(app, addr)
            if bal is not None:
                w["balance"] = bal
                w["balance_q512"] = app.q512(bal)
                w["balance_source"] = "node getaddressbalance"
        else:
            a = ex.address(addr, 5, 0)
            w.update({"balance": a["balance"], "balance_q512": a["balance_q512"], "balance_source": "index",
                      "received_q512": a["received_q512"], "sent_q512": a["sent_q512"],
                      "tx_count": a["tx_count"], "matches_node": a["matches_node"]})
        out["watch"] = w
    return out


def card(app, label, value):
    return '<div class="card"><div class="k">%s</div><div class="v">%s</div></div>' % (app.esc(label), value)


def dashboard(app):
    def handler(q):
        d = data(app)
        e = app.esc
        avg = d["avg_block_time_s"]
        cards = "".join([
            card(app, "Height", e("{:,}".format(d["height"]))),
            card(app, "Est. network hashrate", e(d["network_hashrate"])),
            card(app, "Avg block time (target 120 s)", e("%d s" % round(avg) if avg else "-")),
            card(app, "Difficulty (vs genesis)", e("%.3f" % d["difficulty_vs_genesis"] if d["difficulty_vs_genesis"] else "-")),
            card(app, "Peers", e(d["peers"])),
            card(app, "Mempool", e("%s tx" % d["mempool"] if d["mempool"] is not None else "-")),
        ])
        rows = []
        for b in d["last_blocks"]:
            rows.append(['<a href="/block/%d">%s</a>' % (b["height"], e("{:,}".format(b["height"]))),
                         '<a href="/block/%s">%s</a>' % (e(b["hash"]), e(app.short(b["hash"], 16, 6))),
                         e(app.ago(b["time"])), e(b["ntx"]), e(b["reward_q512"]),
                         '<a href="/address/%s">%s</a>' % (e(b["miner"]), e(app.short(b["miner"], 10, 6))) if b["miner"] else "-"])
        head = "<tr><th>Height</th><th>Hash</th><th>Age</th><th>Txs</th><th>Reward</th><th>Mined by</th></tr>"
        table = '<div class="tw"><table>%s%s</table></div>' % (
            head, "".join("<tr>%s</tr>" % "".join("<td>%s</td>" % c for c in r) for r in rows))
        watch = ""
        w = d["watch"]
        if w:
            if "balance_q512" in w:
                extra = ""
                if "tx_count" in w:
                    extra = " \u00b7 received %s \u00b7 sent %s \u00b7 %s transactions" % (
                        e(w["received_q512"]), e(w["sent_q512"]), e(w["tx_count"]))
                watch = ('<h2>Watched address</h2><p><a class="mono" href="/address/%s">%s</a><br>'
                         'Balance <b>%s Q512</b> <span class="muted">(%s)</span>%s</p>' % (
                             e(w["address"]), e(w["address"]), e(w["balance_q512"]), e(w["balance_source"]), extra))
                if w.get("note"):
                    watch += '<p class="note">%s</p>' % e(w["note"])
            else:
                watch = '<h2>Watched address</h2><p class="note">%s</p>' % e(w.get("note", ""))
        return ('<h1>Dashboard</h1><div class="cards">%s</div>%s<h2>Last 10 blocks</h2>%s'
                '<p class="note">Refreshes every 30 s. Hashrate and average block time use the public '
                'explorer\'s formula. JSON: <a href="/api/addon/dashboard">/api/addon/dashboard</a></p>'
                % (cards, watch, table))
    return handler


def register(app):
    app.add_page("/dashboard", dashboard(app), nav_label="Dashboard", refresh=30)
    app.add_api("", lambda q, parts: data(app), "dashboard numbers: height, hashrate, avg block time, "
                "difficulty vs genesis, peers, mempool, last 10 blocks, watched address")
