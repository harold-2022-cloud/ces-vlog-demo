#!/usr/bin/env bash
set -euo pipefail

SIM_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO_DIR="$(cd "$SIM_DIR/../.." && pwd)"
RUN_DIR="$SIM_DIR/run"
PID_FILE="$RUN_DIR/cv75-simulator.pid"
OUTPUT_LOG="$RUN_DIR/cv75-simulator.out.log"
DATA_ROOT="${CES_VLOG_DATA_ROOT:-/home/lychee/ces-vlog-data}"
DEVICE_KEY_FILE="$DATA_ROOT/config/device_key"
CONTROL_TOKEN="${CV75_CONTROL_TOKEN:-demo-control-token}"

mkdir -p "$RUN_DIR"
if [[ -f "$PID_FILE" ]]; then
  existing_pid="$(<"$PID_FILE")"
  if [[ "$existing_pid" =~ ^[0-9]+$ ]] && kill -0 "$existing_pid" 2>/dev/null; then
    echo "CV75 simulator is already running: pid=$existing_pid"
    exit 0
  fi
fi
if [[ ! -s "$DEVICE_KEY_FILE" ]]; then
  echo "N1 Vlog service must start once before the CV75 simulator" >&2
  exit 1
fi

DEVICE_KEY="$(od -An -v -tx1 "$DEVICE_KEY_FILE" | tr -d ' \n')"
PORTRAIT_JPEG="${CV75_SIM_PORTRAIT_JPEG:-$RUN_DIR/portrait.jpg}"
FULL_BODY_JPEG="${CV75_SIM_FULL_BODY_JPEG:-$RUN_DIR/full-body.jpg}"
if [[ -z "${CV75_SIM_PORTRAIT_JPEG:-}" ]]; then
  base64 -d "$SIM_DIR/fixtures/capture.jpg.b64" >"$PORTRAIT_JPEG"
fi
if [[ -z "${CV75_SIM_FULL_BODY_JPEG:-}" ]]; then
  base64 -d "$SIM_DIR/fixtures/capture.jpg.b64" >"$FULL_BODY_JPEG"
fi

nohup setsid env \
  CV75_SIM_HOST="${CV75_SIM_HOST:-127.0.0.1}" \
  CV75_SIM_PORT="${CV75_SIM_PORT:-8083}" \
  CV75_CONTROL_TOKEN="$CONTROL_TOKEN" \
  N1_DEVICE_KEY="$DEVICE_KEY" \
  CV75_SIM_PORTRAIT_JPEG="$PORTRAIT_JPEG" \
  CV75_SIM_FULL_BODY_JPEG="$FULL_BODY_JPEG" \
  CONVOAI_BASE_URL="${CONVOAI_BASE_URL:-}" \
  CONVOAI_GRAPH_NAME="${CONVOAI_GRAPH_NAME:-}" \
  CONVOAI_ACCESS_TOKEN="${CONVOAI_ACCESS_TOKEN:-}" \
  CV75_SIM_AUDIO_RUNNER="${CV75_SIM_AUDIO_RUNNER:-$REPO_DIR/rtsa/scripts/run_conversation_audio.sh}" \
  CV75_SIM_LOG="$DATA_ROOT/logs/cv75-simulator.jsonl" \
  python3 "$SIM_DIR/server.py" >"$OUTPUT_LOG" 2>&1 </dev/null &

sim_pid=$!
printf '%s\n' "$sim_pid" >"$PID_FILE"
sleep 1
if ! kill -0 "$sim_pid" 2>/dev/null; then
  echo "CV75 simulator failed to stay running" >&2
  tail -n 80 "$OUTPUT_LOG" >&2
  exit 1
fi
curl -fsS "http://127.0.0.1:${CV75_SIM_PORT:-8083}/health" >/dev/null
echo "CV75 simulator started: pid=$sim_pid"
