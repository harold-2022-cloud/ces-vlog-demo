#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
: "${RTSA_SDK_ROOT:=$PROJECT_DIR/vendor/agora_rtsa_sdk_v1.10.1}"
: "${GATEWAY_SDK_ROOT:=/home/lychee/agora_rtc-master@a551d8a7ce8/.ten/app/ten_packages/system/agora_rtc_sdk}"
: "${SIMULATOR_TRANSPORT:=rtsa}"
if [[ -r "$PROJECT_DIR/config/runtime.env" ]]; then
  set -a
  source "$PROJECT_DIR/config/runtime.env"
  set +a
fi

case "$SIMULATOR_TRANSPORT" in
  rtsa)
    binary="$PROJECT_DIR/build/ces_vlog_rtsa_simulator"
    library_dir="$RTSA_SDK_ROOT/agora_sdk/lib/aarch64"
    ;;
  gateway)
    binary="$PROJECT_DIR/build/ces_vlog_gateway_simulator"
    library_dir="$GATEWAY_SDK_ROOT/lib"
    ;;
  *)
    echo "SIMULATOR_TRANSPORT must be rtsa or gateway" >&2
    exit 1
    ;;
esac
export LD_LIBRARY_PATH="$library_dir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

cd "$PROJECT_DIR"
exec "$binary" "$@"
