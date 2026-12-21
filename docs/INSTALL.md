# Installation

English | [简体中文](INSTALL_CN.md)

This guide installs the prebuilt release. To build everything yourself, see [BUILD.md](BUILD.md).

## 1. Prepare OpenCore

If you use the [MECHREVO XingYao 14 EFI](https://github.com/Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI), these settings are already in place; skip to step 2.

1. Copy `kexts/PhxBringup.kext` (`1.0.90`) from the release package to `EFI/OC/Kexts/` and add (or update) it under `Kernel → Add`.
2. Make sure `Lilu.kext` and `AMFIPass.kext` are present and enabled.
3. Under `NVRAM → Add → 7C436110-AB2A-4BBB-A880-FE41995C9F82`:
   - `boot-args` contains `phxdebug=1 -amfipassbeta ipc_control_port_options=0`
   - `csr-active-config` = `7F080000` (`0x87F`, allows third-party kexts in the Auxiliary Kernel Collection)
4. Set `Misc → Security → SecureBootModel` to `Disabled`.
5. Reboot into macOS.

> [!IMPORTANT]
> Never remove `phxdebug=1`. It enables the interface that the userspace firmware loaders use to start the GPU; without it there is no acceleration.

## 2. Install the Release Package

Download `strix-point-radeon-macos-v1.2-preview.tar.gz` and its `.sha256` file from [Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases), then extract and run the installer in two steps:

```bash
tar -xzf strix-point-radeon-macos-v1.2-preview.tar.gz
cd strix-point-radeon-macos-v1.2-preview && sudo ./install.sh
```

Alternatively, double-click `Install-GPU-Driver.command` inside the extracted folder to run the guided terminal installer.

Optional verification and dry-run commands:

```bash
shasum -a 256 -c strix-point-radeon-macos-v1.2-preview.tar.gz.sha256
cd strix-point-radeon-macos-v1.2-preview
shasum -a 256 -c SHA256SUMS.txt

./install.sh status          # one-line health summary + detailed diagnostics
sudo ./install.sh --dry-run  # preview planned changes without modifying disk
```

Running `sudo ./install.sh` with no arguments is equivalent to `sudo ./install.sh install --pkg-root .` (the explicit `install --pkg-root ...` form remains fully supported).

Reboot when the installer finishes.

### What the installer does

1. Checks macOS version, CPU architecture, GPU PCI ID, SIP, `PhxBringup.kext` and `phxdebug=1`.
2. Backs up any files it will replace to `/Users/Shared/gpu_backup/first_archive/` (created once, never overwritten).
3. Downloads the 10 AMD GPU firmware files from `linux-firmware` (tag `20260916`) and verifies their SHA-256 checksums.
4. Installs the Metal/Vulkan userspace driver (`NVMTLDriver` + translator v3.2 + Mesa RADV), the VideoToolbox decoder and encoder plugins, and the runtime tools under `/Users/Shared/gpu/`.
5. Builds a verified `/Users/Shared/gpu/phxgpu_backup/PhxGPU.tgz` archive so `phxboot.sh` can automatically restore `PhxGPU` after a macOS OTA update.
6. Installs `PhxAccel.kext` and `StrixAMDFB.kext` to `/Library/Extensions/` and rebuilds the Auxiliary Kernel Collection.
7. Installs the boot, wake and clock-gating LaunchDaemons.

### Options

| Option | Effect |
|---|---|
| `--with-hdmi` | Enable external HDMI. Off by default; probe your port first, see [PORTING.md](PORTING.md#external-hdmi) |
| `--with-icon-warmup` | Install a small helper that pre-renders desktop icons at login |
| `--offline-fw DIR` | Use firmware files from `DIR` instead of downloading (checksums are still verified) |
| `--skip-firmware` | Skip the firmware step if `/Users/Shared/gpu/fw` is already populated |
| `--force-stage` | Copy files even if `PhxBringup.kext` / `phxdebug=1` are not active yet |
| `--with-tongfang-ec-note` | Print a reminder about the `-phxtongfangec` boot-arg (TongFang chassis only, see [PORTING.md](PORTING.md#embedded-controller)) |

## 3. After Installing

- For S4 hibernation on laptops without working S3 sleep, use the sleep setup from your EFI (the companion EFI repository includes one).
- If anything goes wrong, see [TROUBLESHOOTING.md](TROUBLESHOOTING.md).

## Uninstall

```bash
sudo ./install.sh rollback             # move installed files to Trash and restore first_archive
sudo ./install.sh uninstall --dry-run
sudo ./install.sh uninstall
```

`rollback` is a shortcut for `uninstall --restore-archive`, restoring the original files from `/Users/Shared/gpu_backup/first_archive/`. Removed files are moved to the Trash, not deleted. Finally remove `PhxBringup.kext` and `phxdebug=1` from OpenCore if you no longer need them.
