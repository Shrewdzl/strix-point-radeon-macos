#ifndef PHXHDMI_COMMON_H
#define PHXHDMI_COMMON_H

#include <IOKit/IOKitLib.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PHX_UC_TYPE 0x4E34384Eu
#define PHX_SEL_HELLO 0u
#define PHX_SEL_READREGS 2u
#define PHX_SEL_DBG_VRAM_READ 102u
#define PHX_SEL_DBG_WRITE_REG 108u
#define PHX_SEL_DBG_VRAM_WRITE 109u
#define PHXN_SEL_DBG_HDMI_STATE 115u
#define PHXN_SEL_DBG_HDMI_MODE_REQ 116u

#define PHX_HDMI_STATE_VER 2u
#define PHX_HDMI_STATE_VER_V1 1u
#define PHX_HDMI_EDID_MAX_V1 256u
#define PHX_HDMI_F_ONLINE (1u << 0)
#define PHX_HDMI_F_SCDC_OK (1u << 1)
#define PHX_HDMI_F_HUBP_READY (1u << 2)
#define PHX_HDMI_F_HSYNC_POS (1u << 3)
#define PHX_HDMI_F_VSYNC_POS (1u << 4)

#define PHX_HDMI_REQ_VER 1u
#define PHX_HDMI_REQ_OP_QUERY 0u
#define PHX_HDMI_REQ_OP_ACK 1u
#define PHX_HDMI_REQ_OP_SET 2u
#define PHX_HDMI_REQ_F_SWITCHING (1u << 0)
#define PHX_HDMI_REQ_F_ACK_OK (1u << 1)
#define PHX_HDMI_REQ_F_ACK_FAIL (1u << 2)
#define PHX_HDMI_REFRESH_TOL_MHZ 3000u

struct phx_hdmi_state_v1 {
    uint32_t version;
    uint32_t flags;
    uint32_t width;
    uint32_t height;
    uint32_t refresh_mhz;
    uint32_t h_total;
    uint32_t v_total;
    uint32_t h_sync_off;
    uint32_t h_sync_width;
    uint32_t v_sync_off;
    uint32_t v_sync_width;
    uint32_t pitch_px;
    uint32_t fb_bar_off;
    uint32_t edid_len;
    uint64_t generation;
    uint8_t edid[256];
};

_Static_assert(sizeof(struct phx_hdmi_state_v1) == 320, "phx_hdmi_state_v1 must be 320 bytes");

struct phx_hdmi_state {
    uint32_t version;
    uint32_t flags;
    uint32_t width;
    uint32_t height;
    uint32_t refresh_mhz;
    uint32_t h_total;
    uint32_t v_total;
    uint32_t h_sync_off;
    uint32_t h_sync_width;
    uint32_t v_sync_off;
    uint32_t v_sync_width;
    uint32_t pitch_px;
    uint32_t fb_bar_off;
    uint32_t edid_len;
    uint64_t generation;
    uint8_t edid[512];
};

_Static_assert(sizeof(struct phx_hdmi_state) == 576, "phx_hdmi_state must be 576 bytes");

struct phx_hdmi_mode_req {
    uint32_t version;
    uint32_t op;
    uint32_t req_seq;
    uint32_t ack_seq;
    uint32_t width;
    uint32_t height;
    uint32_t refresh_mhz;
    uint32_t flags;
};

_Static_assert(sizeof(struct phx_hdmi_mode_req) == 32, "phx_hdmi_mode_req must be 32 bytes");

#define DCN_SEG1 0x00C0u
#define DCN_SEG2 0x34C0u
#define DCN_SEG3 0x9000u

#define REG_PHYPLLB_PIXCLK_RESYNC_CNTL (DCN_SEG1 + 0x0041u)
#define REG_DENTIST_DISPCLK_CNTL (DCN_SEG1 + 0x0064u)
#define REG_DCCG_GATE_DISABLE_CNTL5 (DCN_SEG1 + 0x0069u)
#define REG_OTG_PIXEL_RATE_DIV (DCN_SEG1 + 0x006Fu)
#define REG_DCCG_GATE_DISABLE_CNTL2 (DCN_SEG1 + 0x007Cu)
#define REG_OTG1_PIXEL_RATE_CNTL (DCN_SEG1 + 0x0084u)
#define REG_OTG1_PHYPLL_PIXEL_RATE (DCN_SEG1 + 0x0087u)
#define REG_DPPCLK1_DTO_PARAM (DCN_SEG1 + 0x009Au)
#define REG_SYMCLKB_CLOCK_ENABLE (DCN_SEG1 + 0x00A1u)
#define REG_DPPCLK_CTRL (DCN_SEG1 + 0x00A8u)
#define REG_DCCG_GATE_DISABLE_CNTL6 (DCN_SEG1 + 0x00A9u)

#define REG_DOMAIN1_PG_STATUS (DCN_SEG2 + 0x0083u)
#define REG_DMCUB_R4_OFF (DCN_SEG2 + 0x0196u)
#define REG_DMCUB_R4_OFF_HI (DCN_SEG2 + 0x0197u)
#define REG_DMCUB_CW5_BASE (DCN_SEG2 + 0x01AAu)
#define REG_DMCUB_CW5_TOP (DCN_SEG2 + 0x01B2u)
#define REG_DMCUB_CW5_OFF (DCN_SEG2 + 0x01BFu)
#define REG_DMCUB_CW5_OFF_HI (DCN_SEG2 + 0x01C0u)
#define REG_DMCUB_INBOX1_BASE (DCN_SEG2 + 0x01D4u)
#define REG_DMCUB_INBOX1_SIZE (DCN_SEG2 + 0x01D5u)
#define REG_DMCUB_INBOX1_WPTR (DCN_SEG2 + 0x01D6u)
#define REG_DMCUB_INBOX1_RPTR (DCN_SEG2 + 0x01D7u)
#define REG_DMCUB_SCRATCH0 (DCN_SEG2 + 0x01E3u)
#define REG_DMCUB_SCRATCH1 (DCN_SEG2 + 0x01E4u)
#define REG_DMCUB_CNTL (DCN_SEG2 + 0x01F6u)

