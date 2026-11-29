#include "phxhdmi_common.h"

#include <stdio.h>
#include <string.h>

#define DCHUB_REFCLK_KHZ 24000u
#define FP_SCALE_ONE 0x0001F000u
#define MPC_OUT1_DISCONN 0x0000410Fu
#define MPC_OUT1_CONN_MPCC1 0x00000101u
#define HUBP1_CNTL_BLANKED 0x00001011u
#define HUBP1_CNTL_ACTIVE 0x00001010u
#define HUBP1_CNTL_CLEAR_UF 0x80001010u

static uint32_t infer_pclk_khz(const Otg1Timing *timing_ptr) {
    if (timing_ptr->width_px == 1920u && timing_ptr->height_px == 1080u) {
        return 148500u;
    }
    if (timing_ptr->width_px == 3840u && timing_ptr->height_px == 2160u) {
        return 594000u;
    }
    if (timing_ptr->width_px == 2560u && timing_ptr->height_px == 1440u) {
        if (timing_ptr->v_total >= 1500u) {
            return 497750u;
        }
        return 241500u;
    }
    uint64_t calc_khz = ((uint64_t)timing_ptr->h_total * (uint64_t)timing_ptr->v_total * 60ull) / 1000ull;
    if (calc_khz < 25000ull) {
        calc_khz = 148500ull;
    }
    return (uint32_t)calc_khz;
}

int phx_read_otg1_timing(const HwOps *ops_ptr, Otg1Timing *out_timing) {
    memset(out_timing, 0, sizeof(*out_timing));
    uint32_t otg_ctl = phx_safe_rd(ops_ptr, REG_OTG1_CONTROL);
    uint32_t otg_en = phx_safe_rd(ops_ptr, REG_OTG1_MASTER_EN);
    uint32_t h_tot_reg = phx_safe_rd(ops_ptr, REG_OTG1_H_TOTAL);
    uint32_t v_tot_reg = phx_safe_rd(ops_ptr, REG_OTG1_V_TOTAL);
    uint32_t h_blk_reg = phx_safe_rd(ops_ptr, REG_OTG1_H_BLANK_START_END);
    uint32_t v_blk_reg = phx_safe_rd(ops_ptr, REG_OTG1_V_BLANK_START_END);
    uint32_t vstart_reg = phx_safe_rd(ops_ptr, REG_OTG1_VSTARTUP_PARAM);
    if (otg_ctl == 0xFFFFFFFFu || h_tot_reg == 0xFFFFFFFFu || v_tot_reg == 0xFFFFFFFFu) {
        return -1;
    }
    out_timing->enabled = ((otg_ctl & 0x00010001u) == 0x00010001u) &&
                          ((otg_en == 0xFFFFFFFFu) || ((otg_en & 1u) != 0u));
    out_timing->h_total = (h_tot_reg & 0x7FFFu) + 1u;
    out_timing->v_total = (v_tot_reg & 0x7FFFu) + 1u;
    out_timing->h_blank_reg = h_blk_reg;
    out_timing->v_blank_reg = v_blk_reg;
    out_timing->h_blank_start = h_blk_reg & 0x7FFFu;
    out_timing->h_blank_end = (h_blk_reg >> 16) & 0x7FFFu;
    out_timing->v_blank_start = v_blk_reg & 0x7FFFu;
    out_timing->v_blank_end = (v_blk_reg >> 16) & 0x7FFFu;
    out_timing->vstartup = vstart_reg & 0x3FFFu;
    if (out_timing->h_blank_start > out_timing->h_blank_end) {
        out_timing->width_px = out_timing->h_blank_start - out_timing->h_blank_end;
    }
    if (out_timing->v_blank_start > out_timing->v_blank_end) {
        out_timing->height_px = out_timing->v_blank_start - out_timing->v_blank_end;
    }
    out_timing->pclk_khz = infer_pclk_khz(out_timing);
    return 0;
}

int phx_read_fb_mc_layout(const HwOps *ops_ptr, uint64_t *out_mc_base, uint64_t *out_fb_size) {
    uint32_t loc_base = phx_safe_rd(ops_ptr, REG_DCN_VM_FB_LOCATION_BASE);
    uint32_t loc_top = phx_safe_rd(ops_ptr, REG_DCN_VM_FB_LOCATION_TOP);
    if (loc_base == 0xFFFFFFFFu || loc_top == 0xFFFFFFFFu) {
        return -1;
    }
    uint32_t base_units = loc_base & 0x00FFFFFFu;
    uint32_t top_units = loc_top & 0x00FFFFFFu;
    if (base_units == 0u || top_units < base_units) {
        return -2;
    }
    *out_mc_base = ((uint64_t)base_units) << 24;
    *out_fb_size = (((uint64_t)(top_units - base_units)) + 1ull) << 24;
    return 0;
}

