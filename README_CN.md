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
| Metal 加速与 GPU 合成桌面 | ✅ | 120 Hz 桌面；参考机型上程序坞动画约 114–117 fps |
| 硬件视频解码（H.264、HEVC、VP9、AV1） | ✅ | 支持 8/10-bit 与 HDR10；Safari、Chrome、QuickTime 及沙盒应用均可通过 VideoToolbox 调用 |
| 硬件视频编码（H.264、HEVC、AV1） | ✅ | H.264 最高 4K；HEVC、AV1 8/10-bit 最高 8K；VideoToolbox 与 FFmpeg 可用 |
| 休眠（S4）唤醒 | ✅ | 唤醒后约 1 秒内重建 GPU 与视频引擎 |
| GPU/CPU 自适应频率 | ✅ | 按负载（静置、轻量界面、重度合成、持续 3D）调整频率，停止操作约 1 秒内回落 |
| 开机或唤醒后 CPU 锁在 2.0 GHz | ✅ 已修复 | 冷启动与 S4 唤醒时重新写入 CPPC 设置 |
| 外接 HDMI 2.0（最高 4K60 / 1440p120，支持热插拔） | ✅ / ⚠️ | 参考机型 HDMI 口已验证。**默认关闭**；其他主板可能需要配置端口映射，见[移植指南](docs/PORTING_CN.md#外接-hdmi) |
| 4 GiB 以外的 UMA 大小（512 MiB – 8 GiB+） | ⚠️ | 代码已支持，尚未实机测试 |
| 其他内屏、背光类型、无内屏 Mini PC | ⚠️ | 已实现自动识别，参考机型以外未测试 |
| HDMI 音频、HDMI 2.1 FRL、USB-C DP 视频输出、杜比视界 | ❌ | 未实现 |

欢迎其他 Strix Point 笔记本与 Mini PC 用户反馈测试结果。

## 前置要求

- macOS 26 (Tahoe)，x86_64，使用 OpenCore 引导。
- OpenCore 需加载 **`PhxBringup.kext`**、**`Lilu.kext`** 与 **`AMFIPass.kext`**。
- `boot-args` 必须包含 `phxdebug=1 -amfipassbeta ipc_control_port_options=0`。
  `phxdebug=1` 是**必需项**而非日志开关：缺少它将无法加载 GPU 固件。
- `Misc → Security → SecureBootModel = Disabled`，`csr-active-config = 7F080000`（`0x87F`）。
- 安装时需联网（安装器会从官方 `linux-firmware` 仓库下载 AMD GPU 固件），或提前准备好固件目录。

## 快速开始（预编译 Release）

1. 从 [Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases) 下载 `strix-point-radeon-macos-<版本>.tar.gz` 及对应的 `.sha256` 文件。
2. 将包内 `kexts/PhxBringup.kext` 放入 OpenCore EFI，按上文完成设置后重启。
3. 安装驱动栈其余部分：

   ```bash
   shasum -a 256 -c strix-point-radeon-macos-v1.0-preview.tar.gz.sha256
   tar -xzf strix-point-radeon-macos-v1.0-preview.tar.gz
   cd strix-point-radeon-macos-release-pkg
   ./install.sh status
   sudo ./install.sh install --pkg-root . --dry-run
   sudo ./install.sh install --pkg-root .
   ```

4. 重启。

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
