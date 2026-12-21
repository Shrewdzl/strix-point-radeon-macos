Mesa RADV patches for Radeon 880M/890M (Strix Point) and 780M (Phoenix) on macOS
================================================================================

Base
  Mesa commit f5cb8ee032adabef599ae892ec4e42d796b84da9
  + Cobalt64's RADV Darwin port, mesa-patches/0001..0009
    (MIT, https://github.com/Almosst-DEV/Cobalt64, directory mesa-patches)
  + the patches in this directory, applied in order with git am (0001..0017)

Patches
  0001  Selectable built-in ("canned") device description, Phoenix by default.
  0002  Report the Radeon 780M device identity for the Phoenix description.
  0003  Open the PhxBringup kernel service by default.
  0004  Answer AMDGPU_INFO_TIMESTAMP from the SMUIO GOLDEN_TSC counter
        (enables Metal GPUStartTime/GPUEndTime).
  0005  Reach PhxBringup through the accelerator when sandboxed
        (enables Metal in WebKit's GPU process).
  0006  Unroll nested loops without a full optimization pass per level
        (a new compositor shader variant compiles in about 1 s instead of 2 s).
  0007  Strix Point (GC 11.5.0, gfx1150) device description; the build-time
        default device is strix1.
  0008  Name the strix1 device "AMD Radeon 880M/890M Graphics".
  0009  VCN 4.0.5 unified queue, firmware version and video capabilities, so
        RADV exposes Vulkan Video once the video ring is handed to the kext.
  0010  Advertise exactly one GFX and one compute ring, matching the kext.
        Without it RADV offered four compute queues and FFmpeg frame downloads
        on the extra queues failed with EINVAL.
  0011  Remove a freed buffer object from the backend's table before the kext
        frees its handle, so a concurrent allocation cannot receive the same
        handle ("returned BO handle twice").
  0012  Skip the getegid() != getgid() check on Apple platforms in
        src/util/u_debug.h (__normal_user), so the WebKit GPU sandbox (which
        denies getegid) keeps the on-disk shader cache.
  0013  Skip per-submit BO handle list assembly (AMDGPU_CHUNK_ID_BO_HANDLES)
        in radv_amdgpu_cs.c on Apple platforms, reducing Vulkan submission
        CPU overhead because PhxBringup keeps UMA BOs resident.
  0014  Export radv_darwin_set_direct_commit_tls() and attach an optional
        24-byte direct-scanout commit trailer to the final GFX/Compute submit
        in acd_kext_submit() (leaving VCN submissions untouched).
  0015  Deduplicate redundant per-CB shader L2 prefetch CP_DMA packets via a
        64-entry direct-mapped VA cache (runtime kill-switch:
        RADV_NO_PREFETCH_DEDUP=1).
  0016  Deduplicate unchanged VS/PS shader emissions, dynamic rendering
        attachment state, window/screen scissors, and CB blend control ranges
        across consecutive passes (runtime kill-switch: RADV_NO_STATE_DEDUP=1).
  0017  Lower the GFX11+ small-surface DCC/fast-clear threshold from 512x512
        to 64x64 and use a minimal dynamic-state restore mask for meta color
        clears (runtime kill-switch: RADV_NO_DCC64_CLEAR=1).

Build on macOS
  Requirements: Xcode Command Line Tools, Python 3 with meson, ninja, mako,
  pyyaml and packaging, and glslangValidator on PATH.

  meson setup build --buildtype=release -Dvulkan-drivers=amd -Dgallium-drivers= -Dplatforms= \
    -Dllvm=disabled -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled \
    -Dgles2=disabled -Dxmlconfig=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dzstd=disabled \
    -Dbuild-tests=false -Dvulkan-layers= -Dtools= -Dvideo-codecs=all
  ninja -C build

  -Dvideo-codecs=all (or explicitly h264dec,h265dec,av1dec,vp9dec,h264enc,h265enc,av1enc)
  enables both VCN 4.0.5 hardware decode (H.264/HEVC/VP9/AV1) and hardware
  encode (H.264/HEVC/AV1). The prebuilt libvulkan_radeon.dylib in the release
  package is built this way.
