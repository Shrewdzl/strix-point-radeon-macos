#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
COMMON_INC="${SCRIPT_DIR}/../../common/include"
OUT_BIN="${BUILD_DIR}/phxhdmi"

mkdir -p "${BUILD_DIR}"
clang -arch x86_64 -mmacosx-version-min=15.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -I"${COMMON_INC}" -I"${SCRIPT_DIR}" \
    "${SCRIPT_DIR}/phxhdmi_mmio.c" \
    "${SCRIPT_DIR}/phxhdmi_link.c" \
    "${SCRIPT_DIR}/phxhdmi_hubp.c" \
    "${SCRIPT_DIR}/phxhdmi_main.c" \
    -framework IOKit -framework CoreFoundation \
    -o "${OUT_BIN}"

chmod 755 "${OUT_BIN}"
codesign --force --sign - "${OUT_BIN}"
codesign --verify --strict "${OUT_BIN}"
echo "built ${OUT_BIN}"