#define REG_DCN_VM_FB_LOCATION_BASE (DCN_SEG2 + 0x0475u)
#define REG_DCN_VM_FB_LOCATION_TOP (DCN_SEG2 + 0x0476u)
#define REG_DCHUBBUB_COMPBUF_CTRL (DCN_SEG2 + 0x04BAu)
#define REG_DCHUBBUB_DET0_CTRL (DCN_SEG2 + 0x04BBu)
#define REG_DCHUBBUB_DET1_CTRL (DCN_SEG2 + 0x04BCu)
#define REG_VTG1_CONTROL (DCN_SEG2 + 0x0538u)

#define REG_HUBP0_DCSURF_ADDR_CONFIG (DCN_SEG2 + 0x05E6u)
#define REG_HUBP0_DCHUBP_REQ_SIZE_CONFIG (DCN_SEG2 + 0x05F1u)
#define REG_HUBP0_DCHUBP_CNTL (DCN_SEG2 + 0x05F3u)
#define REG_HUBPREQ0_PRIMARY_SURF_ADDR (DCN_SEG2 + 0x060Au)
#define REG_HUBPREQ0_PRIMARY_SURF_ADDR_HI (DCN_SEG2 + 0x060Bu)

#define REG_HUBP1_DCSURF_SURFACE_CONFIG (DCN_SEG2 + 0x06C1u)
#define REG_HUBP1_DCSURF_ADDR_CONFIG (DCN_SEG2 + 0x06C2u)
#define REG_HUBP1_DCSURF_TILING_CONFIG (DCN_SEG2 + 0x06C3u)
#define REG_HUBP1_DCSURF_PRI_VP_START (DCN_SEG2 + 0x06C5u)
#define REG_HUBP1_DCSURF_PRI_VP_DIM (DCN_SEG2 + 0x06C6u)
#define REG_HUBP1_DCSURF_PRI_VP_START_C (DCN_SEG2 + 0x06C7u)
#define REG_HUBP1_DCSURF_PRI_VP_DIM_C (DCN_SEG2 + 0x06C8u)
#define REG_HUBP1_DCSURF_SEC_VP_START (DCN_SEG2 + 0x06C9u)
#define REG_HUBP1_DCSURF_SEC_VP_DIM (DCN_SEG2 + 0x06CAu)
#define REG_HUBP1_DCHUBP_REQ_SIZE_CONFIG (DCN_SEG2 + 0x06CDu)
#define REG_HUBP1_DCHUBP_REQ_SIZE_CONFIG_C (DCN_SEG2 + 0x06CEu)
#define REG_HUBP1_DCHUBP_CNTL (DCN_SEG2 + 0x06CFu)
#define REG_HUBP1_HUBP_CLK_CNTL (DCN_SEG2 + 0x06D0u)
#define REG_HUBP1_DCHUBP_VMPG_CONFIG (DCN_SEG2 + 0x06D1u)
#define REG_HUBP1_DCHUBP_MALL_CONFIG (DCN_SEG2 + 0x06D2u)
#define REG_HUBP1_DCHUBP_MALL_SUB_VP (DCN_SEG2 + 0x06D3u)

