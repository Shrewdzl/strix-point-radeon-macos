#!/bin/bash
export PATH="${PHXWAKE_PATH_PREFIX:+${PHXWAKE_PATH_PREFIX}:}/usr/sbin:/sbin:/usr/bin:/bin:/usr/local/bin"
export HOME="${PHXWAKE_HOME:-/Users/Shared}"
GPU_HOME="${STRIXARC_HOME:-${PHXWAKE_GPU_DIR:-/Users/Shared/gpu}}"
export STRIXARC_HOME="${GPU_HOME}"
PHXCTL_BIN="${GPU_HOME}/phxctl/phxctl"
MESBOOT_BIN="${GPU_HOME}/phxctl/mesboot"
FAST_BIN="${PHXWAKE_FAST_BIN:-${GPU_HOME}/phxctl/phxwake_fast}"
LOG_FILE="${PHXWAKE_LOG:-/var/log/phxwake.log}"
VCNFW_MARK="${PHXWAKE_VCNFW_MARK:-/var/run/strixarc-vcnfw}"
VCNFW_OLD="${PHXWAKE_VCNFW_OLD:-/tmp/strixarc-vcnfw.prewake}"
exec >>"${LOG_FILE}" 2>&1

renice -n -20 $$ >/dev/null 2>&1 || true

dump_wtrace() {
    local tag_name="$1"
    if sysctl -n debug.phxwt_efi_ptrs >/dev/null 2>&1; then
        echo "wtrace(${tag_name}) efi: mode=$(sysctl -n debug.phxwt_efi_mode 2>/dev/null) wake_active=$(sysctl -n debug.phxwt_efi_wake_active 2>/dev/null) calls=$(sysctl -n debug.phxwt_efi_wake_calls 2>/dev/null) blocked=$(sysctl -n debug.phxwt_efi_wake_blocked 2>/dev/null)"
        echo "wtrace(${tag_name}) ptrs: $(sysctl -n debug.phxwt_efi_ptrs 2>/dev/null)"
        echo "wtrace(${tag_name}) log: $(sysctl -n debug.phxwt_efi_log 2>/dev/null)"
    fi
}

echo "== $(date '+%F %T') wake"
dump_wtrace pre
[ -e "${GPU_HOME}/phxboot-off" ] && { echo "GPU off (kill switch): nothing to do"; exit 0; }

wake_start=$(date +%s)
wake_mode="legacy"
need_legacy=1
skip_legacy_probe=0

if [ ! -e "${GPU_HOME}/phxwake-slow" ] && [ -x "${FAST_BIN}" ]; then
    "${FAST_BIN}" wake "${GPU_HOME}"
    fast_rc=$?
    if [ "${fast_rc}" -eq 10 ] || [ "${fast_rc}" -eq 11 ]; then
        exit 0
    elif [ "${fast_rc}" -eq 0 ]; then
        susp_val=$(sysctl -n debug.phx_suspended 2>/dev/null)
        if [ -n "${susp_val}" ] && [ $(( susp_val & 1 )) -eq 0 ]; then
            wake_mode="fast"
            need_legacy=0
        else
            echo "WARN: phxwake_fast returned 0 but debug.phx_suspended=${susp_val:-?}; falling back to legacy full.sh"
            skip_legacy_probe=1
        fi
    else
        echo "WARN: phxwake_fast failed (rc=${fast_rc}); falling back to legacy full.sh"
        if [ "${fast_rc}" -ne 12 ] && [ "${fast_rc}" -ne 1 ]; then
            skip_legacy_probe=1
        fi
    fi
fi