static int program_hubp1_dlg(const HwOps *ops_ptr, const Otg1Timing *timing_ptr, uint32_t pclk_khz) {
    uint64_t ref_khz = (uint64_t)DCHUB_REFCLK_KHZ;
    uint64_t pix_khz = (uint64_t)((pclk_khz > 0u) ? pclk_khz : timing_ptr->pclk_khz);
    uint32_t ref_to_pix = (uint32_t)((ref_khz << 19) / pix_khz);
    if (ref_to_pix == 0u) {
        ref_to_pix = 1u;
    }
    uint32_t refcyc_per_htotal = (uint32_t)(((uint64_t)timing_ptr->h_total * ref_khz * 256ull) / pix_khz);
    uint32_t refcyc_h_blank_end = (uint32_t)(((uint64_t)timing_ptr->h_blank_end * ref_khz) / pix_khz);
    if (refcyc_h_blank_end == 0u) {
        refcyc_h_blank_end = 1u;
    }
    uint32_t blank_off_0 = ((timing_ptr->v_blank_end & 0x7FFFu) << 16) | (refcyc_h_blank_end & 0x1FFFu);
    uint32_t next_start_lines = timing_ptr->v_blank_start > 4u
                                    ? (timing_ptr->v_blank_start - 4u)
                                    : timing_ptr->height_px;
    uint32_t blank_off_1 = (next_start_lines << 2) & 0x3FFFFu;

    uint32_t prefetch_lines = 10u;
    if (timing_ptr->vstartup > 6u && timing_ptr->vstartup < 14u) {
        prefetch_lines = timing_ptr->vstartup - 4u;
    }
    uint32_t dst_y_prefetch = (prefetch_lines << 2) & 0xFFu;
    uint32_t prefetch_reg = (dst_y_prefetch << 24) | 0x00080000u;

    if (phx_safe_wr(ops_ptr, REG_HUBPREQ1_EXPANSION_MODE, 0x00000055u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_TTU_QOS_WM, 0x06920000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_GLOBAL_TTU_CNTL, 0xE0000A64u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_SURF0_TTU_CNTL0, 0x08000115u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_SURF0_TTU_CNTL1, 0x00000089u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_BLANK_OFFSET_0, blank_off_0) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_BLANK_OFFSET_1, blank_off_1) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_DST_DIMENSIONS, refcyc_per_htotal & 0x1FFFFFu) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_DST_AFTER_SCALER, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_PREFETCH_SETTINGS, prefetch_reg) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_PREFETCH_SETTINGS_C, 0x00080000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_VBLANK_PARAM_0, 0x00000301u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_VBLANK_PARAM_1, 0x000001A4u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_VBLANK_PARAM_2, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_VBLANK_PARAM_3, 0x000001A4u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_VBLANK_PARAM_4, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_FLIP_PARAM_0, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_FLIP_PARAM_1, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_FLIP_PARAM_2, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_NOM_PARAM_0, 0x00000200u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_NOM_PARAM_1, 0x0000D249u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_NOM_PARAM_4, 0x00000020u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_NOM_PARAM_5, 0x00000D24u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_PER_LINE_DELIV_PRE, 0x00000030u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_PER_LINE_DELIV, 0x00000061u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_CURSOR_SETTINGS, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_REF_FREQ_TO_PIX, ref_to_pix & 0x1FFFFFu) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_DST_Y_DELTA_LIMIT, 0x00003FFFu) != 0) {
        return -1;
    }
    return 0;
}

