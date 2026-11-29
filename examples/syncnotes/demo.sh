#!/usr/bin/env bash
# A walk through offline sync with two devices, a phone and a laptop.
#
#   examples/syncnotes/demo.sh path/to/syncnotes            # QiSyncServer (Qt 6.8+)
#   examples/syncnotes/demo.sh path/to/syncnotes --node     # server/node instead
#
# Each device is its own SQLite file. Between syncs they're "offline".
set -euo pipefail

BIN="$(cd "$(dirname "${1:?usage: $0 path/to/syncnotes [--node]}")" && pwd)/$(basename "$1")"
USE_NODE="${2:-}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK="$(mktemp -d)"
SERVER_PID=""
trap '[ -n "$SERVER_PID" ] && kill "$SERVER_PID" 2>/dev/null; rm -rf "$WORK"' EXIT

phone()  { "$BIN" --db "$WORK/phone.db"  --server "$URL" "$@" | sed 's/^/  phone:  /'; }
laptop() { "$BIN" --db "$WORK/laptop.db" --server "$URL" "$@" | sed 's/^/  laptop: /'; }
say()    { printf '\n== %s\n' "$*"; }
code()   { sed -n 's/.*added \([0-9A-Z]*\).*/\1/p'; }

# --- the server ---
if [ "$USE_NODE" = "--node" ]; then
    "$BIN" --db "$WORK/schema-src.db" schema > "$WORK/schema.json"
    node "$ROOT/server/node/server.mjs" --schema "$WORK/schema.json" --db "$WORK/server.db" \
         --port 0 --quiet > "$WORK/server.log" 2>&1 &
else
    "$BIN" --db "$WORK/server.db" --port 0 serve > "$WORK/server.log" 2>&1 &
fi
SERVER_PID=$!
for _ in $(seq 1 100); do grep -q "listening on" "$WORK/server.log" 2>/dev/null && break; sleep 0.1; done
URL="$(sed -n 's/.*listening on \(http[^ ]*\).*/\1/p' "$WORK/server.log" | head -1)"
[ -n "$URL" ] || { echo "the server didn't start:"; cat "$WORK/server.log"; exit 1; }
echo "server: $URL"

say "The phone makes a note and syncs; the laptop syncs and has it"
ID=$("$BIN" --db "$WORK/phone.db" add "Shopping" "milk" | code)
phone sync
laptop sync
laptop list

say "Offline, the phone renames it and the laptop edits the text: both edits survive"
phone edit "$ID" title "Groceries"
laptop edit "$ID" body "milk, eggs"
phone sync
laptop sync
phone sync
phone list
laptop list

say "Offline, both rename it: the later edit wins, and the phone is told"
phone edit "$ID" title "Groceries (phone)"
sleep 0.05
laptop edit "$ID" title "Groceries (laptop)"
phone sync
laptop sync
phone sync
phone list
laptop list

say "The phone deletes a note while the laptop edits it: the delete wins"
OLD=$("$BIN" --db "$WORK/laptop.db" add "Old idea" | code)
laptop sync
phone sync
phone delete "$OLD"
sleep 0.05
laptop edit "$OLD" body "on second thought..."
phone sync
laptop sync
phone list
laptop list
