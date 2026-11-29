# 安装与源码构建指南

[English](INSTALL.md) | 简体中文

本指南涵盖**从预编译发布包一键安装**以及**从零开始全量源码构建**两套完整流程。

- **预编译发布包下载**：<https://github.com/Shrewdzl/strix-point-radeon-macos/releases>
- **机械革命 星耀 14 EFI 与 Strix Point 参考外设适配**：[机械革命 星耀 14 EFI（`Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI`）](https://github.com/Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI/blob/main/README_CN.md)

## 第一部分：准备 OpenCore EFI

无论你是从发布包安装还是本地编译，OpenCore EFI 都必须满足以下要求（如需机械革命 星耀 14 EFI、可移植 Strix Point OpenCore EFI 模板、ACPI SSDT 以及声卡/Wi-Fi/蓝牙/S4 参考配置，请参阅 [机械革命 星耀 14 EFI（`Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI`）](https://github.com/Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI/blob/main/README_CN.md)）：

1. 将 `PhxBringup.kext` 复制到 `EFI/OC/Kexts/PhxBringup.kext`，并在 `config.plist -> Kernel -> Add` 中启用。
2. 确认已放置并启用 `Lilu.kext` 与 `AMFIPass.kext`。
3. 在 `NVRAM -> Add -> 7C436110-AB2A-4BBB-A880-FE41995C9F82 -> boot-args` 中加入：
   ```text
   phxdebug=1 -amfipassbeta ipc_control_port_options=0
   ```
   **切勿移除 `phxdebug=1`**：用户态 GPU/VCN 拉起强依赖由 `phxdebug=1` 开启的 `PhxBringup` 特权选择器（`100–116`）。
4. 将 `Misc -> Security -> SecureBootModel` 设为 `Disabled`。
5. 将 `NVRAM -> Add -> 7C436110-AB2A-4BBB-A880-FE41995C9F82 -> csr-active-config` 设为 `7F080000`（`0x87F`）。

## 第二部分：从预编译发布包一键安装

从 [GitHub Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases) 下载最新压缩包及 `.sha256` 校验文件并解压至本地。预编译发布包内含 `kexts/`（含 `PhxBringup.kext 1.0.83`）、`userspace/`、`PhxGPU/`（含 `NVMTLDriver.bundle`、`libnvmtl_translate.dylib`、`air-runtime/`、已启用编码及 r156 `BO_HANDLES` 跳过优化的 `nvmtl/libvulkan_radeon.dylib`，以及 `radv_vcn_encode.enabled`）、`StrixVCNDecoder.bundle`、`StrixVCNEncoder.bundle` 与随附的 FFmpeg 共享库。

### 步骤 1：检查当前系统状态

```bash
./install.sh status
```

### 步骤 2：演练预览（Dry-Run）

```bash
./install.sh install --pkg-root /path/to/release-pkg --dry-run
```

### 步骤 3：执行幂等安装器

```bash
sudo ./install.sh install --pkg-root /path/to/release-pkg
```

常用可选参数：

- `--with-hdmi`：启用外接 HDMI 双屏输出（写入 `phxhdmi-on` 标记并安装 `launchd/optional/org.strixarc.phxhdmid.plist`）。出于跨品牌安全默认关闭。
- `--with-icon-warmup`：安装 `icon_warmup` 与 `launchd/optional/local.iconwarmup.plist`（`LaunchAgent`，`LimitLoadToSessionType = Aqua`）。
- `--with-tongfang-ec-note`：在安装结束检查清单中提示同方/系微 EC 所需的 `-phxtongfangec` 参数说明。
- `--offline-fw /path/to/fw`：从本地目录复制预先下载好的 AMD `.bin` 固件并严格校验全部 10 个 SHA-256 摘要，全程无需联网。
- `--skip-firmware`：若 `/Users/Shared/gpu/fw` 已就绪，跳过固件拉取步骤。
- `--force-stage`：在首次以 `PhxBringup.kext` + `phxdebug=1` 重启前提前将文件部署到磁盘。

`install.sh install` 会依次执行以下操作：

1. 执行前置检查（macOS 26、`x86_64`、`1002:150E`/`1002:1900`、SIP、`PhxBringup`、`phxdebug=1`）。
2. 在 `/Users/Shared/gpu_backup/first_archive/` 创建**不可变**首次备份（重复运行绝不覆盖）。
3. 通过 `scripts/fetch-amdgpu-fw.sh` 拉取并校验全部 10 个 AMD 固件文件（锁定 `linux-firmware` 标签 `20260916`）。
4. 将 `PhxGPU/` 部署到 `/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU/`，创建 `/Library/GPUBundles/{NVMTLDriver.bundle,nvmtl}` 符号链接，并安装 `config/nvmtl-allow.txt` 与 `config/radeon_icd.json`。
5. 将 `StrixVCNDecoder.bundle` 与 `StrixVCNEncoder.bundle` 同时部署到 `PhxGPU/nvmtl/` 和 `/Library/Video/Plug-Ins/`，并写入 `PhxGPU/nvmtl/radv_vcn_encode.enabled`。
6. 将脚本、二进制程序及默认功能开关（`phxboot-m2`、`phxboot-vcn`、`phxboot-gpucopy`、`phxboot-apps`）部署到 `/Users/Shared/gpu/` 与 `/usr/local/libexec/`。
7. 将 `PhxAccel.kext` 与 `StrixAMDFB.kext` 安装至 `/Library/Extensions/`，并通过 `kmutil create -n aux` 重建 `/Library/KernelCollections/AuxiliaryKernelExtensions.kc`。
8. 安装核心 LaunchDaemons（`launchd/local.phxboot.plist`、`launchd/local.phxwake.plist`、`launchd/local.phxgcg.plist`），并设置 `nvram phxfb-boot=1`。

### 安全卸载与回滚

```bash
sudo ./install.sh uninstall --dry-run
sudo ./install.sh uninstall
```

附加 `--restore-archive` 可还原 `/Users/Shared/gpu_backup/first_archive/` 中保存的原始文件。被卸载的项目会移入 `~/.Trash/`（绝不执行不可逆删除），同时清除 NVRAM `phxfb-boot` 并重建干净的 AuxKC。

## 第三部分：从源码全量构建

### 3.1 核心 Kext 与 11 个独立用户态二进制

需要带有 Xcode Command Line Tools（`clang`、`clang++`、`make`、`codesign`、`plutil`）的 macOS 环境。所有产物均在源码树外构建，保持仓库干净：

```bash
./build-all.sh --out ./dist --all
```

也可按需单独构建子集：

```bash
./build-all.sh --out ./dist --kexts
./build-all.sh --out ./dist --userspace
```

构建脚本会自动编译并执行 ad-hoc 签名：

- **3 个内核扩展**（`dist/kexts/`）：`PhxBringup.kext`、`PhxAccel.kext`、`StrixAMDFB.kext`
- **11 个用户态二进制**（`dist/userspace/`）：`phxctl`、`fwplan`、`libvulkan.dylib`（`vkshim`）、`mesboot`、`phxwake_fast`、`phxwaked`、`phxhdmi`、`regdump96`、`libvcnvt.dylib`、`vcn_settle`、`icon_warmup`

编译完成后可立即运行离线自测：

```bash
./dist/userspace/phxhdmi selftest
./dist/userspace/phxwake_fast selftest
```

### 3.2 AMD GPU 固件微码（`20260916`）

```bash
./scripts/fetch-amdgpu-fw.sh --dest /Users/Shared/gpu/fw
./scripts/fetch-amdgpu-fw.sh --check-only --dest /Users/Shared/gpu/fw
```

锁定上游版本：`20260916`（commit `ab23307cfe7f9366c819025ca3e4778299bc2db2`），主源为 GitLab `linux-firmware`，自动回退至 `git.kernel.org`。

### 3.3 外部重型依赖组件

以下五个运行时组件需要拉取较大的外部上游源码树或使用交叉编译工具链：

1. **`NVMTLDriver.bundle`**（`userspace/NVMTLDriver/`）：
   - 使用 `VULKAN_HEADERS_DIR=/path/to/Vulkan-Headers/include BUILD_DIR=./dist/NVMTLDriver bash userspace/NVMTLDriver/build.sh` 编译核心二进制。
   - 使用 `userspace/NVMTLDriver/Info.plist` 组装 `NVMTLDriver.bundle/Contents/Info.plist`，将 `NVMTLDriver` 放入 `Contents/MacOS/`，并补齐 NullMoth 的 `libnvmtl_translate.dylib`（LGPL-3.0-or-later，来自 NullMoth `translator/`）及 `air-runtime/{libLLVM.dylib,libzstd.1.dylib}`（详见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)）。
2. **Mesa RADV（`libvulkan_radeon.dylib`）**（`userspace/mesa-patches/`）：
   - 检出 Mesa commit `f5cb8ee032adabef599ae892ec4e42d796b84da9`，依次打入 Cobalt64 的 Darwin 补丁 `0001..0009`，再打入 `userspace/mesa-patches/0001..0012`（含针对 WebKit GPU 沙盒磁盘缓存的 `0012-radv-darwin-disk-cache-getgid.patch`）。
   - 按 [`userspace/mesa-patches/README.txt`](userspace/mesa-patches/README.txt) 说明使用 `-Dvideo-codecs=all`（或 `h264dec,h265dec,av1dec,vp9dec,h264enc,h265enc,av1enc`）配置编译，以同时开启 H.264/HEVC/AV1 硬件编码与 H.264/HEVC/VP9/AV1 硬件解码。
   - 预编译版 `libvulkan_radeon.dylib` 还包含 Darwin winsys 路径上的 r156 优化：在 `radv_amdgpu_winsys_cs_submit` 中跳过未被使用的 `BO_HANDLES` 列表拼装（详见 [`userspace/mesa-patches/README.txt`](userspace/mesa-patches/README.txt)）。
3. **FFmpeg 8 共享库**（`userspace/ffmpeg-build/`）：
   - 下载 FFmpeg 8.1.2 与 SDL2 2.32.10，使用 `userspace/ffmpeg-build/build-ffmpeg.sh` 及 `userspace/ffmpeg-build/ffmpeg-patches/0001-ffplay-hwaccel-without-the-Vulkan-renderer.patch` 构建。
   - 将 `userspace/vkshim/build.sh` 编译出的 `lib/libvulkan.dylib` 与 FFmpeg 的 `lib/` 目录配套部署。
4. **`StrixVCNDecoder.bundle`**（`userspace/StrixVCNDecoder/`）：
   - 当 FFmpeg 8 共享库已就位于 `${FFMPEG_PREFIX}/lib` 后，执行：
     ```bash
     FFMPEG_PREFIX=/Users/Shared/gpu/ffmpeg BUILD_DIR=./dist/StrixVCNDecoder bash userspace/StrixVCNDecoder/build.sh
     ```
5. **`StrixVCNEncoder.bundle`**（`userspace/StrixVCNEncoder/`）：
   - 当 FFmpeg 8 共享库已就位于 `${FFMPEG_PREFIX}/lib`（或 `StrixVCNDecoder.bundle/Contents/Libraries`）后，执行：
     ```bash
     FFMPEG_PREFIX=/Users/Shared/gpu/ffmpeg BUILD_DIR=./dist/StrixVCNEncoder bash userspace/StrixVCNEncoder/build.sh
     ```

### 3.4 可选的非 GPU CPU 调优

`optional/cpu-cppc/` 提供了可选的 AMD CPPC 调优辅助脚本（`phxcppc.sh` 与 `local.phxcppc.plist`），有意与核心 GPU 安装解耦。`optional/cpu-cppc/phxcppc.sh` 与 `scripts/phxwake.sh` 均内置了冷启与 S4 唤醒时的 `64 -> -1` 非零 EPP 触发脉冲，以防止 Zen 5 / Strix Point SMU 在性能模式下锁死于 2.00 GHz。仅当你确认当前主板需要自定义 CPU CPPC 策略时再审阅或安装。

### 3.5 运行时遥测与调优（`PhxBringup 1.0.83` `sysctl`）

以下 `debug.*` sysctl 旋钮用于查看与调节 r156 Fence、VBL 门控、VCN BAR0 跳过以及 3 模式 × 4 档位自适应 DVFS 特性：

- `debug.phx_wb_fence`（默认 `1`，`0` = 回退 VRAM）与 `debug.phx_wb_fence_status`（只读）：WB 监听型 GTT Fence 状态、VMID0 GART 地址、命中计数与重绑计数。
- `debug.phx_vbl_gate_us`（默认 `4500`，`0` = 关闭）、`debug.phx_bg_hard_ms`（默认 `9`，范围 `1..50`）与 `debug.phx_vbl_period_us`（只读）：DCN 3.5 OTG0 VBL 关键窗口后台 GFX 门控（非 Strix GPU 自动回退使用 `lastScanoutPipe0Abs`）。
- `debug.phxvcn_bar0_skips`（只读）：VCN 空闲 `head == tail` 时跳过的 BAR0 Fence 读取次数。
- `debug.phx_dvfs_auto`（默认 `1`，`0` = 旧版单档提频）与 `debug.phx_dvfs_status`（只读）：当前激活档位（`0..3`）、`ec_thm`、软最小/最大 GFX 频率、实时 CPPC EPP、WindowServer dword 指数滑动均值、各档位切换计数（`t0..t3`）及 `vcn_bar0_skips`。
- `debug.phxboost_min_frames`（默认 `6`，范围 `3..30`）、`debug.phxboost_min_wait_us`（默认 `800`，范围 `0..20000`）、`debug.phx_dvfs_t2_wait_us`（默认 `2800`，范围 `500..20000`）与 `debug.phx_dvfs_t2_dw`（默认 `2500`，范围 `200..65536`）：滑动窗口帧率滤波与 Tier 2 重度合成触发阈值。

在非同方机型（未添加 `-phxtongfangec`）上，`PhxBringup` 绝不会映射或读写同方 EC MMIO（`ec_thm=-1`），并自动将自适应 DVFS 映射至平衡模式（`ecMode=1`：Tier 0 `600 MHz / EPP 128`、Tier 1 `1600 MHz / EPP 64`、Tier 2 `2000 MHz / EPP 64`、Tier 3 `1800–2400 MHz / EPP 64`），也可通过 `debug.phxcpu_mode` 手动切换（`2` = 安静，`3` = 性能）。
