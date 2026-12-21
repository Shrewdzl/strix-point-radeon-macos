# Strix Point Radeon macOS

[English](README.md) | 简体中文

[![Release](https://img.shields.io/github/v/release/Shrewdzl/strix-point-radeon-macos?include_prereleases&label=release)](https://github.com/Shrewdzl/strix-point-radeon-macos/releases)
![macOS](https://img.shields.io/badge/macOS-26%20Tahoe-blue)
![GPU](https://img.shields.io/badge/GPU-Radeon%20880M%20%2F%20890M-red)
[![License](https://img.shields.io/badge/license-multi--license-lightgrey)](LICENSE)

> **AI 生成声明**：代码由 Gemini4neon 与 Claude Opus 5.5 生成，GitHub 说明文档由 Gemini4neon 生成。

面向 macOS 26 (Tahoe) 的 **AMD Radeon 880M / 890M** 核显（Strix Point，RDNA 3.5）开源驱动栈。在使用 OpenCore 引导的 x86_64 黑苹果上提供 Metal 加速、内屏与外接显示输出，以及硬件视频解码 / 编码。

> [!WARNING]
> 当前为**预览版**，仅在一台参考机型上完成验证。安装前请在 U 盘上保留一份可正常引导的备用 EFI。

## 支持的硬件

| GPU | 架构 | PCI ID | 状态 |
|---|---|---|---|
| Radeon 880M（Strix Point） | RDNA 3.5 · GC 11.5.0 · DCN 3.5 · VCN 4.0.5 | `1002:150E` | ✅ 参考机型实机验证 |
| Radeon 890M（Strix Point） | 同上 | `1002:150E` | ⚠️ 同一芯片家族，尚未实机测试 |
| Radeon 780M（Phoenix / Hawk Point） | RDNA 3 · GC 11.0.1 · DCN 3.1.4 | `1002:1900` | ⚠️ 保留上游寄存器表，未重新测试 |

参考机型：机械革命 星耀 14（Ryzen AI 9 H 365、Radeon 880M、2880×1800 120 Hz OLED、4 GiB UMA）。该机型的免编译 EFI 见配套仓库 [MECHREVO-XingYao14-H365-macOS26-EFI](https://github.com/Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI)。

## 工作状态

| 功能 | 状态 | 说明 |
|---|---|---|
| Metal 加速与 GPU 合成桌面 | ✅ | 120 Hz 零 SDMA 直写翻页桌面；参考 2880×1800 OLED 屏在插电与电池模式下均可达 118–119 fps（`~52–55 °C`） |
| 硬件视频解码（H.264、HEVC、VP9、AV1） | ✅ | 支持 8/10-bit、HDR10、全范围/视频范围转换与 B 帧解码序直出；Safari、Chrome（含 x.com）、QuickTime 及沙盒应用均可通过 VideoToolbox 调用 |
| 硬件视频编码（H.264、HEVC、AV1） | ✅ | H.264 最高 4K；HEVC、AV1 8/10-bit 最高 8K；VideoToolbox 与 FFmpeg 可用 |
| 休眠（S4）唤醒 | ✅ | 唤醒后约 1 秒内重建 GPU 与视频引擎 |
| GPU/CPU 自适应频率 | ✅ | 按负载（静置、轻量界面、重度合成、持续 3D）调整频率，停止操作约 1 秒内回落 |
| 开机或唤醒后 CPU 锁在 2.0 GHz | ✅ 已修复 | 冷启动与 S4 唤醒时重新写入 CPPC 设置 |
| 外接 HDMI 2.0（最高 4K60 / 1440p120，支持热插拔） | ✅ / ⚠️ | 参考机型 HDMI 口已验证。**默认关闭**；其他主板可能需要配置端口映射，见[移植指南](docs/PORTING_CN.md#外接-hdmi) |
| macOS OTA 后 `PhxGPU` 自动恢复 | ✅ | `phxboot.sh` 自动备份并在系统更新清空 `PhxGPU` 时自动还原与重建符号链接 |
| 4 GiB 以外的 UMA 大小（512 MiB – 8 GiB+） | ⚠️ | 代码已支持，尚未实机测试 |
| 其他内屏、背光类型、无内屏 Mini PC | ⚠️ | 已实现自动识别，参考机型以外未测试 |
| HDMI 音频、HDMI 2.1 FRL、USB-C DP 视频输出、杜比视界 | ❌ | 未实现 |

欢迎其他 Strix Point 笔记本与 Mini PC 用户反馈测试结果。

## `v1.2-preview` 更新亮点

本次更新重点优化了桌面合成路径、显存直写翻页、RADV 命令流与后台调度，提高了插电和电池模式下 120 Hz 系统动画与窗口拖动的流畅度，并降低了核显功耗与发热。

- **零 SDMA 3 槽硬件直写翻页 + 单 Pass 融合 GPU DCC-Diff**：`PhxBringup`（`1.0.90`）、`PhxAccel` 与 `NVMTLDriver` 协同直接从 3 个预留显存槽位完成 Pipe 0 硬件翻页（`debug.phxscanout_direct=1`），由单 Pass 融合计算着色器直接完成脏区差分与去瓦片写入（`100%` 融合命中、`0` 次 SDMA 回退）。
- **原生 RADV → kext Submit 搭车提交 & MMIO 减负**：`libvulkan_radeon.dylib` 导出原生 `radv_darwin_set_direct_commit_tls()` 接口，将 24 字节直写提交尾包搭车附着到末次 GFX 提交（覆盖率 `~100%`），同时跳过冗余 MMIO 轮询（平均每帧跳过 `~13` 次 MMIO），消除额外内核往返。
- **硬件 LUT + Night Shift 管线色彩同步**：默认启用 CoreDisplay 硬件 LUT 模式（`debug.phxagdc_lut=1`），通过 `PhxAccel` → `StrixAMDFB`（`strixSetPipeColor`）同步驱动 DCN 3.5 `CM_GAMUT_REMAP` 与 `CM_GAMCOR` 硬件色彩管线，支持 Night Shift 采样趾部识别与 Release 模式帧步调。
- **VBL 协同后台突发节流（`bg_pace_v2`）**：`PhxBringup 1.0.90` 在不饿死后台任务的前提下围绕 WindowServer 的 VBL 帧预算协调后台重突发提交（`debug.phx_bg_pace_v2=1`），电池多窗口场景下将 WindowServer 队列等待时间降低 `48%`、`p95` 帧耗时下降 `4.17 ms`。
- **WindowServer Zen 5 P-core 拓扑亲和与沙盒清零**：自动将 WindowServer 核心线程绑定至 Zen 5 P-core（`ws_pcore`），优化了 `NVMTLDriver` Pass/Barrier/唤醒热路径，并消除了 `WebKit.GPU` 稳态沙盒拒绝。
- **Mesa / RADV PM4 命令流瘦身 `-35% ~ -52%`（VCN 4.0.5 100% 零回归）**：新增补丁 `0014..0017` 实现跨 Pass 着色器 L2 预取去重、动态渲染/裁剪/混合状态去重与 `64×64` 小表面 DCC/Clear 瘦身；实机桌面 PM4 命令流净减 `22%–28%`（多 Pass 清除最高 `-52%`），同时完整保留全部 16 项 VCN 4.0.5 编解码扩展（H.264 / HEVC / VP9 8/10-bit 5/5 逐像素零差异通过）。

### 参考机型 2880×1800 @ 120 Hz 实测数据（`v1.2-preview`）

| 电源 / 场景 | 帧率（`120 Hz`） | `p95` 帧间隔 | 直写翻页 / SDMA | 整芯 / 核显功耗 | `Tctl` 温度 |
|---|---|---|---|---|---|
| 插电（AC）— 程序坞动画 | `118.6 fps`（`99.6%` 单周期） | `9.05 ms` | `100%` 直写 / `0` SDMA | `13.1 W` / `7.7 W` | `51.6 °C` |
| 插电（AC）— 访达窗口拖动 | `118.4 fps`（`99.2%` 单周期） | `9.36 ms` | `100%` 直写 / `0` SDMA | `17.0 W` / `12.6 W` | `53.3 °C` |
| 插电（AC）— 重负载多窗口 | `113.3 fps`（`97.7%` 单周期） | `9.67 ms` | `100%` 直写 / `0` SDMA | `18.2 W` / `15.2 W` | `55.0 °C` |
| 电池（DC）— 程序坞动画 | `119.1 fps`（`99.8%` 单周期） | `10.01 ms` | `100%` 直写 / `0` SDMA | `11.9 W` / `6.5 W` | `52.2 °C` |
| 电池（DC）— 访达窗口拖动 | `119.2 fps`（`99.6%` 单周期） | `10.67 ms` | `100%` 直写 / `0` SDMA | `13.1 W` / `8.4 W` | `51.8 °C` |
| 电池（DC）— 重负载多窗口 | `111.1 fps`（`96.3%` 单周期） | `11.25 ms` | `100%` 直写 / `0` SDMA | `13.8 W` / `8.4 W` | `52.2 °C` |

<details>
<summary>回顾 <code>v1.1-preview</code> 历史亮点</summary>

- `StrixVCNDecoder` 修复 Chrome / x.com H.264/HEVC B 帧解码序直出与全范围/视频范围 LUT 转换。
- `NVMTLDriver` 双 Worker 着色器预编译、精确 `gpuCoreCount`（880M 为 12 CU / 890M 为 16 CU）、321 槽位描述符数组与 NullMoth v3.2 翻译器。
- macOS OTA 自动备份/恢复 `PhxGPU` 与开箱即用安装器（`sudo ./install.sh` / `Install-GPU-Driver.command` / `status` / `rollback`）。

</details>

## 前置要求

- macOS 26 (Tahoe)，x86_64，使用 OpenCore 引导。
- OpenCore 需加载 **`PhxBringup.kext`**、**`Lilu.kext`** 与 **`AMFIPass.kext`**。
- `boot-args` 必须包含 `phxdebug=1 -amfipassbeta ipc_control_port_options=0`。
  `phxdebug=1` 是**必需项**而非日志开关：缺少它将无法加载 GPU 固件。
- `Misc → Security → SecureBootModel = Disabled`，`csr-active-config = 7F080000`（`0x87F`）。
- 安装时需联网（安装器会从官方 `linux-firmware` 仓库下载 AMD GPU 固件），或提前准备好固件目录。

## 快速开始（预编译 Release）

1. 从 [Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases) 下载 `strix-point-radeon-macos-v1.2-preview.tar.gz` 及对应的 `.sha256` 文件。
2. 将包内 `kexts/PhxBringup.kext`（`1.0.90`）更新到 OpenCore EFI，按上文完成设置后重启。
3. 解压后两步完成安装（或直接双击解压目录中的 `Install-GPU-Driver.command`）：

   ```bash
   tar -xzf strix-point-radeon-macos-v1.2-preview.tar.gz
   cd strix-point-radeon-macos-v1.2-preview && sudo ./install.sh
   ```

4. 重启。重启后可运行 `./install.sh status` 一行查看驱动 / Metal / VCN 状态，需要回退时运行 `sudo ./install.sh rollback`。

完整步骤、可选功能（HDMI）与卸载方法见 **[docs/INSTALL_CN.md](docs/INSTALL_CN.md)**。

## 文档

| 文档 | 内容 |
|---|---|
| [安装指南](docs/INSTALL_CN.md) | OpenCore 设置、Release 安装、可选参数、卸载 |
| [从源码构建](docs/BUILD_CN.md) | kext、用户态工具、固件、Mesa、FFmpeg 与视频插件 |
| [移植到其他机型](docs/PORTING_CN.md) | UMA 大小、内屏与背光、Mini PC、HDMI 端口映射、EC |
| [故障排查](docs/TROUBLESHOOTING_CN.md) | 应急开关、显示相关 boot-args、诊断方法 |
| [架构说明](docs/ARCHITECTURE_CN.md) | 各组件及其协作方式 |

## 已知问题

- 由于各主板 HDMI 走线不同，外接 HDMI 默认关闭；请先探测端口再启用。
- HDMI 只输出视频，不含音频；不支持 USB-C 视频输出。
- 目前只测试过参考机型，其他机型可能遇到问题，欢迎反馈。

## 许可

本仓库采用多许可结构，详见 [LICENSE](LICENSE) 与 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

- `kernel/PhxAccel/` 与 `userspace/NVMTLDriver/` 衍生自 NullMoth 的 macOS 驱动，采用 **PolyForm Noncommercial License 1.0.0——仅限非商业用途**。
- 其余原创代码大多为 MIT 或 GPL-2.0-only（二选一）。
- 仓库不含 AMD 固件、Apple 二进制或 OEM VBIOS；固件在用户本机下载并校验。

## 致谢

NullMoth Systems、StrixArc、nullarc、Cobalt64 与 Mesa 项目、Linux `amdgpu` 开发者、FFmpeg、Acidanthera 以及 AMD-OSX 社区。详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
