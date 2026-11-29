#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
FFMPEG_PREFIX="${FFMPEG_PREFIX:-/Users/Shared/gpu/ffmpeg}"
FFMPEG_LIB_DIR="${FFMPEG_PREFIX}/lib"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
BUNDLE_DIR="${BUILD_DIR}/StrixVCNDecoder.bundle"

if [ ! -d "${FFMPEG_LIB_DIR}" ]; then
    echo "ERROR: missing FFmpeg library directory: ${FFMPEG_LIB_DIR}" >&2
    exit 1
fi

mkdir -p "${BUNDLE_DIR}/Contents/MacOS" "${BUNDLE_DIR}/Contents/Libraries"
cp "${SCRIPT_DIR}/Info.plist" "${BUNDLE_DIR}/Contents/Info.plist"

for dylib_name in libavcodec.62.dylib libavutil.60.dylib libvulkan.dylib; do
    if [ -f "${FFMPEG_LIB_DIR}/${dylib_name}" ]; then
        cp "${FFMPEG_LIB_DIR}/${dylib_name}" "${BUNDLE_DIR}/Contents/Libraries/${dylib_name}"
    fi
done

clang -arch x86_64 -mmacosx-version-min=15.0 -O3 -mavx2 \
    -Wall -Wextra -Wno-unused-parameter -bundle \
    -o "${BUNDLE_DIR}/Contents/MacOS/StrixVCNDecoder" \
    "${SCRIPT_DIR}/StrixVCNDecoder.c" \
    -framework CoreFoundation -framework CoreMedia -framework CoreVideo \
    -framework IOSurface -framework VideoToolbox -framework IOKit \
    -L"${FFMPEG_LIB_DIR}" -lavcodec.62 -lavutil.60 -lvulkan \
    -Wl,-rpath,@loader_path/../Libraries \
    -Wl,-rpath,"${FFMPEG_LIB_DIR}"

codesign --force --sign - "${BUNDLE_DIR}"
codesign --verify --strict "${BUNDLE_DIR}"
echo "built ${BUNDLE_DIR}"
