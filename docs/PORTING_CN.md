# 移植到其他机型

[English](PORTING.md) | 简体中文

本驱动在一台笔记本上开发（机械革命 星耀 14，Radeon 880M，4 GiB UMA，2880×1800 120 Hz OLED，HDMI 位于 PHY B / DIG1）。以下是不同 Strix Point 机型之间存在差异、可能需要你关注的部分。

无论哪种机型，都要在 OpenCore `boot-args` 中保留 `phxdebug=1`，否则无法加载 GPU 固件。

| 方面 | 自动适配的内容 | 可能需要你做的事 |
|---|---|---|
| UMA 大小 | 固件内存区域的位置 | 在 BIOS 中选择 UMA 大小 |
| 内屏 | EDID、刷新率上限、色深、背光类型 | 识别有误时使用显示相关 boot-arg |
| Mini PC / 无内屏 | 仅外接显示模式 | 启用 HDMI 前先查看日志 |
| 外接 HDMI | 无（默认关闭） | 探测并配置端口 |
| 嵌入式控制器（EC） | 默认完全不访问 | 无需操作，除非是同方模具 |

## UMA 大小

驱动在启动时从 GPU 读取帧缓冲大小，并据此放置固件受保护内存区（TMR），不再假定固定的 4 GiB 划分。共享 GPU 内存池也会随系统内存容量自动调整。

| BIOS UMA 大小 | 状态 |
|---|---|
| 4 GiB | ✅ 参考机型已测试 |
| 512 MiB、1 GiB、2 GiB、8 GiB | ⚠️ 代码已支持，尚未实机测试 |

建议：BIOS 可选时使用 2 GiB 或 4 GiB；4K 或双屏至少 1 GiB。同时关闭 Secure Boot，并保持 Above 4G Decoding 开启。

## 内屏与背光

`StrixAMDFB` 读取屏幕 EDID，只提供屏幕声明支持的刷新率，因此 60 Hz 屏不会被强行驱动到 120 Hz。默认以 SDR 8-bit 启动，EDID 允许时启用 10-bit。EDID 含 HDR 元数据的屏幕可使用 HDR10（PQ / BT.2020）。

背光按以下顺序探测：

1. eDP OLED 亮度寄存器（DPCD）
2. VESA eDP AUX 背光
3. DCN PWM 背光（常见 IPS/LCD 屏）

如果亮度滑块无效或方向相反，先确认选中了哪种方式：

```bash
ioreg -rc PhxAMDFB
log show --last 5m --predicate 'eventMessage CONTAINS "StrixAMDFB"'
```

非标准屏幕需要 HiDPI 缩放选项时，可用 `scripts/generate-display-override.py` 生成显示器覆盖文件（`--help` 查看参数）。

若颜色、刷新率或识别有误，可尝试[故障排查](TROUBLESHOOTING_CN.md#显示相关-boot-args)中的显示相关 boot-args。

## 无内屏的 Mini PC

`StrixAMDFB` 会在启动时检查内置 eDP 屏是否处于活动状态。未检测到时以仅外接显示模式运行，而不会虚构一块内屏。在这类机器上启用 HDMI 之前，请先查看 `ioreg -rc PhxAMDFB` 与 `/var/log/phxboot.log`。

## 外接 HDMI

不同主板会把 HDMI 口接到不同的显示引擎模块（DIG / PHY / PLL / DDC / HPD）。探测错误的模块可能干扰正在使用的输出，或让开机多等最多 12 秒，因此 HDMI 支持**默认关闭**。

**第 1 步：探测。** 接好显示器后逐个尝试预设（`dig0` 至 `dig3`），找到能报告热插拔并读到显示器 EDID 的那个：

```bash
sudo PHX_HDMI_PORT=dig0 /Users/Shared/gpu/phxctl/phxhdmi status
sudo PHX_HDMI_PORT=dig1 /Users/Shared/gpu/phxctl/phxhdmi status
sudo PHX_HDMI_PORT=dig2 /Users/Shared/gpu/phxctl/phxhdmi status
sudo PHX_HDMI_PORT=dig3 /Users/Shared/gpu/phxctl/phxhdmi status
```

**第 2 步：保存映射。** 写入 `/etc/strixarc/hdmi.conf`（也可用 `PHX_HDMI_CONF` 指向其他文件）：

```ini
port = dig1
# 特殊主板可单独覆盖各项：
# dig_idx = 2
# phy_id = 2
# pll_id = 22
# ddc_idx = 3
# hpd_idx = 3
# hpd_gpio_bit = 16
# crtc_idx = 1
```

**第 3 步：在开机与唤醒时启用。** 重新运行安装器并加上 `--with-hdmi`，或手动创建 `/Users/Shared/gpu/phxhdmi-on` 并安装 `launchd/optional/org.strixarc.phxhdmid.plist`。

需要关闭 HDMI 时，创建 `/Users/Shared/gpu/phxhdmi-off`，或在 `boot-args` 中加入 `-strixnoext`。

支持：HDMI 2.0 TMDS，最高 600 MHz（例如 4K60 或 1440p120）、热插拔、HDR10。不支持：HDMI 音频、HDMI 2.1 FRL、USB-C DisplayPort Alt Mode。

## 嵌入式控制器 EC

在参考机型（同方模具）上，驱动可以读取 EC 以跟随厂商性能模式。该功能**默认关闭**：未添加 `-phxtongfangec` 启动参数时，驱动不会访问任何 EC 寄存器，自适应频率使用均衡档。访问未知 EC 可能导致风扇异常、键盘失灵或突然断电，因此只有在确认机器使用相同同方 EC 布局时才添加 `-phxtongfangec`。

## 反馈测试结果

请提交 issue 并附上：

- 机型、CPU/GPU、BIOS UMA 大小、屏幕分辨率与刷新率
- macOS 版本号与驱动版本
- `ioreg -rc PhxAMDFB`、`/var/log/phxboot.log` 的输出，以及哪些功能正常、哪些不正常
