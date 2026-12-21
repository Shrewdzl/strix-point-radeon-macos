#!/bin/bash
GPU_HOME="${STRIXARC_HOME:-${PHXBOOT_GPU_DIR:-/Users/Shared/gpu}}"
export STRIXARC_HOME="${GPU_HOME}"
export HOME="${PHXBOOT_HOME:-/Users/Shared}"
LOG_FILE="${PHXBOOT_LOG:-/var/log/phxboot.log}"
MARK_FILE="${PHXBOOT_MARK:-/var/db/phxboot.pending}"
OFF_FLAG="${GPU_HOME}/phxboot-off"
ALLOW_FILE="${PHXBOOT_ALLOW:-/Library/GPUBundles/nvmtl-allow.txt}"
DIAG_DIR="${PHXBOOT_DR:-/Library/Logs/DiagnosticReports}"
FAST_BIN="${PHXBOOT_FAST_BIN:-${GPU_HOME}/phxctl/phxwake_fast}"
PHXGPU_DIR="${PHXBOOT_PHXGPU_DIR:-/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU}"
PHXGPU_BACKUP_DIR="${PHXBOOT_PHXGPU_BACKUP_DIR:-${GPU_HOME}/phxgpu_backup}"
PHXGPU_BACKUP_TGZ="${PHXGPU_BACKUP_DIR}/PhxGPU.tgz"
PHXGPU_GPUBUNDLES_DIR="${PHXBOOT_GPUBUNDLES_DIR:-/Library/GPUBundles}"
PHXGPU_RESTORED=0
export PATH="${PHXBOOT_PATH_PREFIX:+${PHXBOOT_PATH_PREFIX}:}/usr/sbin:/sbin:/usr/bin:/bin:/usr/local/bin"
exec >>"${LOG_FILE}" 2>&1
renice -n -20 $$ >/dev/null 2>&1 || true
echo "== $(date '+%F %T') phxboot"

phxgpu_is_healthy() {
    [ -s "${PHXGPU_DIR}/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver" ] \
        && [ -s "${PHXGPU_DIR}/NVMTLDriver.bundle/Contents/MacOS/libnvmtl_translate.dylib" ] \
        && [ -s "${PHXGPU_DIR}/nvmtl/libvulkan_radeon.dylib" ] \
        && [ -s "${PHXGPU_DIR}/nvmtl/radeon_icd.json" ]
}

phxgpu_backup_has_required() {
    local archive_path="$1"
    local archive_listing=""
    [ -s "${archive_path}" ] || return 1
    archive_listing=$(tar -tzf "${archive_path}" 2>/dev/null) || return 1
    printf '%s\n' "${archive_listing}" | grep -Eq '^(./)?PhxGPU/NVMTLDriver\.bundle/Contents/MacOS/NVMTLDriver$' \
        && printf '%s\n' "${archive_listing}" | grep -Eq '^(./)?PhxGPU/NVMTLDriver\.bundle/Contents/MacOS/libnvmtl_translate\.dylib$' \
        && printf '%s\n' "${archive_listing}" | grep -Eq '^(./)?PhxGPU/nvmtl/libvulkan_radeon\.dylib$' \
        && printf '%s\n' "${archive_listing}" | grep -Eq '^(./)?PhxGPU/nvmtl/radeon_icd\.json$'
}

phxgpu_ensure_symlinks() {
    mkdir -p "${PHXGPU_GPUBUNDLES_DIR}" 2>/dev/null || return 0
    local entry_name=""
    for entry_name in NVMTLDriver.bundle nvmtl; do
        if [ ! -e "${PHXGPU_GPUBUNDLES_DIR}/${entry_name}" ] && [ ! -L "${PHXGPU_GPUBUNDLES_DIR}/${entry_name}" ]; then
            ln -s "${PHXGPU_DIR}/${entry_name}" "${PHXGPU_GPUBUNDLES_DIR}/${entry_name}" 2>/dev/null || true
        fi
    done
}

phxgpu_restore_if_missing() {
    if phxgpu_is_healthy; then
        phxgpu_ensure_symlinks
        return 0
    fi
    if [ ! -f "${PHXGPU_BACKUP_TGZ}" ]; then
        echo "WARN: PhxGPU missing critical files and no backup archive at ${PHXGPU_BACKUP_TGZ}"
        return 1
    fi
    if ! phxgpu_backup_has_required "${PHXGPU_BACKUP_TGZ}"; then
        echo "ERROR: PhxGPU backup archive ${PHXGPU_BACKUP_TGZ} failed integrity check; skipping restore"
        return 1
    fi
    local parent_dir="${PHXGPU_DIR%/*}"
    mkdir -p "${parent_dir}" 2>/dev/null || return 1
    if tar -C "${parent_dir}" -xzf "${PHXGPU_BACKUP_TGZ}" && phxgpu_is_healthy; then
        if [ "$(id -u)" -eq 0 ] && [ "${PHXBOOT_SKIP_CHOWN:-0}" != "1" ]; then
            chown -R root:wheel "${PHXGPU_DIR}" 2>/dev/null || true
        fi
        phxgpu_ensure_symlinks
        PHXGPU_RESTORED=1
        echo "PhxGPU was missing (macOS OTA?): restored from ${PHXGPU_BACKUP_TGZ}"
        return 0
    fi
    echo "ERROR: PhxGPU restore from ${PHXGPU_BACKUP_TGZ} did not produce healthy files"
    return 1
}

