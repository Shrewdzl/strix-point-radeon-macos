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

## `v1.1-preview` 更新亮点

- **修复 Chrome / x.com 硬解卡加载与崩溃**：`StrixVCNDecoder` 改用 H.264/HEVC B 帧解码序直出与 8/10-bit 全范围/视频范围 LUT 转换，消除 x.com 视频卡顿与 Chrome GPU 表面异常。
- **双 Worker 着色器预编译与抢回直译**：`NVMTLDriver` 将预编译改为固定双 Worker 队列，主线程命中未开跑变体时立即抢回直译，并加装 LLVM AIR 串行锁防止多线程并发解析崩溃。
- **`gpuCoreCount` 与描述符数组修复**：准确上报 CU 核心数（Radeon 880M 为 12，890M 为 16），扩展脏槽位掩码完整覆盖 321 个绑定槽位，并补全 SPIR-V `OpTypeArray` 描述符数组解码。
- **着色器翻译器升级至 v3.2**：内置 NullMoth v3.2 正式版 `libnvmtl_translate.dylib`（LGPL-3.0-or-later），同时加入计算通道只读缓冲追踪、渲染通道 `LOAD` 失败保护与可选 Wave32（`cswave32`）互锁。
- **macOS OTA 更新后自动恢复 `PhxGPU`**：`phxboot.sh` 自动维护经完整性校验的 `PhxGPU.tgz` 备份，开机发现 `PhxGPU` 缺失时自动还原并重建 `/Library/GPUBundles` 符号链接。
- **开箱即用安装器**：支持无参数 `sudo ./install.sh` 一键安装（或双击 `Install-GPU-Driver.command`）、`./install.sh status` 一行查看驱动/Metal/VCN 状态，以及 `sudo ./install.sh rollback` 一键回滚。

## 前置要求

- macOS 26 (Tahoe)，x86_64，使用 OpenCore 引导。
- OpenCore 需加载 **`PhxBringup.kext`**、**`Lilu.kext`** 与 **`AMFIPass.kext`**。
- `boot-args` 必须包含 `phxdebug=1 -amfipassbeta ipc_control_port_options=0`。
  `phxdebug=1` 是**必需项**而非日志开关：缺少它将无法加载 GPU 固件。
- `Misc → Security → SecureBootModel = Disabled`，`csr-active-config = 7F080000`（`0x87F`）。
- 安装时需联网（安装器会从官方 `linux-firmware` 仓库下载 AMD GPU 固件），或提前准备好固件目录。

## 快速开始（预编译 Release）

1. 从 [Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases) 下载 `strix-point-radeon-macos-v1.1-preview.tar.gz` 及对应的 `.sha256` 文件。
2. 将包内 `kexts/PhxBringup.kext` 放入 OpenCore EFI，按上文完成设置后重启。
3. 解压后两步完成安装（或直接双击解压目录中的 `Install-GPU-Driver.command`）：

   ```bash
   tar -xzf strix-point-radeon-macos-v1.1-preview.tar.gz
   cd strix-point-radeon-macos-v1.1-preview && sudo ./install.sh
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
