#!/usr/bin/env bash
set -euo pipefail

WEB_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO_ROOT="$(cd "$WEB_DIR/.." && pwd)"
WEB_ROOT="${WEB_ROOT:-/home/lychee/ces-vlog-demo}"

mkdir -p "$WEB_ROOT/assets" "$WEB_ROOT/docs"
install -m 0644 "$WEB_DIR/index.html" "$WEB_ROOT/index.html"
install -m 0644 "$WEB_DIR/cv75-register.html" "$WEB_ROOT/cv75-register.html"
install -m 0644 "$WEB_DIR/n1-vlog.html" "$WEB_ROOT/n1-vlog.html"
install -m 0644 "$WEB_DIR/assets/styles.css" "$WEB_ROOT/assets/styles.css"
install -m 0644 "$WEB_DIR/assets/app.js" "$WEB_ROOT/assets/app.js"
install -m 0644 "$WEB_DIR/assets/agora-rtc-sdk-ng.js" "$WEB_ROOT/assets/agora-rtc-sdk-ng.js"
install -m 0644 "$WEB_DIR/local_demo_server.js" "$WEB_ROOT/local_demo_server.js"
install -m 0644 "$REPO_ROOT/docs/architecture.html" "$WEB_ROOT/docs/index.html"

echo "RTSA Web subscriber deployed"
echo "url=http://192.168.0.15:8090/cv75-register.html"
