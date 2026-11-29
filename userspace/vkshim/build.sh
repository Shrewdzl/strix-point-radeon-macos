#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
OUT_DYLIB="${BUILD_DIR}/libvulkan.dylib"
INC_FLAGS=()

if [ -n "${VULKAN_HEADERS_DIR:-}" ] && [ -f "${VULKAN_HEADERS_DIR}/vulkan/vulkan.h" ]; then
    INC_FLAGS=(-I"${VULKAN_HEADERS_DIR}")
else
    for candidate_dir in /opt/homebrew/include /usr/local/include; do
        if [ -f "${candidate_dir}/vulkan/vulkan.h" ]; then
            INC_FLAGS=(-I"${candidate_dir}")
            break
        fi
    done
fi

mkdir -p "${BUILD_DIR}"
clang -arch x86_64 -mmacosx-version-min=15.0 -O2 -Wall -Wextra \
    ${INC_FLAGS[@]+"${INC_FLAGS[@]}"} \
    -dynamiclib -install_name @rpath/libvulkan.dylib \
    -o "${OUT_DYLIB}" \
    "${SCRIPT_DIR}/vkshim.c"

codesign --force --sign - "${OUT_DYLIB}"
codesign --verify --strict "${OUT_DYLIB}"
echo "built ${OUT_DYLIB}"
