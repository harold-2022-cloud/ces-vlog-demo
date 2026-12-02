#!/usr/bin/env bash
set -euo pipefail

WEB_ROOT="${WEB_ROOT:-/home/lychee/ces-vlog-demo}"
SERVER_JS="${SERVER_JS:-$WEB_ROOT/local_demo_server.js}"
RUN_DIR="$WEB_ROOT/run"
PID_FILE="$RUN_DIR/n1-web.pid"
OUTPUT_LOG="$RUN_DIR/n1-web.out.log"

mkdir -p "$RUN_DIR"
if [[ -f "$PID_FILE" ]]; then
  existing_pid="$(<"$PID_FILE")"
  if [[ "$existing_pid" =~ ^[0-9]+$ ]] && kill -0 "$existing_pid" 2>/dev/null; then
    echo "N1 Web gateway is already running: pid=$existing_pid"
    exit 0
  fi
fi

nohup setsid env \
  LOCAL_WEB_HOST=0.0.0.0 LOCAL_WEB_PORT="${LOCAL_WEB_PORT:-8090}" \
  N1_HOST=127.0.0.1 N1_API_PORT="${N1_API_PORT:-8081}" \
  N1_VISITOR_API_PORT="${N1_VISITOR_API_PORT:-8082}" WEB_ROOT="$WEB_ROOT" \
  node "$SERVER_JS" >"$OUTPUT_LOG" 2>&1 </dev/null &

server_pid=$!
printf '%s\n' "$server_pid" >"$PID_FILE"
sleep 1
if ! kill -0 "$server_pid" 2>/dev/null; then
  echo "N1 Web gateway failed to stay running" >&2
  cat "$OUTPUT_LOG" >&2
  exit 1
fi
curl -fsS "http://127.0.0.1:${LOCAL_WEB_PORT:-8090}/cv75-register.html" >/dev/null
curl -fsS "http://127.0.0.1:${LOCAL_WEB_PORT:-8090}/api/health" >/dev/null
echo "N1 Web gateway started: pid=$server_pid"
echo "url=http://192.168.0.15:${LOCAL_WEB_PORT:-8090}/cv75-register.html"
