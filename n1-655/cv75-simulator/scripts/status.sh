#!/usr/bin/env bash
set -euo pipefail

SIM_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PID_FILE="$SIM_DIR/run/cv75-simulator.pid"
PORT="${CV75_SIM_PORT:-8083}"
if [[ -f "$PID_FILE" ]]; then
  pid="$(<"$PID_FILE")"
  if [[ "$pid" =~ ^[0-9]+$ ]] && kill -0 "$pid" 2>/dev/null; then
    echo "CV75 simulator running: pid=$pid"
    curl -fsS "http://127.0.0.1:$PORT/health"
    printf '\n'
    exit 0
  fi
fi
echo "CV75 simulator stopped"
exit 1
