#!/usr/bin/env python3
"""Patch a staged Q512 package so a devtest archive can start on provisional genesis."""
import sys
from pathlib import Path

def main() -> int:
    if len(sys.argv) != 4:
        print("usage: package-devtest-overlay.py <stage-dir> windows|linux <flag>", file=sys.stderr)
        return 2
    stage = Path(sys.argv[1])
    kind = sys.argv[2]
    flag = sys.argv[3]
    if kind == "windows":
        script = stage / "start-node.bat"
        old = b"q512d.exe --conf=q512.conf"
        new = b"q512d.exe " + flag.encode("ascii") + b" --conf=q512.conf"
        readme = (
            "DEVTEST BUILD - DISPOSABLE TEST CHAIN ONLY\r\n"
            "\r\n"
            "These binaries are built with the development flag that lets q512d run on the\r\n"
            "provisional (not final) genesis, so you can try the node, wallet and miner on\r\n"
            "this PC before launch. start-node.bat already adds\r\n"
            "--development-allow-provisional-mainnet and q512.conf uses the data-devtest folder.\r\n"
            "\r\n"
            "Everything mined here is throwaway: the launch chain will have a different\r\n"
            "genesis. Delete data-devtest and use the regular release zip at launch.\r\n"
            "\r\n"
            "Test convenience (devtest only): start-miner.bat creates my.q5w on its first\r\n"
            "run and saves your payout to payout.txt, so you can mine with one double-click.\r\n"
            "The production zip never does this: there you create the wallet yourself and\r\n"
            "set your own payout. q512-gui.exe (the wallet window) starts the node with the\r\n"
            "devtest flag by itself, but you still paste your own payout address on its\r\n"
            "Mining page.\r\n"
            "Follow README-WINDOWS.txt for everything else.\r\n"
        ).encode("ascii")
    elif kind == "linux":
        script = stage / "start-node.sh"
        old = b'exec ./q512d --conf=q512.conf'
        new = b"exec ./q512d " + flag.encode("ascii") + b" --conf=q512.conf"
        readme = (
            "DEVTEST BUILD - DISPOSABLE TEST CHAIN ONLY\n"
            "\n"
            "These binaries are built with the development flag that lets q512d run on the\n"
            "provisional (not final) genesis, so you can try the node, wallet and miner\n"
            "before launch. start-node.sh already adds --development-allow-provisional-mainnet\n"
            "and q512.conf uses the data-devtest folder.\n"
            "\n"
            "Everything mined here is throwaway: the launch chain will have a different\n"
            "genesis. Delete data-devtest and use the regular release tarball at launch.\n"
            "\n"
            "Test convenience (devtest only): start-miner.sh creates my.q5w on its first\n"
            "run and saves your payout to payout.txt, so you can mine with one command.\n"
            "The production tarball never does this: there you create the wallet yourself\n"
            "and set your own payout. ./q512-gui (the wallet window) starts the node with\n"
            "the devtest flag by itself, but you still paste your own payout address on\n"
            "its Mining page.\n"
            "Follow README-LINUX.txt for everything else.\n"
        ).encode("ascii")
    else:
        print(f"unknown kind {kind}", file=sys.stderr)
        return 1

    text = script.read_bytes()
    if flag.encode("ascii") in text:
        print(f"package-devtest-overlay: {script} already has {flag}", file=sys.stderr)
        return 1
    if old not in text:
        print(f"package-devtest-overlay: {script} does not have the expected start line", file=sys.stderr)
        return 1
    script.write_bytes(text.replace(old, new, 1))

    conf = stage / "q512.conf"
    cfg = conf.read_bytes()
    if b"datadir=data" not in cfg:
        print(f"package-devtest-overlay: {conf} does not contain datadir=data", file=sys.stderr)
        return 1
    # Only the value, first occurrence. Works with CRLF or LF.
    conf.write_bytes(cfg.replace(b"datadir=data", b"datadir=data-devtest", 1))
    (stage / "README-DEVTEST.txt").write_bytes(readme)
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