int phx_hubp1_enable(const HwOps *ops_ptr, const HdmiMode *mode_ptr, uint32_t surf_bar_off,
                     uint32_t *out_pitch_px) {
    Otg1Timing timing_info;
    if (phx_read_otg1_timing(ops_ptr, &timing_info) != 0 || !timing_info.enabled) {
        fprintf(stderr, "ERROR: OTG1 inactive before HUBP1 attach\n");
        return 2;
    }
    if (timing_info.width_px < 640u || timing_info.width_px > 4096u ||
        timing_info.height_px < 480u || timing_info.height_px > 2160u) {
        fprintf(stderr, "ERROR: unsupported OTG1 geometry %ux%u\n",
                timing_info.width_px, timing_info.height_px);
        return 3;
    }

    uint32_t pitch_px = (timing_info.width_px + 63u) & ~63u;
    uint64_t pitch_bytes = (uint64_t)pitch_px * 4ull;
    uint64_t frame_bytes = pitch_bytes * (uint64_t)timing_info.height_px;
    if ((pitch_bytes & 255ull) != 0ull || frame_bytes > (uint64_t)VRAM_HDMI_SLOT_BYTES) {
        return 4;
    }

    uint64_t fb_mc_base = 0ull;
    uint64_t fb_size = 0ull;
    if (phx_read_fb_mc_layout(ops_ptr, &fb_mc_base, &fb_size) != 0 || fb_size < 0x10000000ull) {
        fprintf(stderr, "ERROR: invalid DCN_VM_FB_LOCATION_BASE/TOP\n");
        return 5;
    }
    uint32_t target_off = surf_bar_off;
    if ((target_off != VRAM_HDMI_STATIC_OFF && target_off != VRAM_HDMI_TRIPLE0_OFF) ||
        ((uint64_t)target_off + frame_bytes > fb_size)) {
        target_off = VRAM_HDMI_STATIC_OFF;
    }
    uint64_t surf_mc_addr = fb_mc_base + (uint64_t)target_off;
    uint32_t vm_ap_lo = (uint32_t)(fb_mc_base >> 18);
    uint32_t vm_ap_hi = (uint32_t)(((fb_mc_base + fb_size) >> 18) - 1ull);

    uint32_t compbuf_val = phx_safe_rd(ops_ptr, REG_DCHUBBUB_COMPBUF_CTRL);
    uint32_t det0_val = phx_safe_rd(ops_ptr, REG_DCHUBBUB_DET0_CTRL);
    uint32_t compbuf_segs = (compbuf_val >> 8) & 0x1Fu;
    uint32_t det0_segs = (det0_val >> 8) & 0x1Fu;
    if ((compbuf_val >> 31) != 0u || (compbuf_segs + det0_segs + DET1_TARGET_SEGS) > CRB_TOTAL_SEGS) {
        fprintf(stderr, "ERROR: CRB budget failed compbuf=%u det0=%u\n", compbuf_segs, det0_segs);
        return 7;
    }

    uint32_t hubp0_addr_cfg = phx_safe_rd(ops_ptr, REG_HUBP0_DCSURF_ADDR_CONFIG);
    uint32_t hubp0_req_cfg = phx_safe_rd(ops_ptr, REG_HUBP0_DCHUBP_REQ_SIZE_CONFIG);
    if (hubp0_req_cfg == 0u || hubp0_req_cfg == 0xFFFFFFFFu || (hubp0_req_cfg & 7u) != 0u) {
        hubp0_req_cfg = 0x055D0300u;
    }
    if (hubp0_addr_cfg == 0xFFFFFFFFu) {
        hubp0_addr_cfg = 0x00000000u;
    }

    if (phx_safe_wr(ops_ptr, REG_HUBP1_DCHUBP_CNTL, HUBP1_CNTL_BLANKED) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_HUBP_CLK_CNTL, 0x00000001u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_MEM_PWR_CTRL, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPRET1_MEM_PWR_CTRL, 0x00000000u) != 0) {
        return 9;
    }

    if (phx_safe_wr(ops_ptr, REG_DPPCLK1_DTO_PARAM, 0x00FF00FFu) != 0 ||
        phx_safe_rmw(ops_ptr, REG_DPPCLK_CTRL, MASK_DPPCLK_CTRL_DPP1, MASK_DPPCLK_CTRL_DPP1) != 0) {
        return 12;
    }

    if (phx_safe_wr(ops_ptr, REG_OTG1_MASTER_UPDATE_LOCK, 0x00000001u) != 0) {
        return 13;
    }

    if (phx_safe_wr(ops_ptr, REG_DCHUBBUB_DET1_CTRL, DET1_TARGET_SEGS) != 0) {
        (void)phx_safe_wr(ops_ptr, REG_OTG1_MASTER_UPDATE_LOCK, 0x00000000u);
        return 10;
    }

    uint32_t vp_dim = ((timing_info.height_px & 0x3FFFu) << 16) | (timing_info.width_px & 0x3FFFu);
    uint32_t dlg_pclk = mode_ptr ? mode_ptr->pixclk_khz : timing_info.pclk_khz;
    int cfg_err = 0;
    if (phx_safe_wr(ops_ptr, REG_HUBPREQ1_VM_SYS_APERTURE_LO, vm_ap_lo) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_VM_SYS_APERTURE_HI, vm_ap_hi) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_VMID_SETTINGS_0, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCSURF_SURFACE_CONFIG, 0x00000008u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCSURF_ADDR_CONFIG, hubp0_addr_cfg) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCSURF_TILING_CONFIG, 0x00000080u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCSURF_PRI_VP_START, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCSURF_PRI_VP_DIM, vp_dim) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCSURF_PRI_VP_START_C, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCSURF_PRI_VP_DIM_C, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCSURF_SEC_VP_START, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCSURF_SEC_VP_DIM, vp_dim) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCHUBP_REQ_SIZE_CONFIG, hubp0_req_cfg) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCHUBP_REQ_SIZE_CONFIG_C, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCHUBP_VMPG_CONFIG, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCHUBP_MALL_CONFIG, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBP1_DCHUBP_MALL_SUB_VP, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_SURFACE_PITCH, (pitch_px - 1u) & 0x3FFFu) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_SURFACE_PITCH_C, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_PRIMARY_META_ADDR, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_PRIMARY_META_ADDR_HI, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_SURFACE_CONTROL, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_FLIP_CONTROL, 0x00000000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_PRIMARY_SURF_ADDR_HI, (uint32_t)((surf_mc_addr >> 32) & 0xFFFFu)) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPREQ1_PRIMARY_SURF_ADDR, (uint32_t)(surf_mc_addr & 0xFFFFFFFFu)) != 0 ||
        phx_safe_wr(ops_ptr, REG_HUBPRET1_CONTROL, 0x00E40000u) != 0 ||
        phx_safe_wr(ops_ptr, REG_CURSOR0_1_CONTROL, 0x00000000u) != 0 ||
        program_hubp1_dlg(ops_ptr, &timing_info, dlg_pclk) != 0) {
        cfg_err = 14;
    }

    if (cfg_err == 0) {
        if (phx_safe_wr(ops_ptr, REG_DPP_TOP1_DPP_CONTROL, 0x00000010u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_PIXEL_FORMAT, 0x00000008u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_FORMAT_CONTROL, 0x24000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_FP_BIAS_R, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_FP_BIAS_G, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_FP_BIAS_B, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_FP_SCALE_R, FP_SCALE_ONE) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_FP_SCALE_G, FP_SCALE_ONE) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_FP_SCALE_B, FP_SCALE_ONE) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_PRE_DEALPHA, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_PRE_CSC_MODE, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_PRE_DEGAM, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CFG1_PRE_REALPHA, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CNVC_CUR1_CURSOR0_CONTROL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_MEM_PWR_CTRL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_OBUF_MEM_PWR_CTRL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_SCL_MODE, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_SCL_TAP_CONTROL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_DSCL_CONTROL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_HORZ_SCALE_RATIO, 0x01000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_HORZ_INIT, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_VERT_SCALE_RATIO, 0x01000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_VERT_INIT, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_EXT_OVERSCAN_LR, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_EXT_OVERSCAN_TB, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_OTG_H_BLANK, timing_info.h_blank_reg) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_OTG_V_BLANK, timing_info.v_blank_reg) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_RECOUT_START, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_RECOUT_SIZE, vp_dim) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_MPC_SIZE, vp_dim) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_LB_MEMORY_CTRL, 0x05051F00u) != 0 ||
            phx_safe_wr(ops_ptr, REG_DSCL1_OBUF_CONTROL, 0x000000E0u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CM1_CM_CONTROL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CM1_POST_CSC_CONTROL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CM1_GAMUT_REMAP_CONTROL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CM1_GAMCOR_CONTROL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_CM1_HDR_MULT_COEF, FP_SCALE_ONE) != 0) {
            cfg_err = 15;
        }
    }

    if (cfg_err == 0) {
        if (phx_safe_wr(ops_ptr, REG_MPCC1_MEM_PWR_CTRL, 0x00000024u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_TOP_SEL, 0x00000001u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_BOT_SEL, 0x0000000Fu) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_OPP_ID, 0x00000001u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_UPDATE_LOCK_SEL, 0x00000001u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_CONTROL, 0xFFFF0422u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_SM_CONTROL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_TOP_GAIN, FP_SCALE_ONE) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_BOT_GAIN_INSIDE, FP_SCALE_ONE) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_BOT_GAIN_OUTSIDE, FP_SCALE_ONE) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_MOVABLE_CM_LOC, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_BG_R_CR, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_BG_G_Y, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC1_BG_B_CB, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC_OGAM1_CONTROL, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPCC_OGAM1_GAMUT_MODE, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPC_OUT1_DENORM_CONTROL, 0x00FFF000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPC_OUT1_DENORM_CLAMP_G, 0x00FFF000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPC_OUT1_DENORM_CLAMP_B, 0x00FFF000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPC_OUT1_CSC_MODE, 0x00000000u) != 0 ||
            phx_safe_wr(ops_ptr, REG_MPC_OUT1_MUX, MPC_OUT1_CONN_MPCC1) != 0 ||
            phx_safe_wr(ops_ptr, REG_HUBP1_DCHUBP_CNTL, HUBP1_CNTL_CLEAR_UF) != 0 ||
            phx_safe_wr(ops_ptr, REG_HUBP1_DCHUBP_CNTL, HUBP1_CNTL_ACTIVE) != 0 ||
            phx_safe_wr(ops_ptr, REG_DPG1_CONTROL, 0x00000000u) != 0) {
            cfg_err = 16;
        }
    }

    (void)phx_safe_wr(ops_ptr, REG_OTG1_MASTER_UPDATE_LOCK, 0x00000000u);
    if (cfg_err != 0) {
        fprintf(stderr, "ERROR: HUBP1 programming failed at step %d\n", cfg_err);
        return cfg_err;
    }

    bool det1_latched = false;
    uint32_t det1_rb = 0u;
    for (uint32_t poll_idx = 0u; poll_idx < 100u; poll_idx++) {
        det1_rb = phx_safe_rd(ops_ptr, REG_DCHUBBUB_DET1_CTRL);
        if (((det1_rb >> 8) & 0x1Fu) == DET1_TARGET_SEGS) {
            det1_latched = true;
            break;
        }
        ops_ptr->delay_us(ops_ptr->ctx_ptr, 1000u);
    }
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 45000u);
    if ((phx_safe_rd(ops_ptr, REG_ODM1_INPUT_GLOBAL_CONTROL) & 0x00000400u) != 0u) {
        (void)phx_safe_rmw(ops_ptr, REG_ODM1_INPUT_GLOBAL_CONTROL, 0x00001000u, 0x00001000u);
        ops_ptr->delay_us(ops_ptr->ctx_ptr, 40000u);
    }
    det1_rb = phx_safe_rd(ops_ptr, REG_DCHUBBUB_DET1_CTRL);
    uint32_t compbuf_after = phx_safe_rd(ops_ptr, REG_DCHUBBUB_COMPBUF_CTRL);
    if (((det1_rb >> 8) & 0x1Fu) == DET1_TARGET_SEGS) {
        det1_latched = true;
    }

    uint32_t hubp1_cntl = phx_safe_rd(ops_ptr, REG_HUBP1_DCHUBP_CNTL);
    uint32_t odm1_glb = phx_safe_rd(ops_ptr, REG_ODM1_INPUT_GLOBAL_CONTROL);
    uint32_t dig1_fifo = phx_safe_rd(ops_ptr, REG_DIG1_FIFO_CTRL0);
    uint32_t hubp1_uf = (hubp1_cntl >> 28) & 7u;
    uint32_t odm1_uf = ((odm1_glb >> 10) & 1u) | ((odm1_glb >> 13) & 1u);
    uint32_t dig1_err = (dig1_fifo >> 28) & 3u;

    printf("phxhdmi: HUBP1 active %ux%u pitch=%u MC=0x%012llx DET1=cur:%u/tgt:%u UF=(%u/%u/%u)\n",
           timing_info.width_px, timing_info.height_px, pitch_px,
           (unsigned long long)surf_mc_addr,
           (det1_rb >> 8) & 0x1Fu, det1_rb & 0x1Fu,
           hubp1_uf, odm1_uf, dig1_err);

    if (out_pitch_px) {
        *out_pitch_px = pitch_px;
    }
    if (!det1_latched || (compbuf_after >> 31) != 0u) {
        fprintf(stderr, "ERROR: DET1 latch failed (det1=0x%08x compbuf=0x%08x)\n",
                det1_rb, compbuf_after);
        return 11;
    }
    if (hubp1_uf != 0u || odm1_uf != 0u || dig1_err != 0u) {
        fprintf(stderr, "WARN: Pipe 1 underflow/FIFO error detected\n");
        return 17;
    }
    return 0;
}

