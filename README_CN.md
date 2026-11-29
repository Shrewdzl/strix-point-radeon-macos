# Strix Point Radeon macOS (`strix-point-radeon-macos`)

[English](README.md) | 简体中文

> **AI 生成声明**：本项目代码由 **Gemini4neon** 和 **Claude Opus 5.5** 生成；本仓库的 GitHub 说明文档由 **Gemini4neon** 生成。

面向 **AMD Radeon 880M / 890M（Strix Point，RDNA 3.5 / GFX1150，PCI `1002:150E`）** 的独立开源 macOS 26 (Tahoe) GPU 驱动栈，同时保留了 **Radeon 780M（Phoenix / Hawk Point，PCI `1002:1900`）** 的基线寄存器配置表。

本仓库为**纯源码发布（零预编译二进制、零 OEM VBIOS、零 Apple 专有文件、零特定主板/CPU/EFI 绑定）**，仅包含 GPU 内核扩展、用户态拉起 / HDMI / VCN / Metal 组件、固件拉取脚本、统一构建脚本与幂等安装器。

> **预编译包与完整参考 EFI**：可直接从 [GitHub Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases) 下载开箱即用的发布包。如果你还需要完整的 OpenCore EFI、ACPI 模板、声卡/Wi-Fi/蓝牙补丁及 S4 休眠参考配置（含开箱即用的机械革命 星耀 14 EFI 与跨品牌 Strix Point 通用模板），请参阅 [机械革命 星耀 14 EFI（`Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI`）](https://github.com/Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI/blob/main/README_CN.md)。

> **许可证声明**：本项目采用**多许可证结构**。其中 `kernel/PhxAccel/` 与 `userspace/NVMTLDriver/` 派生自 NullMoth 的 macOS 驱动，遵循 **PolyForm Noncommercial License 1.0.0**（**仅限非商业用途**）。详见 [`LICENSE`](LICENSE) 与 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。

## 支持的 GPU

| GPU | 架构 | PCI ID | 支持状态 |
|---|---|---|---|
| AMD Radeon 880M / 890M (Strix Point) | RDNA 3.5 / GC 11.5.0 / DCN 3.5.0 / VCN 4.0.5 | `1002:150E` | 主力支持目标（880M 已在参考笔记本实机验证） |
| AMD Radeon 780M (Phoenix / Hawk Point) | RDNA 3 / GC 11.0.1 / DCN 3.1.4 | `1002:1900` | 保留上游寄存器表；未在此独立分支上重新实机验证 |

## 功能矩阵与验证诚实声明

下表严格区分了**实机硬件已验证项**（在 macOS 26 Tahoe 下的 Ryzen AI 9 H 365 / Radeon 880M / 2880x1800@120Hz OLED 参考笔记本上测试）与**已通过编译/自测但尚待多机型社区实测项**：

| 功能模块 | 验证级别 | 详细指标与已知边界 |
|---|---|---|
| Metal 4 3D 加速与 WindowServer GPU 合成 | **实机已验证**（参考 880M） | `PhxBringup 1.0.83` + `PhxAccel` + `StrixAMDFB` + `NVMTLDriver` + Mesa RADV（含 r156 Darwin `BO_HANDLES` 跳过优化：`cs_submit` 自身采样 `-86.7%`，包含采样 `-59.7%`）；120Hz 桌面 `bench141 dock` 114.0–117.2 fps（97.4–98.6% 1-beat），`gpuwait` 1.71 ms，`async_cross` 2.1–2.6% |
| 低开销 WB GTT Fence、OTG0 VBL 优先级门控与 VCN 空闲 BAR0 跳过 | **实机已验证**（参考 880M） | VMID0 GART 末槽（`32767`）WB 监听型 Fence 覆盖 GFX/Compute/SDMA（支持 S4 自动重绑与 VRAM 回退），DCN 3.5 OTG0 VBL 关键窗口 WindowServer 优先级门控（非 Strix 机型自动回退至 `lastScanoutPipe0Abs`），以及 VCN 空闲 `head==tail` 时跳过 BAR0 轮询（`debug.phxvcn_bar0_skips`）；3 秒 `dtrace` 显示 `PhxBringup::queueFence` 由 `100 -> 0`，整颗 kext 非空闲采样为 `0` |
| 3 模式 × 4 档位自适应 CPU/GPU DVFS（`PhxBringup 1.0.83`） | **实机已验证**（参考 880M） | Tier 0 空闲 / Tier 1 轻度 UI / Tier 2 重度合成 / Tier 3 持续 3D（`min_frames=6`、`min_wait_us=800`、`t2_wait_us=2800`、`t2_dw=2500`，支持 `SetSoftMaxGfxClk` Tier 3 恢复）；平衡模式空闲下 31.7 fps 脉冲 100% 过滤回 Tier 0（`8.89 W`，`46–49°C`），`dock` 触发 Tier 1（`17.4–19.1 W`），大窗口 `finder` 触发 Tier 2（`94.6 fps`，`17.9–20.4 W`），空闲回落 Tier 0 `<= 1.0s`；非同方主机默认安全工作在平衡模式（`ecMode=1`）且绝不触碰 EC MMIO |
| VCN 4.0.5 硬件视频编码（H.264 / HEVC / AV1） | **实机已验证**（参考 880M） | 通过 `StrixVCNEncoder` + `PhxBringup 1.0.83`（`IOGVACodec="StrixVCN"`、`IOGVAHEVCEncode="0"`）+ RADV `-Dvideo-codecs=all`（`radv_vcn_encode.enabled`）支持 H.264 最高 4K（`4096x2160`）、HEVC 8/10-bit 最高 8K、AV1 8/10-bit 最高 8K；原生 VideoToolbox / FFmpeg / VideoProc（`-allow_sw 0`）零注入 29/29 项全通 |
| VCN 4.0.5 硬件视频解码（H.264 / HEVC / VP9 / AV1） | **实机已验证**（参考 880M） | 通过 `StrixVCNDecoder` + `libvcnvt` + FFmpeg 8 Vulkan Video 支持 8-bit 与 10-bit（HDR10），覆盖 Chrome、Safari、QuickTime 及沙盒化第三方应用；内置 4 项缺口修复（第三方 App Sandbox 自动代理、同步防死锁注册、`hev1+PQ` HDR10、QuickTime XPC 完整 4K + 10-bit `l10r`） |
| S4 休眠 GPU 唤醒恢复（`phxwake_fast` + `phxwaked`） | **实机已验证**（参考 880M） | 单进程快启在唤醒后约 0.8–1.1 秒内重建 GPU 与 VCN；`phxwake_fast selftest` 离线自测通过 |
| AMD CPPC 冷启与 S4 防锁频（`gPhxCppcForceWrite` + `64 -> -1`） | **实机已验证**（参考 880M） | `PhxBringup 1.0.83` 在启用与 S4 唤醒时强制重写 MSR CPPC 请求（`gPhxCppcForceWrite`），配合 `optional/cpu-cppc/phxcppc.sh` 与 `scripts/phxwake.sh`，彻底消除全核 2.00 GHz SMU 锁频 |
| 外接 HDMI 2.0 双屏输出与热插拔（`phxhdmi`） | PHY B/DIG1 **实机已验证**；其余 DIG **已通过编译/自测** | 支持 4K@60 / 2K@120 / 1080p TMDS；出于跨品牌安全考虑**默认关闭（需手动启用** `phxhdmi-on` 或 `PHX_ENABLE_HDMI=1`）；`phxhdmi selftest` 14/14 PASS |
| 动态 UMA（`512 MiB` – `8 GiB+`）与主机内存池自适应缩放 | `4 GiB` **实机已验证**；`512 MiB / 1 GiB / 2 GiB / 8 GiB` **代码与数学模型已验证** | 已修复 512 MiB 边界（`fTmrOff = 0x16000000`，完整保留 Pipe 1 `[256, 352) MiB`）；欢迎社区反馈不同 UMA 容量测试结果 |
| 跨品牌 eDP EDID、OLED/AUX/PWM 背光与迷你主机无头模式 | **代码与编译已验证**；等待非参考机型硬件反馈 | 自动识别 eDP EDID、刷新率上限、背光通道及无内屏 Mini PC；详见 [`PORTING_CN.md`](PORTING_CN.md) |
| GPU 粗粒度时钟门控（`phxgcg.sh` + `regdump96`） | **实机已验证**（参考 880M） | 开机与唤醒后自动执行 GC 11.5.x RLC 安全模式 RMW 时钟门控 |
| HDMI 数字音频 / HDMI 2.1 FRL / USB-C DP Alt Mode / Dolby Vision P5 | **尚未实现** | HDMI 仅输出视频信号（TMDS <= 600 MHz）；支持 HDR10 PQ / BT.2020 |

## 必备前置条件

在 macOS 26（x86_64）上安装或启动本驱动栈之前，你的 OpenCore EFI **必须**满足以下条件（如需机械革命 星耀 14 EFI 或可移植 Strix Point 参考模板，请参阅 [机械革命 星耀 14 EFI（`Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI`）](https://github.com/Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI/blob/main/README_CN.md)）：

1. 将 **`PhxBringup.kext`** 放入 `EFI/OC/Kexts/` 并在 `config.plist`（`Kernel -> Add`）中启用。
2. 确保已加载 **`Lilu.kext`** 与 **`AMFIPass.kext`**（需在 GPU 用户态拉起前加载）。
3. **`boot-args` 必须包含 `phxdebug=1`**，以及 `-amfipassbeta ipc_control_port_options=0`：
   - **`phxdebug=1` 是强制必需参数，并非可选日志开关。**用户态加载器（`phxwake_fast`、`bringup5.sh`、`phxctl`、`mesboot`、`phxhdmi`、`phxgcg`）依赖由 `phxdebug=1` 解锁的 `PhxBringup` 特权选择器 `100–116`。移除该参数会导致固件加载与硬件加速直接失效。
4. **`Misc -> Security -> SecureBootModel = Disabled`**。
5. **`csr-active-config = 0x87F`**（`7F080000`），以允许 AuxKC 加载第三方内核扩展（`PhxAccel.kext`、`StrixAMDFB.kext`）。

## 快速开始

1. **构建全部独立 kext 与用户态二进制**（需 macOS 环境及 Xcode Command Line Tools）：
   ```bash
   ./build-all.sh --out ./dist --all
   ```
2. **只读检查当前主机状态**：
   ```bash
   ./install.sh status
   ```
3. **拉取并校验 10 个锁定版本（`20260916`）的 AMD GPU 微码固件（SHA-256 严格校验）**：
   ```bash
   ./scripts/fetch-amdgpu-fw.sh --dest /Users/Shared/gpu/fw
   ```
4. **从预编译发布包安装（[GitHub Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases)，建议先用 `--dry-run` 演练）**：
   ```bash
   sudo ./install.sh install --pkg-root /path/to/release-pkg --dry-run
   sudo ./install.sh install --pkg-root /path/to/release-pkg
   ```

完整的安装流程、重型外部依赖构建（`NVMTLDriver`、Mesa RADV、FFmpeg 8、`StrixVCNDecoder`、`StrixVCNEncoder`）以及安全回滚/卸载指引，请参阅 [`INSTALL_CN.md`](INSTALL_CN.md)。如需适配其他品牌笔记本、Mini PC、不同 UMA 显存大小、内屏面板或 HDMI 端口路由，请参阅 [`PORTING_CN.md`](PORTING_CN.md)。

## 仓库目录结构

```text
strix-point-radeon-macos/
├── build-all.sh                  # 统一源码外构建脚本（3 个 kext + 11 个用户态二进制）
├── install.sh                    # scripts/install_gpu.py 的轻量命令行入口
├── README.md                     # 项目总览、功能矩阵与前置条件（英文主文档）
├── README_CN.md                  # 项目总览、功能矩阵与前置条件（简体中文）
├── INSTALL.md                    # 发布包安装与全量源码构建指南（英文）
├── INSTALL_CN.md                 # 发布包安装与全量源码构建指南（简体中文）
├── PORTING.md                    # 跨品牌笔记本 / Mini PC / UMA / HDMI / 面板移植指南（英文）
├── PORTING_CN.md                 # 跨品牌笔记本 / Mini PC / UMA / HDMI / 面板移植指南（简体中文）
├── LICENSE                       # 多许可证索引与 NullMoth PolyForm-NC 必需声明
├── THIRD_PARTY_NOTICES.md        # 上游致谢与对应源码来源说明
├── licenses/                     # 完整上游许可证原文
├── common/                       # 共享芯片寄存器头文件（include/）与 PSP 微码解析器（amd/）
├── kernel/                       # PhxBringup、PhxAccel、StrixAMDFB 内核扩展源码
├── userspace/                    # phxctl、fwplan、vkshim、mesboot、phxwake_fast、phxhdmi、
│                                 # regdump96、libvcnvt、vcn_settle、icon_warmup、
│                                 # NVMTLDriver、StrixVCNDecoder、StrixVCNEncoder、mesa-patches、ffmpeg-build
├── scripts/                      # phxboot.sh、phxwake.sh、bringup5.sh、full.sh、phxgcg.sh、
│                                 # fetch-amdgpu-fw.sh、generate-display-override.py、install_gpu.py
├── config/                       # nvmtl-allow.txt、radeon_icd.json
├── launchd/                      # 核心 LaunchDaemons（phxboot、phxwake、phxgcg）及 optional/
├── optional/cpu-cppc/            # 可选 CPU CPPC 调优脚本（含 64 -> -1 防锁频脉冲）与 plist
└── tools/audit_gpu_release.py    # 6 项独立发布合规与跨模块 ABI 审计工具
```
