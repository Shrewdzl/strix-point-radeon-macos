# 架构说明

[English](ARCHITECTURE.md) | 简体中文

简要介绍各组件及其启动方式。构建方法见 [BUILD_CN.md](BUILD_CN.md)。

## 组件

```text
 应用（Metal、VideoToolbox、FFmpeg）
   │                        │
   ▼                        ▼
 NVMTLDriver.bundle     StrixVCNDecoder / StrixVCNEncoder（+ libvcnvt）
 （Metal → Vulkan）      （VideoToolbox 插件，FFmpeg Vulkan Video）
   │                        │
   └──────► Mesa RADV (libvulkan_radeon.dylib) ◄──────┘
                        │
   ─────────────────────┼──────────────── 用户态 / 内核 ────
                        ▼
 PhxAccel.kext ──► PhxBringup.kext ◄── StrixAMDFB.kext
 （加速器）         （GPU 核心驱动）     （显示 / 帧缓冲）
                        │
                 Radeon 880M / 890M
```

### 内核扩展（`kernel/`）

| kext | 版本 | 作用 |
|---|---|---|
| `PhxBringup.kext` | 1.0.90 | GPU 核心驱动：PCI、经 PSP 加载固件、SMU 电源管理、显存、命令环、fence、零 SDMA 3 槽直写翻页与 Submit 搭车提交、VBL 后台突发节流（`bg_pace_v2`）、自适应频率、视频引擎。由 OpenCore 加载。 |
| `StrixAMDFB.kext` | 1.9.0（源码）/ 1.8.0（预编译） | 内置 eDP 屏与外接 HDMI 的帧缓冲：EDID、时序、背光、HDR、硬件 LUT 与 Night Shift 管线色彩（`StrixPipeColor`）。安装到辅助内核集合。 |
| `PhxAccel.kext` | 0.1 | IOAccelerator 桥接，提供硬件 LUT 协商（`debug.phxagdc_lut`）、管线色彩转发、Release 模式表面步调与零 SDMA 直写翻页衔接。安装到辅助内核集合。PolyForm 非商业许可。 |

### 用户态（`userspace/`）

| 组件 | 作用 |
|---|---|
| `mesboot` | 启动 GPU 微控制器（MES、RLC）与 VCN 视频引擎，并把命令环交给 kext |
| `phxwake_fast` / `phxwaked` | 开机与 S4 唤醒时以单进程快速初始化 GPU 与 VCN |
| `phxctl`、`fwplan`、`regdump96` | 命令行辅助工具：与 kext 通信、规划固件加载、只读寄存器转储 |
| `NVMTLDriver` | 将 Metal 转换为 Vulkan 的用户态插件（内置 NullMoth v3.2 翻译器、单 Pass 融合 GPU DCC-Diff 直写扫描输出、原生 RADV Submit 搭车提交、Zen 5 P-core 拓扑亲和、双 Worker 着色器预编译、精确 CU 核心数上报与 321 槽位描述符数组支持）。PolyForm 非商业许可 |
| `mesa-patches/` | 让 Mesa RADV 在 macOS 上基于 `PhxBringup` 运行的补丁集（`0001..0017`），包含原生直写提交 TLS 搭车导出与 PM4 瘦身优化（`-35% ~ -52%`） |
| `vkshim` | 供 FFmpeg 使用的精简 Vulkan 加载器（`libvulkan.dylib`） |
| `libvcnvt`、`StrixVCNDecoder`、`StrixVCNEncoder` | 通过 FFmpeg Vulkan Video 在 VCN 4.0.5 上实现 VideoToolbox 硬件解码（支持 B 帧解码序直出与全范围/视频范围 LUT 转换）与硬件编码 |
| `ffmpeg-build/` | FFmpeg 8 动态库的构建脚本 |
| `phxhdmi` | HDMI 链路训练、EDID 读取与热插拔守护进程（可选） |
| `vcn_settle`、`icon_warmup` | 开机后预热视频解码器与桌面图标渲染的小工具 |

### 脚本与 LaunchDaemon（`scripts/`、`launchd/`）

| 项目 | 作用 |
|---|---|
| `phxboot.sh`（`local.phxboot`） | 开机初始化、macOS OTA 更新后 `PhxGPU` 自动备份与恢复，以及上次开机未完成时的自动回退 |
| `phxwake.sh`（`local.phxwake`） | S4 唤醒后重建 GPU，并重新应用 CPU 性能设置 |
| `phxgcg.sh`（`local.phxgcg`） | 开机与唤醒后启用 GPU 时钟门控 |
| `bringup5.sh`、`full.sh` | 较慢的分步初始化流程，作为回退方案 |
| `fetch-amdgpu-fw.sh` | 下载并校验 AMD 固件 |
| `generate-display-override.py` | 生成 macOS 显示器覆盖文件以提供 HiDPI 选项 |

## 启动流程

1. OpenCore 加载 `PhxBringup.kext`，macOS 先使用固件（GOP）帧缓冲启动。
2. `local.phxboot` 运行 `phxboot.sh`：加载 AMD 固件、启动 GPU 与视频引擎，并启用加速器。
3. `StrixAMDFB` 以原生刷新率驱动内屏；WindowServer 通过 `PhxAccel` 与 Mesa RADV 在 GPU 上合成画面。
4. S4 唤醒时，`local.phxwake` 在约 1 秒内重建 GPU 状态。

## 使用的芯片模块

| 模块 | Strix Point 上的版本 | 固件文件（`linux-firmware/amdgpu`） |
|---|---|---|
| 图形（GC） | 11.5.0（gfx1150） | `gc_11_5_0_{pfp,me,mec,rlc,imu,mes_2,mes1}.bin` |
| 显示（DCN） | 3.5 | — |
| 视频（VCN） | 4.0.5 | `vcn_4_0_5.bin` |
| 安全处理器（PSP） | — | `psp_14_0_0_toc.bin` |
| 系统 DMA（SDMA） | 6.1.0 | `sdma_6_1_0.bin` |