#define REG_HUBPREQ1_SURFACE_PITCH (DCN_SEG2 + 0x06E3u)
#define REG_HUBPREQ1_SURFACE_PITCH_C (DCN_SEG2 + 0x06E4u)
#define REG_HUBPREQ1_VMID_SETTINGS_0 (DCN_SEG2 + 0x06E5u)
#define REG_HUBPREQ1_PRIMARY_SURF_ADDR (DCN_SEG2 + 0x06E6u)
#define REG_HUBPREQ1_PRIMARY_SURF_ADDR_HI (DCN_SEG2 + 0x06E7u)
#define REG_HUBPREQ1_PRIMARY_META_ADDR (DCN_SEG2 + 0x06EEu)
#define REG_HUBPREQ1_PRIMARY_META_ADDR_HI (DCN_SEG2 + 0x06EFu)
#define REG_HUBPREQ1_SURFACE_CONTROL (DCN_SEG2 + 0x06F6u)
#define REG_HUBPREQ1_FLIP_CONTROL (DCN_SEG2 + 0x06F7u)
#define REG_HUBPREQ1_EARLIEST_INUSE (DCN_SEG2 + 0x0700u)
#define REG_HUBPREQ1_EARLIEST_INUSE_HI (DCN_SEG2 + 0x0701u)
#define REG_HUBPREQ1_EXPANSION_MODE (DCN_SEG2 + 0x0704u)
#define REG_HUBPREQ1_TTU_QOS_WM (DCN_SEG2 + 0x0705u)
#define REG_HUBPREQ1_GLOBAL_TTU_CNTL (DCN_SEG2 + 0x0706u)
#define REG_HUBPREQ1_SURF0_TTU_CNTL0 (DCN_SEG2 + 0x0707u)
#define REG_HUBPREQ1_SURF0_TTU_CNTL1 (DCN_SEG2 + 0x0708u)
#define REG_HUBPREQ1_VM_SYS_APERTURE_LO (DCN_SEG2 + 0x0710u)
#define REG_HUBPREQ1_VM_SYS_APERTURE_HI (DCN_SEG2 + 0x0711u)
#define REG_HUBPREQ1_BLANK_OFFSET_0 (DCN_SEG2 + 0x071Fu)
#define REG_HUBPREQ1_BLANK_OFFSET_1 (DCN_SEG2 + 0x0720u)
#define REG_HUBPREQ1_DST_DIMENSIONS (DCN_SEG2 + 0x0721u)
#define REG_HUBPREQ1_DST_AFTER_SCALER (DCN_SEG2 + 0x0722u)
#define REG_HUBPREQ1_PREFETCH_SETTINGS (DCN_SEG2 + 0x0723u)
#define REG_HUBPREQ1_PREFETCH_SETTINGS_C (DCN_SEG2 + 0x0724u)
#define REG_HUBPREQ1_VBLANK_PARAM_0 (DCN_SEG2 + 0x0725u)
#define REG_HUBPREQ1_VBLANK_PARAM_1 (DCN_SEG2 + 0x0726u)
#define REG_HUBPREQ1_VBLANK_PARAM_2 (DCN_SEG2 + 0x0727u)
#define REG_HUBPREQ1_VBLANK_PARAM_3 (DCN_SEG2 + 0x0728u)
#define REG_HUBPREQ1_VBLANK_PARAM_4 (DCN_SEG2 + 0x0729u)
#define REG_HUBPREQ1_FLIP_PARAM_0 (DCN_SEG2 + 0x072Au)
#define REG_HUBPREQ1_FLIP_PARAM_1 (DCN_SEG2 + 0x072Bu)
#define REG_HUBPREQ1_FLIP_PARAM_2 (DCN_SEG2 + 0x072Cu)
#define REG_HUBPREQ1_NOM_PARAM_0 (DCN_SEG2 + 0x072Du)
#define REG_HUBPREQ1_NOM_PARAM_1 (DCN_SEG2 + 0x072Eu)
#define REG_HUBPREQ1_NOM_PARAM_4 (DCN_SEG2 + 0x0731u)
#define REG_HUBPREQ1_NOM_PARAM_5 (DCN_SEG2 + 0x0732u)
#define REG_HUBPREQ1_PER_LINE_DELIV_PRE (DCN_SEG2 + 0x0735u)
#define REG_HUBPREQ1_PER_LINE_DELIV (DCN_SEG2 + 0x0736u)
#define REG_HUBPREQ1_CURSOR_SETTINGS (DCN_SEG2 + 0x0737u)
#define REG_HUBPREQ1_REF_FREQ_TO_PIX (DCN_SEG2 + 0x0738u)
#define REG_HUBPREQ1_DST_Y_DELTA_LIMIT (DCN_SEG2 + 0x0739u)
#define REG_HUBPREQ1_MEM_PWR_CTRL (DCN_SEG2 + 0x073Au)
#define REG_HUBPREQ1_STATUS_REG0 (DCN_SEG2 + 0x0745u)

#define REG_HUBPRET1_CONTROL (DCN_SEG2 + 0x0748u)
#define REG_HUBPRET1_MEM_PWR_CTRL (DCN_SEG2 + 0x0749u)
#define REG_HUBPRET1_READ_LINE_VALUE (DCN_SEG2 + 0x0750u)
#define REG_HUBPRET1_READ_LINE_STATUS (DCN_SEG2 + 0x0751u)
#define REG_CURSOR0_1_CONTROL (DCN_SEG2 + 0x0754u)

#define REG_DPP_TOP1_DPP_CONTROL (DCN_SEG2 + 0x0E30u)
#define REG_CNVC_CFG1_PIXEL_FORMAT (DCN_SEG2 + 0x0E3Au)
#define REG_CNVC_CFG1_FORMAT_CONTROL (DCN_SEG2 + 0x0E3Bu)
#define REG_CNVC_CFG1_FP_BIAS_R (DCN_SEG2 + 0x0E3Cu)
#define REG_CNVC_CFG1_FP_BIAS_G (DCN_SEG2 + 0x0E3Du)
#define REG_CNVC_CFG1_FP_BIAS_B (DCN_SEG2 + 0x0E3Eu)
#define REG_CNVC_CFG1_FP_SCALE_R (DCN_SEG2 + 0x0E3Fu)
#define REG_CNVC_CFG1_FP_SCALE_G (DCN_SEG2 + 0x0E40u)
#define REG_CNVC_CFG1_FP_SCALE_B (DCN_SEG2 + 0x0E41u)
#define REG_CNVC_CFG1_PRE_DEALPHA (DCN_SEG2 + 0x0E49u)
#define REG_CNVC_CFG1_PRE_CSC_MODE (DCN_SEG2 + 0x0E4Au)
#define REG_CNVC_CFG1_PRE_DEGAM (DCN_SEG2 + 0x0E58u)
#define REG_CNVC_CFG1_PRE_REALPHA (DCN_SEG2 + 0x0E59u)
#define REG_CNVC_CUR1_CURSOR0_CONTROL (DCN_SEG2 + 0x0E5Cu)

