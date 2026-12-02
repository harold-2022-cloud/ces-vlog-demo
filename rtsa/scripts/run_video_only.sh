#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOKEN_API_URL="${TOKEN_API_URL:-http://127.0.0.1:8081/token/generate}"
AGORA_UID="${AGORA_UID:-4001}"
AGORA_CHANNEL="${AGORA_CHANNEL:-ces-vlog-live}"
REQUEST_ID="video-file-$(date +%s)"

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

exec "$PROJECT_DIR/scripts/run.sh" --disable-audio --disable-rtm "$@"
