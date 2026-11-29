#!/bin/zsh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON_INC="$(cd "$HERE/../../common/include" && pwd)"
BRINGUP_INC="$(cd "$HERE/../PhxBringup" && pwd)"
SDK="$(/usr/bin/xcrun --show-sdk-path)"
KRNL_INC="$SDK/System/Library/Frameworks/Kernel.framework/Versions/A/Headers"
BUILD_DIR="${BUILD_DIR:-$HERE/build}"
OUT="$BUILD_DIR/PhxAccel.kext"
mkdir -p "$BUILD_DIR"
mkdir -p "$OUT/Contents/MacOS"

CXXFLAGS=(-arch x86_64 -mmacosx-version-min=11.0 -fapple-kext -mkernel -nostdinc
  -I"$KRNL_INC" -I"$HERE" -I"$COMMON_INC" -I"$BRINGUP_INC"
  -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT
  -std=c++17 -fno-rtti -fno-exceptions -fno-builtin -fno-common -mno-sse -O2
  -Wall -Wno-unused-parameter -Wno-inconsistent-missing-override -Wno-unused-function -Wno-unused-variable -Wno-deprecated-declarations)

/usr/bin/clang++ "${CXXFLAGS[@]}" -I"$HERE/accel" -I"$HERE/accel/iofam" -I"$HERE/accel/re" \
  -DNMX_ACCEL -DNM_TAHOE -DPHX_FB \
  -c "$HERE/accel/nvrm-accel.cpp" -o "$BUILD_DIR/accel.o"
/usr/bin/clang++ "${CXXFLAGS[@]}" \
  -c "$HERE/accel/phxfb.cpp" -o "$BUILD_DIR/phxfb.o"
/usr/bin/clang++ "${CXXFLAGS[@]}" \
  -c "$HERE/accel/phxagdc.cpp" -o "$BUILD_DIR/phxagdc.o"
/usr/bin/clang++ -arch x86_64 -mmacosx-version-min=11.0 -nostdlib -Xlinker -kext -Wl,-undefined,dynamic_lookup \
  "$BUILD_DIR/accel.o" "$BUILD_DIR/phxfb.o" "$BUILD_DIR/phxagdc.o" \
  -o "$OUT/Contents/MacOS/PhxAccel"
cp "$HERE/Info.plist" "$OUT/Contents/Info.plist"
plutil -lint "$OUT/Contents/Info.plist" >/dev/null
codesign --force --sign - "$OUT"
codesign --verify --strict "$OUT"
/usr/bin/dwarfdump --uuid "$OUT/Contents/MacOS/PhxAccel"
/usr/bin/shasum -a 256 "$OUT/Contents/MacOS/PhxAccel"