#define REG_DSCL1_SCL_MODE (DCN_SEG2 + 0x0E66u)
#define REG_DSCL1_SCL_TAP_CONTROL (DCN_SEG2 + 0x0E67u)
#define REG_DSCL1_DSCL_CONTROL (DCN_SEG2 + 0x0E68u)
#define REG_DSCL1_HORZ_SCALE_RATIO (DCN_SEG2 + 0x0E6Bu)
#define REG_DSCL1_HORZ_INIT (DCN_SEG2 + 0x0E6Cu)
#define REG_DSCL1_VERT_SCALE_RATIO (DCN_SEG2 + 0x0E6Fu)
#define REG_DSCL1_VERT_INIT (DCN_SEG2 + 0x0E70u)
#define REG_DSCL1_EXT_OVERSCAN_LR (DCN_SEG2 + 0x0E78u)
#define REG_DSCL1_EXT_OVERSCAN_TB (DCN_SEG2 + 0x0E79u)
#define REG_DSCL1_OTG_H_BLANK (DCN_SEG2 + 0x0E7Au)
#define REG_DSCL1_OTG_V_BLANK (DCN_SEG2 + 0x0E7Bu)
#define REG_DSCL1_RECOUT_START (DCN_SEG2 + 0x0E7Cu)
#define REG_DSCL1_RECOUT_SIZE (DCN_SEG2 + 0x0E7Du)
#define REG_DSCL1_MPC_SIZE (DCN_SEG2 + 0x0E7Eu)
#define REG_DSCL1_LB_MEMORY_CTRL (DCN_SEG2 + 0x0E80u)
#define REG_DSCL1_MEM_PWR_CTRL (DCN_SEG2 + 0x0E82u)
#define REG_DSCL1_OBUF_CONTROL (DCN_SEG2 + 0x0E84u)
#define REG_DSCL1_OBUF_MEM_PWR_CTRL (DCN_SEG2 + 0x0E85u)

#define REG_CM1_CM_CONTROL (DCN_SEG2 + 0x0E8Bu)
#define REG_CM1_POST_CSC_CONTROL (DCN_SEG2 + 0x0E8Cu)
#define REG_CM1_GAMUT_REMAP_CONTROL (DCN_SEG2 + 0x0E99u)
#define REG_CM1_GAMCOR_CONTROL (DCN_SEG2 + 0x0EA8u)
#define REG_CM1_HDR_MULT_COEF (DCN_SEG2 + 0x0EF2u)

#define REG_FMT1_DYNAMIC_EXP_CNTL (DCN_SEG2 + 0x1899u)
#define REG_FMT1_CONTROL (DCN_SEG2 + 0x189Au)
#define REG_FMT1_BIT_DEPTH_CONTROL (DCN_SEG2 + 0x189Bu)
#define REG_FMT1_CLAMP_CNTL (DCN_SEG2 + 0x189Fu)
#define REG_FMT1_422_CONTROL (DCN_SEG2 + 0x18A3u)
#define REG_DPG1_CONTROL (DCN_SEG2 + 0x18AEu)
#define REG_DPG1_RAMP_CONTROL (DCN_SEG2 + 0x18AFu)
#define REG_DPG1_DIMENSIONS (DCN_SEG2 + 0x18B0u)
#define REG_DPG1_COLOUR_R_CR (DCN_SEG2 + 0x18B1u)
#define REG_DPG1_COLOUR_G_Y (DCN_SEG2 + 0x18B2u)
#define REG_DPG1_COLOUR_B_CB (DCN_SEG2 + 0x18B3u)
#define REG_DPG1_OFFSET_SEGMENT (DCN_SEG2 + 0x18B4u)
#define REG_DPG1_STATUS (DCN_SEG2 + 0x18B5u)
#define REG_OPPBUF1_CONTROL (DCN_SEG2 + 0x18DEu)
#define REG_OPP_PIPE1_CONTROL (DCN_SEG2 + 0x18E6u)

#define REG_ODM1_INPUT_GLOBAL_CONTROL (DCN_SEG2 + 0x1ADAu)
#define REG_ODM1_DATA_SOURCE_SELECT (DCN_SEG2 + 0x1ADBu)
#define REG_ODM1_DATA_FORMAT_CONTROL (DCN_SEG2 + 0x1ADCu)
#define REG_ODM1_INPUT_CLOCK_CONTROL (DCN_SEG2 + 0x1ADFu)
#define REG_ODM1_MEMORY_CONFIG (DCN_SEG2 + 0x1AE0u)

