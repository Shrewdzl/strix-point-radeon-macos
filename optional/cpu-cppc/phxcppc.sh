#!/bin/zsh
emulate -L zsh
GPU_HOME="${STRIXARC_HOME:-/Users/Shared/gpu}"
SYSCTL_BIN="${PHXCPPC_SYSCTL:-/usr/sbin/sysctl}"
OFF_FLAG="${PHXCPPC_OFF:-${GPU_HOME}/phxcppc-off}"
LOG_FILE="${PHXCPPC_LOG:-${GPU_HOME}/phxcppc.log}"
DELAY_SEC="${PHXCPPC_DELAY:-90}"
PBLOG_FILE="${PHXCPPC_PBLOG:-/var/log/phxboot.log}"
PBWAIT_SEC="${PHXCPPC_PBWAIT:-300}"
SPIN_SEC="${PHXCPPC_SPIN_SEC:-3}"
SAMPLE_SEC="${PHXCPPC_SAMPLE_SEC:-2}"
RETRY_SLEEP="${PHXCPPC_RETRY_SLEEP:-5}"
FNX_EPP="${PHXCPPC_FNX_EPP:-0}"
STATIC_EPP="${PHXCPPC_EPP:-128}"
KICK_EPP="${PHXCPPC_KICK_EPP:-64}"
KICK_SLEEP="${PHXCPPC_KICK_SLEEP:-0.25}"
MIN_RATIO_PCT="${PHXCPPC_MIN_RATIO_PCT:-45}"

log_msg() {
    print -r -- "$(/bin/date '+%F %T') $*" >> "${LOG_FILE}"
}

check_off_flag() {
    if [[ -e "${OFF_FLAG}" ]]; then
        log_msg "PHXCPPC_STATUS=SKIPPED reason=off_flag"
        exit 0
    fi
}

evaluate_table() {
    /usr/bin/awk -v min_ratio_pct="${MIN_RATIO_PCT}" '
    /^c[0-9]+ /{
      total_cnt++
      delete kv_map
      for (field_idx = 2; field_idx <= NF; field_idx++) {
        split($field_idx, kv_pair, "=")
        kv_map[kv_pair[1]] = kv_pair[2]
      }
      if (kv_map["en"] ~ /^0x[0-9a-fA-F]*[13579bdfBDF]$/) en_cnt++
      if (kv_map["want"] != "0x00000000" && tolower(kv_map["req"]) == tolower(kv_map["want"])) ok_cnt++
      c0_str = kv_map["c0"]; sub(/%/, "", c0_str)
      hi_val = kv_map["hi"] + 0
      nom_val = (kv_map["nom"] + 0 > 0) ? (kv_map["nom"] + 0) : hi_val
      if (total_cnt == 1 || hi_val < min_hi) min_hi = hi_val
      if (total_cnt == 1 || hi_val > max_hi) max_hi = hi_val
      if (c0_str + 0 >= 50) {
        busy_cnt++
        freq_all[busy_cnt] = kv_map["mhz"] + 0
        busy_hi[busy_cnt] = hi_val
        busy_nom[busy_cnt] = nom_val
      }
    }
    END {
      hi_cut = (min_hi + max_hi) / 2.0
      perf_cnt = 0
      for (idx = 1; idx <= busy_cnt; idx++) {
        if (max_hi == min_hi || busy_hi[idx] >= hi_cut) {
          perf_cnt++
          freq_perf[perf_cnt] = freq_all[idx]
        }
      }
      for (idx = 1; idx <= busy_cnt; idx++) {
        for (jdx = idx + 1; jdx <= busy_cnt; jdx++) {
          if (freq_all[jdx] < freq_all[idx]) {
            swap_val = freq_all[idx]; freq_all[idx] = freq_all[jdx]; freq_all[jdx] = swap_val
          }
        }
      }
      for (idx = 1; idx <= perf_cnt; idx++) {
        for (jdx = idx + 1; jdx <= perf_cnt; jdx++) {
          if (freq_perf[jdx] < freq_perf[idx]) {
            swap_val = freq_perf[idx]; freq_perf[idx] = freq_perf[jdx]; freq_perf[jdx] = swap_val
          }
        }
      }
      med_all = busy_cnt ? freq_all[int((busy_cnt + 1) / 2)] : 0
      med_perf = perf_cnt ? freq_perf[int((perf_cnt + 1) / 2)] : 0
      ratio_pct = 0
      if (max_hi > 0 && med_perf > 0) {
        ratio_pct = int((med_perf * 100) / (max_hi * 10 + 1))
      }
      if (med_perf >= 1000 && med_all >= 900) {
        if (med_perf >= med_all && (med_all * 100 >= med_perf * min_ratio_pct)) {
          ratio_ok = 1
        } else {
          ratio_ok = 0
        }
      } else {
        ratio_ok = 0
      }
      printf "%d %d %d %d %d %d %d\n", en_cnt + 0, ok_cnt + 0, total_cnt + 0, busy_cnt + 0, med_perf + 0, med_all + 0, ratio_ok + 0
    }'
}

