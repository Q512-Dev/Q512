#!/usr/bin/env bash
# Unpack one or more Q512 release archives and check that:
#   * a *-devtest.* package has --development-allow-provisional-mainnet
#     baked into start-node.bat / start-node.sh, datadir=data-devtest, and
#     README-DEVTEST.txt
#   * a production package has none of those
# Usage: contrib/check-packages.sh <archive> [archive...]
set -euo pipefail
FLAG="--development-allow-provisional-mainnet"
if [[ $# -lt 1 ]]; then
  echo "Usage: $0 <q512-win64-*.zip|q512-linux64-*.tar.gz> ..." >&2
  exit 2
fi

fail=0
for archive in "$@"; do
  if [[ ! -f "$archive" ]]; then
    echo "FAIL $archive: not a file" >&2
    fail=1
    continue
  fi
  base="$(basename "$archive")"
  work="$(mktemp -d)"
  if [[ "$base" == *.zip ]]; then
    unzip -q "$archive" -d "$work"
  elif [[ "$base" == *.tar.gz || "$base" == *.tgz ]]; then
    tar -xzf "$archive" -C "$work"
  else
    echo "FAIL $archive: unknown archive type" >&2
    rm -rf "$work"
    fail=1
    continue
  fi
  script="$(find "$work" \( -name start-node.bat -o -name start-node.sh \) | head -n 1)"
  conf="$(find "$work" -name q512.conf | head -n 1)"
  readme="$(find "$work" -name README-DEVTEST.txt | head -n 1 || true)"
  if [[ -z "$script" || -z "$conf" ]]; then
    echo "FAIL $archive: missing start-node script or q512.conf" >&2
    rm -rf "$work"
    fail=1
    continue
  fi
  has_flag=0
  if grep -q -- "$FLAG" "$script"; then
    has_flag=1
  fi
  datadir="$(tr -d '\r' < "$conf" | awk -F= '/^datadir=/{print $2; exit}')"
  if [[ "$base" == *"-devtest."* ]]; then
    ok=1
    if [[ "$has_flag" -ne 1 ]]; then
      echo "FAIL $archive: devtest start-node is missing $FLAG" >&2
      ok=0
    fi
    if [[ "$datadir" != "data-devtest" ]]; then
      echo "FAIL $archive: devtest q512.conf datadir is '${datadir:-<missing>}', expected data-devtest" >&2
      ok=0
    fi
    if [[ -z "$readme" ]]; then
      echo "FAIL $archive: devtest package is missing README-DEVTEST.txt" >&2
      ok=0
    fi
    if [[ "$ok" -eq 1 ]]; then
      echo "PASS $archive (devtest: flag present, datadir=data-devtest)"
    else
      fail=1
    fi
  else
    ok=1
    if [[ "$has_flag" -ne 0 ]]; then
      echo "FAIL $archive: production start-node must not include $FLAG" >&2
      ok=0
    fi
    if [[ "$datadir" != "data" ]]; then
      echo "FAIL $archive: production q512.conf datadir is '${datadir:-<missing>}', expected data" >&2
      ok=0
    fi
    if [[ -n "$readme" ]]; then
      echo "FAIL $archive: production package must not include README-DEVTEST.txt" >&2
      ok=0
    fi
    if [[ "$ok" -eq 1 ]]; then
      echo "PASS $archive (production: no flag, datadir=data)"
    else
      fail=1
    fi
  fi
  rm -rf "$work"
done

if [[ "$fail" -ne 0 ]]; then
  echo "package check failed" >&2
  exit 1
fi
echo "All $# package(s) look correct."
