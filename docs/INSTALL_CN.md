# 安装指南

[English](INSTALL.md) | 简体中文

本文介绍如何安装预编译 Release。如需完全从源码构建，请见 [BUILD_CN.md](BUILD_CN.md)。

## 1. 准备 OpenCore

如果使用的是[机械革命 星耀 14 EFI](https://github.com/Shrewdzl/MECHREVO-XingYao14-H365-macOS26-EFI)，以下设置已经配好，可直接跳到第 2 步。

1. 将 Release 包内 `kexts/PhxBringup.kext`（`1.0.90`）复制（或覆盖更新）到 `EFI/OC/Kexts/`，并在 `Kernel → Add` 中确认已启用。
2. 确认 `Lilu.kext` 与 `AMFIPass.kext` 已存在并启用。
3. 在 `NVRAM → Add → 7C436110-AB2A-4BBB-A880-FE41995C9F82` 下：
   - `boot-args` 包含 `phxdebug=1 -amfipassbeta ipc_control_port_options=0`
   - `csr-active-config` 设为 `7F080000`（`0x87F`，允许第三方 kext 进入辅助内核集合）
4. 将 `Misc → Security → SecureBootModel` 设为 `Disabled`。
5. 重启进入 macOS。

> [!IMPORTANT]
> 切勿删除 `phxdebug=1`。用户态固件加载器依赖它开放的接口来启动 GPU，缺少它就没有硬件加速。

## 2. 安装 Release 包

从 [Releases](https://github.com/Shrewdzl/strix-point-radeon-macos/releases) 下载 `strix-point-radeon-macos-v1.2-preview.tar.gz` 与 `.sha256` 文件，解压后两步即可安装：

```bash
tar -xzf strix-point-radeon-macos-v1.2-preview.tar.gz
cd strix-point-radeon-macos-v1.2-preview && sudo ./install.sh
```

新手也可以直接双击解压目录里的 `Install-GPU-Driver.command` 启动终端向导安装。

可选的校验与预演命令：

```bash
shasum -a 256 -c strix-point-radeon-macos-v1.2-preview.tar.gz.sha256
cd strix-point-radeon-macos-v1.2-preview
shasum -a 256 -c SHA256SUMS.txt

./install.sh status          # 一行查看驱动/Metal/VCN 状态与详细诊断
sudo ./install.sh --dry-run  # 预演安装步骤，不修改磁盘
```

无参数运行 `sudo ./install.sh` 等价于 `sudo ./install.sh install --pkg-root .`（旧的 `install --pkg-root ...` 写法仍完全兼容）。

安装完成后重启。

### 安装器会做什么

1. 检查 macOS 版本、CPU 架构、GPU PCI ID、SIP、`PhxBringup.kext` 与 `phxdebug=1`。
2. 把将被替换的文件备份到 `/Users/Shared/gpu_backup/first_archive/`（只创建一次，之后不会覆盖）。
3. 从 `linux-firmware`（tag `20260916`）下载 10 个 AMD GPU 固件并校验 SHA-256。
4. 安装 Metal/Vulkan 用户态驱动（`NVMTLDriver` + 翻译器 v3.2 + Mesa RADV）、VideoToolbox 解码与编码插件，以及 `/Users/Shared/gpu/` 下的运行时工具。
5. 生成经校验的 `/Users/Shared/gpu/phxgpu_backup/PhxGPU.tgz` 备份，供 `phxboot.sh` 在 macOS OTA 更新后自动恢复 `PhxGPU`。
6. 将 `PhxAccel.kext` 与 `StrixAMDFB.kext` 安装到 `/Library/Extensions/` 并重建辅助内核集合。
7. 安装开机、唤醒与时钟门控 LaunchDaemon。

### 可选参数

| 参数 | 作用 |
|---|---|
| `--with-hdmi` | 启用外接 HDMI。默认关闭，请先探测端口，见 [PORTING_CN.md](PORTING_CN.md#外接-hdmi) |
| `--with-icon-warmup` | 安装一个登录时预渲染桌面图标的小工具 |
| `--offline-fw DIR` | 使用 `DIR` 中已下载的固件而不联网下载（仍会校验） |
| `--skip-firmware` | `/Users/Shared/gpu/fw` 已有固件时跳过固件步骤 |
| `--force-stage` | 即使 `PhxBringup.kext` / `phxdebug=1` 尚未生效也先复制文件 |
| `--with-tongfang-ec-note` | 在结尾提示 `-phxtongfangec` 启动参数（仅限同方模具，见 [PORTING_CN.md](PORTING_CN.md#嵌入式控制器-ec)） |

## 3. 安装之后

- 对于没有可用 S3 睡眠的笔记本，S4 休眠请使用 EFI 中的睡眠方案（配套 EFI 仓库已包含）。
- 遇到问题请查看 [TROUBLESHOOTING_CN.md](TROUBLESHOOTING_CN.md)。

## 卸载

```bash
sudo ./install.sh rollback             # 移入废纸篓并从 first_archive 一键回滚
sudo ./install.sh uninstall --dry-run
sudo ./install.sh uninstall
```

`rollback` 等价于 `uninstall --restore-archive`，会从 `/Users/Shared/gpu_backup/first_archive/` 恢复原始文件。被移除的文件会移入废纸篓而不是直接删除。如不再需要，最后从 OpenCore 中移除 `PhxBringup.kext` 与 `phxdebug=1`。