spin_and_sample() {
    local cpu_cnt
    cpu_cnt="$("${SYSCTL_BIN}" -n hw.activecpu 2>/dev/null)"
    (( cpu_cnt > 0 )) || cpu_cnt=4
    local end_sec=$(( SECONDS + SPIN_SEC ))
    local worker_idx
    local -a worker_pids=()
    for (( worker_idx = 1; worker_idx <= cpu_cnt; worker_idx++ )); do
        {
            local accum=0 step_idx=0
            while (( SECONDS < end_sec )); do
                for (( step_idx = 0; step_idx < 2000; step_idx++ )); do
                    (( accum = (accum + step_idx) & 65535 ))
                done
            done
        } &
        worker_pids+=$!
    done
    sleep "${SAMPLE_SEC}"
    "${SYSCTL_BIN}" -n debug.phxcppc > "${TAB_FILE}" 2>/dev/null
    wait "${worker_pids[@]}"
    evaluate_table < "${TAB_FILE}"
}

run_attempt() {
    read -r en_cnt ok_cnt total_cnt busy_cnt med_perf med_all ratio_ok <<< "$(spin_and_sample)"
    local ref_hz ref_mhz perf_floor
    ref_hz="$("${SYSCTL_BIN}" -n hw.cpufrequency 2>/dev/null || echo 0)"
    ref_mhz=$(( ref_hz / 1000000 ))
    if (( ref_mhz >= 1200 )); then
        perf_floor=$(( ref_mhz * MIN_RATIO_PCT / 100 ))
        (( perf_floor < 1000 )) && perf_floor=1000
    else
        perf_floor=1000
    fi
    (( total_cnt > 0 && en_cnt == total_cnt && ok_cnt == total_cnt && busy_cnt * 2 >= total_cnt && ratio_ok == 1 && med_perf >= perf_floor ))
}

