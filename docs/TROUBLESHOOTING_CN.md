# 故障排查

[English](TROUBLESHOOTING.md) | 简体中文

始终在 U 盘上保留一份可正常引导的 EFI，每次修改先在 U 盘上测试，再复制到内置 EFI 分区。

## 逐层定位问题

1. **加载 GPU 驱动时内核崩溃或卡住。** 在 `boot-args` 中临时加入 `-v keepsyms=1 -phxbringupoff -phxfboff` 启动一次。如果能进入（软件渲染的）桌面，说明基础 EFI 没问题，问题出在 GPU 驱动栈。
2. **能开机但内屏黑屏、花屏或闪烁。** 保持驱动启用，加入 `-strixfboff` 排除帧缓冲驱动。若桌面出现但颜色或刷新异常，依次单独尝试 `-strixsdr`、`-strix8bit`、`-strix60`。
3. **插入 HDMI 后卡顿或外屏无信号。** 加入 `-strixnoext`，再按[移植指南](PORTING_CN.md#外接-hdmi)探测正确端口。
4. **仅在休眠唤醒后出现问题。** 创建 `/Users/Shared/gpu/phxwake-slow` 改用较慢但更保守的唤醒流程进行对比。

## 应急开关

创建以下文件（内容不限）即可在下次开机或唤醒时生效，删除后恢复正常。

| 文件 / 操作 | 作用 |
|---|---|
| `/Users/Shared/gpu/phxboot-off` | 开机与唤醒时跳过全部 GPU 初始化 |
| `/Users/Shared/gpu/phxhdmi-off`（或 boot-arg `-strixnoext`） | 完全关闭外接 HDMI |
| `/Users/Shared/gpu/phxgcg-off` | 关闭 GPU 时钟门控 |
| `/Users/Shared/gpu/phxboot-slow`、`/Users/Shared/gpu/phxwake-slow` | 使用较慢但更保守的初始化流程 |
| `/Users/Shared/gpu/phx-no-lut` | 关闭硬件 LUT 协商（`debug.phxagdc_lut=0`），退回旧 WindowServer 色彩路径 |
| `/Users/Shared/gpu/phx-no-direct` | 关闭零 SDMA 3 槽直写翻页（`debug.phxscanout_direct=0`），退回异步 SDMA 拷贝 |
| `/Users/Shared/gpu/phxboot-no-q3` | 关闭副 GFX 高优先级队列（`q3`），保持单队列 `q1` 模式 |
| `/Users/Shared/gpu/nvmtl-no-p0-snap`、`/Users/Shared/gpu/nvmtl-no-p3k`、`/Users/Shared/gpu/nvmtl-no-p3k-piggyback` | 热关 `NVMTLDriver` 渲染快照、内联 `ext_gen` 或原生 RADV Submit 搭车提交 |
| `/Users/Shared/gpu/nvmtl-no-fused-diff`、`/Users/Shared/gpu/nvmtl-no-direct-dirty`、`/Users/Shared/gpu/nvmtl-no-passopt`、`/Users/Shared/gpu/nvmtl-no-pump` | 热关融合 GPU DCC-Diff、脏区追踪、Pass/Barrier 优化或唤醒泵优化 |
| `sudo nvram -d phxfb-boot` | 下次开机让 WindowServer 使用固件帧缓冲 |

## 显示相关 boot-args

加入 OpenCore `boot-args`。`phxdebug=1` 必须始终保留。

| 参数 | 作用 | 适用情况 |
|---|---|---|
| `-strix8bit` | 强制 8-bit 色深 | 10-bit 屏出现色带或花屏 |
| `-strix10bit` | 强制 10-bit 色深 | 屏幕支持 10-bit 但 EDID 未声明 |
| `-strixsdr` | 关闭 HDR | 画面发灰或过亮 |
| `strixhdr=4` | 强制使用 HDR10（PQ）管线 | 在支持的内屏上启用 HDR10 |
| `-strix60` | 内屏锁定 60 Hz | 高刷链路不稳定 |
| `-strixvtotal` / `strixvtotal=<N>` | 覆盖屏幕垂直总行数 | 微调对时序敏感的高刷屏 |
| `-strixbuiltin` | 将主显示器标记为内建 | 笔记本内屏被识别为外接 |
| `-strixextonly` | 仅使用外接显示器 | Mini PC，或拆掉内屏的笔记本 |
| `-strixnoext` | 关闭外接 HDMI 管线 | 与 HDMI 相关的卡死 |
| `-strixnoscaled` | 关闭 HiDPI 缩放模式 | 仅测试原生分辨率 |
| `-strixswcursor` | 使用软件光标 | 光标残影或撕裂 |
| `-strixfboff` | 不加载 `StrixAMDFB` | 黑屏时回退到固件帧缓冲 |
| `-phxfboff` | 关闭驱动的全部帧缓冲 | 排查帧缓冲导致的内核崩溃 |
| `-phxbringupoff` | 关闭 `PhxBringup` 的 GPU 初始化 | GPU 初始化卡死时进入软件渲染桌面 |

## 常用诊断

```bash
./install.sh status                         # 一行查看驱动 / Metal / VCN / OTA 备份状态
tail -n 100 /var/log/phxboot.log            # 开机 GPU 初始化日志
ioreg -rc PhxAMDFB                           # 帧缓冲、屏幕与背光状态
sysctl debug.phx_dvfs_status                 # 当前频率档位与电源配置
```

若 macOS OTA 系统更新清空了 `/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU`，`phxboot.sh` 会在下次开机早期自动校验 `/Users/Shared/gpu/phxgpu_backup/PhxGPU.tgz`、还原 `PhxGPU` 与 `/Library/GPUBundles` 符号链接并保留加速配置重试一次。如果备份不存在，从 Release 包重新执行 `sudo ./install.sh` 即可。

以下两个运行时开关可用于排查性能或稳定性问题（重启后恢复默认）：

| 命令 | 作用 |
|---|---|
| `sudo sysctl debug.phx_dvfs_auto=0` | 关闭自适应频率档位（只保留简单提频） |
| `sudo sysctl debug.phx_wb_fence=0` | 改用旧的基于显存的 GPU fence，而非低开销 fence |
| `sudo sysctl debug.phx_bg_pace_v2=0` | 秒级关闭 VBL 协同后台突发节流 |
| `sudo sysctl debug.phxscanout_direct=0` | 实时退回异步 SDMA 翻页模式 |
| `sudo sysctl debug.strix_pipecolor=0` | 让 `StrixAMDFB` 忽略 `PhxAccel` 下发的硬件管线色彩更新 |

可选的进程级 Metal 与 RADV 调试环境变量：

| 环境变量 | 作用 |
|---|---|
| `NVMTL_COMPUTE_WRITE_ALL=1` | 强制将所有计算着色器缓冲绑定标记为可写（排错回退） |
| `NVMTL_COMPUTE_WAVE_SIZE=32` | 按需启用 Wave32 计算子组大小（自动附加 `RADV_PERFTEST=cswave32`） |
| `NVMTL_SCANOUT_DIRECT=0` | 对单个进程关闭直写扫描输出（例如独立视频解码测试） |
| `RADV_NO_PREFETCH_DEDUP=1` | 关闭 RADV 单命令缓冲着色器 L2 预取去重 |
| `RADV_NO_STATE_DEDUP=1` | 关闭 RADV 动态渲染、着色器、裁剪与混合状态去重 |
| `RADV_NO_DCC64_CLEAR=1` | 关闭 RADV `64×64` 小表面 DCC 阈值与精简清除恢复 |

提交问题时请附上日志、`ioreg` 输出、你的 `boot-args` 以及复现步骤。