phxgpu_refresh_backup() {
    phxgpu_is_healthy || return 0
    local need_refresh=0
    if [ ! -s "${PHXGPU_BACKUP_TGZ}" ]; then
        need_refresh=1
    elif [ -n "$(find "${PHXGPU_DIR}" -newer "${PHXGPU_BACKUP_TGZ}" -not -path '*/aircache*' -not -path '*/spvcache*' -print -quit 2>/dev/null)" ]; then
        need_refresh=1
    fi
    if [ "${need_refresh}" -eq 0 ]; then
        return 0
    fi
    mkdir -p "${PHXGPU_BACKUP_DIR}" 2>/dev/null || return 1
    local parent_dir="${PHXGPU_DIR%/*}"
    local base_name="${PHXGPU_DIR##*/}"
    local tmp_archive="${PHXGPU_BACKUP_TGZ}.new.$$"
    if tar -C "${parent_dir}" --exclude aircache --exclude spvcache -czf "${tmp_archive}" "${base_name}" \
        && phxgpu_backup_has_required "${tmp_archive}" \
        && mv -f "${tmp_archive}" "${PHXGPU_BACKUP_TGZ}"; then
        echo "PhxGPU backup refreshed: ${PHXGPU_BACKUP_TGZ}"
        return 0
    fi
    echo "WARN: failed to refresh PhxGPU backup at ${PHXGPU_BACKUP_TGZ}"
    return 1
}

phxgpu_restore_if_missing || true
if [ "${PHXBOOT_OTA_TEST_MODE:-}" = "restore" ]; then
    exit 0
elif [ "${PHXBOOT_OTA_TEST_MODE:-}" = "refresh" ]; then
    phxgpu_refresh_backup
    exit $?
fi

PHXGCG_BASE_LINES=0
if [ -f "${GPU_HOME}/phxgcg.log" ]; then
    PHXGCG_BASE_LINES=$(wc -l < "${GPU_HOME}/phxgcg.log" 2>/dev/null | tr -d '[:space:]')
    [ -n "${PHXGCG_BASE_LINES}" ] || PHXGCG_BASE_LINES=0
fi

release_fb() {
    sysctl -w debug.phxfb_hold=0 >/dev/null 2>&1
}

RADV_DYLIB="/Library/GPUBundles/nvmtl/libvulkan_radeon.dylib"
radv_state() {
    head -1 "${GPU_HOME}/radv.pending" 2>/dev/null
}
radv_set() {
    { echo "$1"; sed -n 2p "${GPU_HOME}/radv.pending"; } > "${GPU_HOME}/radv.pending.new" && mv "${GPU_HOME}/radv.pending.new" "${GPU_HOME}/radv.pending"
    sync
}
radv_back() {
    local backup_path
    backup_path=$(sed -n 2p "${GPU_HOME}/radv.pending" 2>/dev/null)
    if [ -f "${backup_path}" ] && cp "${backup_path}" "${RADV_DYLIB}"; then
        codesign --force --sign - "${RADV_DYLIB}" >/dev/null 2>&1
        chown root:wheel "${RADV_DYLIB}"
        chmod 755 "${RADV_DYLIB}"
        echo "previous RADV restored from ${backup_path}"
    else
        echo "WARN: no previous RADV backup at '${backup_path}'"
    fi
    rm -f "${GPU_HOME}/radv.pending"
    sync
}

apps_only() {
    printf '# phxboot: Metal for built-in test tools only\n' > "${ALLOW_FILE}"
}

DENY_LIST=(
    "mediaanalysisd"
    "photoanalysisd"
    "intelligenceplatformd"
    "duetexpertd"
    "suggestd"
    "corespotlightd"
    "WallpaperVideoExtension"
    "WallpaperAgent"
    "ScreenTimeWidgetExtension"
    "efilogin-helper"
    "ScreenSaverEngine"
    "Installer Progress"
)

all_apps() {
    local header_note="$1"
    local extra_rule="$2"
    local deny_proc
    {
        printf '# phxboot: Metal for every app%s\n' "${header_note}"
        for deny_proc in "${DENY_LIST[@]}"; do
            printf -- '-%s\n' "${deny_proc}"
        done
        [ -e "${GPU_HOME}/phxboot-login-metal" ] || printf -- '-loginwindow\n'
        printf '*\n'
        [ -z "${extra_rule}" ] || printf '%s\n' "${extra_rule}"
    } > "${ALLOW_FILE}"
}

m2_fail() {
    if [ "${PHXGPU_RESTORED}" = "1" ]; then
        echo "M2 failed ($1) right after PhxGPU restore: keeping M2 and rebooting once"
        rm -f "${MARK_FILE}"
        [ -e "${GPU_HOME}/phxboot-m2" ] && nvram phxfb-boot=1 && nvram IONVRAM-FORCESYNCNOW-PROPERTY=phxfb-boot
        sync
        ${PHX_REBOOT:-shutdown -r now}
        exit 0
    fi
    if [ "$(radv_state)" = "tried" ]; then
        echo "M2 failed ($1) on new RADV: restoring previous RADV and rebooting"
        radv_back
        rm -f "${MARK_FILE}" "${GPU_HOME}/hz120.pending"
        [ -e "${GPU_HOME}/phxboot-m2" ] && nvram phxfb-boot=1 && nvram IONVRAM-FORCESYNCNOW-PROPERTY=phxfb-boot
        sync
        shutdown -r now
        exit 0
    fi
    echo "M2 failed ($1): disabling PhxAMDFB and rebooting"
    apps_only
    sysctl -w debug.phxagdc=0 >/dev/null 2>&1
    nvram -d phxfb-boot
    rm -f "${MARK_FILE}" "${GPU_HOME}/phxboot-m2"
    sync
    shutdown -r now
    exit 0
}

wait_fb() {
    local wait_idx
    for wait_idx in $(seq 1 900); do
        ioreg -rc IOFramebuffer -d0 | grep -q 'class ' && break
        sleep 0.1
    done
}

if [ -e "${OFF_FLAG}" ]; then
    echo "kill switch present: nothing to do"
    release_fb
    exit 0
fi

if [ -e "${GPU_HOME}/hz120.pending" ]; then
    echo "last boot did not complete 120 Hz switch: disabling phxboot-120"
    rm -f "${GPU_HOME}/hz120.pending" "${GPU_HOME}/phxboot-120" "${MARK_FILE}"
    sync
fi
if [ -e "${GPU_HOME}/gpucopy.pending" ]; then
    echo "last boot hung after enabling SDMA copies: clearing gpucopy.pending"
    rm -f "${GPU_HOME}/gpucopy.pending" "${MARK_FILE}"
    sync
