#!/usr/bin/env python3
"""Make or verify a ≤512-byte provenance certificate for an off-chain file."""
import argparse, datetime, hashlib, json, os, sys

LIMIT = 512 - 5 - 3 - len("cert.json")    # one packed cargo file


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def make(a):
    cert = {"q5art": 1, "title": a.title, "artist": a.artist, "file_sha256": digest(a.file),
            "file_size": os.path.getsize(a.file), "created": a.created or datetime.date.today().isoformat(),
            "edition": a.edition, "owner": a.owner, "prev_cert_txid": a.prev}
    raw = json.dumps(cert, separators=(",", ":")).encode()
    if len(raw) > LIMIT:
        sys.exit("certificate is %d bytes; limit %d (shorten title/artist)" % (len(raw), LIMIT))
    open(a.out, "wb").write(raw)
    print("wrote %s (%d bytes). Send it as cargo to the owner." % (a.out, len(raw)))


def verify(a):
    raw = open(a.cert, "rb").read()
    cert = json.loads(raw.decode("utf-8"))   # data only; never eval/exec
    if cert.get("q5art") != 1:
        sys.exit("not a q5art v1 certificate")
    ok = digest(a.file) == cert.get("file_sha256") and os.path.getsize(a.file) == cert.get("file_size")
    print("MATCH" if ok else "MISMATCH", "-", cert.get("title"), "by", cert.get("artist"), "owner", cert.get("owner"))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("make"); m.add_argument("file"); m.add_argument("--title", required=True)
    m.add_argument("--artist", required=True); m.add_argument("--owner", required=True)
    m.add_argument("--edition", default="1/1"); m.add_argument("--created"); m.add_argument("--prev")
    m.add_argument("-o", "--out", default="cert.json")
    v = sub.add_parser("verify"); v.add_argument("file"); v.add_argument("cert")
    a = ap.parse_args()
    make(a) if a.cmd == "make" else verify(a)
