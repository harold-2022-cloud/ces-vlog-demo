#!/usr/bin/env bash
set -euo pipefail

WEB_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WEB_ROOT="${WEB_ROOT:-/home/lychee/ces-vlog-demo}"
RUN_DIR="$WEB_DIR/run"
PID_FILE="$RUN_DIR/https-web.pid"
OUTPUT_LOG="$RUN_DIR/https-web.out.log"

mkdir -p "$RUN_DIR"
if [[ -f "$PID_FILE" ]]; then
  existing_pid="$(<"$PID_FILE")"
  if [[ "$existing_pid" =~ ^[0-9]+$ ]] && kill -0 "$existing_pid" 2>/dev/null; then
    echo "HTTPS Web server is already running: pid=$existing_pid"
    exit 0
  fi
fi

"$WEB_DIR/scripts/generate_https_cert.sh"

nohup setsid env \
  HTTPS_HOST=0.0.0.0 HTTPS_PORT=8443 WEB_ROOT="$WEB_ROOT" \
  TOKEN_API_PORT="${TOKEN_API_PORT:-8081}" VISITOR_API_PORT="${VISITOR_API_PORT:-8082}" \
  CV75_BASE_URL="${CV75_BASE_URL:-http://127.0.0.1:8083}" \
  CV75_CONTROL_TOKEN="${CV75_CONTROL_TOKEN:-}" \
  TLS_CERT="$WEB_DIR/certs/server.crt" TLS_KEY="$WEB_DIR/certs/server.key" \
  node "$WEB_DIR/https_server.js" >"$OUTPUT_LOG" 2>&1 </dev/null &

server_pid=$!
printf '%s\n' "$server_pid" >"$PID_FILE"
sleep 2

if ! kill -0 "$server_pid" 2>/dev/null; then
  echo "HTTPS Web server failed to stay running" >&2
  cat "$OUTPUT_LOG" >&2
  exit 1
fi

curl -kfsS "https://127.0.0.1:8443/cv75-register.html" >/dev/null
curl -kfsS "https://127.0.0.1:8443/api/health" >/dev/null
echo "HTTPS Web server started: pid=$server_pid"
echo "url=https://192.168.0.15:8443/cv75-register.html"
echo "ca=http://192.168.0.15:8090/ces-vlog-demo-ca.crt"
