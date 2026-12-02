#!/usr/bin/env bash
set -euo pipefail

N1_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO_DIR="$(cd "$N1_DIR/.." && pwd)"
export CES_VLOG_DATA_ROOT="${CES_VLOG_DATA_ROOT:-/home/lychee/ces-vlog-data}"
export CV75_BASE_URL="${CV75_BASE_URL:-http://127.0.0.1:8083}"
export CV75_CONTROL_TOKEN="${CV75_CONTROL_TOKEN:-demo-control-token}"
export CV75_BEARER_TOKEN="$CV75_CONTROL_TOKEN"
export N1_PUBLIC_BASE_URL="${N1_PUBLIC_BASE_URL:-http://127.0.0.1:8082}"
export CONVOAI_BASE_URL="${CONVOAI_BASE_URL:-http://127.0.0.1:8081}"
export CONVOAI_ACCESS_TOKEN="${CONVOAI_ACCESS_TOKEN:-demo-convoai-token}"

"$N1_DIR/vlog-service/scripts/start.sh"
"$N1_DIR/cv75-simulator/scripts/start.sh"

if [[ "${START_RTSA_FILE_STREAM:-1}" == "1" ]]; then
  "$REPO_DIR/rtsa/scripts/start_live_demo.sh"
fi

if [[ "${START_HTTPS_WEB:-1}" == "1" ]]; then
  export WEB_ROOT="${WEB_ROOT:-$N1_DIR/web}"
  "$N1_DIR/web/scripts/start_https_web.sh"
fi

echo "CES Vlog N1 fallback started"
echo "web=https://192.168.0.15:8443/cv75-register.html"
echo "vlog=https://192.168.0.15:8443/n1-vlog.html"
