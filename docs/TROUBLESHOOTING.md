# Troubleshooting

English | [简体中文](TROUBLESHOOTING_CN.md)

Always keep a known-good EFI on a USB drive and test changes from it before copying them to the internal EFI partition.

## Isolate the Problem Step by Step

1. **Panic or hang while the GPU driver loads.** Boot once with `-v keepsyms=1 -phxbringupoff -phxfboff` added to `boot-args`. If macOS now reaches a (software-rendered) desktop, the base EFI is fine and the problem is in the GPU stack.
2. **System boots but the internal screen is black, corrupted or flickering.** Keep the driver enabled and add `-strixfboff` to rule out the framebuffer driver. If the desktop appears with wrong colours or refresh problems, try `-strixsdr`, `-strix8bit` and `-strix60` one at a time.
3. **Stutter or no signal after plugging in HDMI.** Add `-strixnoext`, then probe the correct port as described in [PORTING.md](PORTING.md#external-hdmi).
4. **Problems only after wake from hibernation.** Create `/Users/Shared/gpu/phxwake-slow` to use the slower, more conservative wake path and compare.

## Recovery Switches

Create these files (any content) to change behaviour on the next boot or wake. Delete them to return to normal.

| File / action | Effect |
|---|---|
| `/Users/Shared/gpu/phxboot-off` | Skip all GPU bring-up at boot and wake |
| `/Users/Shared/gpu/phxhdmi-off` (or boot-arg `-strixnoext`) | Disable external HDMI completely |
| `/Users/Shared/gpu/phxgcg-off` | Disable GPU clock gating |
| `/Users/Shared/gpu/phxboot-slow`, `/Users/Shared/gpu/phxwake-slow` | Use the slower, conservative bring-up path instead of the fast one |
| `/Users/Shared/gpu/phx-no-lut` | Disable hardware LUT negotiation (`debug.phxagdc_lut=0`) and revert to legacy WindowServer colour path |
| `/Users/Shared/gpu/phx-no-direct` | Disable zero-SDMA 3-slot direct scanout (`debug.phxscanout_direct=0`) and revert to async SDMA copies |
| `/Users/Shared/gpu/phxboot-no-q3` | Disable secondary GFX high-priority queue (`q3`) and stay in single-queue `q1` mode |
| `/Users/Shared/gpu/nvmtl-no-p0-snap`, `/Users/Shared/gpu/nvmtl-no-p3k`, `/Users/Shared/gpu/nvmtl-no-p3k-piggyback` | Hot-disable `NVMTLDriver` render snapshot, inline `ext_gen`, or native RADV submit piggyback |
| `/Users/Shared/gpu/nvmtl-no-fused-diff`, `/Users/Shared/gpu/nvmtl-no-direct-dirty`, `/Users/Shared/gpu/nvmtl-no-passopt`, `/Users/Shared/gpu/nvmtl-no-pump` | Hot-disable fused GPU DCC-Diff, dirty-rect tracking, pass/barrier optimization, or wakeup pump optimization |
| `sudo nvram -d phxfb-boot` | Make WindowServer use the firmware framebuffer on the next boot |

## Display Boot-args

Add to OpenCore `boot-args`. `phxdebug=1` must always stay.

| Boot-arg | Effect | When to use |
|---|---|---|
| `-strix8bit` | Force 8-bit colour | Banding or corruption on 10-bit panels |
| `-strix10bit` | Force 10-bit colour | Panel supports 10-bit but its EDID does not say so |
| `-strixsdr` | Disable HDR | Washed-out or over-bright picture |
| `strixhdr=4` | Force the HDR10 (PQ) pipeline | Enable HDR10 on a capable internal panel |
| `-strix60` | Lock the internal panel to 60 Hz | Unstable high-refresh link |
| `-strixvtotal` / `strixvtotal=<N>` | Override the panel's vertical total | Fine-tuning sensitive high-refresh panels |
| `-strixbuiltin` | Mark the main display as built-in | Laptop screen detected as external |
| `-strixextonly` | External displays only | Mini PCs, or a laptop with the panel disconnected |
| `-strixnoext` | Disable the external HDMI pipeline | Hangs related to HDMI |
| `-strixnoscaled` | Disable HiDPI scaled modes | Testing native resolution only |
| `-strixswcursor` | Software cursor | Cursor ghosting or tearing |
| `-strixfboff` | Do not load `StrixAMDFB` | Black screen; falls back to the firmware framebuffer |
| `-phxfboff` | Disable all driver framebuffers | Isolating framebuffer panics |
| `-phxbringupoff` | Disable GPU initialisation in `PhxBringup` | GPU initialisation hangs; software-rendered desktop |

## Useful Diagnostics

```bash
./install.sh status                         # one-line Driver / Metal / VCN / OTA-Backup status
tail -n 100 /var/log/phxboot.log            # boot-time GPU bring-up log
ioreg -rc PhxAMDFB                           # framebuffer, panel and backlight state
sysctl debug.phx_dvfs_status                 # current clock tier and power profile
```

If a macOS OTA update clears `/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU`, `phxboot.sh` automatically validates `/Users/Shared/gpu/phxgpu_backup/PhxGPU.tgz`, restores `PhxGPU`, recreates `/Library/GPUBundles` symlinks, and retries acceleration on reboot. If the backup archive is missing, re-run `sudo ./install.sh` from the release package.

Two runtime switches can help isolate performance or stability problems (they reset at reboot):

| Command | Effect |
|---|---|
| `sudo sysctl debug.phx_dvfs_auto=0` | Turn off adaptive clock tiers (simple boost only) |
| `sudo sysctl debug.phx_wb_fence=0` | Use the older VRAM-based GPU fence instead of the low-overhead one |
| `sudo sysctl debug.phx_bg_pace_v2=0` | Disable VBL-coordinated background GFX burst pacing |
| `sudo sysctl debug.phxscanout_direct=0` | Immediately fall back from direct scanout to async SDMA copies |
| `sudo sysctl debug.strix_pipecolor=0` | Ignore `PhxAccel` hardware pipe colour updates in `StrixAMDFB` |

Optional per-process Metal and RADV environment variables for debugging:

| Environment variable | Effect |
|---|---|
| `NVMTL_COMPUTE_WRITE_ALL=1` | Force all compute buffer bindings to be tracked as writable |
| `NVMTL_COMPUTE_WAVE_SIZE=32` | Opt-in Wave32 compute subgroup sizing (automatically injects `RADV_PERFTEST=cswave32`) |
| `NVMTL_SCANOUT_DIRECT=0` | Disable direct scanout for a single process (e.g. standalone video decode probes) |
| `RADV_NO_PREFETCH_DEDUP=1` | Disable RADV per-CB shader L2 prefetch deduplication |
| `RADV_NO_STATE_DEDUP=1` | Disable RADV dynamic rendering, shader, scissor and blend state deduplication |
| `RADV_NO_DCC64_CLEAR=1` | Disable RADV `64×64` small-surface DCC threshold and minimal clear restore |

When reporting a bug, include the log, the `ioreg` output, your `boot-args` and the steps to reproduce.
