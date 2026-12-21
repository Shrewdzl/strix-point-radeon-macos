# 从源码构建

[English](BUILD.md) | 简体中文

大多数用户直接安装[预编译 Release](INSTALL_CN.md) 即可。如需修改驱动或自行审计二进制，再从源码构建。

## 环境要求

- 安装了 Xcode Command Line Tools 的 macOS（`clang`、`clang++`、`make`、`codesign`、`plutil`）。
- 构建外部组件（第 3 节）还需要：Vulkan-Headers、Meson/Ninja 与 Python（`mako`、`pyyaml`、`packaging`）、`glslangValidator`，以及 FFmpeg 与 SDL2 源码。

## 1. kext 与用户态工具

```bash
./build-all.sh --out ./dist --all        # 全部
./build-all.sh --out ./dist --kexts      # 仅 kext
./build-all.sh --out ./dist --userspace  # 仅用户态工具
```

产物（源码树外构建，ad-hoc 签名）：

- `dist/kexts/`：`PhxBringup.kext`、`PhxAccel.kext`、`StrixAMDFB.kext`
- `dist/userspace/`：`phxctl`、`fwplan`、`libvulkan.dylib`（vkshim）、`mesboot`、`phxwake_fast`、`phxwaked`、`phxhdmi`、`regdump96`、`libvcnvt.dylib`、`vcn_settle`、`icon_warmup`

无需 GPU 的离线自检：

```bash
./dist/userspace/phxhdmi selftest
./dist/userspace/phxwake_fast selftest
```

## 2. AMD GPU 固件

仓库不包含任何固件。下载并校验：

```bash
./scripts/fetch-amdgpu-fw.sh --dest /Users/Shared/gpu/fw
./scripts/fetch-amdgpu-fw.sh --check-only --dest /Users/Shared/gpu/fw
```

脚本固定使用 `linux-firmware` tag `20260916`（commit `ab23307cfe7f9366c819025ca3e4778299bc2db2`），优先从 GitLab 下载、失败时回退到 `git.kernel.org`，并校验全部 10 个文件的 SHA-256。

## 3. 外部组件

以下组件依赖大型上游源码树，需要单独构建。

| 组件 | 本仓库源码 | 构建方式 |
|---|---|---|
| `NVMTLDriver.bundle`（Metal 插件） | `userspace/NVMTLDriver/` | `VULKAN_HEADERS_DIR=/path/to/Vulkan-Headers/include BUILD_DIR=./dist/NVMTLDriver bash userspace/NVMTLDriver/build.sh` |
| `libvulkan_radeon.dylib`（Mesa RADV） | `userspace/mesa-patches/` | 见 [`userspace/mesa-patches/README.txt`](../userspace/mesa-patches/README.txt) |
| FFmpeg 8 动态库 | `userspace/ffmpeg-build/` | `userspace/ffmpeg-build/build-ffmpeg.sh`（FFmpeg 8.1.2、SDL2 2.32.10） |
| `StrixVCNDecoder.bundle` | `userspace/StrixVCNDecoder/` | `FFMPEG_PREFIX=/Users/Shared/gpu/ffmpeg BUILD_DIR=./dist/StrixVCNDecoder bash userspace/StrixVCNDecoder/build.sh` |
| `StrixVCNEncoder.bundle` | `userspace/StrixVCNEncoder/` | `FFMPEG_PREFIX=/Users/Shared/gpu/ffmpeg BUILD_DIR=./dist/StrixVCNEncoder bash userspace/StrixVCNEncoder/build.sh` |

说明：

- `NVMTLDriver.bundle` 还需要 NullMoth 的着色器转换库 `libnvmtl_translate.dylib`（LGPL-3.0-or-later）及 `air-runtime/` 下的 `libLLVM.dylib`、`libzstd.1.dylib`。把二进制放进 `Contents/MacOS/`，并使用 `userspace/NVMTLDriver/Info.plist`。来源与许可见 [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md)。
- `userspace/NVMTLDriver/build.sh` 与 `kernel/PhxBringup/build.sh` 会自动以相对路径引用 `common/include/phx_scanout_direct_abi.h`，无需配置任何本地绝对路径。
- Mesa 需在 `f5cb8ee` + Cobalt64 `0001..0009` 基础上依次应用 `userspace/mesa-patches/` 中的 `0001..0017` 补丁并以 `-Dvideo-codecs=all` 构建，即可同时启用原生搭车提交、PM4 瘦身与 VCN 4.0.5 硬件编解码。
- FFmpeg 的 `lib/` 目录需与 `userspace/vkshim/build.sh` 生成的 `libvulkan.dylib` 配套使用。

## 4. 安装自己构建的版本

将外部组件按 Release 包的目录结构放好（`PhxGPU/`、`StrixVCNDecoder.bundle`、`StrixVCNEncoder.bundle` 与 `kexts/`、`userspace/` 同级），然后运行安装器：

```bash
sudo ./install.sh install --pkg-root ./dist --dry-run
sudo ./install.sh install --pkg-root ./dist
```

## 5. 可选的 CPU 辅助脚本

`optional/cpu-cppc/` 提供一个可选的 AMD CPPC 调节脚本及 LaunchDaemon，不属于 GPU 安装的一部分。`PhxBringup.kext` 与唤醒脚本已在开机和 S4 唤醒后重新写入 CPU 性能请求，可避免 CPU 停留在 2.0 GHz；该可选脚本仅用于手动调整 CPU 策略。

## 参与贡献

- 源码树中不要提交二进制、固件、Apple 文件或个人信息；`tools/` 下的发布审计脚本会检查这些内容。
- 特别欢迎附带其他 Strix Point 机型测试报告的 PR，请注明机型、BIOS UMA 大小、屏幕类型与 macOS 版本号。
