#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
PAYLOAD_HDR="${BUILD_DIR}/vcn_settle_payload.h"
OUT_BIN="${BUILD_DIR}/vcn_settle"

mkdir -p "${BUILD_DIR}"
if [ ! -f "${PAYLOAD_HDR}" ]; then
    bash "${SCRIPT_DIR}/gen_payload.sh" "${PAYLOAD_HDR}"
fi

clang -arch x86_64 -mmacosx-version-min=15.0 -O2 -Wall -Wextra \
    -I"${BUILD_DIR}" -I"${SCRIPT_DIR}" \
    "${SCRIPT_DIR}/vcn_settle.m" \
    -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework VideoToolbox \
    -o "${OUT_BIN}"

codesign --force --sign - "${OUT_BIN}"
codesign --verify --strict "${OUT_BIN}"
echo "built ${OUT_BIN}"
