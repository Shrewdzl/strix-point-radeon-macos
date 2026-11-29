# 跨品牌机型移植与故障排查指南

[English](PORTING.md) | 简体中文

本指南用于帮助你将 `strix-point-radeon-macos` 适配到非参考机型的 **Strix Point（Radeon 880M / 890M）** 笔记本与 **Mini PC**，涵盖不同 UMA 显存容量、内屏面板、背光通道以及外接 HDMI 走线。

## 1. UMA 显存划分（`512 MiB` – `8 GiB+`）

`kernel/PhxBringup/PhxBringup.cpp`（`readFbLayout()`）、`scripts/bringup5.sh` 与 `userspace/phxwake_fast/phxwake_fast.c` 会根据实时 MMHUB 寄存器自动计算 PSP 可信内存区（TMR）偏移：

| BIOS UMA 大小 | `fTmrOff` 计算公式 | Pipe 1 扫描输出区 | 说明 |
|---|---|---|---|
| `512 MiB`（`0x20000000`） | `(fbSize - 0x0A000000) & ~0x1FFFFF` = `0x16000000`（352 MiB） | `[256, 352) MiB` 完全无冲突 | 137 MiB TMR 上方剩余约 23 MiB；回退逻辑保留顶部 2 MiB 并按 2 MiB 对齐 |
| `1 GiB`（`0x40000000`） | `fbSize - 0x20000000` = `0x20000000`（512 MiB） | `[256, 352) MiB` 完全无冲突 | 流畅运行 4K / 双屏的建议最小值 |
| `2 GiB` / `4 GiB` / `8 GiB` | `fbSize - 0x20000000` | `[256, 352) MiB` 完全无冲突 | `4 GiB` 已在参考笔记本实机验证 |

**BIOS 设置建议**：
- 如果 BIOS 开放了 UMA Frame Buffer Size 选项，建议设为 `2G` 或 `4G`（重度 Metal 负载强烈建议 1G 及以上；512M 作为安全下限支持）。
- 关闭 Secure Boot，并确认开启 Above 4G Decoding。

## 2. Mini PC 与无内屏 / 仅外接显示系统

- `StrixAMDFB` 会在启动时自动检测 OTG0 上是否存在活动的内部 eDP 面板。
- 对于以 HDMI / DP 为主显示输出而非 eDP 的 Mini PC，请在启用 `phxhdmi` 前先检查 `ioreg -rc PhxAMDFB` 与 `/var/log/phxboot.log`。
- 务必在 OpenCore `boot-args` 中保留 `phxdebug=1`；否则 `PhxBringup` 会拒绝用户态 PSP / MES / 寄存器控制命令。

## 3. 外接 HDMI 走线（`phxhdmi` 按需开启与多 DIG 配置）

由于不同品牌的笔记本和 Mini PC 将 HDMI 接口连接到了不同的 DCN 3.5 DIG / PHY / PLL / DDC / HPD 索引，**`scripts/phxboot.sh` 与 `scripts/phxwake.sh` 默认关闭 `phxhdmi`（需手动 opt-in 启用）**。这样可避免未匹配的 PHY B / DIG1 探测干扰现有活动接口或导致开机卡顿 12 秒。

### 步骤 1：通过环境变量安全探测

在开启开机自启前，先交互式测试内置端口预设（`dig0`、`dig1`、`dig2`、`dig3`）：

```bash
sudo PHX_HDMI_PORT=dig1 /Users/Shared/gpu/phxctl/phxhdmi status
sudo PHX_HDMI_PORT=dig2 /Users/Shared/gpu/phxctl/phxhdmi status
```

### 步骤 2：在 `/etc/strixarc/hdmi.conf` 中持久化端口映射

创建 `/etc/strixarc/hdmi.conf`，可直接指定预设，或显式覆盖各项硬件寄存器索引：

```ini
port = dig1
# 若主板采用非标准路由，可按需覆盖单个硬件索引：
# dig_idx = 2
# phy_id = 2
# pll_id = 22
# ddc_idx = 3
# hpd_idx = 3
# hpd_gpio_bit = 16
# crtc_idx = 1
```

### 步骤 3：开启开机与唤醒自动启用

确认交互式探测正常后：

- 运行 `sudo ./install.sh install --pkg-root ... --with-hdmi`，或手动创建 `/Users/Shared/gpu/phxhdmi-on` 并安装 `launchd/optional/org.strixarc.phxhdmid.plist`。
- 随时紧急禁用：创建 `/Users/Shared/gpu/phxhdmi-off`，或在 OpenCore `boot-args` 中加入 `-strixnoext`。

## 4. 非三星内屏面板：背光、刷新率与 HDR

`StrixAMDFB` 会自动读取面板 EDID，并支持三种背光控制通路：

1. **eDP OLED DPCD 亮度控制**（支持 eDP HDR/OLED 亮度寄存器的三星/OLED 面板）
2. **VESA eDP AUX 背光**（`DP_EDP_BACKLIGHT_BRIGHTNESS`）
3. **DCN PWM 背光**（传统 IPS/LCD eDP 面板）

### 显示与背光故障排查

- **亮度滑块无响应或方向相反**：
  - 检查 `ioreg -rc PhxAMDFB` 与 `log show --last 5m --predicate 'eventMessage CONTAINS "StrixAMDFB"'`，确认当前选中的背光后端。
  - 除非你的设备是已确认 EC 与参考主板一致的同方/系微模具，否则**切勿**添加 `-phxtongfangec`。
- **HiDPI 缩放 / 自定义显示器覆盖配置**：
  - 使用 `scripts/generate-display-override.py` 根据面板实时 EDID 生成匹配的 macOS DisplayVendorID/DisplayProductID 覆盖 plist。
- **120Hz / 高刷面板**：
  - `StrixAMDFB` 会严格遵循 EDID 刷新率边界，防止面板超频损坏。
  - 除非你已确认面板精确的 OTG `V_TOTAL` 寄存器参数（`PHX_VTOTAL_REG`、`PHX_VTOTAL_FROM`、`PHX_VTOTAL_TO`），否则**切勿**创建 `/Users/Shared/gpu/phxboot-vtotal-120`。
- **HDR / 色调映射**：
  - 若 eDP 面板的 EDID 声明了 HDR 静态元数据，则同时支持标准 SDR 与 HDR10（PQ / BT.2020）；非 HDR IPS 面板会自动保持 SDR 模式。
  - 不支持 Dolby Vision Profile 5。

## 5. 紧急恢复开关

如果某项配置改动引发 WindowServer 崩溃或黑屏，可使用以下恢复开关：

| 恢复操作 | 生效结果 |
|---|---|
| 创建 `/Users/Shared/gpu/phxboot-off` | 下次启动时禁用所有 `phxboot.sh` 与 `phxwake.sh` GPU 拉起流程 |
| 创建 `/Users/Shared/gpu/phxhdmi-off` 或添加启动参数 `-strixnoext` | 彻底禁用外接 HDMI 管线 |
| 创建 `/Users/Shared/gpu/phxgcg-off` | 禁用 GPU 粗粒度时钟门控（`phxgcg.sh`） |
| 创建 `/Users/Shared/gpu/phxboot-slow` 或 `/Users/Shared/gpu/phxwake-slow` | 从 `phxwake_fast` 回退到旧版 `scripts/full.sh` 路径 |
| 清除 NVRAM `nvram -d phxfb-boot`（或由 `phxboot.sh` 自动回滚） | 下次启动时将 WindowServer 恢复回固件帧缓冲 |
