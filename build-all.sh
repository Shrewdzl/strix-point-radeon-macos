#!/bin/bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT_DIR="${REPO_ROOT}/dist"
BUILD_KEXTS=0
BUILD_USERSPACE=0
EXPLICIT_TARGET=0

while [ "$#" -gt 0 ]; do
    case "$1" in
        --out)
            OUT_DIR="$2"
            shift 2
            ;;
        --all)
            BUILD_KEXTS=1
            BUILD_USERSPACE=1
            EXPLICIT_TARGET=1
            shift
            ;;
        --kexts)
            BUILD_KEXTS=1
            EXPLICIT_TARGET=1
            shift
            ;;
        --userspace)
            BUILD_USERSPACE=1
            EXPLICIT_TARGET=1
            shift
            ;;
        --help|-h)
            echo "Usage: $0 [--out DIR] [--all] [--kexts] [--userspace]"
            exit 0
            ;;
        *)
            echo "ERROR: unknown option: $1" >&2
            echo "Usage: $0 [--out DIR] [--all] [--kexts] [--userspace]" >&2
            exit 2
            ;;
    esac
done

if [ "${EXPLICIT_TARGET}" -eq 0 ]; then
    BUILD_KEXTS=1
    BUILD_USERSPACE=1
fi

mkdir -p "${OUT_DIR}"
OUT_DIR="$(cd "${OUT_DIR}" && pwd)"
OBJ_ROOT="${OUT_DIR}/obj"
KEXT_OUT="${OUT_DIR}/kexts"
USER_OUT="${OUT_DIR}/userspace"
mkdir -p "${OBJ_ROOT}" "${KEXT_OUT}" "${USER_OUT}"

BUILT_ARTIFACTS=()

trash_if_exists() {
    local target_path="$1"
    local trash_tag="$2"
    if [ -e "${target_path}" ] || [ -L "${target_path}" ]; then
        mkdir -p "${HOME}/.Trash"
        mv "${target_path}" "${HOME}/.Trash/${trash_tag}_$(date +%s)_$$"
    fi
}

stage_kext_bundle() {
    local src_bundle="$1"
    local bundle_name="$2"
    local dst_bundle="${KEXT_OUT}/${bundle_name}"
    trash_if_exists "${dst_bundle}" "${bundle_name}"
    cp -R "${src_bundle}" "${dst_bundle}"
    codesign --force --sign - "${dst_bundle}" >/dev/null
    codesign --verify --deep --strict "${dst_bundle}"
    BUILT_ARTIFACTS+=("${dst_bundle}/Contents/MacOS/${bundle_name%.kext}")
}

stage_user_binary() {
    local src_bin="$1"
    local bin_name="$2"
    local dst_bin="${USER_OUT}/${bin_name}"
    trash_if_exists "${dst_bin}" "${bin_name}"
    cp "${src_bin}" "${dst_bin}"
    codesign --force --sign - "${dst_bin}" >/dev/null
    codesign --verify --strict "${dst_bin}"
    BUILT_ARTIFACTS+=("${dst_bin}")
}

if [ "${BUILD_KEXTS}" -eq 1 ]; then
    echo "== Building PhxBringup.kext =="
    BUILD_DIR="${OBJ_ROOT}/PhxBringup" /bin/zsh "${REPO_ROOT}/kernel/PhxBringup/build.sh"
    stage_kext_bundle "${OBJ_ROOT}/PhxBringup/PhxBringup.kext" "PhxBringup.kext"

    echo "== Building PhxAccel.kext =="
    BUILD_DIR="${OBJ_ROOT}/PhxAccel" /bin/zsh "${REPO_ROOT}/kernel/PhxAccel/build.sh"
    stage_kext_bundle "${OBJ_ROOT}/PhxAccel/PhxAccel.kext" "PhxAccel.kext"

    echo "== Building StrixAMDFB.kext =="
    make -C "${REPO_ROOT}/kernel/StrixAMDFB" BUILD_DIR="${OBJ_ROOT}/StrixAMDFB" all
    stage_kext_bundle "${OBJ_ROOT}/StrixAMDFB/StrixAMDFB.kext" "StrixAMDFB.kext"
fi

if [ "${BUILD_USERSPACE}" -eq 1 ]; then
    for component_name in phxctl fwplan vkshim mesboot phxwake_fast phxhdmi regdump96 libvcnvt vcn_settle icon_warmup; do
        echo "== Building ${component_name} =="
        BUILD_DIR="${OBJ_ROOT}/${component_name}" /bin/bash "${REPO_ROOT}/userspace/${component_name}/build.sh"
    done

    stage_user_binary "${OBJ_ROOT}/phxctl/phxctl" "phxctl"
    stage_user_binary "${OBJ_ROOT}/fwplan/fwplan" "fwplan"
    stage_user_binary "${OBJ_ROOT}/vkshim/libvulkan.dylib" "libvulkan.dylib"
    stage_user_binary "${OBJ_ROOT}/mesboot/mesboot" "mesboot"
    stage_user_binary "${OBJ_ROOT}/phxwake_fast/phxwake_fast" "phxwake_fast"
    stage_user_binary "${OBJ_ROOT}/phxwake_fast/phxwaked" "phxwaked"
    stage_user_binary "${OBJ_ROOT}/phxhdmi/phxhdmi" "phxhdmi"
    stage_user_binary "${OBJ_ROOT}/regdump96/regdump96" "regdump96"
    stage_user_binary "${OBJ_ROOT}/libvcnvt/libvcnvt.dylib" "libvcnvt.dylib"
    stage_user_binary "${OBJ_ROOT}/vcn_settle/vcn_settle" "vcn_settle"
    stage_user_binary "${OBJ_ROOT}/icon_warmup/icon_warmup" "icon_warmup"
fi

echo ""
echo "== Build Summary (${#BUILT_ARTIFACTS[@]} artifacts in ${OUT_DIR}) =="
for artifact_path in "${BUILT_ARTIFACTS[@]}"; do
    artifact_sha="$(shasum -a 256 "${artifact_path}" | awk '{print $1}')"
    printf '%s  %s\n' "${artifact_sha}" "${artifact_path}"
done

echo ""
echo "== External Heavy-Dependency Components =="
echo "The following runtime components require external toolchains or upstream source trees and are not compiled by default:"
echo "  1. NVMTLDriver.bundle         : requires Vulkan-Headers (see userspace/NVMTLDriver/build.sh) + NullMoth libnvmtl_translate.dylib & air-runtime (libLLVM.dylib, libzstd.1.dylib)"
echo "  2. libvulkan_radeon.dylib     : requires Mesa f5cb8ee0 + Cobalt64 Darwin patches + userspace/mesa-patches/0001..0012 (see userspace/mesa-patches/README.txt)"
echo "  3. FFmpeg 8 shared libraries  : requires FFmpeg 8.1.2 + SDL2 2.32.10 + userspace/ffmpeg-build/build-ffmpeg.sh"
echo "  4. StrixVCNDecoder.bundle     : requires FFmpeg 8 libavcodec.62 + libavutil.60 (see userspace/StrixVCNDecoder/build.sh)"
echo "  5. StrixVCNEncoder.bundle     : requires FFmpeg 8 libavcodec.62 + libavutil.60 (see userspace/StrixVCNEncoder/build.sh)"
echo "See docs/BUILD.md for building these from source or docs/INSTALL.md for installing a prebuilt release package."