fi
if [ -e "${GPU_HOME}/vcn.pending" ]; then
    echo "last boot hung after bringing VCN up: disabling phxboot-vcn"
    rm -f "${GPU_HOME}/vcn.pending" "${GPU_HOME}/phxboot-vcn" "${MARK_FILE}"
    sync
fi
if [ "$(radv_state)" = "tried" ]; then
    echo "last boot on new RADV did not pass WindowServer watch: reverting"
    radv_back
    rm -f "${MARK_FILE}"
    sync
fi
if [ -e "${MARK_FILE}" ]; then
    echo "previous attempt did not finish: disabling phxboot and PhxAMDFB"
    touch "${OFF_FLAG}"
    rm -f "${MARK_FILE}"
    nvram -d phxfb-boot
    sync
    wait_fb
    if ioreg -rc PhxAMDFB -d0 | grep -q PhxAMDFB; then
        echo "PhxAMDFB active on panel: rebooting"
        shutdown -r now
    fi
    release_fb
    exit 0
fi

for wait_idx in $(seq 1 600); do
    ioreg -rc PhxBringup -d1 | grep -q '"phx-build"' && break
    sleep 0.1
done
wait_fb

M2_ACTIVE=0
ioreg -rc PhxAMDFB -d0 | grep -q PhxAMDFB && M2_ACTIVE=1
CHIP_NAME=$(ioreg -rc PhxBringup -d1 | sed -n 's/.*"phx-chip" = "\(.*\)".*/\1/p' | head -1)
echo "chip ${CHIP_NAME:-?}"
if ! ioreg -rc PhxBringup -d1 | grep -q '"phx-build"'; then
    [ "${M2_ACTIVE}" = 1 ] && m2_fail "PhxBringup not loaded"
    echo "PhxBringup not loaded"
    exit 0
fi
echo "PhxAMDFB on panel: ${M2_ACTIVE}"
touch "${MARK_FILE}"
sync

WATCH_SLEEP_PID=""
VCN_SETTLE_BG_PID=""
vcn_settle_bg_is_child() {
    [ -n "${VCN_SETTLE_BG_PID}" ] || return 1
    kill -0 "${VCN_SETTLE_BG_PID}" 2>/dev/null || return 1
    local bg_ppid=""
    bg_ppid=$(ps -o ppid= -p "${VCN_SETTLE_BG_PID}" 2>/dev/null | tr -d '[:space:]')
    [ -n "${bg_ppid}" ] && [ "${bg_ppid}" = "$$" ]
}

trap '[ -n "${WATCH_SLEEP_PID}" ] && kill "${WATCH_SLEEP_PID}" 2>/dev/null || true
      vcn_settle_bg_is_child && kill "${VCN_SETTLE_BG_PID}" 2>/dev/null || true
      echo "$(date "+%T") shutdown: marks cleared"
      rm -f "${MARK_FILE}" "${GPU_HOME}/gpucopy.pending" "${GPU_HOME}/hz120.pending" "${GPU_HOME}/vcn.pending"
      [ "$(radv_state)" = "tried" ] && radv_set new
      [ -e "${GPU_HOME}/phxboot-m2" ] && nvram phxfb-boot=1 && nvram IONVRAM-FORCESYNCNOW-PROPERTY=phxfb-boot
      sync
      exit 0' TERM

[ "$(radv_state)" = "new" ] && radv_set tried && echo "new RADV on trial this boot"
apps_only

BOOT_MODE="legacy"
if [ ! -e "${GPU_HOME}/phxboot-slow" ] && [ -x "${FAST_BIN}" ]; then
    "${FAST_BIN}" boot "${GPU_HOME}"
    fast_rc=$?
    if [ "${fast_rc}" -eq 0 ]; then
        BOOT_MODE="fast"
    else
        echo "WARN: phxwake_fast boot failed (rc=${fast_rc}); falling back to legacy full.sh"
    fi
fi
if [ "${BOOT_MODE}" != "fast" ]; then
    MC=1 CS=1 ADOPT=1 GFX=1 AG=1 bash "${GPU_HOME}/full.sh" kiqsched | grep -E "^compute:|^gfx:|adopt"
fi
"${GPU_HOME}/phxctl/mesboot" claim
sysctl -w debug.phxbos_flush=0 >/dev/null 2>&1

nmxaccel_oids_ready() {
    sysctl -n debug.nvaccelfb >/dev/null 2>&1 \
        && sysctl -n debug.nvaccel_iop >/dev/null 2>&1 \
        && sysctl -n debug.nvaccel_iop_sse >/dev/null 2>&1 \
        && sysctl -n debug.nvaccel_iop_vsync >/dev/null 2>&1
}
nmxaccel_metal_withheld() {
    ! ioreg -rc NMXAccel -d0 | grep -q '"MetalPluginName"'
}
nmxaccel_arming_ready() {
    local nmx_ioreg_out=""
    nmx_ioreg_out=$(ioreg -rc NMXAccel -d0 2>/dev/null)
    printf '%s\n' "${nmx_ioreg_out}" | grep -q NMXAccel || return 1
    nmxaccel_oids_ready || return 1
    ! printf '%s\n' "${nmx_ioreg_out}" | grep -q '"MetalPluginName"'
}
set_sysctl_checked() {
    local oid_name="$1"
    local oid_val="$2"
    local retry_sleep="${PHXBOOT_SYSCTL_RETRY_SLEEP:-0.1}"
    local attempt_num=1
    while [ "${attempt_num}" -le 2 ]; do
        if sysctl -w "${oid_name}=${oid_val}" >/dev/null; then
            return 0
        fi
        if [ "${attempt_num}" -eq 1 ]; then
            echo "WARN: sysctl -w ${oid_name}=${oid_val} failed on attempt 1, retrying"
            sleep "${retry_sleep}"
        fi
        attempt_num=$((attempt_num + 1))
    done
    echo "ERROR: sysctl -w ${oid_name}=${oid_val} failed after retry"
    return 1
}

