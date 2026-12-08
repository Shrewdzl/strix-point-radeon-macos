# Third-Party Notices

This document lists all third-party software components referenced, patched, or combined with the Strix Point Radeon macOS GPU driver stack, together with their license terms and corresponding source locations. Full license texts are stored in [`licenses/`](licenses/).

## 1. NullMoth macOS Driver (`kernel/PhxAccel/`, `userspace/NVMTLDriver/`)

- **License**: PolyForm Noncommercial License 1.0.0 — [`licenses/PolyForm-Noncommercial-1.0.0.txt`](licenses/PolyForm-Noncommercial-1.0.0.txt)
- **Source**: <https://github.com/nullmoth/nvidia-macos-driver>
- **Usage**: Noncommercial use only. `PhxAccel.kext` and `NVMTLDriver.bundle` derive from NullMoth's macOS accelerator and Metal user-mode plugin, adapted for AMD RDNA 3 / 3.5 hardware.

```text
Required Notice: Copyright (c) 2026 NullMoth Systems (https://nullmothsystems.com)
```

## 2. StrixArc & nullarc

- **License**: Dual MIT / GPL-2.0-only (for original nullarc/StrixArc components) — [`licenses/MIT.txt`](licenses/MIT.txt), [`licenses/GPL-2.0-only.txt`](licenses/GPL-2.0-only.txt)
- **Upstream**: <https://github.com/luuumi-dev/nullarc>
- **Scope**: Core `PhxBringup` architecture, `phxctl`, `fwplan`, `rdna3_ucode_extract`, `mesboot`, `vkshim`, Mesa Phoenix/Strix patches, and FFmpeg build recipe.

## 3. Shader Translator (`libnvmtl_translate.dylib`, external runtime component)

- **Version in Prebuilt Release**: NullMoth v3.2
- **License**: GNU Lesser General Public License v3.0 or later — [`licenses/LGPL-3.0-or-later.txt`](licenses/LGPL-3.0-or-later.txt) (incorporating [`licenses/GPL-3.0.txt`](licenses/GPL-3.0.txt))
- **Origin**: Based on `metal2vulkan` by Anees Iqbal (<https://github.com/steelbrain/metal2vulkan>), modified by NullMoth Systems under LGPL-3.0-or-later (<https://github.com/nullmoth/nvidia-macos-driver>, `translator/` directory).
- **Replacement**: `NVMTLDriver` loads `libnvmtl_translate.dylib` dynamically via `dlopen` using its exported C interface, allowing users to rebuild and substitute their own copy.

## 4. LLVM and zstd (`air-runtime/libLLVM.dylib`, `air-runtime/libzstd.1.dylib`, external runtime components)

- **LLVM License**: Apache License 2.0 with LLVM Exceptions — [`licenses/LLVM-LICENSE.txt`](licenses/LLVM-LICENSE.txt) (<https://github.com/llvm/llvm-project>)
- **zstd License**: BSD-3-Clause / GPL-2.0 — [`licenses/ZSTD-LICENSE.txt`](licenses/ZSTD-LICENSE.txt) and [`licenses/ZSTD-COPYING.txt`](licenses/ZSTD-COPYING.txt) (<https://github.com/facebook/zstd>)

## 5. Mesa RADV (`userspace/mesa-patches/`, `libvulkan_radeon.dylib`)

- **License**: MIT — [`licenses/MIT.txt`](licenses/MIT.txt) (<https://docs.mesa3d.org/license.html>)
- **Source**: <https://gitlab.freedesktop.org/mesa/mesa> (base commit `f5cb8ee032adabef599ae892ec4e42d796b84da9`) plus Cobalt64 Darwin patches (<https://github.com/Almosst-DEV/Cobalt64>) and [`userspace/mesa-patches/`](userspace/mesa-patches/).

## 6. Cobalt64 (`Navi48-MacOS`)

- **License**: MIT License — [`licenses/MIT.txt`](licenses/MIT.txt)
- **Scope**: User-client ABI conventions in `kernel/PhxBringup/PhxNativeABI.h` and RADV Darwin winsys base.

## 7. Khronos Vulkan Loader / Vulkan Headers

- **License**: Apache License 2.0 — [`licenses/Apache-2.0.txt`](licenses/Apache-2.0.txt)
- **Source**: <https://github.com/KhronosGroup/Vulkan-Loader>, <https://github.com/KhronosGroup/Vulkan-Headers>

## 8. FFmpeg & SDL2 (`userspace/ffmpeg-build/`)

- **FFmpeg License**: GNU Lesser General Public License v2.1 or later — [`licenses/LGPL-2.1-or-later.txt`](licenses/LGPL-2.1-or-later.txt) (<https://ffmpeg.org/releases/ffmpeg-8.1.2.tar.xz>)
- **SDL2 License**: zlib License — [`licenses/Zlib-SDL2.txt`](licenses/Zlib-SDL2.txt) (<https://github.com/libsdl-org/SDL/releases/tag/release-2.32.10>)

## 9. Linux `amdgpu` Headers & AMD GPU Microcode (`linux-firmware`)

- **Header License**: MIT (Copyright Advanced Micro Devices, Inc.) — `userspace/mesboot/mes_v11_api_def.h`, `userspace/mesboot/csb_gfx11.h`
- **Firmware Microcode License**: [`licenses/LICENSE.amdgpu.txt`](licenses/LICENSE.amdgpu.txt) (Copyright Advanced Micro Devices, Inc.; binary redistribution only; no reverse engineering, decompilation, or disassembly).
- **Firmware Source**: <https://gitlab.com/kernel-firmware/linux-firmware> (`amdgpu/`, locked tag `20260916`, commit `ab23307cfe7f9366c819025ca3e4778299bc2db2`). Firmware blobs are **not** committed to this repository; users fetch and SHA-256 verify them directly via `scripts/fetch-amdgpu-fw.sh`.

## 10. Explicitly Excluded Material

- No Apple macOS system binaries, private frameworks, `air-opt`, or `AppleHDA` binaries are redistributed.
- No OEM VBIOS, ACPI VFCT dumps, or OpenCore third-party kexts (`Lilu`, `AMFIPass`, etc.) are redistributed.
