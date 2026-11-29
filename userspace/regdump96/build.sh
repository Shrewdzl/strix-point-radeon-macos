#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
OUT_BIN="${BUILD_DIR}/regdump96"

mkdir -p "${BUILD_DIR}"
clang -arch x86_64 -mmacosx-version-min=15.0 -O2 -Wall -Wextra \
    "${SCRIPT_DIR}/regdump96.c" \
    -framework IOKit -framework CoreFoundation \
    -o "${OUT_BIN}"

codesign --force --sign - "${OUT_BIN}"
codesign --verify --strict "${OUT_BIN}"
echo "built ${OUT_BIN}"
