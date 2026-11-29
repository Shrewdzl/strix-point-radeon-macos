#!/bin/zsh
emulate -L zsh
GPU_HOME="${STRIXARC_HOME:-${PHXGCG_DIR:-/Users/Shared/gpu}}"
SYSCTL_BIN="${PHXGCG_SYSCTL:-/usr/sbin/sysctl}"
PHXCTL_BIN="${PHXGCG_PHXCTL:-${GPU_HOME}/phxctl/phxctl}"
REGDUMP_BIN="${PHXGCG_RD:-${GPU_HOME}/phxgcg/regdump96}"
IOREG_BIN="${PHXGCG_IOREG:-/usr/sbin/ioreg}"
OFF_FLAG="${GPU_HOME}/phxgcg-off"
LOG_FILE="${GPU_HOME}/phxgcg.log"
LIST_FILE="${GPU_HOME}/phxgcg/.lst.$$"
PBLOG_FILE="${PHXGCG_PBLOG:-/var/log/phxboot.log}"
PBWAIT_SEC="${PHXGCG_PBWAIT:-300}"

log_msg() {
    print -r -- "$(/bin/date '+%F %T') $*" >> "${LOG_FILE}"
}

quit_clean() {
    if [[ -e "${LIST_FILE}" ]]; then
        mv -f "${LIST_FILE}" "${TMPDIR:-/tmp}/.phxgcg_lst_done.$$" 2>/dev/null || true
    fi
    exit "${1:-0}"
}

REG_SAFE=0xA980
REG_OVR=0xEC48
REG_CG=0xEC49
REG_CG3D=0xECC5
REG_POLL=0x21C2
REG_INT=0x3049
REG_INT0=0x306A
REG_SDMA=0x12BC
REG_GRBM=0x2004
REG_ORDER_ON=(${REG_OVR} ${REG_CG} ${REG_CG3D} ${REG_POLL} ${REG_INT} ${REG_SDMA} ${REG_INT0})
REG_ORDER_OFF=(${REG_INT0} ${REG_INT} ${REG_SDMA} ${REG_CG3D} ${REG_CG} ${REG_POLL} ${REG_OVR})

typeset -A CLR_MASK SET_MASK SAVED_VAL TARGET_ON
CLR_MASK=(
    ${REG_OVR}  0x000007BE
    ${REG_CG}   0x0001FFFF
    ${REG_CG3D} 0x0001FFFF
    ${REG_POLL} 0x00FF0100
    ${REG_INT}  0x003C0000
    ${REG_SDMA} 0x00000002
    ${REG_INT0} 0x003C0000
)
SET_MASK=(
    ${REG_OVR}  0x00000040
    ${REG_CG}   0x0000363F
    ${REG_CG3D} 0x0000363F
    ${REG_POLL} 0x00900100
    ${REG_INT}  0x003C0000
    ${REG_SDMA} 0x00000002
    ${REG_INT0} 0x003C0000
)

fmt_hex() {
    printf '0x%08X' $(( $1 ))
}

read_reg() {
    print "R $1" > "${LIST_FILE}"
    "${REGDUMP_BIN}" "${LIST_FILE}" 2>/dev/null | /usr/bin/awk '{print $3}'
}

write_reg_checked() {
    local reg_addr="$1"
    local want_val="$2"
    local verify_mask="${CLR_MASK[${reg_addr}]}"
    local readback_val
    readback_val="$("${PHXCTL_BIN}" wreg "${reg_addr}" "$(fmt_hex "${want_val}")" 2>&1 | sed -n 's/.*kr 0x00000000  readback \(0x[0-9a-fA-F]*\).*/\1/p')"
    [[ -n "${readback_val}" ]] && (( (readback_val & verify_mask) == (want_val & verify_mask) ))
}

safe_req() {
    "${PHXCTL_BIN}" wreg "${REG_SAFE}" "$1" >/dev/null 2>&1
}

safe_enter() {
    safe_req 0x3
    local poll_idx safe_val
    for poll_idx in {1..200}; do
        safe_val="$(read_reg "${REG_SAFE}")"
        [[ -n "${safe_val}" ]] && (( (safe_val & 1) == 0 )) && return 0
    done
    return 1
}

regs_snapshot() {
    local reg_addr
    for reg_addr in "${REG_ORDER_ON[@]}"; do
        print -n "${reg_addr}=$(read_reg "${reg_addr}") "
    done
}

already_enabled() {
    local reg_addr cur_val cur_mask want_bits
    for reg_addr in "${REG_ORDER_ON[@]}"; do
        cur_val="$(read_reg "${reg_addr}")"
        [[ -n "${cur_val}" ]] || return 1
        cur_mask="${CLR_MASK[${reg_addr}]}"
        want_bits="${SET_MASK[${reg_addr}]}"
        (( (cur_val & cur_mask) == (want_bits & cur_mask) )) || return 1
    done
    return 0
}

capture_and_plan_rmw() {
    local reg_addr cur_val cur_mask set_bits
    for reg_addr in "${REG_ORDER_ON[@]}"; do
        cur_val="$(read_reg "${reg_addr}")"
        [[ -n "${cur_val}" ]] || return 1
        SAVED_VAL[${reg_addr}]="${cur_val}"
        cur_mask="${CLR_MASK[${reg_addr}]}"
        set_bits="${SET_MASK[${reg_addr}]}"
        TARGET_ON[${reg_addr}]="$(fmt_hex $(( (cur_val & ~cur_mask) | set_bits )))"
    done
    return 0
}