nmx_appear_max="${PHXBOOT_NMX_APPEAR_MAX:-200}"
nmx_ready_max="${PHXBOOT_NMX_READY_MAX:-50}"
nmx_poll_step="${PHXBOOT_NMX_POLL_STEP:-0.1}"
for nmx_wait_idx in $(seq 1 "${nmx_appear_max}"); do
    ioreg -rc NMXAccel -d0 | grep -q NMXAccel && break
    sleep "${nmx_poll_step}"
done
if ! ioreg -rc NMXAccel -d0 | grep -q NMXAccel; then
    [ "${M2_ACTIVE}" = 1 ] && m2_fail "NMXAccel did not start"
    echo "NMXAccel did not start"
    release_fb
    rm -f "${MARK_FILE}"
    exit 0
fi

nmx_ready_ok=0
nmx_ready_idx=0
while [ "${nmx_ready_idx}" -lt "${nmx_ready_max}" ]; do
    if nmxaccel_arming_ready; then
        nmx_ready_ok=1
        break
    fi
    nmx_ready_idx=$((nmx_ready_idx + 1))
    if [ "${nmx_ready_idx}" -lt "${nmx_ready_max}" ]; then
        sleep "${nmx_poll_step}"
    fi
done
if [ "${nmx_ready_ok}" -eq 1 ]; then
    if [ "${nmx_ready_idx}" -gt 0 ]; then
        echo "NMXAccel arming prerequisites ready after ${nmx_ready_idx} polls"
    fi
else
    nmx_oids_ok=0
    nmxaccel_oids_ready && nmx_oids_ok=1
    nmx_metal_withheld=0
    nmxaccel_metal_withheld && nmx_metal_withheld=1
    echo "WARN: NMXAccel arming prerequisites timed out after ${nmx_ready_max} polls (oids=${nmx_oids_ok}, metal_withheld=${nmx_metal_withheld})"
fi

start_vcn_at_boot() {
    [ -e "${GPU_HOME}/phxboot-vcn" ] || return 0
    ioreg -rc PhxBringup -d1 | grep -q '"phx-vcn" = 1' && return 0
    local vcn_fw="${GPU_HOME}/fw/vcn_4_0_5.bin"
    local vcn_log="${GPU_HOME}/logs/vcn-boot.txt"
    local vcn_rc
    mkdir -p "${GPU_HOME}/logs"
    if [ ! -f "${vcn_fw}" ]; then
        echo "VCN at boot: missing ${vcn_fw}"
        return 0
    fi
    touch "${GPU_HOME}/vcn.pending"
    sync
    { "${GPU_HOME}/phxctl/mesboot" vcn up "${vcn_fw}" && "${GPU_HOME}/phxctl/mesboot" vcn ringtest 3 && "${GPU_HOME}/phxctl/mesboot" vcn adopt "${vcn_fw}"; } > "${vcn_log}" 2>&1
    vcn_rc=$?
    if [ "${vcn_rc}" = 0 ] && ioreg -rc PhxBringup -d1 | grep -q '"phx-vcn" = 1'; then
        echo "VCN up at $(date '+%T') and handed to PhxBringup"
    else
        echo "VCN at boot failed (rc ${vcn_rc}, ${vcn_log}): disabling phxboot-vcn"
        "${GPU_HOME}/phxctl/mesboot" vcn down >> "${vcn_log}" 2>&1
        rm -f "${GPU_HOME}/phxboot-vcn"
    fi
    ( sleep "${PHXBOOT_VCN_WAIT:-20}"; rm -f "${GPU_HOME}/vcn.pending"; sync ) &
}

arm_phxagdc_lut() {
    if [ -f "${GPU_HOME}/phxagdc-lut-once" ]; then
        local LUT_REQ="" LUT_VAL=1
        { IFS= read -r -n 64 LUT_REQ < "${GPU_HOME}/phxagdc-lut-once"; } 2>/dev/null || true
        rm -f "${GPU_HOME}/phxagdc-lut-once"; sync
        LUT_REQ="${LUT_REQ#"${LUT_REQ%%[![:space:]]*}"}"
        LUT_REQ="${LUT_REQ%"${LUT_REQ##*[![:space:]]}"}"
        case "${LUT_REQ}" in [1-7]) LUT_VAL="${LUT_REQ}" ;; *) LUT_VAL=1 ;; esac
        sysctl -w debug.phxagdc_lut="${LUT_VAL}" >/dev/null 2>&1
        echo "phxagdc_lut one-shot armed: req=${LUT_REQ:-empty} val=${LUT_VAL} live=$(sysctl -n debug.phxagdc_lut 2>/dev/null)"
    elif [ ! -e "${GPU_HOME}/phx-no-lut" ]; then
        sysctl -w debug.phxagdc_lut=1 >/dev/null 2>&1
        echo "phxagdc_lut persistent armed: val=1 live=$(sysctl -n debug.phxagdc_lut 2>/dev/null)"
    else
        echo "phxagdc_lut disabled by ${GPU_HOME}/phx-no-lut (live=$(sysctl -n debug.phxagdc_lut 2>/dev/null))"
    fi
}

arm_phxscanout_direct_when_ready() {
    if [ -e "${GPU_HOME}/phx-no-direct" ]; then
        echo "phxscanout_direct disabled by ${GPU_HOME}/phx-no-direct (live=$(sysctl -n debug.phxscanout_direct 2>/dev/null))"
        return 0
    fi
    local lut_live
    lut_live=$(sysctl -n debug.phxagdc_lut 2>/dev/null || echo 0)
    case "${lut_live}" in ''|*[!0-9]*) lut_live=0 ;; esac
    if [ "${lut_live}" -eq 0 ]; then
        echo "phxscanout_direct skipped: debug.phxagdc_lut=${lut_live}"
        return 0
    fi
    local max_ticks="${PHXBOOT_DIRECT_WAIT_TICKS:-60}"
    local poll_sec="${PHXBOOT_DIRECT_POLL_SEC:-0.5}"
    local tick=0 st="" cp=0
    while [ "${tick}" -lt "${max_ticks}" ]; do
        st=$(sysctl -n debug.phxscanout_state 2>/dev/null || echo "")
        cp=$(sysctl -n debug.phxscanout_copies 2>/dev/null || echo 0)
        case "${cp}" in ''|*[!0-9]*) cp=0 ;; esac
        if [ "${st}" = "on" ] && [ "${cp}" -ge 2 ]; then
            sysctl -w debug.phxscanout_direct=1 >/dev/null 2>&1
            echo "phxscanout_direct armed after scanout ready: lut=${lut_live} state=${st} copies=${cp} live=$(sysctl -n debug.phxscanout_direct 2>/dev/null)"
            return 0
        fi
        sleep "${poll_sec}"
        tick=$((tick + 1))
    done
    echo "phxscanout_direct timed out waiting for scanout ready (state=${st:-unset}, copies=${cp:-0}); keeping 0"
}

