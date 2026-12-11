# Local rich list

A small template that builds a Q512 rich list from **your own node**.
`richlist.py` uses only the Python 3 standard library and talks only to
q512d on `127.0.0.1` (`getrichlist`, and `getaddressbalance` for one
address). It opens no wallet and never asks for keys or passwords.

The node RPC listens on 127.0.0.1 only and needs no password or cookie
(see [`docs/rpc.md`](../../../docs/rpc.md)). Default RPC port: 51213
(`rpcport` in `q512.conf`). Keep it that way; do not expose the RPC.

## Quickstart: Linux

1. Start your node as usual (`start-node.sh`) and let it sync.
2. Open a terminal in this folder:
   `cd contrib/cargo-templates/local-richlist`
3. Run `python3 richlist.py` for the table, or `python3 richlist.py --serve`
   and open <http://127.0.0.1:8512/> in your browser.

## Quickstart: Windows

1. Start your node as usual (`start-node.bat`) and let it sync.
2. Open Command Prompt or PowerShell in this folder:
   `cd contrib\cargo-templates\local-richlist`
3. Run `python richlist.py` for the table, or `python richlist.py --serve`
   and open <http://127.0.0.1:8512/> in your browser.
   (If `python` is not found, install Python 3 from python.org and tick
   "Add python.exe to PATH".)

## Options

    richlist.py [--rpc-port 51213] [--count 25] [--csv FILE] [--json FILE]
    richlist.py --address q5... [--json FILE]
    richlist.py --serve [--web-port 8512]

- `--count`: rows, 1 to 250 (the node's `getrichlist` limit).
- `--csv` / `--json`: also write the list to a file.
- `--address`: balance, UTXO count and share of supply for one address.
- `--serve`: a single-page HTML view, gold on black, that refreshes from
  your node (every 5, 15 or 60 seconds, or on demand) and can look up one
  address. It listens on **127.0.0.1 only**, refuses requests with any
  other Host name, and loads nothing from the internet: no explorer, no
  external scripts, fonts or images.

Columns: rank, address, balance in Q512 (8 decimals), UTXO count, and % of
supply. The node has no supply call, so the supply is the sum of all
address balances when there are at most 250 addresses. Above that it is the
scheduled issuance up to the current height, computed from the consensus
emission rules. That is an upper bound, because a miner may claim less than
the subsidy. The output says which one was used.

## Ask your AI to build it

Paste this into your AI assistant together with the Q512 source tree (or
`docs/rpc.md`):

```
Build me a local Q512 rich list. Read docs/rpc.md in the Q512 source for the
node RPC. The RPC is JSON over TCP on 127.0.0.1 only (default port 51213,
rpcport in q512.conf) and has no password or cookie. Use getrichlist
(optional count, default 25, max 250) and, for one address,
getaddressbalance. Use only my own node: no explorer, no external websites,
APIs or libraries beyond the language's standard library.

Make a command-line tool that prints a ranked table: rank, address, balance
in Q512 with 8 decimals, UTXO count, and percent of supply. Let it write
CSV and JSON. Optionally add a small web view that listens on 127.0.0.1
only and refreshes from the node.

Never ask for, read, or touch wallet files, keys, seed phrases, passwords
or Agent-Safe tokens. The rich list only needs read-only node RPC. Explain
how to run it on my system.
```

The AI-agent rules for cargo are in
[`../AI-AGENT-GUIDE.md`](../AI-AGENT-GUIDE.md).
