# Strix Point Radeon macOS (`strix-point-radeon-macos`)

Standalone open-source macOS 26 (Tahoe) GPU driver stack for **AMD Radeon 880M / 890M (Strix Point, RDNA 3.5 / GFX1150, PCI `1002:150E`)**, with baseline register profiles also retained for **Radeon 780M (Phoenix / Hawk Point, PCI `1002:1900`)**.

This repository is **pure source code (zero compiled binaries, zero OEM VBIOS, zero Apple files, zero CPU/EFI board lock-in)**. It packages only the GPU kernel extensions, userspace bring-up/HDMI/VCN/Metal stack, firmware fetcher, unified builder, and idempotent installer.

> **Prebuilt Packages & Full Reference EFI**: Download ready-to-install release archives from [GitHub Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases). If you also need a full portable Strix Point OpenCore EFI, ACPI templates, audio/Wi-Fi/Bluetooth patches, and S4 sleep reference, see [Shrewdzl/strix-point-macos26](https://github.com/Shrewdzl/strix-point-macos26).

> **License Notice**: This project uses a **multi-license structure**. `kernel/PhxAccel/` and `userspace/NVMTLDriver/` are derived from NullMoth's macOS driver and are governed by **PolyForm Noncommercial License 1.0.0** (**noncommercial use only**). See [`LICENSE`](LICENSE) and [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

## Supported GPUs

| GPU | Architecture | PCI ID | Status |
|---|---|---|---|
| AMD Radeon 880M / 890M (Strix Point) | RDNA 3.5 / GC 11.5.0 / DCN 3.5.0 / VCN 4.0.5 | `1002:150E` | Primary target (880M verified on reference laptop) |
| AMD Radeon 780M (Phoenix / Hawk Point) | RDNA 3 / GC 11.0.1 / DCN 3.1.4 | `1002:1900` | Upstream register tables retained; not re-verified with this standalone fork |

## Feature Matrix & Verification Honesty

The table below explicitly distinguishes **real-hardware verified** items (tested on a reference Ryzen AI 9 H 365 / Radeon 880M / 2880x1800@120Hz OLED laptop under macOS 26 Tahoe) from **compile-verified / self-tested items awaiting multi-machine validation**:

| Feature | Verification Level | Details & Known Boundaries |
|---|---|---|
| Metal 4 3D acceleration & WindowServer GPU compositing | **Hardware-verified** (reference 880M) | `PhxBringup 1.0.83` + `PhxAccel` + `StrixAMDFB` + `NVMTLDriver` + Mesa RADV (with r156 Darwin `BO_HANDLES` skip: `cs_submit` self `-86.7%`, inclusive `-59.7%`); 120Hz desktop `bench141 dock` 114.0–117.2 fps (97.4–98.6% 1-beat), `gpuwait` 1.71 ms, `async_cross` 2.1–2.6% |
| Low-overhead WB GTT fence, OTG0 VBL priority gate & VCN idle BAR0 skip | **Hardware-verified** (reference 880M) | VMID0 GART last-slot (`32767`) WB snooped fence for GFX/Compute/SDMA (with S4 auto-rebind & VRAM fallback), DCN 3.5 OTG0 VBL critical-window WS-priority gating (non-Strix fallback via `lastScanoutPipe0Abs`), and VCN idle `head==tail` BAR0 skip (`debug.phxvcn_bar0_skips`); 3s `dtrace` shows `PhxBringup::queueFence` `100 -> 0` and whole-kext non-idle samples `0` |
| 3-mode × 4-tier adaptive CPU/GPU DVFS (`PhxBringup 1.0.83`) | **Hardware-verified** (reference 880M) | Tier 0 idle / Tier 1 light UI / Tier 2 heavy compositing / Tier 3 sustained 3D (`min_frames=6`, `min_wait_us=800`, `t2_wait_us=2800`, `t2_dw=2500`, `SetSoftMaxGfxClk` Tier 3 restore); balanced-mode idle 31.7 fps pulse 100% filtered to Tier 0 (`8.89 W`, `46–49°C`), `dock` Tier 1 (`17.4–19.1 W`), large `finder` Tier 2 (`94.6 fps`, `17.9–20.4 W`), clean Tier 0 return `<= 1.0s`; non-TongFang hosts default safely to balanced mode (`ecMode=1`) without touching EC MMIO |
| VCN 4.0.5 hardware video encode (H.264 / HEVC / AV1) | **Hardware-verified** (reference 880M) | H.264 up to 4K (`4096x2160`), HEVC 8/10-bit up to 8K, AV1 8/10-bit up to 8K via `StrixVCNEncoder` + `PhxBringup 1.0.83` (`IOGVACodec="StrixVCN"`, `IOGVAHEVCEncode="0"`) + RADV `-Dvideo-codecs=all` (`radv_vcn_encode.enabled`); native VideoToolbox / FFmpeg / VideoProc (`-allow_sw 0`) 29/29 zero-injection PASS |
| VCN 4.0.5 hardware video decode (H.264 / HEVC / VP9 / AV1) | **Hardware-verified** (reference 880M) | 8-bit & 10-bit (HDR10) via `StrixVCNDecoder` + `libvcnvt` + FFmpeg 8 Vulkan Video across Chrome, Safari, QuickTime, and sandboxed third-party apps; includes 4 gap fixes (third-party App Sandbox auto-proxy, synchronous anti-deadlock registration, `hev1+PQ` HDR10, and QuickTime XPC full 4K + 10-bit `l10r`) |
| S4 hibernate GPU wake recovery (`phxwake_fast` + `phxwaked`) | **Hardware-verified** (reference 880M) | Single-process bring-up rebuilds GPU & VCN in ~0.8–1.1s on wake; `phxwake_fast selftest` passes offline |
| AMD CPPC cold-boot & S4 anti-frequency-lock (`gPhxCppcForceWrite` + `64 -> -1`) | **Hardware-verified** (reference 880M) | `PhxBringup 1.0.83` forces MSR CPPC request re-writes on enable and S4 wake (`gPhxCppcForceWrite`), paired with `optional/cpu-cppc/phxcppc.sh` and `scripts/phxwake.sh`, eliminating 2.00 GHz SMU stalls across all cores |
| External HDMI 2.0 dual-display & hotplug (`phxhdmi`) | **Hardware-verified** on PHY B/DIG1; **Compile/selftest-verified** for other DIGs | 4K@60 / 2K@120 / 1080p TMDS; **opt-in by default** (`phxhdmi-on` or `PHX_ENABLE_HDMI=1`) for cross-brand safety; `phxhdmi selftest` 14/14 PASS |
| Dynamic UMA (`512 MiB` – `8 GiB+`) & host-RAM pool scaling | **Hardware-verified** on `4 GiB`; **Code/math-verified** on `512 MiB / 1 GiB / 2 GiB / 8 GiB` | 512 MiB boundary fixed (`fTmrOff = 0x16000000`, Pipe 1 `[256, 352) MiB` intact); awaits community multi-UMA reports |
| Cross-brand eDP EDID, OLED/AUX/PWM backlight & Mini PC headless mode | **Code & compile-verified**; awaits non-reference hardware reports | Auto-detects eDP EDID, refresh limits, backlight path, and headless Mini PC; see [`PORTING.md`](PORTING.md) |
| GPU coarse clock gating (`phxgcg.sh` + `regdump96`) | **Hardware-verified** (reference 880M) | GC 11.5.x RLC safe-mode RMW clock gating after boot and wake |
| HDMI digital audio / HDMI 2.1 FRL / USB-C DP Alt Mode / Dolby Vision P5 | **Not implemented** | HDMI outputs video only (TMDS <= 600 MHz); HDR10 PQ/BT.2020 supported |

## Mandatory Prerequisites

Before installing or booting this driver stack on macOS 26 (x86_64), your OpenCore EFI **must** provide (need a full portable Strix Point reference EFI? See [Shrewdzl/strix-point-macos26](https://github.com/Shrewdzl/strix-point-macos26)):

1. **`PhxBringup.kext`** added to `EFI/OC/Kexts/` and enabled in `config.plist` (`Kernel -> Add`).
2. **`Lilu.kext`** and **`AMFIPass.kext`** (loaded before GPU user-space bring-up).
3. **`boot-args` MUST contain `phxdebug=1`**, plus `-amfipassbeta ipc_control_port_options=0`:
   - **`phxdebug=1` is mandatory, not optional logging.** Userspace loaders (`phxwake_fast`, `bringup5.sh`, `phxctl`, `mesboot`, `phxhdmi`, `phxgcg`) depend on `PhxBringup` privileged selectors `100–116` gated behind `phxdebug=1`. Removing it breaks firmware loading and hardware acceleration.
4. **`Misc -> Security -> SecureBootModel = Disabled`**.
5. **`csr-active-config = 0x87F`** (`7F080000`) to permit AuxKC third-party kexts (`PhxAccel.kext`, `StrixAMDFB.kext`).

## Quick Start

1. **Build all standalone kexts and userspace binaries** (requires Xcode Command Line Tools on macOS):
   ```bash
   ./build-all.sh --out ./dist --all
   ```
2. **Inspect current host state (read-only)**:
   ```bash
   ./install.sh status
   ```
3. **Fetch and SHA-256 verify the 10 locked AMD GPU microcode blobs (`20260916`)**:
   ```bash
   ./scripts/fetch-amdgpu-fw.sh --dest /Users/Shared/gpu/fw
   ```
4. **Install from a prebuilt release package ([GitHub Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases), preview first with `--dry-run`)**:
   ```bash
   sudo ./install.sh install --pkg-root /path/to/release-pkg --dry-run
   sudo ./install.sh install --pkg-root /path/to/release-pkg
   ```

For complete installation, heavy external dependency builds (`NVMTLDriver`, Mesa RADV, FFmpeg 8, `StrixVCNDecoder`, `StrixVCNEncoder`), and uninstall instructions, see [`INSTALL.md`](INSTALL.md). For adapting to other laptops, Mini PCs, UMA sizes, panels, or HDMI port layouts, see [`PORTING.md`](PORTING.md).

## Repository Layout

```text
strix-point-radeon-macos/
├── build-all.sh                  # Unified out-of-tree builder (3 kexts + 11 userspace binaries)
├── install.sh                    # Thin wrapper around scripts/install_gpu.py
├── README.md                     # Project overview, feature matrix & prerequisites
├── INSTALL.md                    # Release install & full source build guide
├── PORTING.md                    # Cross-brand laptop / Mini PC / UMA / HDMI / panel porting guide
├── LICENSE                       # Multi-license index & NullMoth PolyForm-NC Required Notice
├── THIRD_PARTY_NOTICES.md        # Upstream attributions & corresponding source links
├── licenses/                     # Full upstream license texts
├── common/                       # Shared chip register headers (include/) & PSP ucode parser (amd/)
├── kernel/                       # PhxBringup, PhxAccel, StrixAMDFB kext sources
├── userspace/                    # phxctl, fwplan, vkshim, mesboot, phxwake_fast, phxhdmi,
│                                 # regdump96, libvcnvt, vcn_settle, icon_warmup,
│                                 # NVMTLDriver, StrixVCNDecoder, StrixVCNEncoder, mesa-patches, ffmpeg-build
├── scripts/                      # phxboot.sh, phxwake.sh, bringup5.sh, full.sh, phxgcg.sh,
│                                 # fetch-amdgpu-fw.sh, generate-display-override.py, install_gpu.py
├── config/                       # nvmtl-allow.txt, radeon_icd.json
├── launchd/                      # Core LaunchDaemons (phxboot, phxwake, phxgcg) + optional/
├── optional/cpu-cppc/            # Optional CPU CPPC tuning script (with 64 -> -1 anti-lock kick) & plist
└── tools/audit_gpu_release.py    # 6-point standalone release hygiene & ABI auditor
```
