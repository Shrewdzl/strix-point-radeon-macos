#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
OUT_BIN="${BUILD_DIR}/phxctl"

mkdir -p "${BUILD_DIR}"
clang -arch x86_64 -mmacosx-version-min=15.0 -O2 -Wall -Wextra -Wno-unused-parameter \
    -o "${OUT_BIN}" \
    "${SCRIPT_DIR}/phxctl.c" \
    -framework IOKit -framework CoreFoundation

codesign --force --sign - "${OUT_BIN}"
codesign --verify --strict "${OUT_BIN}"
echo "built ${OUT_BIN}"
