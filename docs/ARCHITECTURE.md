# Architecture

English | [简体中文](ARCHITECTURE_CN.md)

A short overview of the components and how they start. For build instructions see [BUILD.md](BUILD.md).

## Components

```text
 Apps (Metal, VideoToolbox, FFmpeg)
   │                        │
   ▼                        ▼
 NVMTLDriver.bundle     StrixVCNDecoder / StrixVCNEncoder (+ libvcnvt)
 (Metal → Vulkan)        (VideoToolbox plugins, FFmpeg Vulkan Video)
   │                        │
   └──────► Mesa RADV (libvulkan_radeon.dylib) ◄──────┘
                        │
   ─────────────────────┼──────────────── user / kernel ────
                        ▼
 PhxAccel.kext ──► PhxBringup.kext ◄── StrixAMDFB.kext
 (accelerator)     (GPU core driver)    (display / framebuffer)
                        │
                 Radeon 880M / 890M
```

### Kernel extensions (`kernel/`)

| Kext | Version | Role |
|---|---|---|
| `PhxBringup.kext` | 1.0.83 | Core GPU driver: PCI, firmware loading through the PSP, SMU power management, memory, command rings, fences, adaptive clocks, video engine. Loaded by OpenCore. |
| `StrixAMDFB.kext` | 1.9.0 | Framebuffer for the internal eDP panel and external HDMI: EDID, timings, backlight, HDR. Installed in the Auxiliary Kernel Collection. |
| `PhxAccel.kext` | 0.1 | IOAccelerator bridge that lets WindowServer and Metal use the GPU. Installed in the Auxiliary Kernel Collection. PolyForm Noncommercial. |

### Userspace (`userspace/`)

| Component | Role |
|---|---|
| `mesboot` | Starts the GPU microcontrollers (MES, RLC) and the VCN video engine, then hands the rings to the kext |
| `phxwake_fast` / `phxwaked` | Fast single-process GPU and VCN bring-up at boot and after S4 wake |
| `phxctl`, `fwplan`, `regdump96` | Command-line helpers: talk to the kext, plan firmware loading, read-only register dumps |
| `NVMTLDriver` | Metal userspace plugin translating Metal to Vulkan (with NullMoth v3.2 translator, dual-worker shader precompilation, accurate CU reporting and 321-slot descriptor arrays). PolyForm Noncommercial |
| `mesa-patches/` | Patches (`0001..0013`) that make Mesa RADV run on macOS against `PhxBringup`, including Darwin `BO_HANDLES` skip optimization |
| `vkshim` | Small Vulkan loader (`libvulkan.dylib`) used by FFmpeg |
| `libvcnvt`, `StrixVCNDecoder`, `StrixVCNEncoder` | VideoToolbox hardware decode (with B-frame decode-order output and full/video-range LUT conversion) and encode on VCN 4.0.5 via FFmpeg Vulkan Video |
| `ffmpeg-build/` | Build recipe for the FFmpeg 8 shared libraries |
| `phxhdmi` | HDMI link training, EDID reading and hot-plug daemon (optional) |
| `vcn_settle`, `icon_warmup` | Small helpers that warm up the video decoder and desktop icon rendering after boot |

### Scripts and LaunchDaemons (`scripts/`, `launchd/`)

| Item | Role |
|---|---|
| `phxboot.sh` (`local.phxboot`) | Boot-time bring-up, automatic `PhxGPU` backup/recovery after macOS OTA updates, and automatic rollback if a previous boot did not complete |
| `phxwake.sh` (`local.phxwake`) | Rebuilds the GPU after S4 wake and re-applies CPU performance settings |
| `phxgcg.sh` (`local.phxgcg`) | Enables GPU clock gating after boot and wake |
| `bringup5.sh`, `full.sh` | Slower step-by-step bring-up path, used as fallback |
| `fetch-amdgpu-fw.sh` | Downloads and verifies the AMD firmware |
| `generate-display-override.py` | Creates macOS display override files for HiDPI options |

## Start-up Sequence

1. OpenCore loads `PhxBringup.kext`; macOS starts on the firmware (GOP) framebuffer.
2. `local.phxboot` runs `phxboot.sh`, which loads the AMD firmware, starts the GPU and the video engine, and enables the accelerator.
3. `StrixAMDFB` drives the internal panel at its native refresh rate; WindowServer composites on the GPU through `PhxAccel` and Mesa RADV.
4. On S4 wake, `local.phxwake` rebuilds the GPU state in about one second.

## Chip Blocks Used

| Block | Version on Strix Point | Firmware files (`linux-firmware/amdgpu`) |
|---|---|---|
| Graphics (GC) | 11.5.0 (gfx1150) | `gc_11_5_0_{pfp,me,mec,rlc,imu,mes_2,mes1}.bin` |
| Display (DCN) | 3.5 | — |
| Video (VCN) | 4.0.5 | `vcn_4_0_5.bin` |
| Security processor (PSP) | — | `psp_14_0_0_toc.bin` |
| System DMA (SDMA) | 6.1.0 | `sdma_6_1_0.bin` |
