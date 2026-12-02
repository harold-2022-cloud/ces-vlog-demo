#!/usr/bin/env bash
set -euo pipefail

WEB_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PID_FILE="$WEB_DIR/run/laptop-web.pid"

if [[ ! -f "$PID_FILE" ]]; then
  echo "Laptop Web viewer is not running"
  exit 0
fi

server_pid="$(<"$PID_FILE")"
if [[ ! "$server_pid" =~ ^[0-9]+$ ]]; then
  echo "invalid Laptop Web PID file" >&2
  exit 1
fi

if kill -0 "$server_pid" 2>/dev/null; then
  kill -TERM -- "-$server_pid"
  for _ in $(seq 1 50); do
    kill -0 "$server_pid" 2>/dev/null || break
    sleep 0.1
  done
fi

if kill -0 "$server_pid" 2>/dev/null; then
  echo "Laptop Web viewer did not stop within 5 seconds" >&2
  exit 1
fi

rm -f "$PID_FILE"
echo "Laptop Web viewer stopped"