if [ "${M2_ACTIVE}" = 1 ]; then
    set_sysctl_checked debug.nvaccelfb 1 || m2_fail "sysctl debug.nvaccelfb=1 failed"
    set_sysctl_checked debug.nvaccel_iop 1 || m2_fail "sysctl debug.nvaccel_iop=1 failed"
    set_sysctl_checked debug.nvaccelfb 3 || m2_fail "sysctl debug.nvaccelfb=3 failed"
    sysctl -w debug.phxagdc=1 >/dev/null
    for agdc_idx in $(seq 1 100); do
        [ "$(sysctl -n debug.phxagdc 2>/dev/null)" = 1 ] && break
        sleep 0.02
    done
    arm_phxagdc_lut
    set_sysctl_checked debug.nvaccel_iop_sse 1 || m2_fail "sysctl debug.nvaccel_iop_sse=1 failed"
    set_sysctl_checked debug.nvaccel_iop_vsync 1 || m2_fail "sysctl debug.nvaccel_iop_vsync=1 failed"
    nvaccelfb_val=$(sysctl -n debug.nvaccelfb 2>/dev/null || echo "")
    nvaccel_iop_val=$(sysctl -n debug.nvaccel_iop 2>/dev/null || echo "")
    if { [ "${nvaccelfb_val}" != "1" ] && [ "${nvaccelfb_val}" != "3" ]; } || [ "${nvaccel_iop_val}" != "1" ]; then
        echo "ERROR: arming readback mismatch (debug.nvaccelfb=${nvaccelfb_val:-unset}, debug.nvaccel_iop=${nvaccel_iop_val:-unset})"
        m2_fail "arming readback mismatch"
    fi
    all_apps "; WindowServer composites on GPU" '!WindowServer'

    if [ ! -e "${GPU_HOME}/phxboot-60" ] && { [ "${PHX_ENABLE_VTOTAL_120:-0}" = "1" ] || [ -e "${GPU_HOME}/phxboot-vtotal-120" ]; }; then
        VT_REG_ADDR="${PHX_VTOTAL_REG:-0x04fef}"
        VT_EXPECT_FROM="${PHX_VTOTAL_FROM:-0x00000eff}"
        VT_TARGET_TO="${PHX_VTOTAL_TO:-0x77f}"
        VT_CUR_VAL=$("${GPU_HOME}/phxctl/phxctl" regs "${VT_REG_ADDR}" 2>/dev/null | awk '{print $2}')
        if [ "${VT_CUR_VAL}" = "${VT_EXPECT_FROM}" ]; then
            "${GPU_HOME}/phxctl/phxctl" wreg "${VT_REG_ADDR}" "${VT_TARGET_TO}" >/dev/null 2>&1
            sleep 0.2
            NEW_MHZ=$(sysctl -w debug.phxfb_remeasure=1 2>/dev/null | awk '{print $NF}')
            echo "V_TOTAL 120Hz switch ${VT_EXPECT_FROM}->${VT_TARGET_TO}: PhxAMDFB measured ${NEW_MHZ:-?} mHz"
            if [ "${NEW_MHZ:-0}" -lt 110000 ] || [ "${NEW_MHZ:-0}" -gt 130000 ]; then
                echo "120Hz out of range, restoring ${VT_EXPECT_FROM}"
                "${GPU_HOME}/phxctl/phxctl" wreg "${VT_REG_ADDR}" "${VT_EXPECT_FROM}" >/dev/null 2>&1
                sysctl -w debug.phxfb_remeasure=1 >/dev/null 2>&1
            fi
        fi
    fi

    if [ -e "${GPU_HOME}/phxboot-120" ]; then
        mkdir -p "${GPU_HOME}/logs"
        touch "${GPU_HOME}/hz120.pending"
        sync
        HZ_QUIET=1 "${GPU_HOME}/phxctl/mesboot" hz 120 > "${GPU_HOME}/logs/hz120-boot.txt" 2>&1
        hz_rc=$?
        if [ "${hz_rc}" = 0 ]; then
            sysctl -w debug.phxfb_remeasure=1 >/dev/null 2>&1
            echo "panel at 120 Hz ($(grep '^hz: done' "${GPU_HOME}/logs/hz120-boot.txt" | cut -c5-)); PhxAMDFB reports $(sysctl -n debug.phxfb_remeasure 2>/dev/null) mHz"
        else
            echo "120 Hz switch failed (rc ${hz_rc}): reverting to 60 Hz"
            rm -f "${GPU_HOME}/phxboot-120"
            HZ_QUIET=1 "${GPU_HOME}/phxctl/mesboot" hz 60 >> "${GPU_HOME}/logs/hz120-boot.txt" 2>&1
            hz_rc=$?
            sysctl -w debug.phxfb_remeasure=1 >/dev/null 2>&1
            if [ "${hz_rc}" != 0 ]; then
                echo "revert to 60 Hz failed (rc ${hz_rc}): rebooting"
                rm -f "${GPU_HOME}/hz120.pending" "${MARK_FILE}"
                sync
                shutdown -r now
                exit 0
            fi
        fi
    fi

    ioreg -rc PhxAMDFB -d2 | grep -q IOFramebufferUserClient && m2_fail "WindowServer opened panel before arming"
    ws_crashes_before=$(ls "${DIAG_DIR}" | grep -c '^WindowServer[-_]')

    SDMA_ENABLED=0
    if [ -e "${GPU_HOME}/phxboot-gpucopy" ]; then
        touch "${GPU_HOME}/gpucopy.pending"
        sync
        sysctl -w debug.phxscanout_verify=0 >/dev/null 2>&1
        if sysctl -w debug.nvaccel_iop_gpucopy=1 >/dev/null 2>&1; then
            SDMA_ENABLED=1
            echo "frames copied by SDMA (verify=0, pre-release)"
        fi
    fi

    if [ -x "${GPU_HOME}/phxctl/phxhdmi" ] && { [ -e "${GPU_HOME}/phxhdmi-on" ] || [ "${PHX_ENABLE_HDMI:-0}" = "1" ]; } && [ ! -e "${GPU_HOME}/phxhdmi-off" ] && ! sysctl -n kern.bootargs 2>/dev/null | grep -qw -- '-strixnoext'; then
        mkdir -p "${GPU_HOME}/logs"
        "${GPU_HOME}/phxctl/phxhdmi" init > "${GPU_HOME}/logs/phxhdmi-boot.txt" 2>&1 &
        hdmi_pid=$!
        hdmi_ticks=0
        while kill -0 "${hdmi_pid}" 2>/dev/null && [ "${hdmi_ticks}" -lt 120 ]; do
            sleep 0.1
            hdmi_ticks=$((hdmi_ticks + 1))
        done
        if kill -0 "${hdmi_pid}" 2>/dev/null; then
            kill "${hdmi_pid}" 2>/dev/null || true
            sleep 0.1
            kill -9 "${hdmi_pid}" 2>/dev/null || true
            "${GPU_HOME}/phxctl/phxhdmi" off >> "${GPU_HOME}/logs/phxhdmi-boot.txt" 2>&1 &
            hdmi_off_pid=$!
            hdmi_off_ticks=0
            while kill -0 "${hdmi_off_pid}" 2>/dev/null && [ "${hdmi_off_ticks}" -lt 20 ]; do
                sleep 0.1
                hdmi_off_ticks=$((hdmi_off_ticks + 1))
            done
            if kill -0 "${hdmi_off_pid}" 2>/dev/null; then
                kill "${hdmi_off_pid}" 2>/dev/null || true
                sleep 0.1
                kill -9 "${hdmi_off_pid}" 2>/dev/null || true
            else
                wait "${hdmi_off_pid}" 2>/dev/null || true
            fi
            echo "phxhdmi init timed out after 12s; off fallback executed"
        else
            hdmi_rc=0
            wait "${hdmi_pid}" || hdmi_rc=$?
            echo "phxhdmi init finished (rc=${hdmi_rc}, $(tail -n 1 "${GPU_HOME}/logs/phxhdmi-boot.txt" 2>/dev/null))"
        fi
        sysctl -w debug.strix_ext_refresh=1 >/dev/null 2>&1 || true
    fi

    release_fb
    echo "armed and released at $(date '+%T') (mode=${BOOT_MODE}); agdc $(sysctl -n debug.phxagdc)"
    ( arm_phxscanout_direct_when_ready ) &
    if [ "${SDMA_ENABLED}" = 1 ]; then
        ( sleep "${PHXBOOT_SDMA_WAIT:-60}"
          echo "SDMA after wait: $(sysctl -n debug.phxscanout_copies 2>/dev/null) frames; state: $(sysctl -n debug.phxscanout_state 2>/dev/null); direct: $(sysctl -n debug.phxscanout_direct 2>/dev/null) (flips=$(sysctl -n debug.phxscanout_direct_flips 2>/dev/null)); mismatch: $(sysctl -n debug.phxscanout_mismatch 2>/dev/null)"
          rm -f "${GPU_HOME}/gpucopy.pending"; sync ) &
    fi

    start_vcn_at_boot
    WATCH_SEC="${PHXBOOT_WATCH_SEC:-30}"
    for ((watch_elapsed = 0; watch_elapsed < WATCH_SEC; watch_elapsed += 5)); do
        sleep 5 & WATCH_SLEEP_PID=$!
        wait "${WATCH_SLEEP_PID}"
        WATCH_SLEEP_PID=""
        crash_delta=$(( $(ls "${DIAG_DIR}" | grep -c '^WindowServer[-_]') - ws_crashes_before ))
        [ "${crash_delta}" -ge 3 ] && m2_fail "WindowServer crashed ${crash_delta} times on GPU"
    done
    pgrep -qx WindowServer || m2_fail "no WindowServer"
    panel_frames=$(sysctl -n debug.nvaccel_iop_ok 2>/dev/null || echo 0)
    case "${panel_frames}" in
        ''|*[!0-9]*) panel_frames=0 ;;
    esac
    echo "WindowServer pid $(pgrep -x WindowServer), frames on panel ${panel_frames}"
    if [ "${panel_frames:-0}" -le 0 ]; then
        echo "ERROR: WindowServer presented 0 frames on panel (debug.nvaccel_iop_ok=${panel_frames})"
        m2_fail "WindowServer presented 0 frames on panel"
    fi
    rm -f "${GPU_HOME}/hz120.pending"
    sync
    if [ -e "${GPU_HOME}/radv.pending" ]; then
        rm -f "${GPU_HOME}/radv.pending"
        sync
        echo "new RADV kept after passing WindowServer watch"
    fi
