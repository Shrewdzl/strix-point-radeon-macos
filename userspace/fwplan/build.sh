#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
COMMON_AMD="${SCRIPT_DIR}/../../common/amd"
OUT_BIN="${BUILD_DIR}/fwplan"

mkdir -p "${BUILD_DIR}"
clang++ -arch x86_64 -mmacosx-version-min=15.0 -std=c++17 -O2 -Wall -Wextra \
    -I"${COMMON_AMD}" \
    -o "${OUT_BIN}" \
    "${SCRIPT_DIR}/fwplan.cpp" \
    "${COMMON_AMD}/rdna3_ucode_extract.cpp"

codesign --force --sign - "${OUT_BIN}"
codesign --verify --strict "${OUT_BIN}"
echo "built ${OUT_BIN}"
