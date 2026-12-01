#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
: "${RTSA_SDK_ROOT:=$PROJECT_DIR/vendor/agora_rtsa_sdk_v1.10.1}"
OUTPUT="$PROJECT_DIR/build/hello_rtm_channel"

test -r "$RTSA_SDK_ROOT/agora_sdk/include/agora_rtc_api.h"
mkdir -p "$PROJECT_DIR/build"
gcc -std=gnu99 -O2 \
  -I"$RTSA_SDK_ROOT/agora_sdk/include" \
  -I"$RTSA_SDK_ROOT/example/utility" \
  "$RTSA_SDK_ROOT/example/hello_rtm/hello_rtm_channel.c" \
  "$RTSA_SDK_ROOT/example/utility/utility.c" \
  "$RTSA_SDK_ROOT/example/utility/md5.c" \
  "$RTSA_SDK_ROOT/example/utility/base64.c" \
  -L"$RTSA_SDK_ROOT/agora_sdk/lib/aarch64" \
  -Wl,-rpath,"$RTSA_SDK_ROOT/agora_sdk/lib/aarch64" \
  -lagora-rtc-sdk -lpthread -ldl -lm -o "$OUTPUT"
echo "RTM peer built: $OUTPUT"
