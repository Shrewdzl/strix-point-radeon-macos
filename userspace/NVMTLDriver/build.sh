#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
COMMON_INC="$(cd "${SCRIPT_DIR}/../../common/include" && pwd)"
OUT_NAME="${1:-NVMTLDriver}"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
DEV_DIR="${DEVELOPER_DIR:-$(xcode-select -p)}"
SDK_PATH="${SDKROOT:-$(DEVELOPER_DIR="${DEV_DIR}" xcrun --show-sdk-path)}"

if [ -z "${VULKAN_HEADERS_DIR:-}" ]; then
    for candidate_dir in /opt/homebrew/include /usr/local/include "${SCRIPT_DIR}/../../../third_party/Vulkan-Headers/include"; do
        if [ -f "${candidate_dir}/vulkan/vulkan.h" ]; then
            VULKAN_HEADERS_DIR="${candidate_dir}"
            break
        fi
    done
fi

if [ -z "${VULKAN_HEADERS_DIR:-}" ] || [ ! -f "${VULKAN_HEADERS_DIR}/vulkan/vulkan.h" ]; then
    echo "ERROR: set VULKAN_HEADERS_DIR to a directory containing vulkan/vulkan.h" >&2
    exit 1
fi

mkdir -p "${BUILD_DIR}"
cd "${SCRIPT_DIR}/src"
DEVELOPER_DIR="${DEV_DIR}" xcrun clang \
    -target x86_64-apple-macos15.0 \
    -isysroot "${SDK_PATH}" \
    -O2 -g0 \
    -I"${COMMON_INC}" \
    -I"${VULKAN_HEADERS_DIR}" \
    -fobjc-arc -w -bundle \
    NVMTLDevice.m nvmtl_dlss.c dlss/elfhost.c dlss/lnxlibc.c \
    -framework Foundation -framework CoreFoundation -framework Metal -framework MetalFX \
    -framework IOSurface -framework IOKit -liconv \
    -o "${BUILD_DIR}/${OUT_NAME}"
echo "built ${BUILD_DIR}/${OUT_NAME}"
