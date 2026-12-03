#!/usr/bin/env bash
# Starts the Q512 node. All settings (data folder, ports, addnode peers)
# live in q512.conf in this folder; q512d reads it itself.
# Extra flags given to this script are passed straight through, e.g.
#     ./start-node.sh --addnode=203.0.113.10:51212
set -euo pipefail
cd "$(dirname "$0")"
echo "Starting q512d with q512.conf ..."
exec ./q512d --conf=q512.conf "$@"
