#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK_URL="${RTSA_SDK_URL:-https://download.agora.io/rtsasdk/release/Agora-RTSALite-RmRdRcAuAcAjCF-aarch64-linux-gnu-v1.10.1-20260907_142445-1285791.tgz}"
SDK_SHA256="${RTSA_SDK_SHA256:-850834b5b925ffb7fb447e97cf9ec5dc33fe0a0f68108e1a4954ee7590870fbe}"
VENDOR_DIR="$PROJECT_DIR/vendor"
DOWNLOAD_DIR="$VENDOR_DIR/downloads"
ARCHIVE_NAME="Agora-RTSALite-aarch64-v1.10.1.tgz"
ARCHIVE_PATH="${RTSA_ARCHIVE:-$DOWNLOAD_DIR/$ARCHIVE_NAME}"
TARGET_DIR="$VENDOR_DIR/agora_rtsa_sdk_v1.10.1"

mkdir -p "$DOWNLOAD_DIR"
if [[ -r "$TARGET_DIR/agora_sdk/include/agora_rtc_api.h" &&
      -r "$TARGET_DIR/agora_sdk/lib/aarch64/libagora-rtc-sdk.so" ]]; then
  echo "RTSA-Lite SDK already installed: $TARGET_DIR"
  exit 0
fi
if [[ -e "$TARGET_DIR" ]]; then
  echo "incomplete SDK target exists; inspect it before retrying: $TARGET_DIR" >&2
  exit 1
fi

if [[ ! -r "$ARCHIVE_PATH" ]]; then
  curl -fL --retry 3 --connect-timeout 20 --max-time 300 \
    -o "$DOWNLOAD_DIR/$ARCHIVE_NAME" "$SDK_URL"
  ARCHIVE_PATH="$DOWNLOAD_DIR/$ARCHIVE_NAME"
fi

actual_sha="$(sha256sum "$ARCHIVE_PATH" | awk '{print $1}')"
if [[ "$actual_sha" != "$SDK_SHA256" ]]; then
  echo "SDK checksum mismatch: expected $SDK_SHA256, got $actual_sha" >&2
  exit 1
fi
if tar -tzf "$ARCHIVE_PATH" | awk '/^\// || /(^|\/)\.\.($|\/)/ {bad=1} END{exit bad}'; then
  :
else
  echo "unsafe path found in SDK archive" >&2
  exit 1
fi

stage_dir="$(mktemp -d "$VENDOR_DIR/.rtsa-stage.XXXXXX")"
cleanup() {
  if [[ -d "$stage_dir" ]]; then
    rm -rf -- "$stage_dir"
  fi
}
trap cleanup EXIT
tar --no-same-owner -xzf "$ARCHIVE_PATH" -C "$stage_dir"
test -r "$stage_dir/agora_rtsa_sdk/agora_sdk/include/agora_rtc_api.h"
test -r "$stage_dir/agora_rtsa_sdk/agora_sdk/lib/aarch64/libagora-rtc-sdk.so"
mv "$stage_dir/agora_rtsa_sdk" "$TARGET_DIR"
rmdir "$stage_dir"
trap - EXIT
echo "RTSA-Lite SDK installed: $TARGET_DIR"
