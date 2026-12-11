#!/usr/bin/env bash
#
#  browser_clock.sh - build the browser clock, start its server, and open the page
#
#      scripts/browser_clock.sh            # port 8080
#      scripts/browser_clock.sh 9000       # another port
#
#  One command for both halves: the C++ program that serves the page and feeds it over WebSocket, and the browser
#  that shows it. Ctrl-C stops the server. `make demo-browser-clock` is the same program checking itself, with no
#  browser, which is what CI runs.
#
set -euo pipefail

cd "$(dirname "$0")/.."
port="${1:-8080}"
case "$port" in
    ''|*[!0-9]*) echo "browser_clock: the port must be a number, not '$port'" >&2; exit 2 ;;
esac
url="http://127.0.0.1:$port"

make build/browser_clock_demo

./build/browser_clock_demo "$port" &
server=$!
trap 'kill "$server" 2>/dev/null; wait "$server" 2>/dev/null; exit 0' INT TERM
trap 'kill "$server" 2>/dev/null || true' EXIT

# Open the page once the server answers, not before: a browser that gets there first shows an error and stays there
for _ in $(seq 1 50); do
    if ! kill -0 "$server" 2>/dev/null; then
        echo "browser_clock: the server did not start (is port $port in use?)" >&2
        exit 1
    fi
    if curl -s -o /dev/null -m 1 "$url/"; then
        break
    fi
    sleep 0.1
done

if command -v open >/dev/null 2>&1; then
    open "$url"                          # macOS
elif command -v xdg-open >/dev/null 2>&1; then
    xdg-open "$url" >/dev/null 2>&1 &    # Linux with a desktop
else
    echo "browser_clock: open $url in a browser"
fi

wait "$server"
