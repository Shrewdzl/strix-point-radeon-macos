#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
FFMPEG_PREFIX="${FFMPEG_PREFIX:-/Users/Shared/gpu/ffmpeg}"
DEFAULT_DECODER_LIBS="/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU/nvmtl/StrixVCNDecoder.bundle/Contents/Libraries"
FFMPEG_LIB_DIR="${FFMPEG_LIB_DIR:-${FFMPEG_PREFIX}/lib}"
if { [ ! -f "${FFMPEG_LIB_DIR}/libavcodec.62.dylib" ] || [ ! -f "${FFMPEG_LIB_DIR}/libavutil.60.dylib" ]; } && [ -d "${DEFAULT_DECODER_LIBS}" ]; then
    FFMPEG_LIB_DIR="${DEFAULT_DECODER_LIBS}"
fi
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
BUNDLE_DIR="${BUILD_DIR}/StrixVCNEncoder.bundle"

if [ ! -d "${FFMPEG_LIB_DIR}" ]; then
    echo "ERROR: missing FFmpeg library directory: ${FFMPEG_LIB_DIR}" >&2
    exit 1
fi

mkdir -p "${BUNDLE_DIR}/Contents/MacOS"
cp "${SCRIPT_DIR}/Info.plist" "${BUNDLE_DIR}/Contents/Info.plist"

clang -arch x86_64 -mmacosx-version-min=15.0 -O3 -mavx2 \
    -Wall -Wextra -Wno-unused-parameter -bundle \
    -o "${BUNDLE_DIR}/Contents/MacOS/StrixVCNEncoder" \
    "${SCRIPT_DIR}/StrixVCNEncoder.c" \
    -framework CoreFoundation -framework CoreMedia -framework CoreVideo \
    -framework IOSurface -framework VideoToolbox -framework IOKit \
    -L"${FFMPEG_LIB_DIR}" -lavcodec.62 -lavutil.60 -lvulkan -lm \
    -Wl,-rpath,@loader_path/../../../StrixVCNDecoder.bundle/Contents/Libraries \
    -Wl,-rpath,"${DEFAULT_DECODER_LIBS}" \
    -Wl,-rpath,"${FFMPEG_LIB_DIR}"

codesign --force --sign - "${BUNDLE_DIR}"
codesign --verify --deep --strict "${BUNDLE_DIR}"
echo "built ${BUNDLE_DIR}"
