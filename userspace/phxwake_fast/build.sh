#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
COMMON_INC="${SCRIPT_DIR}/../../common/include"
MESBOOT_INC="${SCRIPT_DIR}/../mesboot"

mkdir -p "${BUILD_DIR}"

clang -arch x86_64 -mmacosx-version-min=15.0 -O2 -Wall -Wextra \
    -I"${COMMON_INC}" -I"${MESBOOT_INC}" \
    -o "${BUILD_DIR}/phxwake_fast" \
    "${SCRIPT_DIR}/phxwake_fast.c" \
    -framework IOKit -framework CoreFoundation

clang -arch x86_64 -mmacosx-version-min=15.0 -O2 -Wall -Wextra \
    -o "${BUILD_DIR}/phxwaked" \
    "${SCRIPT_DIR}/phxwaked.c" \
    -framework IOKit -framework CoreFoundation

codesign --force --sign - "${BUILD_DIR}/phxwake_fast" "${BUILD_DIR}/phxwaked"
codesign --verify --strict "${BUILD_DIR}/phxwake_fast" "${BUILD_DIR}/phxwaked"
echo "built ${BUILD_DIR}/phxwake_fast and ${BUILD_DIR}/phxwaked"