#define REG_OTG1_H_TOTAL (DCN_SEG2 + 0x1BAAu)
#define REG_OTG1_H_BLANK_START_END (DCN_SEG2 + 0x1BABu)
#define REG_OTG1_H_SYNC_A (DCN_SEG2 + 0x1BACu)
#define REG_OTG1_H_SYNC_A_CNTL (DCN_SEG2 + 0x1BADu)
#define REG_OTG1_H_TIMING_CNTL (DCN_SEG2 + 0x1BAEu)
#define REG_OTG1_V_TOTAL (DCN_SEG2 + 0x1BAFu)
#define REG_OTG1_V_TOTAL_MIN (DCN_SEG2 + 0x1BB0u)
#define REG_OTG1_V_TOTAL_MAX (DCN_SEG2 + 0x1BB1u)
#define REG_OTG1_V_TOTAL_CONTROL (DCN_SEG2 + 0x1BB3u)
#define REG_OTG1_V_COUNT_STOP_CONTROL (DCN_SEG2 + 0x1BB4u)
#define REG_OTG1_V_COUNT_STOP_CONTROL2 (DCN_SEG2 + 0x1BB5u)
#define REG_OTG1_V_BLANK_START_END (DCN_SEG2 + 0x1BB8u)
#define REG_OTG1_V_SYNC_A (DCN_SEG2 + 0x1BB9u)
#define REG_OTG1_V_SYNC_A_CNTL (DCN_SEG2 + 0x1BBAu)
#define REG_OTG1_CONTROL (DCN_SEG2 + 0x1BC3u)
#define REG_OTG1_INTERLACE_CONTROL (DCN_SEG2 + 0x1BC5u)
#define REG_OTG1_STATUS (DCN_SEG2 + 0x1BC9u)
#define REG_OTG1_STATUS_POSITION (DCN_SEG2 + 0x1BCAu)
#define REG_OTG1_STATUS_FRAME_COUNT (DCN_SEG2 + 0x1BCDu)
#define REG_OTG1_STEREO_CONTROL (DCN_SEG2 + 0x1BD5u)
#define REG_OTG1_DOUBLE_BUFFER_CONTROL (DCN_SEG2 + 0x1BDCu)
#define REG_OTG1_MASTER_EN (DCN_SEG2 + 0x1BDDu)
#define REG_OTG1_STATIC_SCREEN_CONTROL (DCN_SEG2 + 0x1C00u)
#define REG_OTG1_3D_STRUCTURE_CONTROL (DCN_SEG2 + 0x1C01u)
#define REG_OTG1_CLOCK_CONTROL (DCN_SEG2 + 0x1C04u)
#define REG_OTG1_VSTARTUP_PARAM (DCN_SEG2 + 0x1C05u)
#define REG_OTG1_VUPDATE_PARAM (DCN_SEG2 + 0x1C06u)
#define REG_OTG1_VREADY_PARAM (DCN_SEG2 + 0x1C07u)
#define REG_OTG1_GLOBAL_SYNC_STATUS (DCN_SEG2 + 0x1C08u)
#define REG_OTG1_MASTER_UPDATE_LOCK (DCN_SEG2 + 0x1C09u)

#define REG_DIG1_STREAM_MAPPER_CONTROL (DCN_SEG2 + 0x1F0Eu)
#define REG_HPD1_INT_STATUS (DCN_SEG2 + 0x1F1Cu)

#define REG_VPG1_PACKET_ACCESS_CTRL (DCN_SEG2 + 0x218Cu)
#define REG_VPG1_PACKET_DATA (DCN_SEG2 + 0x218Du)
#define REG_VPG1_GSP_FRAME_UPDATE (DCN_SEG2 + 0x218Eu)
#define REG_VPG1_GSP_IMMED_UPDATE (DCN_SEG2 + 0x218Fu)
#define REG_VPG1_GENERIC_STATUS (DCN_SEG2 + 0x2190u)
#define REG_VPG1_MEM_PWR (DCN_SEG2 + 0x2191u)
#define REG_AFMT1_INFOFRAME_CONTROL0 (DCN_SEG2 + 0x21A7u)
#define REG_AFMT1_MEM_PWR (DCN_SEG2 + 0x21ABu)
#define REG_DME1_CONTROL (DCN_SEG2 + 0x21B5u)

#define REG_DIG1_FE_CNTL (DCN_SEG2 + 0x21B7u)
#define REG_DIG1_FE_CLK_CNTL (DCN_SEG2 + 0x21B8u)
#define REG_DIG1_FE_EN_CNTL (DCN_SEG2 + 0x21B9u)
#define REG_DIG1_OUTPUT_CRC_CNTL (DCN_SEG2 + 0x21BAu)
#define REG_DIG1_OUTPUT_CRC_RES (DCN_SEG2 + 0x21BBu)
#define REG_DIG1_CLOCK_PATTERN (DCN_SEG2 + 0x21BCu)
#define REG_DIG1_FIFO_CTRL0 (DCN_SEG2 + 0x21BFu)
#define REG_DIG1_FIFO_CTRL1 (DCN_SEG2 + 0x21C0u)
#define REG_DIG1_HDMI_CONTROL (DCN_SEG2 + 0x21C2u)
#define REG_DIG1_HDMI_STATUS (DCN_SEG2 + 0x21C3u)
#define REG_DIG1_HDMI_VBI_PKT_CTRL (DCN_SEG2 + 0x21C6u)
#define REG_DIG1_HDMI_INFO_CTRL0 (DCN_SEG2 + 0x21C7u)
#define REG_DIG1_HDMI_INFO_CTRL1 (DCN_SEG2 + 0x21C8u)
#define REG_DIG1_HDMI_GEN_PKT_CTRL0 (DCN_SEG2 + 0x21C9u)
#define REG_DIG1_HDMI_GEN_PKT_CTRL6 (DCN_SEG2 + 0x21CAu)
#define REG_DIG1_HDMI_GC (DCN_SEG2 + 0x21CCu)
#define REG_DIG1_HDMI_GEN_PKT_CTRL1 (DCN_SEG2 + 0x21CDu)
#define REG_DIG1_HDMI_GEN_PKT_CTRL2 (DCN_SEG2 + 0x21CEu)
#define REG_DIG1_HDMI_GEN_PKT_CTRL3 (DCN_SEG2 + 0x21CFu)
#define REG_DIG1_HDMI_GEN_PKT_CTRL4 (DCN_SEG2 + 0x21D0u)
#define REG_DIG1_HDMI_GEN_PKT_CTRL7 (DCN_SEG2 + 0x21D1u)
#define REG_DIG1_HDMI_GEN_PKT_CTRL8 (DCN_SEG2 + 0x21D2u)
#define REG_DIG1_HDMI_GEN_PKT_CTRL9 (DCN_SEG2 + 0x21D3u)
#define REG_DIG1_HDMI_GEN_PKT_CTRL10 (DCN_SEG2 + 0x21D4u)
#define REG_DIG1_HDMI_DB_CONTROL (DCN_SEG2 + 0x21D5u)
#define REG_DIG1_AFMT_CNTL (DCN_SEG2 + 0x21DEu)
#define REG_DIG1_BE_CLK_CNTL (DCN_SEG2 + 0x21DFu)
#define REG_DIG1_BE_CNTL (DCN_SEG2 + 0x21E0u)
#define REG_DIG1_BE_EN_CNTL (DCN_SEG2 + 0x21E1u)

