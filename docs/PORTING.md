# Porting to Other Machines

English | [简体中文](PORTING_CN.md)

The driver was developed on one laptop (MECHREVO XingYao 14, Radeon 880M, 4 GiB UMA, 2880×1800 120 Hz OLED, HDMI on PHY B / DIG1). The items below are the parts that differ between Strix Point machines and may need attention on yours.

On every machine, keep `phxdebug=1` in OpenCore `boot-args`; without it the GPU firmware cannot be loaded.

| Area | What adapts automatically | What you may need to do |
|---|---|---|
| UMA size | Firmware memory region placement | Choose a UMA size in BIOS |
| Internal panel | EDID, refresh rate limits, colour depth, backlight type | Use a display boot-arg if detection is wrong |
| Mini PC / no panel | External-only mode | Check logs before enabling HDMI |
| External HDMI | Nothing (off by default) | Probe and configure your port |
| Embedded controller | Stays untouched by default | Nothing, unless you have a TongFang chassis |

## UMA Size

The driver reads the frame buffer size from the GPU at boot and places the firmware's protected memory region (TMR) accordingly, so it no longer assumes a fixed 4 GiB carve-out. The shared GPU memory pool also scales with the installed system RAM.

| BIOS UMA size | Status |
|---|---|
| 4 GiB | ✅ Tested on the reference laptop |
| 512 MiB, 1 GiB, 2 GiB, 8 GiB | ⚠️ Supported in code, not tested on hardware |

Recommendation: 2 GiB or 4 GiB if your BIOS lets you choose; at least 1 GiB for 4K or dual displays. Also disable Secure Boot and keep Above 4G Decoding enabled.

## Internal Panel and Backlight

`StrixAMDFB` reads the panel EDID and only offers refresh rates the panel advertises, so a 60 Hz panel is never driven at 120 Hz. It starts in SDR 8-bit and enables 10-bit when the EDID allows it. HDR10 (PQ / BT.2020) is available on panels whose EDID contains HDR metadata.

Backlight is detected in this order:

1. eDP OLED brightness registers (DPCD)
2. VESA eDP AUX backlight
3. DCN PWM backlight (typical IPS/LCD panels)

If the brightness slider does nothing or works backwards, check which method was chosen:

```bash
ioreg -rc PhxAMDFB
log show --last 5m --predicate 'eventMessage CONTAINS "StrixAMDFB"'
```

For HiDPI scaling options on non-standard panels, generate a display override with `scripts/generate-display-override.py` (run it with `--help` for options).

If colours, refresh rate or detection are wrong, try the display boot-args in [TROUBLESHOOTING.md](TROUBLESHOOTING.md#display-boot-args).

## Mini PCs Without an Internal Panel

`StrixAMDFB` checks whether an internal eDP panel is active at boot. If none is found, it runs in external-display-only mode instead of creating a phantom internal screen. Before enabling HDMI on such a machine, check `ioreg -rc PhxAMDFB` and `/var/log/phxboot.log`.

## External HDMI

Boards connect the HDMI port to different display engine blocks (DIG / PHY / PLL / DDC / HPD). Probing the wrong one can disturb an active output or delay boot by up to 12 seconds, so HDMI support is **off by default**.

**Step 1 — probe.** With a monitor connected, try each preset (`dig0` to `dig3`) and look for the one that reports hot-plug and reads the monitor's EDID:

```bash
sudo PHX_HDMI_PORT=dig0 /Users/Shared/gpu/phxctl/phxhdmi status
sudo PHX_HDMI_PORT=dig1 /Users/Shared/gpu/phxctl/phxhdmi status
sudo PHX_HDMI_PORT=dig2 /Users/Shared/gpu/phxctl/phxhdmi status
sudo PHX_HDMI_PORT=dig3 /Users/Shared/gpu/phxctl/phxhdmi status
```

**Step 2 — save the mapping** in `/etc/strixarc/hdmi.conf` (or point `PHX_HDMI_CONF` to another file):

```ini
port = dig1
# Individual overrides for unusual boards:
# dig_idx = 2
# phy_id = 2
# pll_id = 22
# ddc_idx = 3
# hpd_idx = 3
# hpd_gpio_bit = 16
# crtc_idx = 1
```

**Step 3 — enable at boot and wake.** Either re-run the installer with `--with-hdmi`, or create `/Users/Shared/gpu/phxhdmi-on` and install `launchd/optional/org.strixarc.phxhdmid.plist`.

To turn HDMI off again, create `/Users/Shared/gpu/phxhdmi-off`, or add `-strixnoext` to `boot-args`.

Supported: HDMI 2.0 TMDS up to 600 MHz (for example 4K60 or 1440p120), hot-plug, HDR10. Not supported: HDMI audio, HDMI 2.1 FRL, USB-C DisplayPort Alt Mode.

## Embedded Controller

On the reference laptop (TongFang chassis) the driver can read the embedded controller to follow the vendor's performance mode. This is **disabled by default**: without the `-phxtongfangec` boot-arg the driver never touches EC registers, and adaptive clocks use the balanced profile. Touching an unknown EC can cause fan problems, a dead keyboard or sudden power-off, so only add `-phxtongfangec` if your machine uses the same TongFang EC layout.

## Reporting Results

Please open an issue with:

- Machine model, CPU/GPU, BIOS UMA size, panel resolution and refresh rate
- macOS build and driver version
- `ioreg -rc PhxAMDFB`, `/var/log/phxboot.log`, and what works or does not
