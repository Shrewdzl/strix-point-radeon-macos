#!/bin/bash
set -u

SUDO_CMD=""
[ "$(id -u)" = 0 ] || SUDO_CMD=sudo
GPU_HOME="${STRIXARC_HOME:-${PHXBOOT_GPU_DIR:-/Users/Shared/gpu}}"
STEP_ARG="${1:-kiqsched}"

bash "${GPU_HOME}/bringup5.sh" > "${GPU_HOME}/bringup.log" 2>&1 || {
    echo "bringup5.sh failed: see ${GPU_HOME}/bringup.log"
    exit 1
}

${SUDO_CMD} bash -c "nohup shutdown -r +4 >/dev/null 2>&1 &"
${SUDO_CMD} "${GPU_HOME}/phxctl/phxctl" wreg 0xDE0 1 | tail -1
${SUDO_CMD} "${GPU_HOME}/phxctl/phxctl" wreg 0xA802 0 | tail -1
${SUDO_CMD} "${GPU_HOME}/phxctl/phxctl" wreg 0xA803 0x01000000 | tail -1
${SUDO_CMD} "${GPU_HOME}/phxctl/mesboot" gart
${SUDO_CMD} "${GPU_HOME}/phxctl/mesboot" mes
${SUDO_CMD} env \
    MESBOOT_MC="${MC:-}" \
    MESBOOT_CS="${CS:-}" \
    MESBOOT_VMT="${VMT:-}" \
    PTE_SYS="${PS:-}" \
    PTE_NOFB="${NF:-}" \
    FAULT_DEFAULT="${FD:-}" \
    PT_SYS="${PTS:-}" \
    VARONLY="${VAR:-}" \
    PTE_EXTRA="${PX:-}" \
    ROOT_FL="${RF:-}" \
    AGPTEST="${AGP:-}" \
    CTX0_OFF="${C0:-}" \
    VM8="${V8:-}" \
    VM8_MT="${VMT8:-}" \
    IB0="${IB0:-}" \
    VM8_FLAT="${FLAT:-}" \
    VM8_SYS="${VSYS:-}" \
    ADOPT="${ADOPT:-}" \
    MESBOOT_GFX="${GFX:-}" \
    ADOPT_GFX="${AG:-}" \
    VM8_IBSYS="${IBSYS:-}" \
    VM8_HI="${VHI:-}" \
    "${GPU_HOME}/phxctl/mesboot" "${STEP_ARG}" 2>&1 | tail -12
${SUDO_CMD} killall shutdown 2>/dev/null || true