#define REG_UNIPHYB_XBAR_CNTL (DCN_SEG2 + 0x2870u)
#define REG_DC_GPIO_DDC1_MASK (DCN_SEG2 + 0x28D0u)
#define REG_DC_GPIO_DDC1_A (DCN_SEG2 + 0x28D1u)
#define REG_DC_GPIO_DDC1_EN (DCN_SEG2 + 0x28D2u)
#define REG_DC_GPIO_DDC1_Y (DCN_SEG2 + 0x28D3u)
#define REG_DC_GPIO_DDC2_MASK (DCN_SEG2 + 0x28D4u)
#define REG_DC_GPIO_DDC2_A (DCN_SEG2 + 0x28D5u)
#define REG_DC_GPIO_DDC2_EN (DCN_SEG2 + 0x28D6u)
#define REG_DC_GPIO_DDC2_Y (DCN_SEG2 + 0x28D7u)
#define REG_DC_GPIO_DDC3_MASK (DCN_SEG2 + 0x28D8u)
#define REG_DC_GPIO_DDC3_A (DCN_SEG2 + 0x28D9u)
#define REG_DC_GPIO_DDC3_EN (DCN_SEG2 + 0x28DAu)
#define REG_DC_GPIO_DDC3_Y (DCN_SEG2 + 0x28DBu)
#define REG_DC_GPIO_DDC4_MASK (DCN_SEG2 + 0x28DCu)
#define REG_DC_GPIO_DDC4_A (DCN_SEG2 + 0x28DDu)
#define REG_DC_GPIO_DDC4_EN (DCN_SEG2 + 0x28DEu)
#define REG_DC_GPIO_DDC4_Y (DCN_SEG2 + 0x28DFu)
#define REG_DC_GPIO_HPD_Y (DCN_SEG2 + 0x28F7u)

#define REG_MPCC1_TOP_SEL (DCN_SEG3 + 0x0015u)
#define REG_MPCC1_BOT_SEL (DCN_SEG3 + 0x0016u)
#define REG_MPCC1_OPP_ID (DCN_SEG3 + 0x0017u)
#define REG_MPCC1_CONTROL (DCN_SEG3 + 0x0018u)
#define REG_MPCC1_SM_CONTROL (DCN_SEG3 + 0x0019u)
#define REG_MPCC1_UPDATE_LOCK_SEL (DCN_SEG3 + 0x001Au)
#define REG_MPCC1_TOP_GAIN (DCN_SEG3 + 0x001Bu)
#define REG_MPCC1_BOT_GAIN_INSIDE (DCN_SEG3 + 0x001Cu)
#define REG_MPCC1_BOT_GAIN_OUTSIDE (DCN_SEG3 + 0x001Du)
#define REG_MPCC1_MOVABLE_CM_LOC (DCN_SEG3 + 0x001Eu)
#define REG_MPCC1_BG_R_CR (DCN_SEG3 + 0x001Fu)
#define REG_MPCC1_BG_G_Y (DCN_SEG3 + 0x0020u)
#define REG_MPCC1_BG_B_CB (DCN_SEG3 + 0x0021u)
#define REG_MPCC1_MEM_PWR_CTRL (DCN_SEG3 + 0x0022u)
#define REG_MPCC1_STATUS (DCN_SEG3 + 0x0023u)
#define REG_MPCC_OGAM1_CONTROL (DCN_SEG3 + 0x0106u)
#define REG_MPCC_OGAM1_GAMUT_MODE (DCN_SEG3 + 0x0151u)
#define REG_MPC_OUT1_MUX (DCN_SEG3 + 0x03DCu)
#define REG_MPC_OUT1_DENORM_CONTROL (DCN_SEG3 + 0x03DDu)
#define REG_MPC_OUT1_DENORM_CLAMP_G (DCN_SEG3 + 0x03DEu)
#define REG_MPC_OUT1_DENORM_CLAMP_B (DCN_SEG3 + 0x03DFu)
#define REG_MPC_OUT1_CSC_MODE (DCN_SEG3 + 0x03FEu)

#define MASK_OTG_PIXEL_RATE_DIV_OTG1 0x00000038u
#define MASK_DCCG_CNTL5_SYMCLKB 0x02080000u
#define MASK_DPPCLK_CTRL_DPP1 0x00000008u

#define DDC2_CLK_BIT 0x00000001u
#define DDC2_DATA_BIT 0x00000100u
#define DDC2_BOTH_BITS (DDC2_CLK_BIT | DDC2_DATA_BIT)
#define DDC2_AUX_PAD2_MODE 0x00010000u

