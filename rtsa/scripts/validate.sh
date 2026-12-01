#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
"$PROJECT_DIR/scripts/run.sh" --validate-only "$@"
ffmpeg -hide_banner -v error -f h264 -i "$PROJECT_DIR/fixtures/demo.h264" -f null -
echo "ffmpeg H.264 decode passed"