apply_on_rmw() {
    local reg_addr
    safe_enter || { safe_req 0x1; log_msg "PHXGCG_STATUS=ERROR reason=rlc_safe_enter_failed"; return 1; }
    for reg_addr in "${REG_ORDER_ON[@]}"; do
        if ! write_reg_checked "${reg_addr}" "${TARGET_ON[${reg_addr}]}"; then
            safe_req 0x1
            log_msg "PHXGCG_STATUS=ERROR reason=write_readback_mismatch reg=${reg_addr}"
            return 1
        fi
    done
    safe_req 0x1
    already_enabled || { log_msg "PHXGCG_STATUS=ERROR reason=verify_failed regs=$(regs_snapshot)"; return 1; }
    return 0
}

rollback_saved() {
    local reg_addr
    safe_enter || { safe_req 0x1; log_msg "PHXGCG_STATUS=ROLLBACK_FAIL reason=rlc_safe_enter_failed"; return 1; }
    for reg_addr in "${REG_ORDER_OFF[@]}"; do
        if ! write_reg_checked "${reg_addr}" "${SAVED_VAL[${reg_addr}]}"; then
            safe_req 0x1
            log_msg "PHXGCG_STATUS=ROLLBACK_FAIL reg=${reg_addr}"
            return 1
        fi
    done
    safe_req 0x1
    log_msg "PHXGCG_STATUS=ROLLED_BACK regs=$(regs_snapshot)"
    return 0
}

phxboot_done() {
    local hdr_line hdr_epoch
    hdr_line="$(grep -n '^== [0-9-]* [0-9:]* phxboot' "${PBLOG_FILE}" 2>/dev/null | tail -1)"
    [[ -n "${hdr_line}" ]] || return 1
    hdr_epoch="$(/bin/date -j -f '%Y-%m-%d %H:%M:%S' "${${hdr_line#*:== }% phxboot*}" +%s 2>/dev/null)" || return 1
    (( hdr_epoch >= boot_epoch - 30 )) || return 1
    tail -n +"${hdr_line%%:*}" "${PBLOG_FILE}" | grep -q '^done '
}

is_gc115_chip() {
    local chip_name="$1"
    local gc_ver="$2"
    [[ "${PHXGCG_FORCE:-0}" == "1" ]] && return 0
    case "${chip_name}" in
        strix-point|strix-halo|krackan|gc11.5*) return 0 ;;
    esac
    case "${gc_ver}" in
        11.5.*) return 0 ;;
    esac
    return 1
}

mkdir -p "${GPU_HOME}/phxgcg"
log_msg "PHXGCG_STATUS=START pid=$$"
[[ -e "${OFF_FLAG}" ]] && { log_msg "PHXGCG_STATUS=SKIPPED reason=off_flag"; quit_clean 0; }
boot_epoch="$("${SYSCTL_BIN}" -n kern.boottime | sed -n 's/^{ sec = \([0-9]*\),.*/\1/p')"
(( boot_epoch > 1000000000 )) || { log_msg "PHXGCG_STATUS=SKIPPED reason=boottime_unreadable"; quit_clean 0; }

until phxboot_done; do
    (( $(/bin/date +%s) >= boot_epoch + PBWAIT_SEC )) && { log_msg "PHXGCG_STATUS=SKIPPED reason=phxboot_timeout"; quit_clean 0; }
    sleep 2
done
log_msg "PHXGCG_STATUS=PHXBOOT_READY elapsed=$(( $(/bin/date +%s) - boot_epoch ))s"
[[ -e "${OFF_FLAG}" ]] && { log_msg "PHXGCG_STATUS=SKIPPED reason=off_flag"; quit_clean 0; }

chip_name="$("${IOREG_BIN}" -rc PhxBringup -d1 | sed -n 's/.*"phx-chip" = "\(.*\)".*/\1/p' | head -1)"
gc_ver="$("${IOREG_BIN}" -rc PhxBringup -d1 | sed -n 's/.*"phx-gc-ver" = "\(.*\)".*/\1/p' | head -1)"
if ! is_gc115_chip "${chip_name}" "${gc_ver}"; then
    log_msg "PHXGCG_STATUS=SKIPPED reason=unsupported_chip chip=${chip_name:-none} gc=${gc_ver:-none}"
    quit_clean 0
fi

[[ -x "${PHXCTL_BIN}" && -x "${REGDUMP_BIN}" ]] || { log_msg "PHXGCG_STATUS=ERROR reason=missing_tools"; quit_clean 1; }
safe_init="$(read_reg "${REG_SAFE}")"
[[ -n "${safe_init}" ]] || { log_msg "PHXGCG_STATUS=ERROR reason=regs_unreadable"; quit_clean 1; }
(( safe_init == 0 )) || { log_msg "PHXGCG_STATUS=SKIPPED reason=rlc_safe_nonzero val=${safe_init}"; quit_clean 1; }

if already_enabled; then
    log_msg "PHXGCG_STATUS=ENABLED mode=already_on regs=$(regs_snapshot)"
    quit_clean 0
fi

if ! capture_and_plan_rmw; then
    log_msg "PHXGCG_STATUS=ERROR reason=capture_failed"
    quit_clean 1
fi

if ! apply_on_rmw; then
    rollback_saved
    quit_clean 1
fi

busy_samples=0
for sample_idx in {1..10}; do
    grbm_val="$(read_reg "${REG_GRBM}")"
    [[ -n "${grbm_val}" ]] && (( grbm_val & 0x80000000 )) && (( busy_samples++ ))
    sleep 0.5
done
if (( busy_samples == 10 )); then
    log_msg "PHXGCG_STATUS=ERROR reason=gui_active_stuck grbm=$(read_reg "${REG_GRBM}")"
    rollback_saved
    quit_clean 1
fi

log_msg "PHXGCG_STATUS=ENABLED mode=rmw busy=${busy_samples}/10 regs=$(regs_snapshot)"
quit_clean 0
