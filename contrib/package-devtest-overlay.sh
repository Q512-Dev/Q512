#!/usr/bin/env bash
# Apply the disposable-devtest overlay to a staged package directory.
# Usage: package-devtest-overlay.sh <stage-dir> windows|linux
#  - inserts --development-allow-provisional-mainnet into start-node
#  - sets datadir=data-devtest in q512.conf
#  - writes README-DEVTEST.txt
#  - swaps in the convenience start-miner (creates my.q5w and pays it)
# Production packages must not call this.
set -euo pipefail
STAGE="${1:?stage dir}"
KIND="${2:?windows or linux}"
FLAG="--development-allow-provisional-mainnet"
HERE="$(cd "$(dirname "$0")" && pwd)"

case "$KIND" in
  windows|linux) ;;
  *)
    echo "package-devtest-overlay: kind must be windows or linux, not $KIND" >&2
    exit 1
    ;;
esac

python3 "$HERE/package-devtest-overlay.py" "$STAGE" "$KIND" "$FLAG"
if [[ "$KIND" == linux ]]; then
  cp "$HERE/linux/package-devtest/start-miner.sh" "$STAGE/start-miner.sh"
  chmod +x "$STAGE/start-node.sh" "$STAGE/start-miner.sh"
else
  cp "$HERE/windows/package-devtest/start-miner.bat" "$STAGE/start-miner.bat"
fi