int phx_hubp1_disable(const HwOps *ops_ptr) {
    if (phx_safe_wr(ops_ptr, REG_OTG1_MASTER_UPDATE_LOCK, 0x00000001u) != 0) {
        return 1;
    }
    (void)phx_safe_wr(ops_ptr, REG_DPG1_CONTROL, 0x00000000u);
    (void)phx_safe_wr(ops_ptr, REG_MPC_OUT1_MUX, MPC_OUT1_DISCONN);
    (void)phx_safe_wr(ops_ptr, REG_MPCC1_TOP_SEL, 0x0000000Fu);
    (void)phx_safe_wr(ops_ptr, REG_MPCC1_OPP_ID, 0x0000000Fu);
    (void)phx_safe_wr(ops_ptr, REG_HUBP1_DCHUBP_CNTL, HUBP1_CNTL_BLANKED);
    (void)phx_safe_wr(ops_ptr, REG_OTG1_MASTER_UPDATE_LOCK, 0x00000000u);

    for (uint32_t wait_idx = 0u; wait_idx < 50u; wait_idx++) {
        uint32_t hubp1_cntl = phx_safe_rd(ops_ptr, REG_HUBP1_DCHUBP_CNTL);
        if ((hubp1_cntl & 0x0000000Au) == 0x0000000Au) {
            break;
        }
        ops_ptr->delay_us(ops_ptr->ctx_ptr, 1000u);
    }

    (void)phx_safe_wr(ops_ptr, REG_HUBP1_HUBP_CLK_CNTL, 0x00000000u);
    (void)phx_safe_wr(ops_ptr, REG_DPP_TOP1_DPP_CONTROL, 0x00000000u);
    (void)phx_safe_rmw(ops_ptr, REG_DPPCLK_CTRL, MASK_DPPCLK_CTRL_DPP1, 0u);
    (void)phx_safe_wr(ops_ptr, REG_DCHUBBUB_DET1_CTRL, 0x00000000u);
    for (uint32_t poll_idx = 0u; poll_idx < 50u; poll_idx++) {
        uint32_t det1_rb = phx_safe_rd(ops_ptr, REG_DCHUBBUB_DET1_CTRL);
        if (((det1_rb >> 8) & 0x1Fu) == 0u) {
            break;
        }
        ops_ptr->delay_us(ops_ptr->ctx_ptr, 1000u);
    }
    return 0;
}

