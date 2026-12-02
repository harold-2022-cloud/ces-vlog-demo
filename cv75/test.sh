#!/usr/bin/env bash
set -euo pipefail

CV75_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RTSA_DIR="$(cd "$CV75_DIR/../rtsa" && pwd)"
BUILD_DIR="$(mktemp -d /tmp/ces-vlog-cv75-test.XXXXXX)"
trap 'rm -rf "$BUILD_DIR"' EXIT

"${CXX:-g++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$RTSA_DIR/include" -I"$CV75_DIR/include" \
  "$CV75_DIR/src/cv75_integration.cpp" \
  "$CV75_DIR/tests/cv75_integration_test.cpp" \
  -o "$BUILD_DIR/cv75_integration_test"

"$BUILD_DIR/cv75_integration_test"
echo "CV75 integration contract test passed"