#define HDMI_CTRL_MASK 0x313F741Fu
#define HDMI_CTRL_LTE_340 0x00010019u
#define HDMI_CTRL_GT_340 0x0001001Fu

#define VRAM_HDMI_STATIC_OFF 0x0E000000u
#define VRAM_HDMI_TRIPLE0_OFF 0x10000000u
#define VRAM_HDMI_SLOT_BYTES 0x02000000u
#define CRB_TOTAL_SEGS 28u
#define DET1_TARGET_SEGS 6u

#define PHX_HDMI_LOCK_PATH "/var/run/phxhdmi.lock"
#define PHX_HDMI_CONF_PATH "/etc/strixarc/hdmi.conf"
#define PHX_BOOT_PENDING_PATH "/var/db/phxboot.pending"

#define EDID_MAX_BYTES 512u
#define EDID_MAX_DTDS 16u

typedef struct {
    const char *name;
    uint8_t dig_idx;
    uint8_t phy_id;
    uint8_t pll_id;
    uint8_t ddc_idx;
    uint8_t hpd_idx;
    uint8_t hpd_gpio_bit;
    uint8_t crtc_idx;
} HDMI_PORT_PROFILE;

typedef struct {
    char name[32];
    uint32_t pixclk_khz;
    uint32_t refresh_mhz;
    uint32_t h_active;
    uint32_t h_fp;
    uint32_t h_sync;
    uint32_t h_total;
    uint32_t h_pol;
    uint32_t v_active;
    uint32_t v_fp;
    uint32_t v_sync;
    uint32_t v_total;
    uint32_t v_pol;
    uint32_t vstartup;
    uint32_t vupdate_off;
    uint32_t vupdate_width;
    uint32_t vready_off;
    uint8_t vic;
    bool scrambling;
} HdmiMode;

typedef struct {
    bool valid;
    uint32_t edid_len;
    uint8_t raw[EDID_MAX_BYTES];
    char mfg[4];
    char mon_name[16];
    uint16_t product_code;
    uint32_t ext_count_hdr;
    uint32_t ext_count_eeodb;
    uint32_t max_tmds_mhz;
    uint32_t min_v_hz;
    uint32_t max_v_hz;
    uint32_t min_h_khz;
    uint32_t max_h_khz;
    uint32_t max_pclk_mhz;
    bool has_hf_vsdb;
    bool scdc_present;
    bool has_vic97;
    bool has_vic16;
    bool has_vic63;
    bool has_vic64;
    bool has_displayid;
    uint8_t displayid_ver;
    uint32_t dtd_count;
    HdmiMode dtds[EDID_MAX_DTDS];
} EdidInfo;

typedef enum {
    SW_OK = 0,
    SW_ERR_AUX_MODE,
    SW_ERR_BUS_STUCK_LOW,
    SW_ERR_WRITE_FAIL,
    SW_ERR_START_FAIL,
    SW_ERR_SCL_TIMEOUT,
    SW_ERR_NACK,
    SW_ERR_STOP_FAIL,
    SW_ERR_BAD_HEADER,
    SW_ERR_BAD_CHECKSUM
} SwResult;

typedef struct {
    bool ack_ok;
    uint8_t sink_ver;
    uint8_t src_ver;
    uint8_t tmds_cfg;
    uint8_t scram_status;
    uint8_t status_flags0;
    uint8_t status_flags1;
    bool err_ok;
    bool err_csum_ok;
    uint16_t err_ch0;
    uint16_t err_ch1;
    uint16_t err_ch2;
    uint8_t valid_ch0;
    uint8_t valid_ch1;
    uint8_t valid_ch2;
} ScdcSnapshot;

typedef struct {
    uint32_t width_px;
    uint32_t height_px;
    uint32_t h_total;
    uint32_t v_total;
    uint32_t h_blank_start;
    uint32_t h_blank_end;
    uint32_t v_blank_start;
    uint32_t v_blank_end;
    uint32_t h_blank_reg;
    uint32_t v_blank_reg;
    uint32_t vstartup;
    uint32_t pclk_khz;
    bool enabled;
} Otg1Timing;

typedef struct {
    uint32_t (*rd)(void *ctx_ptr, uint32_t reg_addr);
    int (*wr)(void *ctx_ptr, uint32_t reg_addr, uint32_t reg_val);
    uint32_t (*vram_rd)(void *ctx_ptr, uint64_t byte_off);
    int (*vram_wr)(void *ctx_ptr, uint64_t byte_off, uint32_t reg_val);
    void (*delay_us)(void *ctx_ptr, uint32_t delay_usec);
    uint64_t (*now_ns)(void *ctx_ptr);
    int (*hdmi_state_io)(void *ctx_ptr, const struct phx_hdmi_state *in_state,
                         struct phx_hdmi_state *out_state);
    int (*hdmi_mode_req_io)(void *ctx_ptr, const struct phx_hdmi_mode_req *in_req,
                            struct phx_hdmi_mode_req *out_req);
    void (*ext_refresh_notify)(void *ctx_ptr, int refresh_val);
    void *ctx_ptr;
    uint64_t fb_mc_base;
    uint64_t fb_size;
    bool allow_pipe_write;
    bool allow_diag_write;
    uint32_t trace_seen;
    bool trace_inited;
} HwOps;

typedef struct {
    io_connect_t conn;
    uint32_t kext_build;
} LiveCtx;

