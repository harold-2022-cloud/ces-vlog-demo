#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
AGENT_SERVER_URL="${AGENT_SERVER_URL:-http://127.0.0.1:8081}"
RUN_SECONDS="${RUN_SECONDS:-18}"
PUBLISH_DELAY_SECONDS="${PUBLISH_DELAY_SECONDS:-8}"
PEER_UID="${PEER_UID:-5002}"
RUN_ID="rtsa-twopeer-$(date +%s)"
CHANNEL="${AGORA_CHANNEL:-ces-rtsa-rtm-$RUN_ID}"
LOG_DIR="$PROJECT_DIR/logs/$RUN_ID"
EVIDENCE_DIR="$PROJECT_DIR/evidence/$RUN_ID"
PEER_LOG="$EVIDENCE_DIR/rtm_peer.log"
: "${RTSA_SDK_ROOT:=$PROJECT_DIR/vendor/agora_rtsa_sdk_v1.10.1}"

mkdir -p "$LOG_DIR" "$EVIDENCE_DIR"
if [[ ! -x "$PROJECT_DIR/build/hello_rtm_channel" ]]; then
  "$PROJECT_DIR/scripts/build_rtm_peer.sh"
fi

peer_response="$(curl -fsS -X POST "$AGENT_SERVER_URL/token/generate" \
  -H 'Content-Type: application/json' \
  -d "{\"request_id\":\"$RUN_ID-peer-token\",\"channel_name\":\"$CHANNEL\",\"uid\":$PEER_UID}")"
peer_app_id="$(jq -er '.data.appId' <<<"$peer_response")"
peer_token="$(jq -er '.data.token' <<<"$peer_response")"

peer_pid=""
cleanup() {
  if [[ -n "$peer_pid" ]] && kill -0 "$peer_pid" 2>/dev/null; then
    kill "$peer_pid" 2>/dev/null || true
    wait "$peer_pid" 2>/dev/null || true
  fi
}
trap cleanup EXIT INT TERM

LD_LIBRARY_PATH="$RTSA_SDK_ROOT/agora_sdk/lib/aarch64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
  stdbuf -oL -eL "$PROJECT_DIR/build/hello_rtm_channel" \
  -i "$peer_app_id" -t "$peer_token" -u "$PEER_UID" -c "$CHANNEL" \
  -m hello-from-rtsa-peer -y string -T ces-vlog-peer \
  -d "$PUBLISH_DELAY_SECONDS" -w "$RUN_SECONDS" >"$PEER_LOG" 2>&1 &
peer_pid=$!

peer_ready=0
for _ in $(seq 1 100); do
  if rg -q 'SUBSCRIBE_RESULT .*code=0' "$PEER_LOG"; then
    peer_ready=1
    break
  fi
  kill -0 "$peer_pid" 2>/dev/null || break
  sleep 0.1
done
if [[ "$peer_ready" != "1" ]]; then
  echo "RTM peer did not subscribe successfully" >&2
  sed -n '1,80p' "$PEER_LOG" >&2
  exit 1
fi

AGORA_CHANNEL="$CHANNEL" RUN_SECONDS="$RUN_SECONDS" SIMULATOR_TRANSPORT=rtsa \
  "$PROJECT_DIR/scripts/run_with_agent.sh" \
  --log-dir "$LOG_DIR" --evidence-dir "$EVIDENCE_DIR"
wait "$peer_pid"
peer_pid=""

events="$LOG_DIR/events.jsonl"
rg -q '"event":"rtsa_rtm_subscribe_result".*"error":"0"' "$events"
rg -q '"event":"rtsa_rtm_publish_result".*"state":"1"' "$events"
rg -q "\"event\":\"rtsa_rtm_data\".*\"source\":\"$PEER_UID\"" "$events"
rg -q '"event":"simulator_complete".*"send_failures":"0"' "$events"
rg -q 'RECV .*sender=4001 .*custom_type=ces-vlog-status' "$PEER_LOG"
rg -q 'PUBLISH_RESULT .*state=RECEIVED' "$PEER_LOG"

echo "RTSA RTC + ConvoAI + bidirectional RTM validation passed"
echo "logs=$LOG_DIR"
echo "evidence=$EVIDENCE_DIR"