if [ "${need_legacy}" -eq 1 ]; then
    if [ "${skip_legacy_probe}" -eq 0 ]; then
        ioreg -rc NMXAccel -d0 | grep -q NMXAccel || { echo "no accelerator: nothing to do"; exit 0; }
        grbm_pre=$("${PHXCTL_BIN}" regs 0x2004 2>/dev/null | awk '{print $2}')
        if [ "${grbm_pre}" != "0x00000000" ]; then
            echo "GPU still up (GRBM_STATUS ${grbm_pre:-unreadable}): nothing to do"
            exit 0
        fi
    fi

    mkdir -p "${GPU_HOME}/logs"
    FULL_LOG="${GPU_HOME}/logs/full-wake.log"
    BRINGUP_LOG="${GPU_HOME}/logs/bringup-wake.log"

    BRINGUP_FORCE=1 MESBOOT_FORCE=1 MC=1 CS=1 ADOPT=1 GFX=1 AG=1 bash "${GPU_HOME}/full.sh" kiqsched > "${FULL_LOG}" 2>&1
    full_rc=$?
    [ -f "${GPU_HOME}/bringup.log" ] && cp "${GPU_HOME}/bringup.log" "${BRINGUP_LOG}" 2>/dev/null || true
    killall shutdown 2>/dev/null || true
    grep -E "^compute:|^gfx:|adopt|STOP:|failed|ERROR" "${FULL_LOG}" || tail -n 12 "${FULL_LOG}"

    grbm_post=$("${PHXCTL_BIN}" regs 0x2004 2>/dev/null | awk '{print $2}')
    susp_val=$(sysctl -n debug.phx_suspended 2>/dev/null)
    if [ -z "${grbm_post}" ] || [ "${grbm_post}" = "0x00000000" ] || [ "${grbm_post}" = "0xffffffff" ] || [ $(( ${susp_val:-1} & 1 )) -ne 0 ]; then
        echo "ERROR: GPU wake bring-up failed (full_rc=${full_rc} GRBM_STATUS=${grbm_post:-unreadable} suspended=${susp_val:-?})"
        sysctl -w debug.phx_vcn_resume_abort=1 >/dev/null 2>&1 || true
        dump_wtrace fail
        exit 1
    fi
    if [ "${skip_legacy_probe}" -eq 1 ]; then
        wake_mode="fallback"
    fi
fi

sysctl -w debug.phxbos_flush=0 >/dev/null 2>&1 || true
if [ -x "${GPU_HOME}/phxctl/phxhdmi" ] && { [ -e "${GPU_HOME}/phxhdmi-on" ] || [ "${PHX_ENABLE_HDMI:-0}" = "1" ]; } && [ ! -e "${GPU_HOME}/phxhdmi-off" ] && ! sysctl -n kern.bootargs 2>/dev/null | grep -qw -- '-strixnoext'; then
    "${GPU_HOME}/phxctl/phxhdmi" pause >/dev/null 2>&1 || true
fi
sysctl -w debug.phxfb_wake=1 >/dev/null 2>&1 || true
sysctl -w debug.nvaccelfb=9 >/dev/null 2>&1 || true
sysctl -w debug.strix_wake_refresh=1 >/dev/null 2>&1 || true
echo "display released at $(date '+%F %T') (mode=${wake_mode}, +$(( $(date +%s) - wake_start ))s)"

