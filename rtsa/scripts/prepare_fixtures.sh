#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RTSA_SDK_ROOT="${RTSA_SDK_ROOT:-$PROJECT_DIR/vendor/agora_rtsa_sdk_v1.10.1}"
SDK_TEST_DATA_DIR="$RTSA_SDK_ROOT/example/test_data"
VIDEO_SOURCE="${VIDEO_SOURCE:-$SDK_TEST_DATA_DIR/send_video.h264}"
AUDIO_SOURCE="${AUDIO_SOURCE:-$SDK_TEST_DATA_DIR/send_audio_16k_1ch.pcm}"
VIDEO_FPS="${VIDEO_FPS:-25}"
FIXTURE_DIR="$PROJECT_DIR/fixtures"

mkdir -p "$FIXTURE_DIR"
test -r "$VIDEO_SOURCE"
test -r "$AUDIO_SOURCE"

codec="$(ffprobe -v error -select_streams v:0 -show_entries stream=codec_name -of csv=p=0 "$VIDEO_SOURCE")"
test "$codec" = h264
ffmpeg -hide_banner -loglevel warning -y -framerate "$VIDEO_FPS" -i "$VIDEO_SOURCE" \
  -map 0:v:0 -an -c:v copy -bsf:v h264_metadata=aud=insert \
  -f h264 "$FIXTURE_DIR/demo.h264"
cp "$AUDIO_SOURCE" "$FIXTURE_DIR/question-16k-mono.pcm"

video_sha="$(sha256sum "$FIXTURE_DIR/demo.h264" | awk '{print $1}')"
audio_sha="$(sha256sum "$FIXTURE_DIR/question-16k-mono.pcm" | awk '{print $1}')"
video_bytes="$(stat -c %s "$FIXTURE_DIR/demo.h264")"
audio_bytes="$(stat -c %s "$FIXTURE_DIR/question-16k-mono.pcm")"
video_dimensions="$(ffprobe -v error -f h264 -show_entries stream=width,height -of csv=p=0:s=x "$FIXTURE_DIR/demo.h264")"
cat >"$FIXTURE_DIR/manifest.json" <<EOF
{
  "video": {"path":"demo.h264","source":"RTSA-Lite example/test_data/send_video.h264","format":"h264_annexb_aud","dimensions":"$video_dimensions","fps":$VIDEO_FPS,"sha256":"$video_sha","bytes":$video_bytes},
  "audio": {"path":"question-16k-mono.pcm","source":"RTSA-Lite example/test_data/send_audio_16k_1ch.pcm","format":"pcm_s16le_16000_mono","sha256":"$audio_sha","bytes":$audio_bytes}
}
EOF

echo "fixtures prepared in $FIXTURE_DIR"
