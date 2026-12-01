#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
AGENT_SERVER_URL="${AGENT_SERVER_URL:-http://127.0.0.1:8081}"
GRAPH_NAME="${GRAPH_NAME:-voice_assistant}"
AGORA_UID="${AGORA_UID:-4001}"
AGORA_CHANNEL="${AGORA_CHANNEL:-ces-vlog-file-$(date +%s)}"
RUN_SECONDS="${RUN_SECONDS:-30}"
REQUEST_ID="file-sim-$(date +%s)"

for command in curl jq; do
  command -v "$command" >/dev/null || { echo "missing command: $command" >&2; exit 1; }
done

token_response="$(curl -fsS -X POST "$AGENT_SERVER_URL/token/generate" \
  -H 'Content-Type: application/json' \
  -d "{\"request_id\":\"$REQUEST_ID-token\",\"channel_name\":\"$AGORA_CHANNEL\",\"uid\":$AGORA_UID}")"
export AGORA_APP_ID="$(jq -er '.data.appId' <<<"$token_response")"
export AGORA_TOKEN="$(jq -er '.data.token' <<<"$token_response")"
export AGORA_RTM_TOKEN="$AGORA_TOKEN"
export AGORA_RTM_UID="${AGORA_RTM_UID:-$AGORA_UID}"
export AGORA_RTM_CHANNEL="${AGORA_RTM_CHANNEL:-$AGORA_CHANNEL}"
export AGORA_CHANNEL AGORA_UID AGORA_RTM_TOKEN AGORA_RTM_UID AGORA_RTM_CHANNEL

start_response_file="$(mktemp)"
agent_started=0
cleanup() {
  if [[ "$agent_started" == "1" ]]; then
    curl -fsS -X POST "$AGENT_SERVER_URL/stop" -H 'Content-Type: application/json' \
      -d "{\"request_id\":\"$REQUEST_ID-stop\",\"channel_name\":\"$AGORA_CHANNEL\"}" \
      >/dev/null 2>&1 || true
  fi
  rm -f "$start_response_file"
}
trap cleanup EXIT INT TERM

start_status="$(curl -sS -o "$start_response_file" -w '%{http_code}' -X POST "$AGENT_SERVER_URL/start" \
  -H 'Content-Type: application/json' \
  -d "{\"request_id\":\"$REQUEST_ID-start\",\"channel_name\":\"$AGORA_CHANNEL\",\"user_uid\":$AGORA_UID,\"graph_name\":\"$GRAPH_NAME\",\"timeout\":$((RUN_SECONDS + 60))}")"
if [[ "$start_status" != "200" ]]; then
  echo "agent start failed with HTTP $start_status: $(jq -c '{code,msg}' "$start_response_file" 2>/dev/null || true)" >&2
  exit 1
fi
agent_started=1

echo "channel=$AGORA_CHANNEL graph=$GRAPH_NAME uid=$AGORA_UID"
"$PROJECT_DIR/scripts/run.sh" --duration "$RUN_SECONDS" "$@"
