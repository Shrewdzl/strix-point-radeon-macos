# Building from Source

English | [简体中文](BUILD_CN.md)

Most users should install the [prebuilt release](INSTALL.md). Build from source if you want to modify the driver or audit the binaries.

## Requirements

- macOS with Xcode Command Line Tools (`clang`, `clang++`, `make`, `codesign`, `plutil`).
- For the external components (section 3): Vulkan-Headers, Meson/Ninja and Python (`mako`, `pyyaml`, `packaging`), `glslangValidator`, and the FFmpeg and SDL2 sources.

## 1. Kexts and Userspace Tools

```bash
./build-all.sh --out ./dist --all        # everything
./build-all.sh --out ./dist --kexts      # kexts only
./build-all.sh --out ./dist --userspace  # userspace tools only
```

Output (built out of tree, ad-hoc signed):

- `dist/kexts/`: `PhxBringup.kext`, `PhxAccel.kext`, `StrixAMDFB.kext`
- `dist/userspace/`: `phxctl`, `fwplan`, `libvulkan.dylib` (vkshim), `mesboot`, `phxwake_fast`, `phxwaked`, `phxhdmi`, `regdump96`, `libvcnvt.dylib`, `vcn_settle`, `icon_warmup`

Offline self-tests that need no GPU:

```bash
./dist/userspace/phxhdmi selftest
./dist/userspace/phxwake_fast selftest
```

## 2. AMD GPU Firmware

Firmware is never committed to this repository. Download and verify it:

```bash
./scripts/fetch-amdgpu-fw.sh --dest /Users/Shared/gpu/fw
./scripts/fetch-amdgpu-fw.sh --check-only --dest /Users/Shared/gpu/fw
```

The script is pinned to `linux-firmware` tag `20260916` (commit `ab23307cfe7f9366c819025ca3e4778299bc2db2`), downloads from GitLab with `git.kernel.org` as fallback, and checks the SHA-256 of all 10 files.

## 3. External Components

These need large upstream source trees and are built separately.

| Component | Source in this repo | Build |
|---|---|---|
| `NVMTLDriver.bundle` (Metal plugin) | `userspace/NVMTLDriver/` | `VULKAN_HEADERS_DIR=/path/to/Vulkan-Headers/include BUILD_DIR=./dist/NVMTLDriver bash userspace/NVMTLDriver/build.sh` |
| `libvulkan_radeon.dylib` (Mesa RADV) | `userspace/mesa-patches/` | See [`userspace/mesa-patches/README.txt`](../userspace/mesa-patches/README.txt) |
| FFmpeg 8 shared libraries | `userspace/ffmpeg-build/` | `userspace/ffmpeg-build/build-ffmpeg.sh` (FFmpeg 8.1.2, SDL2 2.32.10) |
| `StrixVCNDecoder.bundle` | `userspace/StrixVCNDecoder/` | `FFMPEG_PREFIX=/Users/Shared/gpu/ffmpeg BUILD_DIR=./dist/StrixVCNDecoder bash userspace/StrixVCNDecoder/build.sh` |
| `StrixVCNEncoder.bundle` | `userspace/StrixVCNEncoder/` | `FFMPEG_PREFIX=/Users/Shared/gpu/ffmpeg BUILD_DIR=./dist/StrixVCNEncoder bash userspace/StrixVCNEncoder/build.sh` |

Notes:

- `NVMTLDriver.bundle` also needs NullMoth's shader translator `libnvmtl_translate.dylib` (LGPL-3.0-or-later) and the `air-runtime/` libraries (`libLLVM.dylib`, `libzstd.1.dylib`). Place the binary in `Contents/MacOS/` and use `userspace/NVMTLDriver/Info.plist`. Sources and licenses are listed in [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md).
- `userspace/NVMTLDriver/build.sh` and `kernel/PhxBringup/build.sh` automatically pick up the shared direct-scanout ABI header from `common/include/phx_scanout_direct_abi.h`.
- Apply all patches `0001..0017` in `userspace/mesa-patches/` on top of Mesa `f5cb8ee` + Cobalt64 `0001..0009` and build with `-Dvideo-codecs=all` so that direct-commit piggyback, PM4 optimizations, and VCN 4.0.5 hardware decode/encode are all enabled.
- Pair FFmpeg's `lib/` directory with the `libvulkan.dylib` produced by `userspace/vkshim/build.sh`.

## 4. Installing Your Build

Arrange the external components in the same layout as the release package (`PhxGPU/`, `StrixVCNDecoder.bundle`, `StrixVCNEncoder.bundle` next to `kexts/` and `userspace/`), then run the installer against it:

```bash
sudo ./install.sh install --pkg-root ./dist --dry-run
sudo ./install.sh install --pkg-root ./dist
```

## 5. Optional CPU Helper

`optional/cpu-cppc/` contains an optional AMD CPPC tuning script and LaunchDaemon. It is not part of the GPU install. `PhxBringup.kext` and the wake script already re-apply the CPU performance request after boot and S4 wake, which prevents the CPU from staying at 2.0 GHz; the optional script only adds manual CPU policy tuning.

## Contributing

- Keep the source tree free of binaries, firmware, Apple files and personal data; the release audit script in `tools/` checks this.
- Pull requests with test reports from other Strix Point machines are especially welcome. Please include your machine model, BIOS UMA size, panel type and macOS build.