phxboot_done() {
    local hdr_line hdr_epoch
    hdr_line="$(grep -n '^== [0-9-]* [0-9:]* phxboot' "${PBLOG_FILE}" 2>/dev/null | tail -1)"
    [[ -n "${hdr_line}" ]] || return 1
    hdr_epoch="$(/bin/date -j -f '%Y-%m-%d %H:%M:%S' "${${hdr_line#*:== }% phxboot*}" +%s 2>/dev/null)" || return 1
    (( hdr_epoch >= boot_epoch - 30 )) || return 1
    tail -n +"${hdr_line%%:*}" "${PBLOG_FILE}" | grep -q '^done '
}

log_msg "PHXCPPC_STATUS=START pid=$$"
check_off_flag
boot_epoch="$("${SYSCTL_BIN}" -n kern.boottime | sed -n 's/^{ sec = \([0-9]*\),.*/\1/p')"
now_epoch="$(/bin/date +%s)"
(( boot_epoch > 1000000000 )) || boot_epoch="${now_epoch}"
(( boot_epoch + DELAY_SEC > now_epoch )) && sleep $(( boot_epoch + DELAY_SEC - now_epoch ))

until phxboot_done; do
    (( $(/bin/date +%s) >= boot_epoch + PBWAIT_SEC )) && { log_msg "PHXCPPC_STATUS=WAIT_TIMEOUT continuing"; break; }
    sleep 2
done
phxboot_done && log_msg "PHXCPPC_STATUS=PHXBOOT_READY elapsed=$(( $(/bin/date +%s) - boot_epoch ))s"
check_off_flag

build_num=""
for try_idx in {1..${PHXCPPC_TRIES:-60}}; do
    build_num="$("${SYSCTL_BIN}" -n debug.phxcppc 2>/dev/null | head -1 | sed -n 's/^cppc: build=\([0-9]*\).*/\1/p')"
    [[ -n "${build_num}" ]] && break
    sleep 2
done
[[ -n "${build_num}" ]] || { log_msg "PHXCPPC_STATUS=SKIPPED reason=no_cppc_sysctl"; exit 0; }

target_epp="${STATIC_EPP}"
if [[ "${FNX_EPP}" == "1" ]] && (( build_num >= 65 )); then
    target_epp="-1"
fi
"${SYSCTL_BIN}" -w debug.phxcppc_mhz=-1 >/dev/null || { log_msg "PHXCPPC_STATUS=ERROR reason=mhz_write_failed"; exit 1; }
if [[ "${target_epp}" == "-1" || "${target_epp}" == "0" ]]; then
    "${SYSCTL_BIN}" -w debug.phxcppc_epp="${KICK_EPP}" >/dev/null || { log_msg "PHXCPPC_STATUS=ERROR reason=kick_epp_write_failed"; exit 1; }
    "${SYSCTL_BIN}" -w debug.phxcppc_enable=1 >/dev/null || { log_msg "PHXCPPC_STATUS=ERROR reason=enable_failed"; exit 1; }
    sleep "${KICK_SLEEP}"
    "${SYSCTL_BIN}" -w debug.phxcppc_epp="${target_epp}" >/dev/null || { log_msg "PHXCPPC_STATUS=ERROR reason=target_epp_restore_failed"; exit 1; }
    log_msg "PHXCPPC_STATUS=EPP_KICK kick_epp=${KICK_EPP} target_epp=${target_epp} sleep=${KICK_SLEEP}s"
else
    "${SYSCTL_BIN}" -w debug.phxcppc_epp="${target_epp}" >/dev/null || { log_msg "PHXCPPC_STATUS=ERROR reason=epp_write_failed"; exit 1; }
    "${SYSCTL_BIN}" -w debug.phxcppc_enable=1 >/dev/null || { log_msg "PHXCPPC_STATUS=ERROR reason=enable_failed"; exit 1; }
fi

TAB_FILE="${LOG_FILE:h}/.phxcppc_tab.$$"
format_summary() {
    print -r -- "en=${en_cnt}/${total_cnt} req=${ok_cnt}/${total_cnt} busy=${busy_cnt} perf_med=${med_perf}MHz all_med=${med_all}MHz"
}
format_cores() {
    /usr/bin/awk '/^c[0-9]+ /{ for (field_idx = 2; field_idx <= NF; field_idx++) { split($field_idx, kv_pair, "="); kv_map[kv_pair[1]] = kv_pair[2] } printf " %s=%s/%s/%s", $1, kv_map["mhz"], kv_map["c0"], kv_map["req"] }' "${TAB_FILE}"
}

sleep "${SAMPLE_SEC}"
for round_idx in 1 2 3; do
    if run_attempt; then
        log_msg "PHXCPPC_STATUS=ENABLED round=${round_idx} epp=${target_epp} $(format_summary) $(head -1 "${TAB_FILE}" | cut -d'|' -f1)"
        mv -f "${TAB_FILE}" "${LOG_FILE:h}/.phxcppc_tab.last" 2>/dev/null
        exit 0
    fi
    log_msg "PHXCPPC_STATUS=RETRY round=${round_idx} $(format_summary) cores:$(format_cores)"
    (( round_idx < 3 )) && sleep "${RETRY_SLEEP}"
done

log_msg "PHXCPPC_STATUS=FALLBACK reason=selftest_failed $(head -1 "${TAB_FILE}" | cut -d'|' -f1)"
"${SYSCTL_BIN}" -w debug.phxcppc_mhz=0 >/dev/null
sleep "${SAMPLE_SEC}"
run_attempt || true
log_msg "PHXCPPC_STATUS=FALLBACK_DONE $(format_summary)"
mv -f "${TAB_FILE}" "${LOG_FILE:h}/.phxcppc_tab.last" 2>/dev/null
exit 1
