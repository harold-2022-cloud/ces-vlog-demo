#!/usr/bin/env bash
set -euo pipefail

SIM_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PID_FILE="$SIM_DIR/run/cv75-simulator.pid"
if [[ ! -f "$PID_FILE" ]]; then
  echo "CV75 simulator is not running"
  exit 0
fi
pid="$(<"$PID_FILE")"
if [[ "$pid" =~ ^[0-9]+$ ]] && kill -0 "$pid" 2>/dev/null; then
  kill "$pid"
  for _ in $(seq 1 20); do
    kill -0 "$pid" 2>/dev/null || break
    sleep 0.1
  done
fi
rm -f "$PID_FILE"
echo "CV75 simulator stopped"