if [ -e "${GPU_HOME}/phxboot-vcn" ] && [ -f "${GPU_HOME}/fw/vcn_4_0_5.bin" ]; then
    vcn_fw="${GPU_HOME}/fw/vcn_4_0_5.bin"
    vcn_log="${GPU_HOME}/logs/vcn-wake.txt"
    mkdir -p "${GPU_HOME}/logs"
    [ -e "${VCNFW_MARK}" ] && mv -f "${VCNFW_MARK}" "${VCNFW_OLD}" 2>/dev/null || true
    {
        if ioreg -rc PhxBringup -d1 | grep -q '"phx-vcn" = 1'; then
            "${MESBOOT_BIN}" vcn release || true
        fi
        "${MESBOOT_BIN}" vcn up "${vcn_fw}" && "${MESBOOT_BIN}" vcn ringtest 3 && "${MESBOOT_BIN}" vcn adopt "${vcn_fw}"
    } > "${vcn_log}" 2>&1
    vcn_rc=$?
    if [ "${vcn_rc}" = 0 ] && ioreg -rc PhxBringup -d1 | grep -q '"phx-vcn" = 1'; then
        echo "VCN 4.0.5 re-adopted after wake"
        if [ -x "${PHXWAKE_SETTLE_BIN:-${GPU_HOME}/vcn_settle}" ]; then
            (
                wake_self_pid=""
                wake_sleep_pid=""
                wake_cmd_pid=""
                wake_pm_pid=""
                wake_bin="${PHXWAKE_SETTLE_BIN:-${GPU_HOME}/vcn_settle}"
                wake_raw_file="${GPU_HOME}/vcn_settle.raw"
                wake_pm_file="${GPU_HOME}/vcn_settle.pm"
                wake_pm_cmd="${PHXWAKE_SETTLE_PM_CMD:-}"
                wake_python="${PHXWAKE_SETTLE_PYTHON:-/usr/bin/python3}"
                wake_sysctl="${PHXWAKE_SETTLE_SYSCTL:-/usr/sbin/sysctl}"
                wake_delay="${PHXWAKE_SETTLE_DELAY:-18}"
                wake_pm_wait="${PHXWAKE_SETTLE_PM_WAIT:-8}"
                wake_retry_wait="${PHXWAKE_SETTLE_RETRY_WAIT:-2}"
                wake_sec=0
                wake_pm_sec=0
                wake_retry_sec=0
                attempt_idx=1
                settle_rc=0
                settle_line=""
                settle_first=""
                pm_rc=0
                pm_status=""
                pm_vclk=""
                pm_dpm7=""
                pm_extra=""
                pm_eval=2
                wake_pm_py='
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
                wake_kill_child() {
                    local child_pid="$1"
                    local child_ppid=""
                    [ -n "${child_pid}" ] || return 0
                    kill -0 "${child_pid}" 2>/dev/null || return 0
                    if [ -n "${wake_self_pid}" ]; then
                        child_ppid=$(ps -o ppid= -p "${child_pid}" 2>/dev/null | tr -d '[:space:]')
                        [ "${child_ppid}" = "${wake_self_pid}" ] || return 0
                    fi
                    kill "${child_pid}" 2>/dev/null || true
                }
                trap 'wake_kill_child "${wake_sleep_pid}"
                      wake_kill_child "${wake_cmd_pid}"
                      wake_kill_child "${wake_pm_pid}"
                      exit 0' TERM INT
                sh -c 'renice 0 "$PPID" >/dev/null 2>&1 || true'
                wake_self_pid=$(sh -c 'ps -o ppid= -p "$PPID"' | tr -d '[:space:]')
                while [ "${wake_sec}" -lt "${wake_delay}" ]; do
                    sleep 1 & wake_sleep_pid=$!
                    wait "${wake_sleep_pid}" || exit 0
                    wake_sleep_pid=""
                    wake_sec=$((wake_sec + 1))
                done
                for attempt_idx in 1 2; do
                    if [ ! -x "${wake_bin}" ] || ! ioreg -rc PhxBringup -d1 | grep -q '"phx-vcn" = 1'; then
                        break
                    fi
                    "${wake_bin}" > "${wake_raw_file}" 2>&1 &
                    wake_cmd_pid=$!
                    settle_rc=0
                    wait "${wake_cmd_pid}" || settle_rc=$?
                    wake_cmd_pid=""
                    settle_line=$(grep '^vcn_settle:' "${wake_raw_file}" 2>/dev/null | tail -n 1 || true)
                    if [ -z "${settle_line}" ]; then
                        settle_first=$(head -n 1 "${wake_raw_file}" 2>/dev/null || true)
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
                    wake_pm_sec=0
                    while [ "${wake_pm_sec}" -lt "${wake_pm_wait}" ]; do
                        sleep 1 & wake_sleep_pid=$!
                        wait "${wake_sleep_pid}" || exit 0
                        wake_sleep_pid=""
                        wake_pm_sec=$((wake_pm_sec + 1))
                    done
                    pm_rc=0
                    if [ -n "${wake_pm_cmd}" ]; then
                        "${wake_pm_cmd}" "${attempt_idx}" > "${wake_pm_file}" 2>/dev/null &
                    else
                        "${wake_python}" -I -S -c "${wake_pm_py}" "${wake_sysctl}" > "${wake_pm_file}" 2>/dev/null &
                    fi
                    wake_pm_pid=$!
                    wait "${wake_pm_pid}" || pm_rc=$?
                    wake_pm_pid=""
                    pm_status=""
                    pm_vclk=""
                    pm_dpm7=""
                    pm_extra=""
                    if [ "${pm_rc}" -eq 0 ] && [ -f "${wake_pm_file}" ]; then
                        read -r pm_status pm_vclk pm_dpm7 pm_extra < "${wake_pm_file}" 2>/dev/null || true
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
                        wake_retry_sec=0
                        while [ "${wake_retry_sec}" -lt "${wake_retry_wait}" ]; do
                            sleep 1 & wake_sleep_pid=$!
                            wait "${wake_sleep_pid}" || exit 0
                            wake_sleep_pid=""
                            wake_retry_sec=$((wake_retry_sec + 1))
                        done
                    else
                        printf '%s %s attempt=%s vclk=%s dpm7=%s\n' "$(date '+%F %T')" "${settle_line}" "${attempt_idx}" "${pm_vclk}" "${pm_dpm7}" > "${GPU_HOME}/vcn_settle.log"
                        break
                    fi
                done
            ) </dev/null >/dev/null 2>&1 &
        fi
    else
        echo "VCN 4.0.5 wake re-bringup failed (rc=${vcn_rc}, see ${vcn_log})"
        "${MESBOOT_BIN}" vcn down >> "${vcn_log}" 2>&1 || true
        sysctl -w debug.phx_vcn_resume_abort=1 >/dev/null 2>&1 || true
    fi
