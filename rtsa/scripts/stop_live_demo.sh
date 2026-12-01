#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PID_FILE="$PROJECT_DIR/run/live-demo.pid"

if [[ ! -f "$PID_FILE" ]]; then
  echo "RTSA live demo is not running"
  exit 0
fi

live_pid="$(<"$PID_FILE")"
if [[ ! "$live_pid" =~ ^[0-9]+$ ]]; then
  echo "invalid live demo PID file" >&2
  exit 1
fi

if kill -0 "$live_pid" 2>/dev/null; then
  kill -TERM -- "-$live_pid"
  for _ in $(seq 1 100); do
    kill -0 "$live_pid" 2>/dev/null || break
    sleep 0.1
  done
fi

if kill -0 "$live_pid" 2>/dev/null; then
  echo "RTSA live demo did not stop within 10 seconds" >&2
  exit 1
fi

rm -f "$PID_FILE"
echo "RTSA live demo stopped"
