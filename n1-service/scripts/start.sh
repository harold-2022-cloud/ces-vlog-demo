#!/usr/bin/env bash
set -euo pipefail

SERVICE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RUN_DIR="$SERVICE_DIR/run"
PID_FILE="$RUN_DIR/visitor-service.pid"
OUTPUT_LOG="$RUN_DIR/visitor-service.out.log"
DATA_ROOT="${CES_VLOG_DATA_ROOT:-/home/lychee/ces-vlog-data}"

mkdir -p "$RUN_DIR"
if [[ -f "$PID_FILE" ]]; then
  existing_pid="$(<"$PID_FILE")"
  if [[ "$existing_pid" =~ ^[0-9]+$ ]] && kill -0 "$existing_pid" 2>/dev/null; then
    echo "Visitor service is already running: pid=$existing_pid"
    exit 0
  fi
fi

nohup setsid env \
  CES_VLOG_HOST="${CES_VLOG_HOST:-127.0.0.1}" \
  CES_VLOG_PORT="${CES_VLOG_PORT:-8082}" \
  CES_VLOG_DATA_ROOT="$DATA_ROOT" \
  CV75_CAPTURE_URL="${CV75_CAPTURE_URL:-}" \
  CV75_BEARER_TOKEN="${CV75_BEARER_TOKEN:-}" \
  N1_PUBLIC_BASE_URL="${N1_PUBLIC_BASE_URL:-}" \
  CV75_AUDIO_UPLINK_URL="${CV75_AUDIO_UPLINK_URL:-}" \
  CONVOAI_API_URL="${CONVOAI_API_URL:-http://127.0.0.1:8081}" \
  AGORA_CHANNEL="${AGORA_CHANNEL:-ces-vlog-live}" \
  AGORA_UID="${AGORA_UID:-4001}" \
  CONVOAI_GRAPH_NAME="${CONVOAI_GRAPH_NAME:-voice_assistant}" \
  CONVERSATION_TIMEOUT_SECONDS="${CONVERSATION_TIMEOUT_SECONDS:-600}" \
  python3 "$SERVICE_DIR/server.py" >"$OUTPUT_LOG" 2>&1 </dev/null &

service_pid=$!
printf '%s\n' "$service_pid" >"$PID_FILE"
sleep 1
if ! kill -0 "$service_pid" 2>/dev/null; then
  echo "Visitor service failed to stay running" >&2
  cat "$OUTPUT_LOG" >&2
  exit 1
fi
curl -fsS "http://127.0.0.1:${CES_VLOG_PORT:-8082}/health" >/dev/null
echo "Visitor service started: pid=$service_pid"
echo "data_root=$DATA_ROOT"
