#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
: "${RTSA_SDK_ROOT:=$PROJECT_DIR/vendor/agora_rtsa_sdk_v1.10.1}"
: "${GATEWAY_SDK_ROOT:=/home/lychee/agora_rtc-master@a551d8a7ce8/.ten/app/ten_packages/system/agora_rtc_sdk}"
export RTSA_SDK_ROOT GATEWAY_SDK_ROOT

cmake -S "$PROJECT_DIR" -B "$PROJECT_DIR/build" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DRTSA_SDK_ROOT="$RTSA_SDK_ROOT" \
  -DGATEWAY_SDK_ROOT="$GATEWAY_SDK_ROOT"
cmake --build "$PROJECT_DIR/build" --parallel
