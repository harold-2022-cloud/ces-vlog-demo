#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PID_FILE="$PROJECT_DIR/run/live-demo.pid"
STATE_FILE="$PROJECT_DIR/run/live-demo.state"

if [[ -f "$PID_FILE" ]]; then
  live_pid="$(<"$PID_FILE")"
  if [[ "$live_pid" =~ ^[0-9]+$ ]] && kill -0 "$live_pid" 2>/dev/null; then
    echo "status=running"
    cat "$STATE_FILE"
    exit 0
  fi
fi

echo "status=stopped"
exit 1
