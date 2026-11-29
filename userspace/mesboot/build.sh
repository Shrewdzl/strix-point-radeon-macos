#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
COMMON_INC="${SCRIPT_DIR}/../../common/include"
OUT_BIN="${BUILD_DIR}/mesboot"

mkdir -p "${BUILD_DIR}"
clang -arch x86_64 -mmacosx-version-min=15.0 -O2 \
    -I"${COMMON_INC}" -I"${SCRIPT_DIR}" \
    -o "${OUT_BIN}" \
    "${SCRIPT_DIR}/mesboot.c" \
    -framework IOKit -framework CoreFoundation

codesign --force --sign - "${OUT_BIN}"
codesign --verify --strict "${OUT_BIN}"
echo "built ${OUT_BIN}"
