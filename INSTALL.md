# Installation & Build Guide

English | [简体中文](INSTALL_CN.md)

This guide covers both **installing from a prebuilt release package** and **building the entire stack from source**.

- **Prebuilt Release Downloads**: <https://github.com/Shrewdzl/strix-point-radeon-macos/releases>
- **MECHREVO XingYao 14 EFI & Strix Point Reference Peripherals**: [MECHREVO XingYao 14 EFI (`Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI`)](https://github.com/Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI)

## Part 1: Prepare Your OpenCore EFI

Regardless of whether you install from a release package or build locally, your OpenCore EFI requires (for the MECHREVO XingYao 14 EFI, portable Strix Point OpenCore EFI template, ACPI SSDTs, and audio/Wi-Fi/Bluetooth/S4 reference, see [MECHREVO XingYao 14 EFI (`Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI`)](https://github.com/Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI)):

1. Copy `PhxBringup.kext` into `EFI/OC/Kexts/PhxBringup.kext` and add it to `config.plist -> Kernel -> Add`.
2. Ensure `Lilu.kext` and `AMFIPass.kext` are present and enabled.
3. In `NVRAM -> Add -> 7C436110-AB2A-4BBB-A880-FE41995C9F82 -> boot-args`, include:
   ```text
   phxdebug=1 -amfipassbeta ipc_control_port_options=0
   ```
   **Never remove `phxdebug=1`**: userspace GPU/VCN bring-up requires `PhxBringup` privileged selectors (`100–116`) enabled by `phxdebug=1`.
4. Set `Misc -> Security -> SecureBootModel` to `Disabled`.
5. Set `NVRAM -> Add -> 7C436110-AB2A-4BBB-A880-FE41995C9F82 -> csr-active-config` to `7F080000` (`0x87F`).

## Part 2: One-Click Install from a Prebuilt Release Package

Download the latest archive and `.sha256` checksum from [GitHub Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases) and extract it locally. A prebuilt release package contains `kexts/` (including `PhxBringup.kext 1.0.83`), `userspace/`, `PhxGPU/` (with `NVMTLDriver.bundle`, `libnvmtl_translate.dylib`, `air-runtime/`, encode-enabled + r156 `BO_HANDLES`-skip `nvmtl/libvulkan_radeon.dylib`, and `radv_vcn_encode.enabled`), `StrixVCNDecoder.bundle`, `StrixVCNEncoder.bundle`, and bundled FFmpeg shared libraries.

### Step 1: Check Current System State

```bash
./install.sh status
```

### Step 2: Dry-Run Preview

```bash
./install.sh install --pkg-root /path/to/release-pkg --dry-run
```

### Step 3: Run the Idempotent Installer

```bash
sudo ./install.sh install --pkg-root /path/to/release-pkg
```

Useful optional flags:

- `--with-hdmi`: enable external HDMI dual-display (`phxhdmi-on` flag + `launchd/optional/org.strixarc.phxhdmid.plist`). Disabled by default for cross-brand safety.
- `--with-icon-warmup`: install `icon_warmup` + `launchd/optional/local.iconwarmup.plist` (`LaunchAgent`, `LimitLoadToSessionType = Aqua`).
- `--with-tongfang-ec-note`: print TongFang/Insyde EC `-phxtongfangec` reminder in the final checklist.
- `--offline-fw /path/to/fw`: copy pre-downloaded AMD `.bin` blobs and strictly verify all 10 SHA-256 digests without network access.
- `--skip-firmware`: skip the firmware step if `/Users/Shared/gpu/fw` is already populated.
- `--force-stage`: stage files on disk before your first reboot into `PhxBringup.kext` + `phxdebug=1`.

What `install.sh install` performs:

1. Runs pre-flight checks (macOS 26, `x86_64`, `1002:150E`/`1002:1900`, SIP, `PhxBringup`, `phxdebug=1`).
2. Creates an **immutable** backup in `/Users/Shared/gpu_backup/first_archive/` (never overwritten on repeat runs).
3. Fetches & verifies all 10 AMD firmware blobs via `scripts/fetch-amdgpu-fw.sh` (locked to `linux-firmware` tag `20260916`).
4. Deploys `PhxGPU/` into `/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU/`, symlinks `/Library/GPUBundles/{NVMTLDriver.bundle,nvmtl}`, and installs `config/nvmtl-allow.txt` and `config/radeon_icd.json`.
5. Deploys `StrixVCNDecoder.bundle` and `StrixVCNEncoder.bundle` into both `PhxGPU/nvmtl/` and `/Library/Video/Plug-Ins/`, and writes `PhxGPU/nvmtl/radv_vcn_encode.enabled`.
6. Deploys scripts, binaries, and default feature flags (`phxboot-m2`, `phxboot-vcn`, `phxboot-gpucopy`, `phxboot-apps`) under `/Users/Shared/gpu/` and `/usr/local/libexec/`.
7. Installs `PhxAccel.kext` and `StrixAMDFB.kext` to `/Library/Extensions/` and rebuilds `/Library/KernelCollections/AuxiliaryKernelExtensions.kc` via `kmutil create -n aux`.
8. Installs core LaunchDaemons (`launchd/local.phxboot.plist`, `launchd/local.phxwake.plist`, `launchd/local.phxgcg.plist`) and sets `nvram phxfb-boot=1`.

### Uninstalling Safely

```bash
sudo ./install.sh uninstall --dry-run
sudo ./install.sh uninstall
```

Add `--restore-archive` to restore the original files saved in `/Users/Shared/gpu_backup/first_archive/`. Removed items are moved to `~/.Trash/` (never deleted irreversibly), NVRAM `phxfb-boot` is cleared, and a clean AuxKC is rebuilt.

## Part 3: Building Everything from Source

### 3.1 Core Kexts & 11 Standalone Userspace Binaries

Requires macOS with Xcode Command Line Tools (`clang`, `clang++`, `make`, `codesign`, `plutil`). All outputs are built out-of-tree so the source tree remains clean:

```bash
./build-all.sh --out ./dist --all
```

You can also target subsets:

```bash
./build-all.sh --out ./dist --kexts
./build-all.sh --out ./dist --userspace
```

This compiles and ad-hoc signs:

- **3 Kexts** (`dist/kexts/`): `PhxBringup.kext`, `PhxAccel.kext`, `StrixAMDFB.kext`
- **11 Userspace Binaries** (`dist/userspace/`): `phxctl`, `fwplan`, `libvulkan.dylib` (`vkshim`), `mesboot`, `phxwake_fast`, `phxwaked`, `phxhdmi`, `regdump96`, `libvcnvt.dylib`, `vcn_settle`, `icon_warmup`

Offline self-tests available right after compilation:

```bash
./dist/userspace/phxhdmi selftest
./dist/userspace/phxwake_fast selftest
```

### 3.2 AMD GPU Firmware Blobs (`20260916`)

```bash
./scripts/fetch-amdgpu-fw.sh --dest /Users/Shared/gpu/fw
./scripts/fetch-amdgpu-fw.sh --check-only --dest /Users/Shared/gpu/fw
```

Locked upstream revision: `20260916` (commit `ab23307cfe7f9366c819025ca3e4778299bc2db2`), primary mirror GitLab `linux-firmware`, automatic fallback `git.kernel.org`.

### 3.3 External Heavy-Dependency Components

Five runtime components require large external upstream trees or cross-toolchains:

1. **`NVMTLDriver.bundle`** (`userspace/NVMTLDriver/`):
   - Compile the bundle binary with `VULKAN_HEADERS_DIR=/path/to/Vulkan-Headers/include BUILD_DIR=./dist/NVMTLDriver bash userspace/NVMTLDriver/build.sh`.
   - Assemble `NVMTLDriver.bundle/Contents/Info.plist` from `userspace/NVMTLDriver/Info.plist`, place `NVMTLDriver` in `Contents/MacOS/`, and supply NullMoth's `libnvmtl_translate.dylib` (LGPL-3.0-or-later, from NullMoth `translator/`) plus `air-runtime/{libLLVM.dylib,libzstd.1.dylib}` (see [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)).
2. **Mesa RADV (`libvulkan_radeon.dylib`)** (`userspace/mesa-patches/`):
   - Checkout Mesa commit `f5cb8ee032adabef599ae892ec4e42d796b84da9`, apply Cobalt64's Darwin patches `0001..0009`, then apply `userspace/mesa-patches/0001..0012` (including `0012-radv-darwin-disk-cache-getgid.patch` for WebKit GPU sandbox disk cache).
   - Configure with `-Dvideo-codecs=all` (or `h264dec,h265dec,av1dec,vp9dec,h264enc,h265enc,av1enc`) as documented in [`userspace/mesa-patches/README.txt`](userspace/mesa-patches/README.txt) so H.264/HEVC/AV1 hardware encode and H.264/HEVC/VP9/AV1 hardware decode are both enabled.
   - The prebuilt `libvulkan_radeon.dylib` also skips unused `BO_HANDLES` list assembly in `radv_amdgpu_winsys_cs_submit` on the Darwin winsys path (see [`userspace/mesa-patches/README.txt`](userspace/mesa-patches/README.txt)).
3. **FFmpeg 8 Shared Libraries** (`userspace/ffmpeg-build/`):
   - Fetch FFmpeg 8.1.2 and SDL2 2.32.10, then build with `userspace/ffmpeg-build/build-ffmpeg.sh` and `userspace/ffmpeg-build/ffmpeg-patches/0001-ffplay-hwaccel-without-the-Vulkan-renderer.patch`.
   - Pair `lib/libvulkan.dylib` built by `userspace/vkshim/build.sh` with FFmpeg's `lib/` directory.
4. **`StrixVCNDecoder.bundle`** (`userspace/StrixVCNDecoder/`):
   - Once FFmpeg 8 libraries exist at `${FFMPEG_PREFIX}/lib`, run:
     ```bash
     FFMPEG_PREFIX=/Users/Shared/gpu/ffmpeg BUILD_DIR=./dist/StrixVCNDecoder bash userspace/StrixVCNDecoder/build.sh
     ```
5. **`StrixVCNEncoder.bundle`** (`userspace/StrixVCNEncoder/`):
   - Once FFmpeg 8 libraries exist at `${FFMPEG_PREFIX}/lib` (or inside `StrixVCNDecoder.bundle/Contents/Libraries`), run:
     ```bash
     FFMPEG_PREFIX=/Users/Shared/gpu/ffmpeg BUILD_DIR=./dist/StrixVCNEncoder bash userspace/StrixVCNEncoder/build.sh
     ```

### 3.4 Optional Non-GPU CPU Tuning

`optional/cpu-cppc/` contains an optional AMD CPPC tuning helper (`phxcppc.sh` and `local.phxcppc.plist`) intentionally separated from the core GPU installation. Both `optional/cpu-cppc/phxcppc.sh` and `scripts/phxwake.sh` include the `64 -> -1` non-zero EPP kick on cold boot and S4 wake to prevent Zen 5 / Strix Point SMU performance mode from stalling at 2.00 GHz. Only inspect or install it if you specifically need CPU CPPC policy adjustments on your board.

### 3.5 Runtime Telemetry & Tuning (`PhxBringup 1.0.83` `sysctl`)

The following `debug.*` sysctl knobs control and inspect the r156 fence, VBL gating, VCN BAR0 skip, and 3-mode × 4-tier adaptive DVFS features:

- `debug.phx_wb_fence` (`1` default, `0` = VRAM fallback) and `debug.phx_wb_fence_status` (read-only): WB snooped GTT fence state, VMID0 GART address, hits, and rebinds.
- `debug.phx_vbl_gate_us` (`4500` default, `0` = off), `debug.phx_bg_hard_ms` (`9` default, `1..50`), and `debug.phx_vbl_period_us` (read-only): DCN 3.5 OTG0 VBL critical-window background GFX gating (with automatic `lastScanoutPipe0Abs` fallback on non-Strix GPUs).
- `debug.phxvcn_bar0_skips` (read-only): count of idle VCN BAR0 fence reads skipped when `head == tail`.
- `debug.phx_dvfs_auto` (`1` default, `0` = legacy single-tier boost) and `debug.phx_dvfs_status` (read-only): active tier (`0..3`), `ec_thm`, soft min/max GFX clocks, live CPPC EPP, WindowServer dword EMA, tier transition counters (`t0..t3`), and `vcn_bar0_skips`.
- `debug.phxboost_min_frames` (`6` default, `3..30`), `debug.phxboost_min_wait_us` (`800` default, `0..20000`), `debug.phx_dvfs_t2_wait_us` (`2800` default, `500..20000`), and `debug.phx_dvfs_t2_dw` (`2500` default, `200..65536`): sliding-window frame filter and Tier 2 heavy-compositing thresholds.

On non-TongFang machines (without `-phxtongfangec`), `PhxBringup` never maps or touches TongFang EC MMIO (`ec_thm=-1`) and automatically maps adaptive DVFS to balanced mode (`ecMode=1`: Tier 0 `600 MHz / EPP 128`, Tier 1 `1600 MHz / EPP 64`, Tier 2 `2000 MHz / EPP 64`, Tier 3 `1800–2400 MHz / EPP 64`), or follows `debug.phxcpu_mode` (`2` = quiet, `3` = performance).
