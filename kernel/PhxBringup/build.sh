#!/bin/zsh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON_INC="$(cd "$HERE/../../common/include" && pwd)"
SDK="$(/usr/bin/xcrun --show-sdk-path)"
KRNL_INC="$SDK/System/Library/Frameworks/Kernel.framework/Versions/A/Headers"
BUILD_DIR="${BUILD_DIR:-$HERE/build}"
OUT="$BUILD_DIR/PhxBringup.kext"
mkdir -p "$OUT/Contents/MacOS"

CFLAGS=(-arch x86_64 -mmacosx-version-min=11.0 -mkernel -fno-builtin -fno-common -nostdinc -mno-sse -mno-sse2 -mno-mmx -mno-avx
  -I"$KRNL_INC" -I"$COMMON_INC" -I"$HERE" -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT -Os
  -Wall -Wextra -Wno-unused-parameter -Wno-inconsistent-missing-override -Wno-unused-function -Wno-deprecated-declarations)

/usr/bin/clang -x c "${CFLAGS[@]}" -c "$HERE/kmod_info.c" -o "$BUILD_DIR/kmod_info.o"
/usr/bin/clang++ "${CFLAGS[@]}" -std=c++17 -fapple-kext -fno-rtti -fno-exceptions \
  -c "$HERE/PhxBringup.cpp" -o "$BUILD_DIR/PhxBringup.o"
/usr/bin/clang++ -arch x86_64 -mmacosx-version-min=11.0 -nostdlib -Xlinker -kext -Wl,-undefined,dynamic_lookup \
  "$BUILD_DIR/kmod_info.o" "$BUILD_DIR/PhxBringup.o" \
  -o "$OUT/Contents/MacOS/PhxBringup"
cp "$HERE/Info.plist" "$OUT/Contents/Info.plist"
plutil -lint "$OUT/Contents/Info.plist" >/dev/null
codesign --force --sign - "$OUT"
codesign --verify --strict "$OUT"
/usr/bin/dwarfdump --uuid "$OUT/Contents/MacOS/PhxBringup"
/usr/bin/shasum -a 256 "$OUT/Contents/MacOS/PhxBringup"
