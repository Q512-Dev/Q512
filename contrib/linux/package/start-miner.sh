#!/usr/bin/env bash
# Solo-mines Q512 (QuantumX proof of work, RandomX-based) against the
# local node started with start-node.sh.
#
# You MUST set your own payout first. This script never creates a wallet
# and never picks a payout for you. See README.md (section "Mining") or
# README-LINUX.txt for how to create a wallet and read your q51 address.
#
# Set PAYOUT below, or pass it in the environment:
#   PAYOUT=q51... ./start-miner.sh
#   PAYOUT=q51... THREADS=8 PRIORITY=low ./start-miner.sh
set -euo pipefail
cd "$(dirname "$0")"

# Your q51... address, or a 64-hex ownership_commitment.
PAYOUT="${PAYOUT:-}"
# Leave THREADS empty to use every logical CPU.
THREADS="${THREADS:-}"
# low/idle = gentlest; belownormal; normal.
PRIORITY="${PRIORITY:-belownormal}"
# Extra miner flags, e.g. EXTRA="--light --no-large-pages"
EXTRA="${EXTRA:-}"

if [[ ! -x ./q512-miner ]]; then
  echo "q512-miner is not in this folder. Unpack the Q512 Linux package and run this script from there." >&2
  exit 1
fi

PAYOUT="$(printf '%s' "${PAYOUT}" | tr -d ' \t\r\n')"
if [[ -z "${PAYOUT}" ]]; then
  cat >&2 <<'MSG'
No payout is set, so the miner was not started.

Set PAYOUT to your own q51... address (or 64-hex ownership_commitment):
  1. Create a wallet once:   ./q512-wallet create --wallet=my.q5w
  2. Show its address:       ./q512-wallet address --wallet=my.q5w
  3. Mine to it:             PAYOUT=q51... ./start-miner.sh
     (or edit PAYOUT= near the top of this script)

Full steps: README-LINUX.txt in this folder, or the README on the project's GitHub page.
MSG
  exit 1
fi

PAYOUT_ARG=()
if [[ "${PAYOUT}" =~ ^[0-9A-Fa-f]{64}$ ]]; then
  PAYOUT_ARG=(--payout-commitment="${PAYOUT}")
elif [[ "${PAYOUT}" == q51* ]]; then
  PAYOUT_ARG=(--payout-address="${PAYOUT}")
else
  echo "PAYOUT must be a q51... address or exactly 64 hex characters. See README-LINUX.txt." >&2
  exit 1
fi

RPCPORT=51213
if [[ -f q512.conf ]]; then
  while IFS= read -r line || [[ -n "${line}" ]]; do
    line="${line%%#*}"
    line="$(printf '%s' "${line}" | tr -d ' \t\r')"
    [[ "${line}" == rpcport=* ]] && RPCPORT="${line#rpcport=}"
  done < q512.conf
fi

case "${PRIORITY}" in
  low|idle|belownormal|normal|abovenormal|high) ;;
  *)
    echo "Unknown PRIORITY='${PRIORITY}'. Use low, belownormal or normal." >&2
    exit 1
    ;;
esac

THREADARG=()
if [[ -n "${THREADS}" ]]; then
  THREADARG=(--threads="${THREADS}")
fi
# shellcheck disable=SC2206
EXTRA_ARGS=( ${EXTRA} )

echo "Mining to ${PAYOUT} at ${PRIORITY} priority against 127.0.0.1:${RPCPORT} ..."
echo "Back up your wallet file. It is the only way to spend mined coins."
echo "Press Ctrl+C to stop."
# exec so a terminal Ctrl+C goes straight to the miner.
exec ./q512-miner \
  --rpc-host=127.0.0.1 \
  --rpc-port="${RPCPORT}" \
  --priority="${PRIORITY}" \
  "${THREADARG[@]}" \
  "${EXTRA_ARGS[@]}" \
  "${PAYOUT_ARG[@]}"
