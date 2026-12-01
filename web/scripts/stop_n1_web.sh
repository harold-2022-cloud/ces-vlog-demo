#!/usr/bin/env bash
set -euo pipefail

WEB_ROOT="${WEB_ROOT:-/home/lychee/ces-vlog-demo}"
PID_FILE="$WEB_ROOT/run/n1-web.pid"
if [[ ! -f "$PID_FILE" ]]; then
  echo "N1 Web gateway is not running"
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
echo "N1 Web gateway stopped"
