#!/usr/bin/env bash
# Runs the HTTP sync tests against both servers:
#   1. the protocol suite (tests/sync-protocol/conformance.mjs)
#   2. three C++ devices syncing over HTTP (qivot-sync-e2e)
# against QiSyncServer (qivot-sync-testserver) and the Node server (server/node).
#
#   tools/run-sync-tests.sh <cmake build dir>
#
# The build dir must be configured with -DQIVOT_BUILD_SYNC_TESTS=ON (Qt 6.8+
# with HttpServer). Needs Node 22.13+.
set -euo pipefail

BUILD="$(cd "${1:?usage: $0 <cmake build dir>}" && pwd)"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TESTSERVER="$BUILD/tests/synchttp/qivot-sync-testserver"
E2E="$BUILD/tests/synchttp/qivot-sync-e2e"
SCHEMA="$ROOT/tests/sync-protocol/schema.json"
TOKEN="conformance-$$"
WORK="$(mktemp -d)"
PIDS=()
cleanup() {
    for pid in "${PIDS[@]:-}"; do [ -n "$pid" ] && kill "$pid" 2>/dev/null || true; done
    rm -rf "$WORK"
}
trap cleanup EXIT

for f in "$TESTSERVER" "$E2E"; do
    [ -x "$f" ] || { echo "missing $f: build with -DQIVOT_BUILD_SYNC_TESTS=ON" >&2; exit 2; }
done

# Start a server in the background; echo its base URL once it says where it is.
start() {
    local log="$WORK/$1.log"; shift
    "$@" > "$log" 2>&1 &
    PIDS+=("$!")
    for _ in $(seq 1 100); do
        if grep -q "listening on" "$log" 2>/dev/null; then
            sed -n 's/.*listening on \(http[^ ]*\).*/\1/p' "$log" | head -1
            return 0
        fi
        sleep 0.1
    done
    echo "server did not start:" >&2; cat "$log" >&2; return 1
}

FAILED=0
run_suite() {
    local name="$1" url="$2"
    echo "=== $name: protocol suite ($url)"
    if ! SYNC_URL="$url" SYNC_TOKEN="$TOKEN" node --test "$ROOT/tests/sync-protocol/conformance.mjs"; then
        FAILED=1
    fi
    echo "=== $name: devices over HTTP"
    if ! "$E2E" --url "$url" --token "$TOKEN" --schema "$SCHEMA"; then
        FAILED=1
    fi
}

# The schema the Node server is given must be the one Qivot produces.
if ! diff <("$TESTSERVER" --print-schema) "$SCHEMA" > /dev/null; then
    echo "tests/sync-protocol/schema.json is out of date: regenerate it with" >&2
    echo "  $TESTSERVER --print-schema > tests/sync-protocol/schema.json" >&2
    exit 1
fi

QT_URL="$(start qt "$TESTSERVER" --token "$TOKEN" --db "$WORK/qt.db")"
run_suite "QiSyncServer" "$QT_URL"

NODE_URL="$(start node node "$ROOT/server/node/server.mjs" --schema "$SCHEMA" \
            --db "$WORK/node.db" --port 0 --token "$TOKEN" --quiet)"
run_suite "Node server" "$NODE_URL"

echo "=== QiSyncServer in-process (qivot-sync-e2e)"
"$E2E" --token "$TOKEN" --schema "$SCHEMA" || FAILED=1

if [ "$FAILED" = 0 ]; then echo "ALL SYNC TESTS PASSED"; else echo "SYNC TESTS FAILED"; fi
exit "$FAILED"
