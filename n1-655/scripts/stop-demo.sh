#!/usr/bin/env bash
set -euo pipefail

N1_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO_DIR="$(cd "$N1_DIR/.." && pwd)"

"$N1_DIR/web/scripts/stop_https_web.sh" || true
if [[ -x "$REPO_DIR/rtsa/scripts/stop_live_demo.sh" ]]; then
  "$REPO_DIR/rtsa/scripts/stop_live_demo.sh" || true
fi
"$N1_DIR/cv75-simulator/scripts/stop.sh" || true
"$N1_DIR/vlog-service/scripts/stop.sh" || true
echo "CES Vlog N1 fallback stopped"
