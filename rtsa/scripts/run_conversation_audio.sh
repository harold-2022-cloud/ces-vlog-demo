#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 2 ]]; then
  echo "usage: $0 CHANNEL CV75_UID" >&2
  exit 2
fi
PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
AGORA_CHANNEL="$1"
AGORA_UID="$2"
TOKEN_API_URL="${TOKEN_API_URL:-http://127.0.0.1:8081/token/generate}"
RUN_SECONDS="${CONVERSATION_RUN_SECONDS:-3600}"
RUN_ID="conversation-${AGORA_CHANNEL//[^0-9A-Za-z_-]/_}"
REQUEST_ID="audio-file-$(date +%s)-$AGORA_UID"

for command in curl jq; do
  command -v "$command" >/dev/null || {
    echo "missing command: $command" >&2
    exit 1
  }
done

token_response="$(curl -fsS -X POST "$TOKEN_API_URL" \
  -H 'Content-Type: application/json' \
  -d "{\"request_id\":\"$REQUEST_ID\",\"channel_name\":\"$AGORA_CHANNEL\",\"uid\":$AGORA_UID}")"
export AGORA_APP_ID="$(jq -er '.data.appId' <<<"$token_response")"
export AGORA_TOKEN="$(jq -er '.data.token' <<<"$token_response")"
export AGORA_CHANNEL AGORA_UID

exec "$PROJECT_DIR/scripts/run.sh" \
  --disable-video --disable-rtm \
  --audio "$PROJECT_DIR/fixtures/question-16k-mono.pcm" \
  --duration "$RUN_SECONDS" \
  --log-dir "$PROJECT_DIR/logs/$RUN_ID" \
  --evidence-dir "$PROJECT_DIR/evidence/$RUN_ID"
