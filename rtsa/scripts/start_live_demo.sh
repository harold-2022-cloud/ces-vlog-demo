#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CHANNEL="${AGORA_CHANNEL:-ces-vlog-live}"
RUN_SECONDS="${RUN_SECONDS:-86400}"
RUN_DIR="$PROJECT_DIR/run"
PID_FILE="$RUN_DIR/live-demo.pid"
STATE_FILE="$RUN_DIR/live-demo.state"
OUTPUT_LOG="$RUN_DIR/live-demo.out.log"
RUN_ID="live-$(date +%s)"

mkdir -p "$RUN_DIR" "$PROJECT_DIR/logs/$RUN_ID" "$PROJECT_DIR/evidence/$RUN_ID"

if [[ -f "$PID_FILE" ]]; then
  existing_pid="$(<"$PID_FILE")"
  if [[ "$existing_pid" =~ ^[0-9]+$ ]] && kill -0 "$existing_pid" 2>/dev/null; then
    echo "RTSA live demo is already running: pid=$existing_pid"
    cat "$STATE_FILE"
    exit 0
  fi
fi

if [[ ! -s "$PROJECT_DIR/fixtures/demo.h264" || ! -s "$PROJECT_DIR/fixtures/question-16k-mono.pcm" ]]; then
  "$PROJECT_DIR/scripts/prepare_fixtures.sh"
fi

nohup setsid env \
  AGORA_CHANNEL="$CHANNEL" \
  AGORA_RTM_CHANNEL="$CHANNEL" \
  RUN_SECONDS="$RUN_SECONDS" \
  SIMULATOR_TRANSPORT=rtsa \
  "$PROJECT_DIR/scripts/run_with_agent.sh" \
    --video "$PROJECT_DIR/fixtures/demo.h264" \
    --audio "$PROJECT_DIR/fixtures/question-16k-mono.pcm" \
    --width 352 --height 288 --fps 25 \
    --log-dir "$PROJECT_DIR/logs/$RUN_ID" \
    --evidence-dir "$PROJECT_DIR/evidence/$RUN_ID" \
  >"$OUTPUT_LOG" 2>&1 </dev/null &

live_pid=$!
printf '%s\n' "$live_pid" >"$PID_FILE"
printf 'channel=%s\npublisher_uid=4001\npid=%s\nrun_id=%s\nlog=%s\n' \
  "$CHANNEL" "$live_pid" "$RUN_ID" "$OUTPUT_LOG" >"$STATE_FILE"

sleep 2
if ! kill -0 "$live_pid" 2>/dev/null; then
  echo "RTSA live demo failed to stay running" >&2
  tail -n 80 "$OUTPUT_LOG" >&2
  exit 1
fi

echo "RTSA live demo started"
cat "$STATE_FILE"
echo "web=http://192.168.0.15:8090/cv75-register.html"