else
    sysctl -w debug.phx_vcn_resume_abort=1 >/dev/null 2>&1 || true
fi

if [ -x "${GPU_HOME}/phxgcg/phxgcg.sh" ] && [ ! -e "${GPU_HOME}/phxgcg-off" ]; then
    ( sleep "${PHXWAKE_GCG_DELAY:-2}"; /bin/zsh "${GPU_HOME}/phxgcg/phxgcg.sh" >/dev/null 2>&1 ) &
    echo "phxgcg scheduled in background"
fi

if [ -x "${GPU_HOME}/phxctl/phxhdmi" ] && { [ -e "${GPU_HOME}/phxhdmi-on" ] || [ "${PHX_ENABLE_HDMI:-0}" = "1" ]; } && [ ! -e "${GPU_HOME}/phxhdmi-off" ] && ! sysctl -n kern.bootargs 2>/dev/null | grep -qw -- '-strixnoext'; then
    mkdir -p "${GPU_HOME}/logs"
    (
        renice -n -10 $$ >/dev/null 2>&1 || true
        "${GPU_HOME}/phxctl/phxhdmi" wake > "${GPU_HOME}/logs/phxhdmi-wake.txt" 2>&1 &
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
            "${GPU_HOME}/phxctl/phxhdmi" off >> "${GPU_HOME}/logs/phxhdmi-wake.txt" 2>&1 &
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
        else
            wait "${hdmi_pid}" 2>/dev/null || true
        fi
        sysctl -w debug.strix_ext_refresh=1 >/dev/null 2>&1 || true
        sysctl -w debug.nvaccelfb=9 >/dev/null 2>&1 || true
    ) </dev/null >/dev/null 2>&1 &
    echo "phxhdmi wake scheduled in background"
fi

phxwake_cppc_kick() {
    local sysctl_bin="${PHXWAKE_CPPC_SYSCTL:-/usr/sbin/sysctl}"
    local kick_delay="${PHXWAKE_CPPC_DELAY:-4}"
    local kick_sleep="${PHXWAKE_CPPC_KICK_SLEEP:-0.25}"
    local kick_epp="${PHXWAKE_CPPC_KICK_EPP:-64}"
    local cppc_off="${PHXWAKE_CPPC_OFF:-${GPU_HOME}/phxcppc-off}"
    local cppc_log="${PHXWAKE_CPPC_LOG:-${GPU_HOME}/phxcppc.log}"
    local cppc_enabled=""
    local orig_epp=""
    if [ -e "${cppc_off}" ]; then
        return 0
    fi
    if [ "${kick_delay}" != "0" ]; then
        sleep "${kick_delay}"
    fi
    cppc_enabled=$("${sysctl_bin}" -n debug.phxcppc_enable 2>/dev/null || true)
    if [ "${cppc_enabled}" != "1" ]; then
        return 0
    fi
    orig_epp=$("${sysctl_bin}" -n debug.phxcppc_epp 2>/dev/null || true)
    if [ "${orig_epp}" != "-1" ] && [ "${orig_epp}" != "0" ]; then
        return 0
    fi
    if "${sysctl_bin}" -w "debug.phxcppc_epp=${kick_epp}" >/dev/null 2>&1; then
        sleep "${kick_sleep}"
        "${sysctl_bin}" -w "debug.phxcppc_epp=${orig_epp}" >/dev/null 2>&1 || true
        printf '%s phxwake: PHXCPPC_STATUS=EPP_KICK kick_epp=%s target_epp=%s delay=%ss sleep=%ss\n' \
            "$(date '+%F %T')" "${kick_epp}" "${orig_epp}" "${kick_delay}" "${kick_sleep}" >> "${cppc_log}" 2>/dev/null || true
    fi
}

if [ ! -e "${PHXWAKE_CPPC_OFF:-${GPU_HOME}/phxcppc-off}" ]; then
    (
        sh -c 'renice 0 "$PPID" >/dev/null 2>&1 || true'
        phxwake_cppc_kick
    ) </dev/null >/dev/null 2>&1 &
    echo "phxcppc kick scheduled in background"
fi

dump_wtrace post
echo "done in $(( $(date +%s) - wake_start )) s (mode=${wake_mode}): GRBM_STATUS $("${PHXCTL_BIN}" regs 0x2004 2>/dev/null | awk '{print $2}'), frames $(sysctl -n debug.nvaccel_iop_ok 2>/dev/null), suspended $(sysctl -n debug.phx_suspended 2>/dev/null), scanout $(sysctl -n debug.phxscanout_state 2>/dev/null)"