void phx_hubp1_print_status(const HwOps *ops_ptr) {
    uint32_t compbuf_val = phx_safe_rd(ops_ptr, REG_DCHUBBUB_COMPBUF_CTRL);
    uint32_t det0_val = phx_safe_rd(ops_ptr, REG_DCHUBBUB_DET0_CTRL);
    uint32_t det1_val = phx_safe_rd(ops_ptr, REG_DCHUBBUB_DET1_CTRL);
    uint32_t hubp1_cntl = phx_safe_rd(ops_ptr, REG_HUBP1_DCHUBP_CNTL);
    uint32_t hubp1_lo = phx_safe_rd(ops_ptr, REG_HUBPREQ1_PRIMARY_SURF_ADDR);
    uint32_t hubp1_hi = phx_safe_rd(ops_ptr, REG_HUBPREQ1_PRIMARY_SURF_ADDR_HI);
    uint32_t hubp0_cntl = phx_safe_rd(ops_ptr, REG_HUBP0_DCHUBP_CNTL);
    printf("== HUBP1 / CRB / Pipe 0 RO ==\n");
    printf("  COMPBUF cur=%u tgt=%u err=%u | DET0 cur=%u | DET1 cur=%u tgt=%u\n",
           (compbuf_val >> 8) & 0x1Fu, compbuf_val & 0x1Fu, (compbuf_val >> 31) & 1u,
           (det0_val >> 8) & 0x1Fu, (det1_val >> 8) & 0x1Fu, det1_val & 0x1Fu);
    printf("  HUBP1_CNTL=0x%08x (blank=%u uf=%u) ADDR=0x%04x_%08x | HUBP0_UF=%u\n",
           hubp1_cntl, hubp1_cntl & 1u, (hubp1_cntl >> 28) & 7u,
           hubp1_hi & 0xFFFFu, hubp1_lo, (hubp0_cntl >> 28) & 7u);
}
