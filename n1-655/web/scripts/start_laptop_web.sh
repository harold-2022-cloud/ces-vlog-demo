#!/usr/bin/env bash
set -euo pipefail

WEB_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RUN_DIR="$WEB_DIR/run"
PID_FILE="$RUN_DIR/laptop-web.pid"
OUTPUT_LOG="$RUN_DIR/laptop-web.out.log"

mkdir -p "$RUN_DIR"
if [[ -f "$PID_FILE" ]]; then
  existing_pid="$(<"$PID_FILE")"
  if [[ "$existing_pid" =~ ^[0-9]+$ ]] && kill -0 "$existing_pid" 2>/dev/null; then
    echo "Laptop Web viewer is already running: pid=$existing_pid"
    echo "url=http://localhost:18090/cv75-register.html"
    exit 0
  fi
fi

nohup setsid env \
  LOCAL_WEB_HOST=127.0.0.1 LOCAL_WEB_PORT=18090 \
  N1_HOST=192.168.0.15 N1_API_PORT=8081 N1_VISITOR_API_PORT=8082 WEB_ROOT="$WEB_DIR" \
  node "$WEB_DIR/local_demo_server.js" >"$OUTPUT_LOG" 2>&1 </dev/null &

server_pid=$!
printf '%s\n' "$server_pid" >"$PID_FILE"
sleep 1

if ! kill -0 "$server_pid" 2>/dev/null; then
  echo "Laptop Web viewer failed to stay running" >&2
  cat "$OUTPUT_LOG" >&2
  exit 1
fi

curl -fsS "http://127.0.0.1:18090/cv75-register.html" >/dev/null
curl -fsS "http://127.0.0.1:18090/api/list" >/dev/null
echo "Laptop Web viewer started: pid=$server_pid"
echo "url=http://localhost:18090/cv75-register.html"
