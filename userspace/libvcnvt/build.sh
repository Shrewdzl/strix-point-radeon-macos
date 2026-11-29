#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
OUT_DYLIB="${BUILD_DIR}/libvcnvt.dylib"

mkdir -p "${BUILD_DIR}"
clang -arch x86_64 -mmacosx-version-min=15.0 -O2 -Wall -Wextra -dynamiclib \
    -install_name /Library/GPUBundles/nvmtl/libvcnvt.dylib \
    -o "${OUT_DYLIB}" \
    "${SCRIPT_DIR}/libvcnvt.c" \
    -framework CoreFoundation

codesign --force --sign - "${OUT_DYLIB}"
codesign --verify --strict "${OUT_DYLIB}"
echo "built ${OUT_DYLIB}"
