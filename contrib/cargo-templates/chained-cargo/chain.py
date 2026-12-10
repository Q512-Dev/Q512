#!/usr/bin/env python3
"""Chained-cargo demo: split a file into hash-linked 512-byte-cargo parts and join them back."""
import argparse, hashlib, os, struct, sys

MAGIC, VERSION = b"Q5CH", 1
HEADER = struct.Struct("<4sBHH32s")          # 41 bytes
BODY = 454                                   # fits one packed cargo file named chain.bin


def split(src, out_dir):
    data = open(src, "rb").read()
    chunks = [data[i:i + BODY] for i in range(0, len(data), BODY)] or [b""]
    if len(chunks) > 0xFFFF:
        sys.exit("too many parts")
    os.makedirs(out_dir, exist_ok=True)
    prev = bytes(32)
    for i, body in enumerate(chunks):
        part = HEADER.pack(MAGIC, VERSION, i, len(chunks), prev) + body
        path = os.path.join(out_dir, "part-%03d" % i, "chain.bin")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        open(path, "wb").write(part)
        prev = hashlib.sha256(part).digest()
    print("%d parts in %s (send each chain.bin as its own cargo, in any order)" % (len(chunks), out_dir))


def join(paths, out):
    parts = {}
    total = None
    for p in paths:
        raw = open(p, "rb").read()
        if len(raw) < HEADER.size:
            sys.exit("%s: too short" % p)
        magic, ver, idx, tot, prev = HEADER.unpack_from(raw)
        if magic != MAGIC or ver != VERSION:
            sys.exit("%s: not a chained-cargo part" % p)
        if total is None:
            total = tot
        if tot != total or idx >= tot or idx in parts:
            sys.exit("%s: inconsistent index/total" % p)
        parts[idx] = raw
    if total is None or len(parts) != total:
        sys.exit("missing parts: have %d of %s" % (len(parts), total))
    prev = bytes(32)
    body = b""
    for i in range(total):
        raw = parts[i]
        if HEADER.unpack_from(raw)[4] != prev:
            sys.exit("part %d does not link to part %d" % (i, i - 1))
        body += raw[HEADER.size:]
        prev = hashlib.sha256(raw).digest()
    open(out, "wb").write(body)
    print("joined %d parts -> %s (%d bytes)" % (total, out, len(body)))


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("split"); s.add_argument("src"); s.add_argument("out_dir")
    j = sub.add_parser("join"); j.add_argument("parts", nargs="+"); j.add_argument("-o", "--out", required=True)
    a = ap.parse_args()
    split(a.src, a.out_dir) if a.cmd == "split" else join(a.parts, a.out)
