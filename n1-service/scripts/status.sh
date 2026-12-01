#!/usr/bin/env bash
set -euo pipefail

SERVICE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PID_FILE="$SERVICE_DIR/run/visitor-service.pid"
PORT="${CES_VLOG_PORT:-8082}"

if [[ -f "$PID_FILE" ]]; then
  pid="$(<"$PID_FILE")"
  if [[ "$pid" =~ ^[0-9]+$ ]] && kill -0 "$pid" 2>/dev/null; then
    echo "Visitor service running: pid=$pid"
    curl -fsS "http://127.0.0.1:$PORT/health"
    printf '\n'
    exit 0
  fi
fi
echo "Visitor service stopped"
exit 1