extern const HdmiMode kMode1080p60;
extern const HdmiMode kMode1080p120;
extern const HdmiMode kMode1080p144;
extern const HdmiMode kMode1080p160;
extern const HdmiMode kMode1080p240;
extern const HdmiMode kMode2k120;
extern const HdmiMode kMode4k60;

void phx_put_le32(uint8_t *dst_buf, uint32_t word_val);
uint32_t phx_get_le32(const uint8_t *src_buf);
const char *phx_sw_res_name(SwResult res_code);

bool phx_is_blacklisted_reg(uint32_t reg_addr);
bool phx_reg_in_read_whitelist(uint32_t reg_addr);
uint32_t phx_safe_rd(const HwOps *ops_ptr, uint32_t reg_addr);
int phx_safe_wr(const HwOps *ops_ptr, uint32_t reg_addr, uint32_t reg_val);
int phx_safe_rmw(const HwOps *ops_ptr, uint32_t reg_addr, uint32_t bit_mask, uint32_t shifted_val);
bool phx_wait_mask_eq(const HwOps *ops_ptr, uint32_t reg_addr, uint32_t bit_mask, uint32_t want_val,
                      uint32_t step_us, uint32_t max_tries);

int phx_live_open(LiveCtx *live_ctx, HwOps *ops_ptr, bool allow_pipe_write);
void phx_live_close(LiveCtx *live_ctx);
bool phx_bootargs_has_noext(void);
void phx_notify_ext_refresh(void);
int phx_sysctl_set_int(const char *oid_name, int int_val);
bool phx_sysctl_get_int(const char *oid_name, int *out_val);
bool phx_sysctl_get_u64(const char *oid_name, uint64_t *out_val);
void phx_notify_ext_refresh_val(int refresh_val);
void phx_notify_fb_wake(void);
int phx_lock_acquire(const char *lock_path, uint32_t timeout_ms);
void phx_lock_release(int lock_fd);
bool phx_mode_load_saved(char *out_buf, size_t out_cap);
bool phx_mode_save(const char *mode_name);
const char *phx_strixarc_home(void);
void phx_build_home_path(char *out_buf, size_t out_cap, const char *rel_name);
const HDMI_PORT_PROFILE *phx_get_hdmi_port_profile(void);
bool phx_resolve_hdmi_port_profile(const char *spec_name, HDMI_PORT_PROFILE *out_profile);

int phx_hdmi_state_publish(const HwOps *ops_ptr, const struct phx_hdmi_state *in_state,
                           struct phx_hdmi_state *out_state);
int phx_hdmi_state_read(const HwOps *ops_ptr, struct phx_hdmi_state *out_state);
void phx_hdmi_state_v2_to_v1(const struct phx_hdmi_state *src_v2, struct phx_hdmi_state_v1 *out_v1);
int phx_hdmi_mode_req_query(const HwOps *ops_ptr, struct phx_hdmi_mode_req *out_req);
int phx_hdmi_mode_req_ack(const HwOps *ops_ptr, uint32_t ack_seq, bool ack_ok,
                          struct phx_hdmi_mode_req *out_req);
void phx_build_offline_state(struct phx_hdmi_state *out_state);
void phx_build_online_state(struct phx_hdmi_state *out_state, const HdmiMode *mode_ptr,
                            const EdidInfo *edid_ptr, uint32_t pitch_px,
                            bool scdc_ok, bool hubp_ready);

bool phx_hpd2_connected(const HwOps *ops_ptr);
SwResult phx_ddc2_read_edid(const HwOps *ops_ptr, uint8_t out_edid[EDID_MAX_BYTES], uint32_t *out_len);
int phx_scdc_write_config(const HwOps *ops_ptr, bool enable_scrambling, bool verify_match);
int phx_scdc_read_snapshot(const HwOps *ops_ptr, ScdcSnapshot *out_snap);

bool phx_edid_checksum_ok(const uint8_t *block_ptr);
bool phx_edid_parse(const uint8_t *raw_edid, uint32_t raw_len, EdidInfo *out_info);
void phx_edid_print_summary(const EdidInfo *edid_info);
bool phx_edid_select_mode(const EdidInfo *edid_info, const char *req_mode_name, HdmiMode *out_mode);
const HdmiMode *phx_find_preset_mode(const char *mode_name);
const char *phx_match_mode_name(uint32_t width, uint32_t height, uint32_t refresh_mhz);

void phx_build_avi_infoframe(const HdmiMode *mode_ptr, uint32_t out_dwords[9]);
bool phx_verify_avi_checksum(const uint32_t avi_words[9], uint8_t expect_vic);
int phx_link_off(HwOps *ops_ptr, bool reset_scdc);
int phx_link_program_single(HwOps *ops_ptr, const HdmiMode *mode_ptr);
int phx_link_bringup_with_heal(HwOps *ops_ptr, const HdmiMode *mode_ptr, bool *out_scdc_ok);
void phx_link_print_status(const HwOps *ops_ptr);

int phx_read_otg1_timing(const HwOps *ops_ptr, Otg1Timing *out_timing);
int phx_read_fb_mc_layout(const HwOps *ops_ptr, uint64_t *out_mc_base, uint64_t *out_fb_size);
int phx_hubp1_enable(const HwOps *ops_ptr, const HdmiMode *mode_ptr, uint32_t surf_bar_off,
                     uint32_t *out_pitch_px);
int phx_hubp1_disable(const HwOps *ops_ptr);
void phx_hubp1_print_status(const HwOps *ops_ptr);

#endif