else
    release_fb
    [ "$(radv_state)" = "tried" ] && radv_set new
    if [ "${CHIP_NAME}" = "strix-point" ] && [ ! -e "${GPU_HOME}/phxboot-apps" ]; then
        apps_only
        echo "Strix Point: Metal for test tools only (touch ${GPU_HOME}/phxboot-apps for all apps)"
    else
        all_apps " (WindowServer stays on firmware framebuffer)" ""
    fi
fi

start_vcn_at_boot
[ -e "${GPU_HOME}/phxboot-m2" ] && nvram phxfb-boot=1 && nvram IONVRAM-FORCESYNCNOW-PROPERTY=phxfb-boot && echo "PhxAMDFB armed for next boot"
rm -f "${MARK_FILE}"
sync
echo "done $(date '+%T')"
phxgpu_refresh_backup || true

run_vcn_settle_after_boot() {
    local settle_self_pid=""
    local settle_sleep_pid=""
    local settle_cmd_pid=""
    local settle_pm_pid=""
    local gcg_log="${GPU_HOME}/phxgcg.log"
    local settle_bin="${PHXBOOT_SETTLE_BIN:-${GPU_HOME}/vcn_settle}"
    local settle_raw_file="${GPU_HOME}/vcn_settle.raw"
    local settle_pm_file="${GPU_HOME}/vcn_settle.pm"
    local settle_pm_cmd="${PHXBOOT_SETTLE_PM_CMD:-}"
    local settle_python="${PHXBOOT_SETTLE_PYTHON:-/usr/bin/python3}"
    local settle_sysctl="${PHXBOOT_SETTLE_SYSCTL:-/usr/sbin/sysctl}"
    local max_wait="${PHXBOOT_SETTLE_GCG_WAIT:-20}"
    local post_wait="${PHXBOOT_SETTLE_POST_WAIT:-2}"
    local pm_wait="${PHXBOOT_SETTLE_PM_WAIT:-8}"
    local retry_wait="${PHXBOOT_SETTLE_RETRY_WAIT:-2}"
    local wait_sec=0
    local post_sec=0
    local pm_sec=0
    local retry_sec=0
    local cur_lines=0
    local base_lines="${PHXGCG_BASE_LINES}"
    local attempt_idx=1
    local settle_rc=0
    local settle_line=""
    local settle_first=""
    local pm_rc=0
    local pm_status=""
    local pm_vclk=""
    local pm_dpm7=""
    local pm_extra=""
    local pm_eval=2
    local settle_pm_py='
import math, os, struct, subprocess, sys
PM_LAYOUTS = {
    0x5D0008: (0x4F4, 0x764, 0xD54),
    0x5D0009: (0x4F4, 0x764, 0xD54),
    0x5D000A: (0x4F4, 0x764, 0xD54),
}
try:
    sysctl_bin = sys.argv[1]
    refresh_res = subprocess.run([sysctl_bin, "-w", "debug.phxpm=1"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5)
    table_res = subprocess.run([sysctl_bin, "-b", "debug.phxpm_table"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=5)
    raw_buf = table_res.stdout
    if refresh_res.returncode != 0 or table_res.returncode != 0 or len(raw_buf) < 12:
        print("unavail")
    else:
        pm_ver, pm_size, _pm_cnt = struct.unpack_from("<III", raw_buf, 0)
        vclk_override = os.environ.get("STRIX_PM_VCLK_OFF")
        dpm7_override = os.environ.get("STRIX_PM_DPM7_OFF")
        if vclk_override and dpm7_override:
            vclk_off = int(vclk_override, 0)
            dpm7_off = int(dpm7_override, 0)
            min_size = max(vclk_off, dpm7_off) + 4
        elif pm_ver in PM_LAYOUTS:
            vclk_off, dpm7_off, min_size = PM_LAYOUTS[pm_ver]
        else:
            vclk_off = dpm7_off = min_size = -1
        if min_size < 0 or pm_size < min_size or len(raw_buf) < 12 + pm_size:
            print("unavail")
        else:
            vclk_mhz = struct.unpack_from("<f", raw_buf, 12 + vclk_off)[0]
            dpm7_pct = struct.unpack_from("<f", raw_buf, 12 + dpm7_off)[0]
            if not (math.isfinite(vclk_mhz) and math.isfinite(dpm7_pct)):
                print("unavail")
            else:
                vclk_mhz = 0.0 if vclk_mhz == 0.0 else vclk_mhz
                dpm7_pct = 0.0 if dpm7_pct == 0.0 else dpm7_pct
                print(f"ok {vclk_mhz:.1f} {dpm7_pct:.1f}")
except Exception:
    print("unavail")
'
    settle_kill_child() {
        local child_pid="$1"
        local child_ppid=""
        [ -n "${child_pid}" ] || return 0
        kill -0 "${child_pid}" 2>/dev/null || return 0
        if [ -n "${settle_self_pid}" ]; then
            child_ppid=$(ps -o ppid= -p "${child_pid}" 2>/dev/null | tr -d '[:space:]')
            [ "${child_ppid}" = "${settle_self_pid}" ] || return 0
        fi
        kill "${child_pid}" 2>/dev/null || true
    }
    trap 'settle_kill_child "${settle_sleep_pid}"
          settle_kill_child "${settle_cmd_pid}"
          settle_kill_child "${settle_pm_pid}"
          exit 0' TERM INT
    sh -c 'renice 0 "$PPID" >/dev/null 2>&1 || true'
    settle_self_pid=$(sh -c 'ps -o ppid= -p "$PPID"' | tr -d '[:space:]')
    while [ "${wait_sec}" -lt "${max_wait}" ]; do
        if [ -f "${gcg_log}" ]; then
            cur_lines=$(wc -l < "${gcg_log}" 2>/dev/null | tr -d '[:space:]')
            [ -n "${cur_lines}" ] || cur_lines=0
            if [ "${cur_lines}" -lt "${base_lines}" ]; then
                base_lines=0
            fi
            if [ "${cur_lines}" -gt "${base_lines}" ] && tail -n "+$((base_lines + 1))" "${gcg_log}" 2>/dev/null | grep -q 'PHXGCG_STATUS=ENABLED'; then
                break
            fi
        fi
        sleep 1 & settle_sleep_pid=$!
        wait "${settle_sleep_pid}" || exit 0
        settle_sleep_pid=""
        wait_sec=$((wait_sec + 1))
    done
    while [ "${post_sec}" -lt "${post_wait}" ]; do
        sleep 1 & settle_sleep_pid=$!
        wait "${settle_sleep_pid}" || exit 0
        settle_sleep_pid=""
        post_sec=$((post_sec + 1))
    done
    for attempt_idx in 1 2; do
        if [ ! -x "${settle_bin}" ] || ! ioreg -rc PhxBringup -d1 | grep -q '"phx-vcn" = 1'; then
            break
        fi
        "${settle_bin}" > "${settle_raw_file}" 2>&1 &
        settle_cmd_pid=$!
        settle_rc=0
        wait "${settle_cmd_pid}" || settle_rc=$?
        settle_cmd_pid=""
        settle_line=$(grep '^vcn_settle:' "${settle_raw_file}" 2>/dev/null | tail -n 1 || true)
        if [ -z "${settle_line}" ]; then
            settle_first=$(head -n 1 "${settle_raw_file}" 2>/dev/null || true)
            if [ -n "${settle_first}" ]; then
                settle_line="vcn_settle: rc=${settle_rc} ${settle_first}"
            else
                settle_line="vcn_settle: fail rc=${settle_rc}"
            fi
        fi
        if [ "${settle_rc}" -ne 0 ]; then
            printf '%s %s attempt=%s\n' "$(date '+%F %T')" "${settle_line}" "${attempt_idx}" > "${GPU_HOME}/vcn_settle.log"
            break
        fi
        pm_sec=0
        while [ "${pm_sec}" -lt "${pm_wait}" ]; do
            sleep 1 & settle_sleep_pid=$!
            wait "${settle_sleep_pid}" || exit 0
            settle_sleep_pid=""
            pm_sec=$((pm_sec + 1))
        done
        pm_rc=0
        if [ -n "${settle_pm_cmd}" ]; then
            "${settle_pm_cmd}" "${attempt_idx}" > "${settle_pm_file}" 2>/dev/null &
        else
            "${settle_python}" -I -S -c "${settle_pm_py}" "${settle_sysctl}" > "${settle_pm_file}" 2>/dev/null &
        fi
        settle_pm_pid=$!
        wait "${settle_pm_pid}" || pm_rc=$?
        settle_pm_pid=""
        pm_status=""
        pm_vclk=""
        pm_dpm7=""
        pm_extra=""
        if [ "${pm_rc}" -eq 0 ] && [ -f "${settle_pm_file}" ]; then
            read -r pm_status pm_vclk pm_dpm7 pm_extra < "${settle_pm_file}" 2>/dev/null || true
        fi
        pm_eval=2
        if [ "${pm_status}" = "ok" ] && [ -n "${pm_vclk}" ] && [ -n "${pm_dpm7}" ]; then
            pm_eval=0
            awk -v vclk_str="${pm_vclk}" -v dpm7_str="${pm_dpm7}" 'BEGIN {
                if (vclk_str !~ /^[0-9]+(\.[0-9]+)?$/ || dpm7_str !~ /^[0-9]+(\.[0-9]+)?$/) exit 2
                if ((vclk_str + 0 <= 1200.0) && (dpm7_str + 0 >= 50.0)) exit 0
                exit 1
            }' 2>/dev/null || pm_eval=$?
        fi
        if [ "${pm_eval}" -eq 0 ]; then
            printf '%s %s attempt=%s vclk=%s dpm7=%s\n' "$(date '+%F %T')" "${settle_line}" "${attempt_idx}" "${pm_vclk}" "${pm_dpm7}" > "${GPU_HOME}/vcn_settle.log"
            break
        elif [ "${pm_eval}" -eq 2 ]; then
            printf '%s %s attempt=%s pm=unavail\n' "$(date '+%F %T')" "${settle_line}" "${attempt_idx}" > "${GPU_HOME}/vcn_settle.log"
            break
        elif [ "${attempt_idx}" -eq 1 ]; then
            retry_sec=0
            while [ "${retry_sec}" -lt "${retry_wait}" ]; do
                sleep 1 & settle_sleep_pid=$!
                wait "${settle_sleep_pid}" || exit 0
                settle_sleep_pid=""
                retry_sec=$((retry_sec + 1))
            done
        else
            printf '%s %s attempt=%s vclk=%s dpm7=%s\n' "$(date '+%F %T')" "${settle_line}" "${attempt_idx}" "${pm_vclk}" "${pm_dpm7}" > "${GPU_HOME}/vcn_settle.log"
            break
        fi
    done
}

if [ -x "${PHXBOOT_SETTLE_BIN:-${GPU_HOME}/vcn_settle}" ]; then
    run_vcn_settle_after_boot </dev/null >/dev/null 2>&1 &
    VCN_SETTLE_BG_PID=$!
fi

watch_hangs() {
    local base_cnt cur_cnt now_ts first_ts=0
    base_cnt=$(ls "${DIAG_DIR}" | grep -c '^WindowServer-.*\.ips$')
    while :; do
        if [ -n "${VCN_SETTLE_BG_PID}" ] && ! vcn_settle_bg_is_child; then
            VCN_SETTLE_BG_PID=""
        fi
        sleep 15 & WATCH_SLEEP_PID=$!
        wait "${WATCH_SLEEP_PID}" || break
        WATCH_SLEEP_PID=""
        cur_cnt=$(ls "${DIAG_DIR}" | grep -c '^WindowServer-.*\.ips$')
        [ "${cur_cnt}" -gt "${base_cnt}" ] || continue
        now_ts=$(date +%s)
        [ "${first_ts}" = 0 ] && first_ts="${now_ts}"
        if [ $((cur_cnt - base_cnt)) -ge 2 ]; then
            echo "$(date '+%F %T') WindowServer hung $((cur_cnt - base_cnt)) times on GPU: rebooting"
            echo "${now_ts}" >> "${GPU_HOME}/hang-reboots"
            if [ "$(awk -v cutoff=$((now_ts - 3600)) '$1 > cutoff' "${GPU_HOME}/hang-reboots" | wc -l)" -ge 3 ]; then
                echo "3 GPU hangs within an hour: reverting WindowServer to firmware framebuffer"
                rm -f "${GPU_HOME}/phxboot-m2"
                nvram -d phxfb-boot
            fi
            sync
            ${PHX_REBOOT:-shutdown -r now}
            return
        fi
        [ $((now_ts - first_ts)) -gt 300 ] && { base_cnt="${cur_cnt}"; first_ts=0; }
    done
}

if [ "${M2_ACTIVE}" = 1 ] && [ "${PHXBOOT_NO_WATCH_HANGS:-0}" != 1 ]; then
    watch_hangs
fi
