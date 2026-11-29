# Cross-Brand Porting & Troubleshooting Guide

English | [简体中文](PORTING_CN.md)

This guide helps adapt `strix-point-radeon-macos` to non-reference **Strix Point (Radeon 880M / 890M)** laptops and **Mini PCs** with different UMA sizes, displays, backlights, and HDMI wiring.

## 1. UMA Carve-Out Sizing (`512 MiB` – `8 GiB+`)

`kernel/PhxBringup/PhxBringup.cpp` (`readFbLayout()`), `scripts/bringup5.sh`, and `userspace/phxwake_fast/phxwake_fast.c` automatically calculate the PSP Trusted Memory Region (TMR) placement from live MMHUB registers:

| BIOS UMA Size | `fTmrOff` Formula | Pipe 1 Scanout Region | Notes |
|---|---|---|---|
| `512 MiB` (`0x20000000`) | `(fbSize - 0x0A000000) & ~0x1FFFFF` = `0x16000000` (352 MiB) | `[256, 352) MiB` fully clear | Leaves ~23 MiB above 137 MiB TMR; fallback reserves top 2 MiB & 2 MiB aligns |
| `1 GiB` (`0x40000000`) | `fbSize - 0x20000000` = `0x20000000` (512 MiB) | `[256, 352) MiB` fully clear | Recommended minimum for smooth 4K/dual-display |
| `2 GiB` / `4 GiB` / `8 GiB` | `fbSize - 0x20000000` | `[256, 352) MiB` fully clear | `4 GiB` is hardware-verified on the reference laptop |

**BIOS recommendations**:
- Set UMA Frame Buffer Size to `2G` or `4G` if your BIOS exposes it (1G+ is strongly recommended for heavy Metal workloads; 512M is supported as a safe floor).
- Disable Secure Boot and ensure Above 4G Decoding is enabled.

## 2. Mini PCs & Headless / External-Only Systems

- `StrixAMDFB` detects whether an internal eDP panel is active on OTG0 during boot.
- On Mini PCs where the primary display is HDMI/DP rather than eDP, inspect `ioreg -rc PhxAMDFB` and `/var/log/phxboot.log` first before enabling `phxhdmi`.
- Keep `phxdebug=1` in OpenCore `boot-args`; without it, `PhxBringup` refuses userspace PSP/MES/register commands.

## 3. External HDMI Wiring (`phxhdmi` Opt-In & Multi-DIG Config)

Because laptops and Mini PCs route their HDMI connector to different DCN 3.5 DIG / PHY / PLL / DDC / HPD indices, **`scripts/phxboot.sh` and `scripts/phxwake.sh` keep `phxhdmi` disabled by default (opt-in)**. This prevents an unmapped PHY B / DIG1 probe from clobbering an active connector or stalling boot for 12 seconds.

### Step 1: Probe Safely via Environment Variable

Try built-in port presets (`dig0`, `dig1`, `dig2`, `dig3`) interactively before enabling at boot:

```bash
sudo PHX_HDMI_PORT=dig1 /Users/Shared/gpu/phxctl/phxhdmi status
sudo PHX_HDMI_PORT=dig2 /Users/Shared/gpu/phxctl/phxhdmi status
```

### Step 2: Persist Port Mapping in `/etc/strixarc/hdmi.conf`

Create `/etc/strixarc/hdmi.conf` with either a preset or explicit hardware register indices:

```ini
port = dig1
# Or override individual indices when your board uses custom routing:
# dig_idx = 2
# phy_id = 2
# pll_id = 22
# ddc_idx = 3
# hpd_idx = 3
# hpd_gpio_bit = 16
# crtc_idx = 1
```

### Step 3: Opt In for Boot & Wake

Once interactive probing succeeds:

- Either run `sudo ./install.sh install --pkg-root ... --with-hdmi`, or manually create `/Users/Shared/gpu/phxhdmi-on` and install `launchd/optional/org.strixarc.phxhdmid.plist`.
- Emergency disable at any time: create `/Users/Shared/gpu/phxhdmi-off`, or add `-strixnoext` to OpenCore `boot-args`.

## 4. Non-Samsung Internal Panels: Backlight, Refresh Rate & HDR

`StrixAMDFB` reads panel EDID automatically and supports three backlight control paths:

1. **eDP OLED DPCD brightness** (Samsung/OLED panels supporting eDP HDR/OLED luminance registers)
2. **VESA eDP AUX backlight** (`DP_EDP_BACKLIGHT_BRIGHTNESS`)
3. **DCN PWM backlight** (traditional IPS/LCD eDP panels)

### Display & Backlight Troubleshooting

- **Brightness slider unresponsive or inverted**:
  - Check `ioreg -rc PhxAMDFB` and `log show --last 5m --predicate 'eventMessage CONTAINS "StrixAMDFB"'` to see which backlight backend was selected.
  - Do **not** enable `-phxtongfangec` unless your machine is a verified TongFang/Insyde chassis whose EC matches the reference board.
- **HiDPI scaling / custom display override**:
  - Use `scripts/generate-display-override.py` to generate a macOS DisplayVendorID/DisplayProductID override plist matching your panel's live EDID.
- **120Hz / high-refresh panels**:
  - `StrixAMDFB` enforces EDID refresh bounds to prevent panel overclocking.
  - Do **not** create `/Users/Shared/gpu/phxboot-vtotal-120` unless you have confirmed your panel's exact OTG `V_TOTAL` register values (`PHX_VTOTAL_REG`, `PHX_VTOTAL_FROM`, `PHX_VTOTAL_TO`).
- **HDR / tone mapping**:
  - Standard SDR and HDR10 (PQ / BT.2020) are supported on eDP panels that advertise HDR static metadata in EDID. Non-HDR IPS panels automatically remain in SDR mode.
  - Dolby Vision Profile 5 is not supported.

## 5. Emergency Recovery Switches

If a configuration change causes WindowServer crashes or a black screen:

| Recovery Action | Effect |
|---|---|
| Create `/Users/Shared/gpu/phxboot-off` | Disables all `phxboot.sh` and `phxwake.sh` GPU bring-up on next boot |
| Create `/Users/Shared/gpu/phxhdmi-off` or boot arg `-strixnoext` | Disables external HDMI pipeline completely |
| Create `/Users/Shared/gpu/phxgcg-off` | Disables GPU coarse clock gating (`phxgcg.sh`) |
| Create `/Users/Shared/gpu/phxboot-slow` or `/Users/Shared/gpu/phxwake-slow` | Falls back from `phxwake_fast` to legacy `scripts/full.sh` |
| Clear NVRAM `nvram -d phxfb-boot` (or `phxboot.sh` auto-rollback) | Returns WindowServer to the firmware framebuffer on next boot |
