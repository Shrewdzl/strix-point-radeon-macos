#include "phxhdmi_common.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#define SW_QUARTER_US 6u
#define SW_SCL_TIMEOUT_US 15000u
#define SW_START_RETRIES 8u
#define SW_STOP_RETRIES 4u
#define SCDC_SLAVE_ADDR 0x54u
#define SCDC_WRITE_RETRIES 3u
#define EDID_SLAVE_ADDR 0x50u
#define EDID_SEG_ADDR 0x30u

const HdmiMode kMode1080p60 = {
    "1080p60", 148500u, 60000u,
    1920u, 88u, 44u, 2200u, 0u,
    1080u, 4u, 5u, 1125u, 0u,
    44u, 550u, 247u, 328u,
    16u, false
};

const HdmiMode kMode1080p120 = {
    "1080p120", 297000u, 120000u,
    1920u, 88u, 44u, 2200u, 0u,
    1080u, 4u, 5u, 1125u, 0u,
    44u, 550u, 247u, 328u,
    63u, false
};

const HdmiMode kMode1080p144 = {
    "1080p144", 329472u, 144000u,
    1920u, 8u, 32u, 2000u, 0u,
    1080u, 50u, 8u, 1144u, 1u,
    60u, 550u, 247u, 328u,
    0u, false
};

const HdmiMode kMode1080p160 = {
    "1080p160", 368640u, 160000u,
    1920u, 8u, 32u, 2000u, 0u,
    1080u, 58u, 8u, 1152u, 1u,
    68u, 550u, 247u, 328u,
    0u, true
};

const HdmiMode kMode1080p240 = {
    "1080p240", 568800u, 240000u,
    1920u, 8u, 32u, 2000u, 0u,
    1080u, 91u, 8u, 1185u, 1u,
    101u, 550u, 247u, 328u,
    0u, true
};

const HdmiMode kMode2k120 = {
    "2k120", 497750u, 119998u,
    2560u, 48u, 32u, 2720u, 0u,
    1440u, 3u, 5u, 1525u, 1u,
    84u, 550u, 247u, 328u,
    0u, true
};

const HdmiMode kMode4k60 = {
    "4k60", 594000u, 60000u,
    3840u, 176u, 88u, 4400u, 0u,
    2160u, 8u, 10u, 2250u, 0u,
    86u, 550u, 247u, 328u,
    97u, true
};

typedef struct {
    uint32_t reg_addr;
    uint32_t allowed_mask;
    bool diag_only;
} WriteRule;

typedef struct {
    const HwOps *ops_ptr;
    uint32_t saved_mask;
    uint32_t saved_val_a;
    uint32_t saved_en;
    uint32_t cur_en_cache;
    uint32_t quarter_us;
    bool opened;
} Ddc2SwBus;

static const uint32_t kReadOnlyRegs[] = {
    REG_DENTIST_DISPCLK_CNTL,
    REG_DCCG_GATE_DISABLE_CNTL2,
    REG_DCCG_GATE_DISABLE_CNTL6,
    REG_OTG1_PHYPLL_PIXEL_RATE,
    REG_DOMAIN1_PG_STATUS,
    REG_DMCUB_R4_OFF,
    REG_DMCUB_R4_OFF_HI,
    REG_DMCUB_CW5_BASE,
    REG_DMCUB_CW5_TOP,
    REG_DMCUB_CW5_OFF,
    REG_DMCUB_CW5_OFF_HI,
    REG_DMCUB_INBOX1_BASE,
    REG_DMCUB_INBOX1_SIZE,
    REG_DMCUB_INBOX1_RPTR,
    REG_DMCUB_SCRATCH0,
    REG_DMCUB_SCRATCH1,
    REG_DMCUB_CNTL,
    REG_DCN_VM_FB_LOCATION_BASE,
    REG_DCN_VM_FB_LOCATION_TOP,
    REG_DCHUBBUB_COMPBUF_CTRL,
    REG_DCHUBBUB_DET0_CTRL,
    REG_HUBP0_DCSURF_ADDR_CONFIG,
    REG_HUBP0_DCHUBP_REQ_SIZE_CONFIG,
    REG_HUBP0_DCHUBP_CNTL,
    REG_HUBPREQ0_PRIMARY_SURF_ADDR,
    REG_HUBPREQ0_PRIMARY_SURF_ADDR_HI,
    REG_HUBPREQ1_EARLIEST_INUSE,
    REG_HUBPREQ1_EARLIEST_INUSE_HI,
    REG_HUBPREQ1_STATUS_REG0,
    REG_HUBPRET1_READ_LINE_VALUE,
    REG_HUBPRET1_READ_LINE_STATUS,
    REG_DPG1_STATUS,
    REG_OTG1_STATUS,
    REG_OTG1_STATUS_POSITION,
    REG_OTG1_STATUS_FRAME_COUNT,
    REG_OTG1_DOUBLE_BUFFER_CONTROL,
    REG_OTG1_MASTER_EN,
    REG_OTG1_GLOBAL_SYNC_STATUS,
    REG_HPD1_INT_STATUS,
    REG_DIG1_OUTPUT_CRC_RES,
    REG_DIG1_FIFO_CTRL1,
    REG_DIG1_HDMI_STATUS,
    REG_DIG1_BE_EN_CNTL,
    REG_UNIPHYB_XBAR_CNTL,
    REG_DC_GPIO_DDC1_Y,
    REG_DC_GPIO_DDC2_Y,
    REG_DC_GPIO_DDC3_Y,
    REG_DC_GPIO_DDC4_Y,
    REG_DC_GPIO_HPD_Y,
    REG_MPCC1_STATUS,
};

static const WriteRule kWriteRules[] = {
    {REG_PHYPLLB_PIXCLK_RESYNC_CNTL, 0xFFFFFFFFu, false},
    {REG_DCCG_GATE_DISABLE_CNTL5, MASK_DCCG_CNTL5_SYMCLKB, false},
    {REG_OTG_PIXEL_RATE_DIV, MASK_OTG_PIXEL_RATE_DIV_OTG1, false},
    {REG_OTG1_PIXEL_RATE_CNTL, 0xFFFFFFFFu, false},
    {REG_DPPCLK1_DTO_PARAM, 0xFFFFFFFFu, false},
    {REG_SYMCLKB_CLOCK_ENABLE, 0xFFFFFFFFu, false},
    {REG_DPPCLK_CTRL, MASK_DPPCLK_CTRL_DPP1, false},
    {REG_DMCUB_INBOX1_WPTR, 0xFFFFFFFFu, false},
    {REG_DCHUBBUB_DET1_CTRL, 0xFFFFFFFFu, false},
    {REG_VTG1_CONTROL, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCSURF_SURFACE_CONFIG, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCSURF_ADDR_CONFIG, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCSURF_TILING_CONFIG, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCSURF_PRI_VP_START, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCSURF_PRI_VP_DIM, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCSURF_PRI_VP_START_C, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCSURF_PRI_VP_DIM_C, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCSURF_SEC_VP_START, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCSURF_SEC_VP_DIM, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCHUBP_REQ_SIZE_CONFIG, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCHUBP_REQ_SIZE_CONFIG_C, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCHUBP_CNTL, 0xFFFFFFFFu, false},
    {REG_HUBP1_HUBP_CLK_CNTL, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCHUBP_VMPG_CONFIG, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCHUBP_MALL_CONFIG, 0xFFFFFFFFu, false},
    {REG_HUBP1_DCHUBP_MALL_SUB_VP, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_SURFACE_PITCH, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_SURFACE_PITCH_C, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_VMID_SETTINGS_0, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_PRIMARY_SURF_ADDR, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_PRIMARY_SURF_ADDR_HI, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_PRIMARY_META_ADDR, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_PRIMARY_META_ADDR_HI, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_SURFACE_CONTROL, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_FLIP_CONTROL, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_EXPANSION_MODE, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_TTU_QOS_WM, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_GLOBAL_TTU_CNTL, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_SURF0_TTU_CNTL0, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_SURF0_TTU_CNTL1, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_VM_SYS_APERTURE_LO, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_VM_SYS_APERTURE_HI, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_BLANK_OFFSET_0, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_BLANK_OFFSET_1, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_DST_DIMENSIONS, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_DST_AFTER_SCALER, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_PREFETCH_SETTINGS, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_PREFETCH_SETTINGS_C, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_VBLANK_PARAM_0, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_VBLANK_PARAM_1, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_VBLANK_PARAM_2, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_VBLANK_PARAM_3, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_VBLANK_PARAM_4, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_FLIP_PARAM_0, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_FLIP_PARAM_1, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_FLIP_PARAM_2, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_NOM_PARAM_0, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_NOM_PARAM_1, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_NOM_PARAM_4, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_NOM_PARAM_5, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_PER_LINE_DELIV_PRE, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_PER_LINE_DELIV, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_CURSOR_SETTINGS, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_REF_FREQ_TO_PIX, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_DST_Y_DELTA_LIMIT, 0xFFFFFFFFu, false},
    {REG_HUBPREQ1_MEM_PWR_CTRL, 0xFFFFFFFFu, false},
    {REG_HUBPRET1_CONTROL, 0xFFFFFFFFu, false},
    {REG_HUBPRET1_MEM_PWR_CTRL, 0xFFFFFFFFu, false},
    {REG_CURSOR0_1_CONTROL, 0xFFFFFFFFu, false},
    {REG_DPP_TOP1_DPP_CONTROL, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_PIXEL_FORMAT, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_FORMAT_CONTROL, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_FP_BIAS_R, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_FP_BIAS_G, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_FP_BIAS_B, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_FP_SCALE_R, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_FP_SCALE_G, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_FP_SCALE_B, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_PRE_DEALPHA, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_PRE_CSC_MODE, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_PRE_DEGAM, 0xFFFFFFFFu, false},
    {REG_CNVC_CFG1_PRE_REALPHA, 0xFFFFFFFFu, false},
    {REG_CNVC_CUR1_CURSOR0_CONTROL, 0xFFFFFFFFu, false},
    {REG_DSCL1_SCL_MODE, 0xFFFFFFFFu, false},
    {REG_DSCL1_SCL_TAP_CONTROL, 0xFFFFFFFFu, false},
    {REG_DSCL1_DSCL_CONTROL, 0xFFFFFFFFu, false},
    {REG_DSCL1_HORZ_SCALE_RATIO, 0xFFFFFFFFu, false},
    {REG_DSCL1_HORZ_INIT, 0xFFFFFFFFu, false},
    {REG_DSCL1_VERT_SCALE_RATIO, 0xFFFFFFFFu, false},
    {REG_DSCL1_VERT_INIT, 0xFFFFFFFFu, false},
    {REG_DSCL1_EXT_OVERSCAN_LR, 0xFFFFFFFFu, false},
    {REG_DSCL1_EXT_OVERSCAN_TB, 0xFFFFFFFFu, false},
    {REG_DSCL1_OTG_H_BLANK, 0xFFFFFFFFu, false},
    {REG_DSCL1_OTG_V_BLANK, 0xFFFFFFFFu, false},
    {REG_DSCL1_RECOUT_START, 0xFFFFFFFFu, false},
    {REG_DSCL1_RECOUT_SIZE, 0xFFFFFFFFu, false},
    {REG_DSCL1_MPC_SIZE, 0xFFFFFFFFu, false},
    {REG_DSCL1_LB_MEMORY_CTRL, 0xFFFFFFFFu, false},
    {REG_DSCL1_MEM_PWR_CTRL, 0xFFFFFFFFu, false},
    {REG_DSCL1_OBUF_CONTROL, 0xFFFFFFFFu, false},
    {REG_DSCL1_OBUF_MEM_PWR_CTRL, 0xFFFFFFFFu, false},
    {REG_CM1_CM_CONTROL, 0xFFFFFFFFu, false},
    {REG_CM1_POST_CSC_CONTROL, 0xFFFFFFFFu, false},
    {REG_CM1_GAMUT_REMAP_CONTROL, 0xFFFFFFFFu, false},
    {REG_CM1_GAMCOR_CONTROL, 0xFFFFFFFFu, false},
    {REG_CM1_HDR_MULT_COEF, 0xFFFFFFFFu, false},
    {REG_FMT1_DYNAMIC_EXP_CNTL, 0xFFFFFFFFu, false},
    {REG_FMT1_CONTROL, 0xFFFFFFFFu, false},
    {REG_FMT1_BIT_DEPTH_CONTROL, 0xFFFFFFFFu, false},
    {REG_FMT1_CLAMP_CNTL, 0xFFFFFFFFu, false},
    {REG_FMT1_422_CONTROL, 0xFFFFFFFFu, false},
    {REG_DPG1_CONTROL, 0xFFFFFFFFu, false},
    {REG_DPG1_RAMP_CONTROL, 0xFFFFFFFFu, false},
    {REG_DPG1_DIMENSIONS, 0xFFFFFFFFu, false},
    {REG_DPG1_COLOUR_R_CR, 0xFFFFFFFFu, false},
    {REG_DPG1_COLOUR_G_Y, 0xFFFFFFFFu, false},
    {REG_DPG1_COLOUR_B_CB, 0xFFFFFFFFu, false},
    {REG_DPG1_OFFSET_SEGMENT, 0xFFFFFFFFu, false},
    {REG_OPPBUF1_CONTROL, 0xFFFFFFFFu, false},
    {REG_OPP_PIPE1_CONTROL, 0xFFFFFFFFu, false},
    {REG_ODM1_INPUT_GLOBAL_CONTROL, 0xFFFFFFFFu, false},
    {REG_ODM1_DATA_SOURCE_SELECT, 0xFFFFFFFFu, false},
    {REG_ODM1_DATA_FORMAT_CONTROL, 0xFFFFFFFFu, false},
    {REG_ODM1_INPUT_CLOCK_CONTROL, 0xFFFFFFFFu, false},
    {REG_ODM1_MEMORY_CONFIG, 0xFFFFFFFFu, false},
    {REG_OTG1_H_TOTAL, 0xFFFFFFFFu, false},
    {REG_OTG1_H_BLANK_START_END, 0xFFFFFFFFu, false},
    {REG_OTG1_H_SYNC_A, 0xFFFFFFFFu, false},
    {REG_OTG1_H_SYNC_A_CNTL, 0xFFFFFFFFu, false},
    {REG_OTG1_H_TIMING_CNTL, 0xFFFFFFFFu, false},
    {REG_OTG1_V_TOTAL, 0xFFFFFFFFu, false},
    {REG_OTG1_V_TOTAL_MIN, 0xFFFFFFFFu, false},
    {REG_OTG1_V_TOTAL_MAX, 0xFFFFFFFFu, false},
    {REG_OTG1_V_TOTAL_CONTROL, 0xFFFFFFFFu, false},
    {REG_OTG1_V_COUNT_STOP_CONTROL, 0xFFFFFFFFu, false},
    {REG_OTG1_V_COUNT_STOP_CONTROL2, 0xFFFFFFFFu, false},
    {REG_OTG1_V_BLANK_START_END, 0xFFFFFFFFu, false},
    {REG_OTG1_V_SYNC_A, 0xFFFFFFFFu, false},
    {REG_OTG1_V_SYNC_A_CNTL, 0xFFFFFFFFu, false},
    {REG_OTG1_CONTROL, 0xFFFFFFFFu, false},
    {REG_OTG1_INTERLACE_CONTROL, 0xFFFFFFFFu, false},
    {REG_OTG1_STEREO_CONTROL, 0xFFFFFFFFu, false},
    {REG_OTG1_STATIC_SCREEN_CONTROL, 0xFFFFFFFFu, false},
    {REG_OTG1_3D_STRUCTURE_CONTROL, 0xFFFFFFFFu, false},
    {REG_OTG1_CLOCK_CONTROL, 0xFFFFFFFFu, false},
    {REG_OTG1_VSTARTUP_PARAM, 0xFFFFFFFFu, false},
    {REG_OTG1_VUPDATE_PARAM, 0xFFFFFFFFu, false},
    {REG_OTG1_VREADY_PARAM, 0xFFFFFFFFu, false},
    {REG_OTG1_MASTER_UPDATE_LOCK, 0xFFFFFFFFu, false},
    {REG_DIG1_STREAM_MAPPER_CONTROL, 0xFFFFFFFFu, false},
    {REG_VPG1_PACKET_ACCESS_CTRL, 0xFFFFFFFFu, false},
    {REG_VPG1_PACKET_DATA, 0xFFFFFFFFu, false},
    {REG_VPG1_GSP_FRAME_UPDATE, 0xFFFFFFFFu, false},
    {REG_VPG1_GSP_IMMED_UPDATE, 0xFFFFFFFFu, false},
    {REG_VPG1_GENERIC_STATUS, 0xFFFFFFFFu, false},
    {REG_VPG1_MEM_PWR, 0x00000011u, false},
    {REG_AFMT1_INFOFRAME_CONTROL0, 0xFFFFFFFFu, false},
    {REG_AFMT1_MEM_PWR, 0x00000031u, false},
    {REG_DME1_CONTROL, 0xFFFFFFFFu, false},
    {REG_DIG1_FE_CNTL, 0xFFFFFFFFu, false},
    {REG_DIG1_FE_CLK_CNTL, 0xFFFFFFFFu, false},
    {REG_DIG1_FE_EN_CNTL, 0xFFFFFFFFu, false},
    {REG_DIG1_OUTPUT_CRC_CNTL, 0xFFFFFFFFu, true},
    {REG_DIG1_CLOCK_PATTERN, 0xFFFFFFFFu, false},
    {REG_DIG1_FIFO_CTRL0, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_CONTROL, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_VBI_PKT_CTRL, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_INFO_CTRL0, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_INFO_CTRL1, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GEN_PKT_CTRL0, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GEN_PKT_CTRL6, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GC, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GEN_PKT_CTRL1, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GEN_PKT_CTRL2, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GEN_PKT_CTRL3, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GEN_PKT_CTRL4, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GEN_PKT_CTRL7, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GEN_PKT_CTRL8, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GEN_PKT_CTRL9, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_GEN_PKT_CTRL10, 0xFFFFFFFFu, false},
    {REG_DIG1_HDMI_DB_CONTROL, 0xFFFFFFFFu, false},
    {REG_DIG1_AFMT_CNTL, 0xFFFFFFFFu, false},
    {REG_DIG1_BE_CLK_CNTL, 0xFFFFFFFFu, false},
    {REG_DIG1_BE_CNTL, 0xFFFFFFFFu, false},
    {REG_DC_GPIO_DDC1_MASK, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC1_A, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC1_EN, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC2_MASK, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC2_A, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC2_EN, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC3_MASK, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC3_A, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC3_EN, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC4_MASK, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC4_A, DDC2_BOTH_BITS, true},
    {REG_DC_GPIO_DDC4_EN, DDC2_BOTH_BITS, true},
    {REG_MPCC1_TOP_SEL, 0xFFFFFFFFu, false},
    {REG_MPCC1_BOT_SEL, 0xFFFFFFFFu, false},
    {REG_MPCC1_OPP_ID, 0xFFFFFFFFu, false},
    {REG_MPCC1_CONTROL, 0xFFFFFFFFu, false},
    {REG_MPCC1_SM_CONTROL, 0xFFFFFFFFu, false},
    {REG_MPCC1_UPDATE_LOCK_SEL, 0xFFFFFFFFu, false},
    {REG_MPCC1_TOP_GAIN, 0xFFFFFFFFu, false},
    {REG_MPCC1_BOT_GAIN_INSIDE, 0xFFFFFFFFu, false},
    {REG_MPCC1_BOT_GAIN_OUTSIDE, 0xFFFFFFFFu, false},
    {REG_MPCC1_MOVABLE_CM_LOC, 0xFFFFFFFFu, false},
    {REG_MPCC1_BG_R_CR, 0xFFFFFFFFu, false},
    {REG_MPCC1_BG_G_Y, 0xFFFFFFFFu, false},
    {REG_MPCC1_BG_B_CB, 0xFFFFFFFFu, false},
    {REG_MPCC1_MEM_PWR_CTRL, 0xFFFFFFFFu, false},
    {REG_MPCC_OGAM1_CONTROL, 0xFFFFFFFFu, false},
    {REG_MPCC_OGAM1_GAMUT_MODE, 0xFFFFFFFFu, false},
    {REG_MPC_OUT1_MUX, 0xFFFFFFFFu, false},
    {REG_MPC_OUT1_DENORM_CONTROL, 0xFFFFFFFFu, false},
    {REG_MPC_OUT1_DENORM_CLAMP_G, 0xFFFFFFFFu, false},
    {REG_MPC_OUT1_DENORM_CLAMP_B, 0xFFFFFFFFu, false},
    {REG_MPC_OUT1_CSC_MODE, 0xFFFFFFFFu, false},
};

void phx_put_le32(uint8_t *dst_buf, uint32_t word_val) {
    dst_buf[0] = (uint8_t)(word_val & 0xFFu);
    dst_buf[1] = (uint8_t)((word_val >> 8) & 0xFFu);
    dst_buf[2] = (uint8_t)((word_val >> 16) & 0xFFu);
    dst_buf[3] = (uint8_t)((word_val >> 24) & 0xFFu);
}

uint32_t phx_get_le32(const uint8_t *src_buf) {
    return (uint32_t)src_buf[0] |
           ((uint32_t)src_buf[1] << 8) |
           ((uint32_t)src_buf[2] << 16) |
           ((uint32_t)src_buf[3] << 24);
}

const char *phx_sw_res_name(SwResult res_code) {
    switch (res_code) {
    case SW_OK: return "OK";
    case SW_ERR_AUX_MODE: return "AUX_MODE";
    case SW_ERR_BUS_STUCK_LOW: return "BUS_STUCK_LOW";
    case SW_ERR_WRITE_FAIL: return "WRITE_FAIL";
    case SW_ERR_START_FAIL: return "START_FAIL";
    case SW_ERR_SCL_TIMEOUT: return "SCL_TIMEOUT";
    case SW_ERR_NACK: return "NACK";
    case SW_ERR_STOP_FAIL: return "STOP_FAIL";
    case SW_ERR_BAD_HEADER: return "BAD_HEADER";
    case SW_ERR_BAD_CHECKSUM: return "BAD_CHECKSUM";
    }
    return "UNKNOWN";
}

bool phx_is_blacklisted_reg(uint32_t reg_addr) {
    if (reg_addr == 0x00124u || reg_addr == 0x0397Au || reg_addr == 0x0397Bu) {
        return true;
    }
    if (reg_addr == 0x0539Eu || reg_addr == 0x053A0u || reg_addr == 0x094DDu) {
        return true;
    }
    if (reg_addr == 0x05DDDu || reg_addr == 0x05DDEu || reg_addr == 0x05D30u) {
        return true;
    }
    if (reg_addr >= 0x05358u && reg_addr <= 0x05372u) {
        return true;
    }
    if (reg_addr >= 0x053A4u && reg_addr <= 0x053AFu) {
        return true;
    }
    if (reg_addr >= 0x05D90u && reg_addr <= 0x05D93u) {
        return true;
    }
    if (reg_addr >= 0x03AA5u && reg_addr <= 0x03B41u) {
        return true;
    }
    if (reg_addr >= 0x04185u && reg_addr <= 0x04247u) {
        return true;
    }
    if (reg_addr >= 0x04CD9u && reg_addr <= 0x04D58u) {
        return true;
    }
    if (reg_addr >= 0x04FEAu && reg_addr <= 0x05060u) {
        return true;
    }
    if (reg_addr >= 0x05580u && reg_addr <= 0x0564Bu) {
        return true;
    }
    if (reg_addr >= 0x09000u && reg_addr <= 0x0900Eu) {
        return true;
    }
    return false;
}

static const WriteRule *lookup_write_rule(uint32_t reg_addr) {
    size_t rule_cnt = sizeof(kWriteRules) / sizeof(kWriteRules[0]);
    for (size_t rule_idx = 0u; rule_idx < rule_cnt; rule_idx++) {
        if (kWriteRules[rule_idx].reg_addr == reg_addr) {
            return &kWriteRules[rule_idx];
        }
    }
    return NULL;
}

bool phx_reg_in_read_whitelist(uint32_t reg_addr) {
    if (lookup_write_rule(reg_addr) != NULL) {
        return true;
    }
    size_t ro_cnt = sizeof(kReadOnlyRegs) / sizeof(kReadOnlyRegs[0]);
    for (size_t ro_idx = 0u; ro_idx < ro_cnt; ro_idx++) {
        if (kReadOnlyRegs[ro_idx] == reg_addr) {
            return true;
        }
    }
    return false;
}

static bool write_permitted(const HwOps *ops_ptr, const WriteRule *rule_ptr) {
    if (rule_ptr == NULL) {
        return false;
    }
    if (rule_ptr->diag_only) {
        return ops_ptr->allow_diag_write || ops_ptr->allow_pipe_write;
    }
    return ops_ptr->allow_pipe_write;
}

uint32_t phx_safe_rd(const HwOps *ops_ptr, uint32_t reg_addr) {
    if (!phx_reg_in_read_whitelist(reg_addr)) {
        fprintf(stderr, "SAFETY BLOCK: refused read of reg 0x%05x\n", reg_addr);
        return 0xFFFFFFFFu;
    }
    return ops_ptr->rd(ops_ptr->ctx_ptr, reg_addr);
}

int phx_safe_wr(const HwOps *ops_ptr, uint32_t reg_addr, uint32_t reg_val) {
    if (phx_is_blacklisted_reg(reg_addr)) {
        fprintf(stderr, "SAFETY BLOCK: blacklisted write to reg 0x%05x val=0x%08x\n",
                reg_addr, reg_val);
        return -99;
    }
    const WriteRule *rule_ptr = lookup_write_rule(reg_addr);
    if (!write_permitted(ops_ptr, rule_ptr) || rule_ptr->allowed_mask != 0xFFFFFFFFu) {
        fprintf(stderr, "SAFETY BLOCK: refused full write to reg 0x%05x val=0x%08x\n",
                reg_addr, reg_val);
        return -99;
    }
    return ops_ptr->wr(ops_ptr->ctx_ptr, reg_addr, reg_val);
}

int phx_safe_rmw(const HwOps *ops_ptr, uint32_t reg_addr, uint32_t bit_mask, uint32_t shifted_val) {
    if (phx_is_blacklisted_reg(reg_addr)) {
        fprintf(stderr, "SAFETY BLOCK: blacklisted rmw to reg 0x%05x\n", reg_addr);
        return -99;
    }
    const WriteRule *rule_ptr = lookup_write_rule(reg_addr);
    if (!write_permitted(ops_ptr, rule_ptr) || rule_ptr->allowed_mask == 0u) {
        fprintf(stderr, "SAFETY BLOCK: refused rmw to reg 0x%05x\n", reg_addr);
        return -99;
    }
    if ((bit_mask & ~rule_ptr->allowed_mask) != 0u) {
        fprintf(stderr, "SAFETY BLOCK: refused rmw outside mask on reg 0x%05x mask=0x%08x allowed=0x%08x\n",
                reg_addr, bit_mask, rule_ptr->allowed_mask);
        return -98;
    }
    uint32_t cur_val = phx_safe_rd(ops_ptr, reg_addr);
    uint32_t next_val = (cur_val & ~bit_mask) | (shifted_val & bit_mask);
    if (rule_ptr->allowed_mask != 0xFFFFFFFFu && next_val == cur_val) {
        return 0;
    }
    return ops_ptr->wr(ops_ptr->ctx_ptr, reg_addr, next_val);
}

bool phx_wait_mask_eq(const HwOps *ops_ptr, uint32_t reg_addr, uint32_t bit_mask, uint32_t want_val,
                      uint32_t step_us, uint32_t max_tries) {
    for (uint32_t try_idx = 0u; try_idx < max_tries; try_idx++) {
        if ((phx_safe_rd(ops_ptr, reg_addr) & bit_mask) == want_val) {
            return true;
        }
        ops_ptr->delay_us(ops_ptr->ctx_ptr, step_us);
    }
    return false;
}

static uint32_t live_rd(void *vctx_ptr, uint32_t reg_addr) {
    LiveCtx *live_ctx = (LiveCtx *)vctx_ptr;
    uint64_t in_args[3] = {reg_addr, 1u, 0xFFFFFFFFull};
    uint32_t out_val = 0u;
    size_t out_sz = sizeof(out_val);
    kern_return_t call_ret = IOConnectCallMethod(live_ctx->conn, PHX_SEL_READREGS, in_args, 3u,
                                                 NULL, 0u, NULL, NULL, &out_val, &out_sz);
    if (call_ret != KERN_SUCCESS) {
        fprintf(stderr, "rreg 0x%05x failed: kr=0x%x\n", reg_addr, call_ret);
        return 0xFFFFFFFFu;
    }
    return out_val;
}

static int live_wr(void *vctx_ptr, uint32_t reg_addr, uint32_t reg_val) {
    LiveCtx *live_ctx = (LiveCtx *)vctx_ptr;
    uint64_t in_args[2] = {reg_addr, reg_val};
    uint64_t out_args[1] = {0u};
    uint32_t out_cnt = 1u;
    kern_return_t call_ret = IOConnectCallScalarMethod(live_ctx->conn, PHX_SEL_DBG_WRITE_REG,
                                                       in_args, 2u, out_args, &out_cnt);
    if (call_ret != KERN_SUCCESS) {
        fprintf(stderr, "wreg 0x%05x=0x%08x failed: kr=0x%x\n", reg_addr, reg_val, call_ret);
        return -1;
    }
    return 0;
}

static uint32_t live_vram_rd(void *vctx_ptr, uint64_t byte_off) {
    LiveCtx *live_ctx = (LiveCtx *)vctx_ptr;
    uint64_t in_args[2] = {byte_off, 1u};
    uint32_t out_val = 0u;
    size_t out_sz = sizeof(out_val);
    kern_return_t call_ret = IOConnectCallMethod(live_ctx->conn, PHX_SEL_DBG_VRAM_READ, in_args, 2u,
                                                 NULL, 0u, NULL, NULL, &out_val, &out_sz);
    if (call_ret != KERN_SUCCESS) {
        fprintf(stderr, "vram_rd 0x%llx failed: kr=0x%x\n", (unsigned long long)byte_off, call_ret);
        return 0xFFFFFFFFu;
    }
    return out_val;
}

static int live_vram_wr(void *vctx_ptr, uint64_t byte_off, uint32_t reg_val) {
    LiveCtx *live_ctx = (LiveCtx *)vctx_ptr;
    uint64_t in_args[2] = {byte_off, reg_val};
    kern_return_t call_ret = IOConnectCallScalarMethod(live_ctx->conn, PHX_SEL_DBG_VRAM_WRITE,
                                                       in_args, 2u, NULL, NULL);
    if (call_ret != KERN_SUCCESS) {
        fprintf(stderr, "vram_wr 0x%llx=0x%08x failed: kr=0x%x\n",
                (unsigned long long)byte_off, reg_val, call_ret);
        return -1;
    }
    return 0;
}

static void live_delay_us(void *vctx_ptr, uint32_t delay_usec) {
    (void)vctx_ptr;
    if (delay_usec > 0u) {
        usleep(delay_usec);
    }
}

static uint64_t live_now_ns(void *vctx_ptr) {
    (void)vctx_ptr;
    struct timespec ts_now;
    clock_gettime(CLOCK_MONOTONIC, &ts_now);
    return (uint64_t)ts_now.tv_sec * 1000000000ull + (uint64_t)ts_now.tv_nsec;
}

static int live_hdmi_state_io(void *vctx_ptr, const struct phx_hdmi_state *in_state,
                              struct phx_hdmi_state *out_state) {
    LiveCtx *live_ctx = (LiveCtx *)vctx_ptr;
    size_t in_sz = in_state ? sizeof(*in_state) : 0u;
    size_t out_sz = out_state ? sizeof(*out_state) : 0u;
    kern_return_t call_ret = IOConnectCallStructMethod(live_ctx->conn, PHXN_SEL_DBG_HDMI_STATE,
                                                       in_state, in_sz,
                                                       out_state, out_state ? &out_sz : NULL);
    if (call_ret == kIOReturnBadArgument) {
        struct phx_hdmi_state_v1 in_v1;
        struct phx_hdmi_state_v1 out_v1;
        const struct phx_hdmi_state_v1 *in_v1_ptr = NULL;
        size_t in_v1_sz = 0u;
        size_t out_v1_sz = 0u;
        if (in_state) {
            phx_hdmi_state_v2_to_v1(in_state, &in_v1);
            in_v1_ptr = &in_v1;
            in_v1_sz = sizeof(in_v1);
        }
        if (out_state) {
            memset(&out_v1, 0, sizeof(out_v1));
            out_v1_sz = sizeof(out_v1);
        }
        call_ret = IOConnectCallStructMethod(live_ctx->conn, PHXN_SEL_DBG_HDMI_STATE,
                                             in_v1_ptr, in_v1_sz,
                                             out_state ? &out_v1 : NULL,
                                             out_state ? &out_v1_sz : NULL);
        if (call_ret == KERN_SUCCESS && out_state) {
            memset(out_state, 0, sizeof(*out_state));
            memcpy(out_state, &out_v1, sizeof(out_v1));
        }
    }
    if (call_ret == kIOReturnBadArgument || call_ret == kIOReturnUnsupported) {
        fprintf(stderr, "INFO: PHXN_SEL_DBG_HDMI_STATE(115) unavailable (kr=0x%x, kext_build=%u)\n",
                call_ret, live_ctx->kext_build);
        return 1;
    }
    if (call_ret != KERN_SUCCESS) {
        fprintf(stderr, "WARN: PHXN_SEL_DBG_HDMI_STATE(115) failed kr=0x%x\n", call_ret);
        return -1;
    }
    return 0;
}

static int live_hdmi_mode_req_io(void *vctx_ptr, const struct phx_hdmi_mode_req *in_req,
                                 struct phx_hdmi_mode_req *out_req) {
    LiveCtx *live_ctx = (LiveCtx *)vctx_ptr;
    size_t in_sz = in_req ? sizeof(*in_req) : 0u;
    size_t out_sz = out_req ? sizeof(*out_req) : 0u;
    kern_return_t call_ret = IOConnectCallStructMethod(live_ctx->conn, PHXN_SEL_DBG_HDMI_MODE_REQ,
                                                       in_req, in_sz,
                                                       out_req, out_req ? &out_sz : NULL);
    if (call_ret == kIOReturnBadArgument || call_ret == kIOReturnUnsupported) {
        return 1;
    }
    if (call_ret != KERN_SUCCESS) {
        return -1;
    }
    return 0;
}

static void live_ext_refresh_notify(void *vctx_ptr, int refresh_val) {
    (void)vctx_ptr;
    phx_notify_ext_refresh_val(refresh_val);
}

static bool read_u64_prop(io_service_t svc_obj, CFStringRef prop_key, uint64_t *out_val) {
    CFTypeRef prop_ref = IORegistryEntryCreateCFProperty(svc_obj, prop_key, kCFAllocatorDefault, 0u);
    if (!prop_ref) {
        return false;
    }
    bool read_ok = false;
    if (CFGetTypeID(prop_ref) == CFNumberGetTypeID()) {
        long long raw_val = 0;
        if (CFNumberGetValue((CFNumberRef)prop_ref, kCFNumberLongLongType, &raw_val)) {
            *out_val = (uint64_t)raw_val;
            read_ok = true;
        }
    }
    CFRelease(prop_ref);
    return read_ok;
}

int phx_live_open(LiveCtx *live_ctx, HwOps *ops_ptr, bool allow_pipe_write) {
    memset(live_ctx, 0, sizeof(*live_ctx));
    memset(ops_ptr, 0, sizeof(*ops_ptr));
    io_service_t svc_obj = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PhxBringup"));
    if (!svc_obj) {
        fprintf(stderr, "PhxBringup service not found\n");
        return -1;
    }
    uint64_t mc_val = 0x8000000000ull;
    uint64_t sz_val = 0x80000000ull;
    (void)read_u64_prop(svc_obj, CFSTR("phx-fb-mc-base"), &mc_val);
    (void)read_u64_prop(svc_obj, CFSTR("phx-fb-size"), &sz_val);
    kern_return_t open_ret = IOServiceOpen(svc_obj, mach_task_self(), PHX_UC_TYPE, &live_ctx->conn);
    IOObjectRelease(svc_obj);
    if (open_ret != KERN_SUCCESS) {
        fprintf(stderr, "IOServiceOpen(PhxBringup) failed: kr=0x%x\n", open_ret);
        return -2;
    }
    uint64_t hello_in[2] = {1u, 0u};
    uint64_t hello_out[4] = {0u, 0u, 0u, 0u};
    uint32_t hello_cnt = 4u;
    kern_return_t hello_ret = IOConnectCallScalarMethod(live_ctx->conn, PHX_SEL_HELLO,
                                                        hello_in, 2u, hello_out, &hello_cnt);
    if (hello_ret != KERN_SUCCESS) {
        IOServiceClose(live_ctx->conn);
        live_ctx->conn = IO_OBJECT_NULL;
        fprintf(stderr, "PHX_SEL_HELLO failed: kr=0x%x\n", hello_ret);
        return -3;
    }
    live_ctx->kext_build = (uint32_t)hello_out[1];
    ops_ptr->rd = live_rd;
    ops_ptr->wr = live_wr;
    ops_ptr->vram_rd = live_vram_rd;
    ops_ptr->vram_wr = live_vram_wr;
    ops_ptr->delay_us = live_delay_us;
    ops_ptr->now_ns = live_now_ns;
    ops_ptr->hdmi_state_io = live_hdmi_state_io;
    ops_ptr->hdmi_mode_req_io = live_hdmi_mode_req_io;
    ops_ptr->ext_refresh_notify = live_ext_refresh_notify;
    ops_ptr->ctx_ptr = live_ctx;
    ops_ptr->fb_mc_base = mc_val;
    ops_ptr->fb_size = sz_val;
    ops_ptr->allow_pipe_write = allow_pipe_write;
    ops_ptr->allow_diag_write = true;
    return 0;
}

void phx_live_close(LiveCtx *live_ctx) {
    if (live_ctx->conn != IO_OBJECT_NULL) {
        IOServiceClose(live_ctx->conn);
        live_ctx->conn = IO_OBJECT_NULL;
    }
}

bool phx_bootargs_has_noext(void) {
    char boot_buf[1024];
    size_t buf_len = sizeof(boot_buf) - 1u;
    memset(boot_buf, 0, sizeof(boot_buf));
    if (sysctlbyname("kern.bootargs", boot_buf, &buf_len, NULL, 0u) != 0) {
        return false;
    }
    boot_buf[sizeof(boot_buf) - 1u] = '\0';
    const char *needle = "-strixnoext";
    size_t needle_len = strlen(needle);
    const char *cursor = boot_buf;
    while ((cursor = strstr(cursor, needle)) != NULL) {
        bool left_ok = (cursor == boot_buf) ||
                       (cursor[-1] == ' ') || (cursor[-1] == '\t');
        char right_ch = cursor[needle_len];
        bool right_ok = (right_ch == '\0') || (right_ch == ' ') ||
                        (right_ch == '\t') || (right_ch == '\n');
        if (left_ok && right_ok) {
            return true;
        }
        cursor += needle_len;
    }
    return false;
}

void phx_notify_ext_refresh(void) {
    phx_notify_ext_refresh_val(1);
}

int phx_sysctl_set_int(const char *oid_name, int int_val) {
    if (!oid_name) {
        return -1;
    }
    return sysctlbyname(oid_name, NULL, NULL, &int_val, sizeof(int_val));
}

bool phx_sysctl_get_int(const char *oid_name, int *out_val) {
    if (!oid_name || !out_val) {
        return false;
    }
    int raw_val = 0;
    size_t val_sz = sizeof(raw_val);
    if (sysctlbyname(oid_name, &raw_val, &val_sz, NULL, 0u) != 0) {
        return false;
    }
    *out_val = raw_val;
    return true;
}

bool phx_sysctl_get_u64(const char *oid_name, uint64_t *out_val) {
    if (!oid_name || !out_val) {
        return false;
    }
    uint64_t raw_u64 = 0ull;
    size_t val_sz = sizeof(raw_u64);
    if (sysctlbyname(oid_name, &raw_u64, &val_sz, NULL, 0u) == 0 && val_sz == sizeof(raw_u64)) {
        *out_val = raw_u64;
        return true;
    }
    int raw_i32 = 0;
    size_t i32_sz = sizeof(raw_i32);
    if (sysctlbyname(oid_name, &raw_i32, &i32_sz, NULL, 0u) == 0 && i32_sz == sizeof(raw_i32)) {
        *out_val = (raw_i32 >= 0) ? (uint64_t)raw_i32 : 0ull;
        return true;
    }
    return false;
}

void phx_notify_ext_refresh_val(int refresh_val) {
    (void)phx_sysctl_set_int("debug.strix_ext_refresh", refresh_val);
}

void phx_notify_fb_wake(void) {
    (void)phx_sysctl_set_int("debug.phxfb_wake", 1);
}

int phx_lock_acquire(const char *lock_path, uint32_t timeout_ms) {
    const char *use_path = (lock_path && lock_path[0] != '\0') ? lock_path : PHX_HDMI_LOCK_PATH;
    int lock_fd = open(use_path, O_CREAT | O_RDWR, 0644);
    if (lock_fd < 0) {
        fprintf(stderr, "phxhdmi: open lock %s failed (errno=%d)\n", use_path, errno);
        return -1;
    }
    uint64_t start_ns = live_now_ns(NULL);
    uint64_t limit_ns = (uint64_t)timeout_ms * 1000000ull;
    for (;;) {
        if (flock(lock_fd, LOCK_EX | LOCK_NB) == 0) {
            return lock_fd;
        }
        if (errno != EWOULDBLOCK && errno != EINTR) {
            fprintf(stderr, "phxhdmi: flock %s failed (errno=%d)\n", use_path, errno);
            close(lock_fd);
            return -1;
        }
        uint64_t elapsed_ns = live_now_ns(NULL) - start_ns;
        if (elapsed_ns >= limit_ns) {
            fprintf(stderr, "phxhdmi: lock %s timeout after %u ms\n", use_path, timeout_ms);
            close(lock_fd);
            return -2;
        }
        usleep(10000u);
    }
}

void phx_lock_release(int lock_fd) {
    if (lock_fd >= 0) {
        (void)flock(lock_fd, LOCK_UN);
        (void)close(lock_fd);
    }
}

static const HDMI_PORT_PROFILE kHdmiPortProfiles[] = {
    {"dig1", 1u, 1u, 21u, 2u, 2u, 8u, 1u},
    {"dig0", 0u, 0u, 20u, 1u, 1u, 0u, 1u},
    {"dig2", 2u, 2u, 22u, 3u, 3u, 16u, 1u},
    {"dig3", 3u, 3u, 23u, 4u, 4u, 24u, 1u},
};

const char *phx_strixarc_home(void) {
    const char *env_home = getenv("STRIXARC_HOME");
    if (env_home && env_home[0] == '/') {
        return env_home;
    }
    return "/Users/Shared/gpu";
}

void phx_build_home_path(char *out_buf, size_t out_cap, const char *rel_name) {
    if (!out_buf || out_cap == 0u) {
        return;
    }
    snprintf(out_buf, out_cap, "%s/%s", phx_strixarc_home(), rel_name ? rel_name : "");
}

bool phx_resolve_hdmi_port_profile(const char *spec_name, HDMI_PORT_PROFILE *out_profile) {
    if (!spec_name || !out_profile) {
        return false;
    }
    if (strcasecmp(spec_name, "dig1") == 0 || strcasecmp(spec_name, "uniphy_b") == 0 ||
        strcasecmp(spec_name, "ddc2") == 0 || strcasecmp(spec_name, "hpd2") == 0 ||
        strcasecmp(spec_name, "default") == 0) {
        *out_profile = kHdmiPortProfiles[0];
        return true;
    }
    if (strcasecmp(spec_name, "dig0") == 0 || strcasecmp(spec_name, "uniphy_a") == 0 ||
        strcasecmp(spec_name, "ddc1") == 0 || strcasecmp(spec_name, "hpd1") == 0) {
        *out_profile = kHdmiPortProfiles[1];
        return true;
    }
    if (strcasecmp(spec_name, "dig2") == 0 || strcasecmp(spec_name, "uniphy_c") == 0 ||
        strcasecmp(spec_name, "ddc3") == 0 || strcasecmp(spec_name, "hpd3") == 0) {
        *out_profile = kHdmiPortProfiles[2];
        return true;
    }
    if (strcasecmp(spec_name, "dig3") == 0 || strcasecmp(spec_name, "uniphy_d") == 0 ||
        strcasecmp(spec_name, "ddc4") == 0 || strcasecmp(spec_name, "hpd4") == 0) {
        *out_profile = kHdmiPortProfiles[3];
        return true;
    }
    return false;
}

static void trim_ascii_whitespace(char *text_buf) {
    size_t text_len = strlen(text_buf);
    while (text_len > 0u && (text_buf[text_len - 1u] == '\n' || text_buf[text_len - 1u] == '\r' ||
                             text_buf[text_len - 1u] == ' ' || text_buf[text_len - 1u] == '\t')) {
        text_buf[--text_len] = '\0';
    }
    size_t lead_idx = 0u;
    while (text_buf[lead_idx] == ' ' || text_buf[lead_idx] == '\t') {
        lead_idx++;
    }
    if (lead_idx > 0u) {
        memmove(text_buf, text_buf + lead_idx, strlen(text_buf + lead_idx) + 1u);
    }
}

static bool parse_u8_field(const char *val_str, uint8_t max_val, uint8_t *out_val) {
    char *end_ptr = NULL;
    unsigned long parsed_val = strtoul(val_str, &end_ptr, 0);
    if (end_ptr == val_str || *end_ptr != '\0' || parsed_val > (unsigned long)max_val) {
        return false;
    }
    *out_val = (uint8_t)parsed_val;
    return true;
}

static void apply_hdmi_conf_file(const char *conf_path, HDMI_PORT_PROFILE *profile_ptr) {
    FILE *conf_fp = fopen(conf_path, "r");
    if (!conf_fp) {
        return;
    }
    char line_buf[256];
    while (fgets(line_buf, (int)sizeof(line_buf), conf_fp) != NULL) {
        trim_ascii_whitespace(line_buf);
        if (line_buf[0] == '\0' || line_buf[0] == '#') {
            continue;
        }
        char *eq_ptr = strchr(line_buf, '=');
        if (!eq_ptr) {
            continue;
        }
        *eq_ptr = '\0';
        char *key_str = line_buf;
        char *val_str = eq_ptr + 1;
        trim_ascii_whitespace(key_str);
        trim_ascii_whitespace(val_str);
        uint8_t parsed_u8 = 0u;
        if (strcasecmp(key_str, "port") == 0 || strcasecmp(key_str, "profile") == 0) {
            (void)phx_resolve_hdmi_port_profile(val_str, profile_ptr);
        } else if (strcasecmp(key_str, "dig_idx") == 0 && parse_u8_field(val_str, 7u, &parsed_u8)) {
            profile_ptr->dig_idx = parsed_u8;
        } else if (strcasecmp(key_str, "phy_id") == 0 && parse_u8_field(val_str, 7u, &parsed_u8)) {
            profile_ptr->phy_id = parsed_u8;
        } else if (strcasecmp(key_str, "pll_id") == 0 && parse_u8_field(val_str, 63u, &parsed_u8)) {
            profile_ptr->pll_id = parsed_u8;
        } else if (strcasecmp(key_str, "ddc_idx") == 0 && parse_u8_field(val_str, 4u, &parsed_u8) && parsed_u8 >= 1u) {
            profile_ptr->ddc_idx = parsed_u8;
        } else if (strcasecmp(key_str, "hpd_idx") == 0 && parse_u8_field(val_str, 7u, &parsed_u8)) {
            profile_ptr->hpd_idx = parsed_u8;
        } else if (strcasecmp(key_str, "hpd_gpio_bit") == 0 && parse_u8_field(val_str, 31u, &parsed_u8)) {
            profile_ptr->hpd_gpio_bit = parsed_u8;
        } else if (strcasecmp(key_str, "crtc_idx") == 0 && parse_u8_field(val_str, 7u, &parsed_u8)) {
            profile_ptr->crtc_idx = parsed_u8;
        }
    }
    fclose(conf_fp);
}

const HDMI_PORT_PROFILE *phx_get_hdmi_port_profile(void) {
    static HDMI_PORT_PROFILE active_profile;
    active_profile = kHdmiPortProfiles[0];
    const char *conf_env = getenv("PHX_HDMI_CONF");
    const char *conf_path = (conf_env && conf_env[0] == '/') ? conf_env : PHX_HDMI_CONF_PATH;
    apply_hdmi_conf_file(conf_path, &active_profile);
    const char *port_env = getenv("PHX_HDMI_PORT");
    if (port_env && port_env[0] != '\0') {
        (void)phx_resolve_hdmi_port_profile(port_env, &active_profile);
    }
    if (active_profile.ddc_idx < 1u || active_profile.ddc_idx > 4u) {
        active_profile.ddc_idx = 2u;
    }
    if (active_profile.hpd_gpio_bit > 31u) {
        active_profile.hpd_gpio_bit = 8u;
    }
    return &active_profile;
}

static uint32_t ddc_reg_base(uint8_t ddc_idx) {
    uint32_t clamped_idx = (ddc_idx >= 1u && ddc_idx <= 4u) ? (uint32_t)ddc_idx : 2u;
    return REG_DC_GPIO_DDC1_MASK + ((clamped_idx - 1u) * 4u);
}

bool phx_mode_load_saved(char *out_buf, size_t out_cap) {
    if (!out_buf || out_cap < 16u) {
        return false;
    }
    out_buf[0] = '\0';
    char mode_path[1024];
    phx_build_home_path(mode_path, sizeof(mode_path), "phxhdmi.mode");
    FILE *mode_fp = fopen(mode_path, "r");
    if (!mode_fp) {
        return false;
    }
    char line_buf[64];
    memset(line_buf, 0, sizeof(line_buf));
    bool read_ok = (fgets(line_buf, (int)sizeof(line_buf), mode_fp) != NULL);
    fclose(mode_fp);
    if (!read_ok) {
        return false;
    }
    size_t str_len = strlen(line_buf);
    while (str_len > 0u && (line_buf[str_len - 1u] == '\n' ||
                            line_buf[str_len - 1u] == '\r' ||
                            line_buf[str_len - 1u] == ' ' ||
                            line_buf[str_len - 1u] == '\t')) {
        line_buf[--str_len] = '\0';
    }
    if (str_len == 0u || phx_find_preset_mode(line_buf) == NULL) {
        return false;
    }
    snprintf(out_buf, out_cap, "%s", line_buf);
    return true;
}

bool phx_mode_save(const char *mode_name) {
    if (!mode_name || phx_find_preset_mode(mode_name) == NULL) {
        return false;
    }
    char mode_path[1024];
    char tmp_path[1100];
    phx_build_home_path(mode_path, sizeof(mode_path), "phxhdmi.mode");
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", mode_path, (long)getpid());
    FILE *mode_fp = fopen(tmp_path, "w");
    if (!mode_fp) {
        return false;
    }
    int wr_rc = fprintf(mode_fp, "%s\n", mode_name);
    int flush_rc = fflush(mode_fp);
    int sync_rc = fsync(fileno(mode_fp));
    int close_rc = fclose(mode_fp);
    if (wr_rc <= 0 || flush_rc != 0 || sync_rc != 0 || close_rc != 0) {
        return false;
    }
    return rename(tmp_path, mode_path) == 0;
}

int phx_hdmi_state_publish(const HwOps *ops_ptr, const struct phx_hdmi_state *in_state,
                           struct phx_hdmi_state *out_state) {
    if (!ops_ptr || !ops_ptr->hdmi_state_io || !in_state) {
        return -1;
    }
    return ops_ptr->hdmi_state_io(ops_ptr->ctx_ptr, in_state, out_state);
}

int phx_hdmi_state_read(const HwOps *ops_ptr, struct phx_hdmi_state *out_state) {
    if (!ops_ptr || !ops_ptr->hdmi_state_io || !out_state) {
        return -1;
    }
    memset(out_state, 0, sizeof(*out_state));
    return ops_ptr->hdmi_state_io(ops_ptr->ctx_ptr, NULL, out_state);
}

void phx_hdmi_state_v2_to_v1(const struct phx_hdmi_state *src_v2, struct phx_hdmi_state_v1 *out_v1) {
    static const uint8_t kEdidMagic[8] = {0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u};
    if (!src_v2 || !out_v1) {
        return;
    }
    memset(out_v1, 0, sizeof(*out_v1));
    memcpy(out_v1, src_v2, offsetof(struct phx_hdmi_state_v1, edid));
    out_v1->version = PHX_HDMI_STATE_VER_V1;
    bool truncated = (src_v2->edid_len > sizeof(out_v1->edid));
    uint32_t copy_len = truncated ? (uint32_t)sizeof(out_v1->edid) : src_v2->edid_len;
    out_v1->edid_len = copy_len;
    if (copy_len > 0u) {
        memcpy(out_v1->edid, src_v2->edid, copy_len);
    }
    if (copy_len < sizeof(out_v1->edid)) {
        memset(out_v1->edid + copy_len, 0, sizeof(out_v1->edid) - copy_len);
    }
    if (truncated && out_v1->edid_len == PHX_HDMI_EDID_MAX_V1 &&
        memcmp(out_v1->edid, kEdidMagic, sizeof(kEdidMagic)) == 0 &&
        out_v1->edid[126] > 1u) {
        out_v1->edid[126] = 1u;
        uint32_t sum_bytes = 0u;
        for (uint32_t byte_idx = 0u; byte_idx < 127u; byte_idx++) {
            sum_bytes += out_v1->edid[byte_idx];
        }
        out_v1->edid[127] = (uint8_t)((256u - (sum_bytes & 0xFFu)) & 0xFFu);
    }
}

int phx_hdmi_mode_req_query(const HwOps *ops_ptr, struct phx_hdmi_mode_req *out_req) {
    if (!ops_ptr || !ops_ptr->hdmi_mode_req_io || !out_req) {
        return -1;
    }
    struct phx_hdmi_mode_req in_req;
    memset(&in_req, 0, sizeof(in_req));
    in_req.version = PHX_HDMI_REQ_VER;
    in_req.op = PHX_HDMI_REQ_OP_QUERY;
    memset(out_req, 0, sizeof(*out_req));
    return ops_ptr->hdmi_mode_req_io(ops_ptr->ctx_ptr, &in_req, out_req);
}

int phx_hdmi_mode_req_ack(const HwOps *ops_ptr, uint32_t ack_seq, bool ack_ok,
                          struct phx_hdmi_mode_req *out_req) {
    if (!ops_ptr || !ops_ptr->hdmi_mode_req_io) {
        return -1;
    }
    struct phx_hdmi_mode_req in_req;
    struct phx_hdmi_mode_req local_out;
    memset(&in_req, 0, sizeof(in_req));
    memset(&local_out, 0, sizeof(local_out));
    in_req.version = PHX_HDMI_REQ_VER;
    in_req.op = PHX_HDMI_REQ_OP_ACK;
    in_req.ack_seq = ack_seq;
    in_req.flags = ack_ok ? PHX_HDMI_REQ_F_ACK_OK : PHX_HDMI_REQ_F_ACK_FAIL;
    struct phx_hdmi_mode_req *dst_out = out_req ? out_req : &local_out;
    memset(dst_out, 0, sizeof(*dst_out));
    return ops_ptr->hdmi_mode_req_io(ops_ptr->ctx_ptr, &in_req, dst_out);
}

void phx_build_offline_state(struct phx_hdmi_state *out_state) {
    memset(out_state, 0, sizeof(*out_state));
    out_state->version = PHX_HDMI_STATE_VER;
    out_state->flags = 0u;
    out_state->fb_bar_off = VRAM_HDMI_STATIC_OFF;
}

void phx_build_online_state(struct phx_hdmi_state *out_state, const HdmiMode *mode_ptr,
                            const EdidInfo *edid_ptr, uint32_t pitch_px,
                            bool scdc_ok, bool hubp_ready) {
    memset(out_state, 0, sizeof(*out_state));
    out_state->version = PHX_HDMI_STATE_VER;
    uint32_t flag_bits = PHX_HDMI_F_ONLINE;
    if (scdc_ok) {
        flag_bits |= PHX_HDMI_F_SCDC_OK;
    }
    if (hubp_ready) {
        flag_bits |= PHX_HDMI_F_HUBP_READY;
    }
    if (mode_ptr->h_pol == 0u) {
        flag_bits |= PHX_HDMI_F_HSYNC_POS;
    }
    if (mode_ptr->v_pol == 0u) {
        flag_bits |= PHX_HDMI_F_VSYNC_POS;
    }
    out_state->flags = flag_bits;
    out_state->width = mode_ptr->h_active;
    out_state->height = mode_ptr->v_active;
    out_state->refresh_mhz = mode_ptr->refresh_mhz;
    out_state->h_total = mode_ptr->h_total;
    out_state->v_total = mode_ptr->v_total;
    out_state->h_sync_off = mode_ptr->h_fp;
    out_state->h_sync_width = mode_ptr->h_sync;
    out_state->v_sync_off = mode_ptr->v_fp;
    out_state->v_sync_width = mode_ptr->v_sync;
    out_state->pitch_px = pitch_px;
    out_state->fb_bar_off = VRAM_HDMI_STATIC_OFF;
    if (edid_ptr && edid_ptr->valid && edid_ptr->edid_len >= 128u) {
        uint32_t copy_len = edid_ptr->edid_len;
        if (copy_len > (uint32_t)sizeof(out_state->edid)) {
            copy_len = (uint32_t)sizeof(out_state->edid);
        }
        out_state->edid_len = copy_len;
        memcpy(out_state->edid, edid_ptr->raw, copy_len);
    }
}

bool phx_hpd2_connected(const HwOps *ops_ptr) {
    const HDMI_PORT_PROFILE *port_prof = phx_get_hdmi_port_profile();
    uint32_t hpd_reg = phx_safe_rd(ops_ptr, REG_DC_GPIO_HPD_Y);
    if (hpd_reg == 0xFFFFFFFFu) {
        return false;
    }
    return ((hpd_reg >> port_prof->hpd_gpio_bit) & 1u) != 0u;
}

static bool ddc2_read_pin(const Ddc2SwBus *bus_ptr, bool is_sda) {
    const HDMI_PORT_PROFILE *port_prof = phx_get_hdmi_port_profile();
    uint32_t reg_y = phx_safe_rd(bus_ptr->ops_ptr, ddc_reg_base(port_prof->ddc_idx) + 3u);
    uint32_t pin_bit = is_sda ? DDC2_DATA_BIT : DDC2_CLK_BIT;
    return (reg_y & pin_bit) != 0u;
}

static int ddc2_write_pin(Ddc2SwBus *bus_ptr, bool is_sda, bool high_level) {
    const HDMI_PORT_PROFILE *port_prof = phx_get_hdmi_port_profile();
    uint32_t reg_en = ddc_reg_base(port_prof->ddc_idx) + 2u;
    uint32_t pin_bit = is_sda ? DDC2_DATA_BIT : DDC2_CLK_BIT;
    uint32_t next_en = high_level ? (bus_ptr->cur_en_cache & ~pin_bit) : (bus_ptr->cur_en_cache | pin_bit);
    if (next_en == bus_ptr->cur_en_cache) {
        return 0;
    }
    uint32_t new_bit = high_level ? 0u : pin_bit;
    if (phx_safe_rmw(bus_ptr->ops_ptr, reg_en, pin_bit, new_bit) != 0) {
        return -1;
    }
    bus_ptr->cur_en_cache = next_en;
    return 0;
}

static SwResult ddc2_gpio_open(Ddc2SwBus *bus_ptr, const HwOps *ops_ptr, uint32_t quarter_us) {
    const HDMI_PORT_PROFILE *port_prof = phx_get_hdmi_port_profile();
    uint32_t ddc_base = ddc_reg_base(port_prof->ddc_idx);
    memset(bus_ptr, 0, sizeof(*bus_ptr));
    bus_ptr->ops_ptr = ops_ptr;
    bus_ptr->quarter_us = (quarter_us > 0u) ? quarter_us : SW_QUARTER_US;
    bus_ptr->saved_mask = phx_safe_rd(ops_ptr, ddc_base + 0u);
    bus_ptr->saved_val_a = phx_safe_rd(ops_ptr, ddc_base + 1u);
    bus_ptr->saved_en = phx_safe_rd(ops_ptr, ddc_base + 2u);
    if ((bus_ptr->saved_mask & DDC2_AUX_PAD2_MODE) != 0u) {
        return SW_ERR_AUX_MODE;
    }
    if (phx_safe_rmw(ops_ptr, ddc_base + 1u, DDC2_BOTH_BITS, 0u) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    if (phx_safe_rmw(ops_ptr, ddc_base + 2u, DDC2_BOTH_BITS, 0u) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    bus_ptr->cur_en_cache = bus_ptr->saved_en & ~DDC2_BOTH_BITS;
    if (phx_safe_rmw(ops_ptr, ddc_base + 0u, DDC2_BOTH_BITS, DDC2_BOTH_BITS) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    bus_ptr->opened = true;
    ops_ptr->delay_us(ops_ptr->ctx_ptr, bus_ptr->quarter_us * 2u);
    uint32_t reg_y = phx_safe_rd(ops_ptr, ddc_base + 3u);
    if ((reg_y & DDC2_BOTH_BITS) != DDC2_BOTH_BITS) {
        return SW_ERR_BUS_STUCK_LOW;
    }
    return SW_OK;
}

static void ddc2_gpio_close(Ddc2SwBus *bus_ptr) {
    if (!bus_ptr->opened) {
        return;
    }
    const HDMI_PORT_PROFILE *port_prof = phx_get_hdmi_port_profile();
    uint32_t ddc_base = ddc_reg_base(port_prof->ddc_idx);
    (void)phx_safe_rmw(bus_ptr->ops_ptr, ddc_base + 2u, DDC2_BOTH_BITS, 0u);
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
    (void)phx_safe_rmw(bus_ptr->ops_ptr, ddc_base + 0u, DDC2_BOTH_BITS,
                       bus_ptr->saved_mask & DDC2_BOTH_BITS);
    (void)phx_safe_rmw(bus_ptr->ops_ptr, ddc_base + 1u, DDC2_BOTH_BITS,
                       bus_ptr->saved_val_a & DDC2_BOTH_BITS);
    (void)phx_safe_rmw(bus_ptr->ops_ptr, ddc_base + 2u, DDC2_BOTH_BITS,
                       bus_ptr->saved_en & DDC2_BOTH_BITS);
    bus_ptr->opened = false;
}

static bool sw_wait_scl_high(Ddc2SwBus *bus_ptr) {
    uint32_t step_us = bus_ptr->quarter_us;
    uint32_t max_tries = SW_SCL_TIMEOUT_US / step_us;
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, step_us);
    for (uint32_t try_idx = 0u; try_idx <= max_tries; try_idx++) {
        if (ddc2_read_pin(bus_ptr, false)) {
            return true;
        }
        bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, step_us);
    }
    return false;
}

static SwResult sw_start_sync(Ddc2SwBus *bus_ptr) {
    if (ddc2_write_pin(bus_ptr, false, true) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
    for (uint32_t retry_idx = 0u; retry_idx <= SW_START_RETRIES; retry_idx++) {
        if (ddc2_write_pin(bus_ptr, true, true) != 0) {
            return SW_ERR_WRITE_FAIL;
        }
        bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
        if (!ddc2_read_pin(bus_ptr, true)) {
            continue;
        }
        if (ddc2_write_pin(bus_ptr, false, true) != 0) {
            return SW_ERR_WRITE_FAIL;
        }
        if (!sw_wait_scl_high(bus_ptr)) {
            return SW_ERR_SCL_TIMEOUT;
        }
        if (ddc2_write_pin(bus_ptr, true, false) != 0) {
            return SW_ERR_WRITE_FAIL;
        }
        bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
        if (ddc2_write_pin(bus_ptr, false, false) != 0) {
            return SW_ERR_WRITE_FAIL;
        }
        bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
        return SW_OK;
    }
    return SW_ERR_START_FAIL;
}

static SwResult sw_stop_sync(Ddc2SwBus *bus_ptr) {
    if (ddc2_write_pin(bus_ptr, false, false) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
    if (ddc2_write_pin(bus_ptr, true, false) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
    if (ddc2_write_pin(bus_ptr, false, true) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    if (!sw_wait_scl_high(bus_ptr)) {
        return SW_ERR_SCL_TIMEOUT;
    }
    if (ddc2_write_pin(bus_ptr, true, true) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    for (uint32_t retry_idx = 0u; retry_idx <= SW_STOP_RETRIES; retry_idx++) {
        bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
        if (ddc2_read_pin(bus_ptr, true)) {
            return SW_OK;
        }
    }
    return SW_ERR_STOP_FAIL;
}

static SwResult sw_write_byte(Ddc2SwBus *bus_ptr, uint8_t byte_val) {
    for (int bit_shift = 7; bit_shift >= 0; bit_shift--) {
        bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
        if (ddc2_write_pin(bus_ptr, true, ((byte_val >> bit_shift) & 1u) != 0u) != 0) {
            return SW_ERR_WRITE_FAIL;
        }
        bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
        if (ddc2_write_pin(bus_ptr, false, true) != 0) {
            return SW_ERR_WRITE_FAIL;
        }
        if (!sw_wait_scl_high(bus_ptr)) {
            return SW_ERR_SCL_TIMEOUT;
        }
        if (ddc2_write_pin(bus_ptr, false, false) != 0) {
            return SW_ERR_WRITE_FAIL;
        }
    }
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
    if (ddc2_write_pin(bus_ptr, true, true) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
    if (ddc2_write_pin(bus_ptr, false, true) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    if (!sw_wait_scl_high(bus_ptr)) {
        return SW_ERR_SCL_TIMEOUT;
    }
    bool got_ack = !ddc2_read_pin(bus_ptr, true);
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us * 2u);
    if (ddc2_write_pin(bus_ptr, false, false) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us * 2u);
    return got_ack ? SW_OK : SW_ERR_NACK;
}

static SwResult sw_read_byte(Ddc2SwBus *bus_ptr, uint8_t *out_byte, bool send_ack) {
    uint8_t accum_val = 0u;
    if (ddc2_write_pin(bus_ptr, true, true) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    for (int bit_shift = 7; bit_shift >= 0; bit_shift--) {
        if (ddc2_write_pin(bus_ptr, false, true) != 0) {
            return SW_ERR_WRITE_FAIL;
        }
        if (!sw_wait_scl_high(bus_ptr)) {
            return SW_ERR_SCL_TIMEOUT;
        }
        if (ddc2_read_pin(bus_ptr, true)) {
            accum_val |= (uint8_t)(1u << bit_shift);
        }
        if (ddc2_write_pin(bus_ptr, false, false) != 0) {
            return SW_ERR_WRITE_FAIL;
        }
        bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us * 2u);
    }
    *out_byte = accum_val;
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
    if (ddc2_write_pin(bus_ptr, true, !send_ack) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
    if (ddc2_write_pin(bus_ptr, false, true) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    if (!sw_wait_scl_high(bus_ptr)) {
        return SW_ERR_SCL_TIMEOUT;
    }
    if (ddc2_write_pin(bus_ptr, false, false) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
    if (ddc2_write_pin(bus_ptr, true, true) != 0) {
        return SW_ERR_WRITE_FAIL;
    }
    bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, bus_ptr->quarter_us);
    return SW_OK;
}

static SwResult sw_ddc_read(Ddc2SwBus *bus_ptr, uint8_t slave_addr, uint8_t reg_offset,
                            uint8_t *out_buf, uint32_t byte_len) {
    SwResult res_code = sw_start_sync(bus_ptr);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, (uint8_t)(slave_addr << 1));
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, reg_offset);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_start_sync(bus_ptr);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, (uint8_t)((slave_addr << 1) | 1u));
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    for (uint32_t byte_idx = 0u; byte_idx < byte_len; byte_idx++) {
        res_code = sw_read_byte(bus_ptr, &out_buf[byte_idx], (byte_idx + 1u) < byte_len);
        if (res_code != SW_OK) {
            (void)sw_stop_sync(bus_ptr);
            return res_code;
        }
    }
    return sw_stop_sync(bus_ptr);
}

static SwResult sw_ddc_read_seg(Ddc2SwBus *bus_ptr, uint8_t seg_num, uint8_t slave_addr,
                                uint8_t reg_offset, uint8_t *out_buf, uint32_t byte_len) {
    if (seg_num == 0u) {
        return sw_ddc_read(bus_ptr, slave_addr, reg_offset, out_buf, byte_len);
    }
    SwResult res_code = sw_start_sync(bus_ptr);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, (uint8_t)(EDID_SEG_ADDR << 1));
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, seg_num);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_start_sync(bus_ptr);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, (uint8_t)(slave_addr << 1));
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, reg_offset);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_start_sync(bus_ptr);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, (uint8_t)((slave_addr << 1) | 1u));
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    for (uint32_t byte_idx = 0u; byte_idx < byte_len; byte_idx++) {
        res_code = sw_read_byte(bus_ptr, &out_buf[byte_idx], (byte_idx + 1u) < byte_len);
        if (res_code != SW_OK) {
            (void)sw_stop_sync(bus_ptr);
            return res_code;
        }
    }
    return sw_stop_sync(bus_ptr);
}

static uint32_t parse_cta_eeodb_ext_count(const uint8_t *cta_block) {
    if (!cta_block || cta_block[0] != 0x02u) {
        return 0u;
    }
    uint8_t dtd_off = cta_block[2];
    uint32_t cursor = 4u;
    while (cursor < dtd_off && cursor < 127u) {
        uint8_t block_hdr = cta_block[cursor];
        uint8_t block_tag = (block_hdr >> 5) & 0x7u;
        uint8_t block_len = block_hdr & 0x1Fu;
        if (cursor + 1u + block_len > dtd_off) {
            break;
        }
        if (block_tag == 7u && block_len >= 2u && cta_block[cursor + 1u] == 0x78u) {
            return (uint32_t)cta_block[cursor + 2u];
        }
        cursor += 1u + block_len;
    }
    return 0u;
}

static SwResult sw_scdc_write_once(Ddc2SwBus *bus_ptr, uint8_t reg_offset, uint8_t reg_val) {
    SwResult res_code = sw_start_sync(bus_ptr);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, (uint8_t)(SCDC_SLAVE_ADDR << 1));
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, reg_offset);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    res_code = sw_write_byte(bus_ptr, reg_val);
    if (res_code != SW_OK) {
        (void)sw_stop_sync(bus_ptr);
        return res_code;
    }
    return sw_stop_sync(bus_ptr);
}

static SwResult sw_scdc_write_retry(Ddc2SwBus *bus_ptr, uint8_t reg_offset, uint8_t reg_val) {
    SwResult last_res = SW_OK;
    for (uint32_t attempt_idx = 0u; attempt_idx < SCDC_WRITE_RETRIES; attempt_idx++) {
        last_res = sw_scdc_write_once(bus_ptr, reg_offset, reg_val);
        if (last_res == SW_OK) {
            return SW_OK;
        }
        bus_ptr->ops_ptr->delay_us(bus_ptr->ops_ptr->ctx_ptr, 10000u);
    }
    return last_res;
}

bool phx_edid_checksum_ok(const uint8_t *block_ptr) {
    uint8_t sum_val = 0u;
    for (uint32_t byte_idx = 0u; byte_idx < 128u; byte_idx++) {
        sum_val = (uint8_t)(sum_val + block_ptr[byte_idx]);
    }
    return sum_val == 0u;
}

SwResult phx_ddc2_read_edid(const HwOps *ops_ptr, uint8_t out_edid[EDID_MAX_BYTES], uint32_t *out_len) {
    static const uint8_t expected_hdr[8] = {0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u};
    memset(out_edid, 0, EDID_MAX_BYTES);
    *out_len = 0u;
    Ddc2SwBus bus_state;
    SwResult res_code = ddc2_gpio_open(&bus_state, ops_ptr, SW_QUARTER_US);
    if (res_code != SW_OK) {
        ddc2_gpio_close(&bus_state);
        return res_code;
    }
    res_code = sw_ddc_read(&bus_state, EDID_SLAVE_ADDR, 0u, out_edid, 128u);
    if (res_code == SW_OK) {
        if (memcmp(out_edid, expected_hdr, 8u) != 0) {
            res_code = SW_ERR_BAD_HEADER;
        } else if (!phx_edid_checksum_ok(out_edid)) {
            res_code = SW_ERR_BAD_CHECKSUM;
        } else {
            *out_len = 128u;
            uint32_t ext_blocks = (uint32_t)out_edid[126];
            if (ext_blocks >= 1u) {
                SwResult ext_res = sw_ddc_read(&bus_state, EDID_SLAVE_ADDR, 128u, out_edid + 128u, 128u);
                if (ext_res == SW_OK && phx_edid_checksum_ok(out_edid + 128u)) {
                    *out_len = 256u;
                    uint32_t eeodb_cnt = parse_cta_eeodb_ext_count(out_edid + 128u);
                    if (eeodb_cnt > ext_blocks) {
                        ext_blocks = eeodb_cnt;
                    }
                    uint32_t max_blocks = EDID_MAX_BYTES / 128u;
                    uint32_t want_blocks = ext_blocks + 1u;
                    if (want_blocks > max_blocks) {
                        want_blocks = max_blocks;
                    }
                    for (uint32_t blk_idx = 2u; blk_idx < want_blocks; blk_idx++) {
                        uint8_t seg_num = (uint8_t)(blk_idx / 2u);
                        uint8_t blk_off = (uint8_t)((blk_idx & 1u) * 128u);
                        uint8_t *dst_blk = out_edid + (blk_idx * 128u);
                        SwResult seg_res = sw_ddc_read_seg(&bus_state, seg_num, EDID_SLAVE_ADDR,
                                                           blk_off, dst_blk, 128u);
                        if (seg_res != SW_OK || !phx_edid_checksum_ok(dst_blk)) {
                            ops_ptr->delay_us(ops_ptr->ctx_ptr, 5000u);
                            seg_res = sw_ddc_read_seg(&bus_state, seg_num, EDID_SLAVE_ADDR,
                                                      blk_off, dst_blk, 128u);
                        }
                        if (seg_res == SW_OK && phx_edid_checksum_ok(dst_blk)) {
                            *out_len = (blk_idx + 1u) * 128u;
                        } else {
                            memset(dst_blk, 0, 128u);
                            break;
                        }
                    }
                } else if (ext_res == SW_OK) {
                    res_code = SW_ERR_BAD_CHECKSUM;
                }
            }
        }
    }
    ddc2_gpio_close(&bus_state);
    return res_code;
}

int phx_scdc_write_config(const HwOps *ops_ptr, bool enable_scrambling, bool verify_match) {
    Ddc2SwBus bus_state;
    SwResult open_res = ddc2_gpio_open(&bus_state, ops_ptr, SW_QUARTER_US);
    if (open_res != SW_OK) {
        ddc2_gpio_close(&bus_state);
        return -1;
    }
    uint8_t sink_ver = 0u;
    (void)sw_ddc_read(&bus_state, SCDC_SLAVE_ADDR, 0x01u, &sink_ver, 1u);
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 2000u);
    SwResult rc_src = sw_scdc_write_retry(&bus_state, 0x02u, 0x01u);
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 2000u);
    uint8_t target_cfg = enable_scrambling ? 0x03u : 0x00u;
    SwResult rc_cfg = sw_scdc_write_retry(&bus_state, 0x20u, target_cfg);
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 2000u);
    uint8_t readback_cfg = 0xFFu;
    SwResult rc_rd = sw_ddc_read(&bus_state, SCDC_SLAVE_ADDR, 0x20u, &readback_cfg, 1u);
    ddc2_gpio_close(&bus_state);

    uint32_t ddc_base = ddc_reg_base(phx_get_hdmi_port_profile()->ddc_idx);
    uint32_t post_mask = phx_safe_rd(ops_ptr, ddc_base + 0u);
    uint32_t post_val_a = phx_safe_rd(ops_ptr, ddc_base + 1u);
    uint32_t post_en = phx_safe_rd(ops_ptr, ddc_base + 2u);
    bool restore_ok = (post_mask == bus_state.saved_mask &&
                       post_val_a == bus_state.saved_val_a &&
                       post_en == bus_state.saved_en);
    if (rc_src != SW_OK || rc_cfg != SW_OK || rc_rd != SW_OK || !restore_ok) {
        return -2;
    }
    if (verify_match && readback_cfg != target_cfg) {
        return -3;
    }
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 10000u);
    return 0;
}

int phx_scdc_read_snapshot(const HwOps *ops_ptr, ScdcSnapshot *out_snap) {
    memset(out_snap, 0, sizeof(*out_snap));
    Ddc2SwBus bus_state;
    SwResult open_res = ddc2_gpio_open(&bus_state, ops_ptr, SW_QUARTER_US);
    if (open_res != SW_OK) {
        ddc2_gpio_close(&bus_state);
        return -1;
    }
    SwResult rc_sink = sw_ddc_read(&bus_state, SCDC_SLAVE_ADDR, 0x01u, &out_snap->sink_ver, 1u);
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 500u);
    (void)sw_ddc_read(&bus_state, SCDC_SLAVE_ADDR, 0x02u, &out_snap->src_ver, 1u);
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 500u);
    SwResult rc_cfg = sw_ddc_read(&bus_state, SCDC_SLAVE_ADDR, 0x20u, &out_snap->tmds_cfg, 1u);
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 500u);
    SwResult rc_scram = sw_ddc_read(&bus_state, SCDC_SLAVE_ADDR, 0x21u, &out_snap->scram_status, 1u);
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 500u);
    SwResult rc_st0 = sw_ddc_read(&bus_state, SCDC_SLAVE_ADDR, 0x40u, &out_snap->status_flags0, 1u);
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 500u);
    (void)sw_ddc_read(&bus_state, SCDC_SLAVE_ADDR, 0x41u, &out_snap->status_flags1, 1u);
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 500u);

    uint8_t err_buf[7];
    memset(err_buf, 0, sizeof(err_buf));
    SwResult rc_err = sw_ddc_read(&bus_state, SCDC_SLAVE_ADDR, 0x50u, err_buf, 7u);
    ddc2_gpio_close(&bus_state);

    out_snap->ack_ok = (rc_sink == SW_OK && rc_cfg == SW_OK && rc_scram == SW_OK && rc_st0 == SW_OK);
    out_snap->err_ok = (rc_err == SW_OK);
    if (out_snap->err_ok) {
        out_snap->err_ch0 = (uint16_t)err_buf[0] | ((uint16_t)(err_buf[1] & 0x7Fu) << 8);
        out_snap->err_ch1 = (uint16_t)err_buf[2] | ((uint16_t)(err_buf[3] & 0x7Fu) << 8);
        out_snap->err_ch2 = (uint16_t)err_buf[4] | ((uint16_t)(err_buf[5] & 0x7Fu) << 8);
        out_snap->valid_ch0 = (err_buf[1] >> 7) & 1u;
        out_snap->valid_ch1 = (err_buf[3] >> 7) & 1u;
        out_snap->valid_ch2 = (err_buf[5] >> 7) & 1u;
        uint8_t sum_val = 0u;
        for (uint32_t byte_idx = 0u; byte_idx < 7u; byte_idx++) {
            sum_val = (uint8_t)(sum_val + err_buf[byte_idx]);
        }
        out_snap->err_csum_ok = (sum_val == 0u);
    }
    return out_snap->ack_ok ? 0 : -2;
}

static void finalize_parsed_mode(HdmiMode *out_mode, uint32_t pixclk_khz,
                                 uint32_t h_active, uint32_t h_blank,
                                 uint32_t h_fp, uint32_t h_sync, bool h_pos,
                                 uint32_t v_active, uint32_t v_blank,
                                 uint32_t v_fp, uint32_t v_sync, bool v_pos) {
    uint32_t h_total = h_active + h_blank;
    uint32_t v_total = v_active + v_blank;
    uint64_t total_px = (uint64_t)h_total * (uint64_t)v_total;
    uint32_t refresh_mhz = (uint32_t)(((uint64_t)pixclk_khz * 1000000ull + (total_px / 2ull)) / total_px);

    memset(out_mode, 0, sizeof(*out_mode));
    out_mode->pixclk_khz = pixclk_khz;
    out_mode->refresh_mhz = refresh_mhz;
    out_mode->h_active = h_active;
    out_mode->h_fp = h_fp;
    out_mode->h_sync = h_sync;
    out_mode->h_total = h_total;
    out_mode->h_pol = h_pos ? 0u : 1u;
    out_mode->v_active = v_active;
    out_mode->v_fp = v_fp;
    out_mode->v_sync = v_sync;
    out_mode->v_total = v_total;
    out_mode->v_pol = v_pos ? 0u : 1u;
    out_mode->vupdate_off = 550u;
    out_mode->vupdate_width = 247u;
    out_mode->vready_off = 328u;
    out_mode->scrambling = (pixclk_khz > 340000u);
    out_mode->vstartup = (v_blank > 5u) ? (v_blank - 4u) : v_blank;
    out_mode->vic = 0u;

    if (h_active == 3840u && v_active == 2160u && refresh_mhz >= 59000u && refresh_mhz <= 61000u) {
        snprintf(out_mode->name, sizeof(out_mode->name), "4k60");
        out_mode->vstartup = 86u;
        out_mode->vic = 97u;
    } else if (h_active == 2560u && v_active == 1440u && refresh_mhz >= 118000u && refresh_mhz <= 122000u) {
        snprintf(out_mode->name, sizeof(out_mode->name), "2k120");
        out_mode->vstartup = 84u;
    } else if (h_active == 2560u && v_active == 1440u && refresh_mhz >= 142000u && refresh_mhz <= 146000u) {
        snprintf(out_mode->name, sizeof(out_mode->name), "2k144");
    } else if (h_active == 1920u && v_active == 1080u && refresh_mhz >= 59000u && refresh_mhz <= 61000u) {
        snprintf(out_mode->name, sizeof(out_mode->name), "1080p60");
        out_mode->vstartup = 44u;
        out_mode->vic = 16u;
    } else if (h_active == 1920u && v_active == 1080u && refresh_mhz >= 118000u && refresh_mhz <= 122000u) {
        snprintf(out_mode->name, sizeof(out_mode->name), "1080p120");
        if (h_total == 2200u && v_total == 1125u) {
            out_mode->vstartup = 44u;
            out_mode->vic = 63u;
        }
    } else if (h_active == 1920u && v_active == 1080u && refresh_mhz >= 142000u && refresh_mhz <= 146000u) {
        snprintf(out_mode->name, sizeof(out_mode->name), "1080p144");
    } else if (h_active == 1920u && v_active == 1080u && refresh_mhz >= 158000u && refresh_mhz <= 162000u) {
        snprintf(out_mode->name, sizeof(out_mode->name), "1080p160");
    } else if (h_active == 1920u && v_active == 1080u && refresh_mhz >= 238000u && refresh_mhz <= 242000u) {
        snprintf(out_mode->name, sizeof(out_mode->name), "1080p240");
    } else {
        snprintf(out_mode->name, sizeof(out_mode->name), "%ux%u@%u",
                 h_active, v_active, (refresh_mhz + 500u) / 1000u);
    }
}

static bool parse_dtd_block(const uint8_t *dtd_ptr, HdmiMode *out_mode) {
    uint32_t pclk_10khz = (uint32_t)dtd_ptr[0] | ((uint32_t)dtd_ptr[1] << 8);
    if (pclk_10khz == 0u) {
        return false;
    }
    uint32_t h_active = (uint32_t)dtd_ptr[2] | (((uint32_t)(dtd_ptr[4] >> 4) & 0xFu) << 8);
    uint32_t h_blank = (uint32_t)dtd_ptr[3] | (((uint32_t)dtd_ptr[4] & 0xFu) << 8);
    uint32_t v_active = (uint32_t)dtd_ptr[5] | (((uint32_t)(dtd_ptr[7] >> 4) & 0xFu) << 8);
    uint32_t v_blank = (uint32_t)dtd_ptr[6] | (((uint32_t)dtd_ptr[7] & 0xFu) << 8);
    uint32_t h_fp = (uint32_t)dtd_ptr[8] | (((uint32_t)(dtd_ptr[11] >> 6) & 0x3u) << 8);
    uint32_t h_sync = (uint32_t)dtd_ptr[9] | (((uint32_t)(dtd_ptr[11] >> 4) & 0x3u) << 8);
    uint32_t v_fp = ((uint32_t)(dtd_ptr[10] >> 4) & 0xFu) | (((uint32_t)(dtd_ptr[11] >> 2) & 0x3u) << 4);
    uint32_t v_sync = ((uint32_t)dtd_ptr[10] & 0xFu) | (((uint32_t)(dtd_ptr[11] & 0x3u)) << 4);
    if (h_active < 640u || v_active < 480u || h_blank < 16u || v_blank < 8u) {
        return false;
    }
    bool edid_hpos = ((dtd_ptr[17] >> 1) & 1u) != 0u;
    bool edid_vpos = ((dtd_ptr[17] >> 2) & 1u) != 0u;
    finalize_parsed_mode(out_mode, pclk_10khz * 10u,
                         h_active, h_blank, h_fp, h_sync, edid_hpos,
                         v_active, v_blank, v_fp, v_sync, edid_vpos);
    return true;
}

static bool parse_displayid_timing20(const uint8_t *desc_ptr, bool is_type7, HdmiMode *out_mode) {
    uint32_t pclk_raw = (uint32_t)desc_ptr[0] |
                        ((uint32_t)desc_ptr[1] << 8) |
                        ((uint32_t)desc_ptr[2] << 16);
    uint32_t pixclk_khz = is_type7 ? (pclk_raw + 1u) : ((pclk_raw + 1u) * 10u);
    bool is_interlaced = ((desc_ptr[3] >> 4) & 1u) != 0u;
    if (is_interlaced || pixclk_khz == 0u) {
        return false;
    }
    uint32_t h_active = ((uint32_t)desc_ptr[4] | ((uint32_t)desc_ptr[5] << 8)) + 1u;
    uint32_t h_blank = ((uint32_t)desc_ptr[6] | ((uint32_t)desc_ptr[7] << 8)) + 1u;
    uint16_t h_fp_raw = (uint16_t)((uint16_t)desc_ptr[8] | ((uint16_t)desc_ptr[9] << 8));
    uint32_t h_fp = (uint32_t)(h_fp_raw & 0x7FFFu) + 1u;
    bool h_pos = ((h_fp_raw >> 15) & 1u) != 0u;
    uint32_t h_sync = ((uint32_t)desc_ptr[10] | ((uint32_t)desc_ptr[11] << 8)) + 1u;
    uint32_t v_active = ((uint32_t)desc_ptr[12] | ((uint32_t)desc_ptr[13] << 8)) + 1u;
    uint32_t v_blank = ((uint32_t)desc_ptr[14] | ((uint32_t)desc_ptr[15] << 8)) + 1u;
    uint16_t v_fp_raw = (uint16_t)((uint16_t)desc_ptr[16] | ((uint16_t)desc_ptr[17] << 8));
    uint32_t v_fp = (uint32_t)(v_fp_raw & 0x7FFFu) + 1u;
    bool v_pos = ((v_fp_raw >> 15) & 1u) != 0u;
    uint32_t v_sync = ((uint32_t)desc_ptr[18] | ((uint32_t)desc_ptr[19] << 8)) + 1u;
    if (h_active < 640u || v_active < 480u || h_blank < 16u || v_blank < 8u ||
        h_fp + h_sync > h_blank || v_fp + v_sync > v_blank) {
        return false;
    }
    finalize_parsed_mode(out_mode, pixclk_khz,
                         h_active, h_blank, h_fp, h_sync, h_pos,
                         v_active, v_blank, v_fp, v_sync, v_pos);
    return true;
}

static bool build_cvt_rb_mode(uint32_t h_active, uint32_t v_active, uint32_t v_rate,
                              uint8_t formula_code, HdmiMode *out_mode) {
    if (h_active < 640u || v_active < 480u || v_rate < 24u || v_rate > 500u) {
        return false;
    }
    uint64_t denom_us = 1000000ull - (460ull * (uint64_t)v_rate);
    if (denom_us == 0ull || (460ull * (uint64_t)v_rate) >= 1000000ull) {
        return false;
    }
    uint64_t vbi_calc = ((460ull * (uint64_t)v_active * (uint64_t)v_rate) / denom_us) + 1ull;
    if (formula_code == 1u) {
        uint32_t v_fp = 3u;
        uint32_t v_sync = 10u;
        if (h_active * 9u == v_active * 16u) {
            v_sync = 5u;
        } else if (h_active * 3u == v_active * 4u) {
            v_sync = 4u;
        } else if (h_active * 10u == v_active * 16u) {
            v_sync = 6u;
        }
        uint32_t min_vbi = v_fp + v_sync + 6u;
        uint32_t v_blank = (vbi_calc < (uint64_t)min_vbi) ? min_vbi : (uint32_t)vbi_calc;
        uint32_t h_blank = 160u;
        uint32_t h_total = h_active + h_blank;
        uint32_t v_total = v_active + v_blank;
        uint32_t pixclk_khz = (uint32_t)((((uint64_t)v_rate * (uint64_t)v_total * (uint64_t)h_total) / 250000ull) * 250ull);
        if (pixclk_khz == 0u) {
            return false;
        }
        finalize_parsed_mode(out_mode, pixclk_khz,
                             h_active, h_blank, 48u, 32u, true,
                             v_active, v_blank, v_fp, v_sync, false);
        return true;
    }
    if (formula_code == 2u) {
        uint32_t v_sync = 8u;
        uint32_t v_bp = 6u;
        uint32_t min_vbi = v_sync + v_bp + 1u;
        uint32_t v_blank = (vbi_calc < (uint64_t)min_vbi) ? min_vbi : (uint32_t)vbi_calc;
        uint32_t v_fp = v_blank - v_sync - v_bp;
        uint32_t h_blank = 80u;
        uint32_t h_total = h_active + h_blank;
        uint32_t v_total = v_active + v_blank;
        uint32_t pixclk_khz = (uint32_t)(((uint64_t)v_rate * (uint64_t)v_total * (uint64_t)h_total) / 1000ull);
        if (pixclk_khz == 0u) {
            return false;
        }
        finalize_parsed_mode(out_mode, pixclk_khz,
                             h_active, h_blank, 8u, 32u, true,
                             v_active, v_blank, v_fp, v_sync, false);
        return true;
    }
    return false;
}

static bool parse_displayid_type10_desc(const uint8_t *desc_ptr, HdmiMode *out_mode) {
    uint8_t formula_code = desc_ptr[0] & 0x07u;
    uint32_t h_active = ((uint32_t)desc_ptr[1] | ((uint32_t)desc_ptr[2] << 8)) + 1u;
    uint32_t v_active = ((uint32_t)desc_ptr[3] | ((uint32_t)desc_ptr[4] << 8)) + 1u;
    uint32_t v_rate = (uint32_t)desc_ptr[5] + 1u;
    return build_cvt_rb_mode(h_active, v_active, v_rate, formula_code, out_mode);
}

static void parse_cta_ext_block(const uint8_t *ext_ptr, EdidInfo *out_info) {
    uint8_t dtd_off = ext_ptr[2];
    uint32_t cursor = 4u;
    while (cursor < dtd_off && cursor < 127u) {
        uint8_t block_hdr = ext_ptr[cursor];
        uint8_t block_tag = (block_hdr >> 5) & 0x7u;
        uint8_t block_len = block_hdr & 0x1Fu;
        if (cursor + 1u + block_len > dtd_off) {
            break;
        }
        const uint8_t *pay_ptr = ext_ptr + cursor + 1u;
        if (block_tag == 2u) {
            for (uint32_t svd_idx = 0u; svd_idx < block_len; svd_idx++) {
                uint8_t vic_val = pay_ptr[svd_idx] & 0x7Fu;
                if (vic_val == 97u) {
                    out_info->has_vic97 = true;
                } else if (vic_val == 16u) {
                    out_info->has_vic16 = true;
                } else if (vic_val == 63u) {
                    out_info->has_vic63 = true;
                } else if (vic_val == 64u) {
                    out_info->has_vic64 = true;
                }
            }
        } else if (block_tag == 3u && block_len >= 3u) {
            if (pay_ptr[0] == 0x03u && pay_ptr[1] == 0x0Cu && pay_ptr[2] == 0x00u && block_len >= 7u) {
                uint32_t tmds_14 = (uint32_t)pay_ptr[6] * 5u;
                if (tmds_14 > out_info->max_tmds_mhz) {
                    out_info->max_tmds_mhz = tmds_14;
                }
            } else if (pay_ptr[0] == 0xD8u && pay_ptr[1] == 0x5Du && pay_ptr[2] == 0xC4u && block_len >= 6u) {
                out_info->has_hf_vsdb = true;
                uint32_t tmds_20 = (uint32_t)pay_ptr[4] * 5u;
                if (tmds_20 > out_info->max_tmds_mhz) {
                    out_info->max_tmds_mhz = tmds_20;
                }
                if (((pay_ptr[5] >> 7) & 1u) != 0u) {
                    out_info->scdc_present = true;
                }
            }
        } else if (block_tag == 7u && block_len >= 2u && pay_ptr[0] == 0x78u) {
            out_info->ext_count_eeodb = (uint32_t)pay_ptr[1];
        } else if (block_tag == 7u && block_len >= 22u && pay_ptr[0] == 0x22u) {
            out_info->has_displayid = true;
            for (uint32_t desc_off = 2u;
                 desc_off + 20u <= (uint32_t)block_len && out_info->dtd_count < EDID_MAX_DTDS;
                 desc_off += 20u) {
                HdmiMode parsed_mode;
                if (parse_displayid_timing20(pay_ptr + desc_off, true, &parsed_mode)) {
                    out_info->dtds[out_info->dtd_count++] = parsed_mode;
                }
            }
        } else if (block_tag == 7u && block_len >= 8u && pay_ptr[0] == 0x2Au) {
            out_info->has_displayid = true;
            uint32_t desc_stride = 6u + (uint32_t)((pay_ptr[1] >> 4) & 0x07u);
            for (uint32_t desc_off = 2u;
                 desc_off + desc_stride <= (uint32_t)block_len && out_info->dtd_count < EDID_MAX_DTDS;
                 desc_off += desc_stride) {
                HdmiMode parsed_mode;
                if (parse_displayid_type10_desc(pay_ptr + desc_off, &parsed_mode)) {
                    out_info->dtds[out_info->dtd_count++] = parsed_mode;
                }
            }
        }
        cursor += 1u + block_len;
    }
    for (uint32_t dtd_pos = dtd_off; dtd_pos + 18u <= 127u && out_info->dtd_count < EDID_MAX_DTDS; dtd_pos += 18u) {
        if (ext_ptr[dtd_pos] == 0u && ext_ptr[dtd_pos + 1u] == 0u) {
            break;
        }
        HdmiMode parsed_mode;
        if (parse_dtd_block(ext_ptr + dtd_pos, &parsed_mode)) {
            out_info->dtds[out_info->dtd_count++] = parsed_mode;
        }
    }
}

static void parse_displayid_ext_block(const uint8_t *ext_ptr, EdidInfo *out_info) {
    uint8_t sec_ver = ext_ptr[1];
    uint8_t sec_len = ext_ptr[2];
    if (sec_len == 0u || (uint32_t)sec_len + 6u > 127u) {
        return;
    }
    out_info->has_displayid = true;
    out_info->displayid_ver = sec_ver;
    uint32_t end_off = 5u + (uint32_t)sec_len;
    uint32_t cursor = 5u;
    while (cursor + 3u <= end_off) {
        uint8_t db_tag = ext_ptr[cursor];
        uint8_t db_len = ext_ptr[cursor + 2u];
        if (db_tag == 0u && ext_ptr[cursor + 1u] == 0u && db_len == 0u) {
            break;
        }
        if (cursor + 3u + (uint32_t)db_len > end_off) {
            break;
        }
        const uint8_t *pay_ptr = ext_ptr + cursor + 3u;
        if (db_tag == 0x03u || db_tag == 0x22u) {
            bool is_type7 = (db_tag == 0x22u);
            for (uint32_t desc_off = 0u; desc_off + 20u <= (uint32_t)db_len && out_info->dtd_count < EDID_MAX_DTDS; desc_off += 20u) {
                HdmiMode parsed_mode;
                if (parse_displayid_timing20(pay_ptr + desc_off, is_type7, &parsed_mode)) {
                    out_info->dtds[out_info->dtd_count++] = parsed_mode;
                }
            }
        } else if (db_tag == 0x2Au) {
            uint32_t desc_stride = 6u + (uint32_t)((ext_ptr[cursor + 1u] >> 4) & 0x07u);
            for (uint32_t desc_off = 0u;
                 desc_off + desc_stride <= (uint32_t)db_len && out_info->dtd_count < EDID_MAX_DTDS;
                 desc_off += desc_stride) {
                HdmiMode parsed_mode;
                if (parse_displayid_type10_desc(pay_ptr + desc_off, &parsed_mode)) {
                    out_info->dtds[out_info->dtd_count++] = parsed_mode;
                }
            }
        }
        cursor += 3u + (uint32_t)db_len;
    }
}

bool phx_edid_parse(const uint8_t *raw_edid, uint32_t raw_len, EdidInfo *out_info) {
    static const uint8_t expected_hdr[8] = {0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u};
    memset(out_info, 0, sizeof(*out_info));
    if (!raw_edid || raw_len < 128u || memcmp(raw_edid, expected_hdr, 8u) != 0) {
        return false;
    }
    if (!phx_edid_checksum_ok(raw_edid)) {
        return false;
    }
    uint32_t capped_len = (raw_len > EDID_MAX_BYTES) ? EDID_MAX_BYTES : raw_len;
    uint32_t avail_blocks = capped_len / 128u;
    uint32_t valid_len = 128u;
    if (avail_blocks >= 2u && raw_edid[126] >= 1u) {
        if (!phx_edid_checksum_ok(raw_edid + 128u)) {
            return false;
        }
        valid_len = 256u;
        uint32_t eeodb_cnt = parse_cta_eeodb_ext_count(raw_edid + 128u);
        uint32_t total_ext = (uint32_t)raw_edid[126];
        if (eeodb_cnt > total_ext) {
            total_ext = eeodb_cnt;
        }
        uint32_t expect_blocks = total_ext + 1u;
        if (expect_blocks > avail_blocks) {
            expect_blocks = avail_blocks;
        }
        for (uint32_t blk_idx = 2u; blk_idx < expect_blocks; blk_idx++) {
            if (!phx_edid_checksum_ok(raw_edid + (blk_idx * 128u))) {
                break;
            }
            valid_len = (blk_idx + 1u) * 128u;
        }
    }
    out_info->valid = true;
    out_info->edid_len = valid_len;
    out_info->ext_count_hdr = (uint32_t)raw_edid[126];
    memcpy(out_info->raw, raw_edid, valid_len);

    uint16_t mfg_raw = (uint16_t)(((uint16_t)raw_edid[8] << 8) | raw_edid[9]);
    out_info->mfg[0] = (char)('@' + ((mfg_raw >> 10) & 0x1Fu));
    out_info->mfg[1] = (char)('@' + ((mfg_raw >> 5) & 0x1Fu));
    out_info->mfg[2] = (char)('@' + (mfg_raw & 0x1Fu));
    out_info->mfg[3] = '\0';
    out_info->product_code = (uint16_t)((uint16_t)raw_edid[10] | ((uint16_t)raw_edid[11] << 8));
    snprintf(out_info->mon_name, sizeof(out_info->mon_name), "HDMI");

    for (uint32_t desc_idx = 0u; desc_idx < 4u; desc_idx++) {
        const uint8_t *desc_ptr = raw_edid + 54u + desc_idx * 18u;
        if (desc_ptr[0] == 0u && desc_ptr[1] == 0u && desc_ptr[2] == 0u && desc_ptr[3] == 0xFCu) {
            size_t out_pos = 0u;
            for (size_t char_idx = 5u; char_idx < 18u && out_pos < 13u; char_idx++) {
                if (desc_ptr[char_idx] == '\n' || desc_ptr[char_idx] == '\r' || desc_ptr[char_idx] == '\0') {
                    break;
                }
                out_info->mon_name[out_pos++] = (char)desc_ptr[char_idx];
            }
            out_info->mon_name[out_pos] = '\0';
        } else if (desc_ptr[0] == 0u && desc_ptr[1] == 0u && desc_ptr[2] == 0u && desc_ptr[3] == 0xFDu) {
            uint8_t off_flags = desc_ptr[4];
            out_info->min_v_hz = (uint32_t)desc_ptr[5] + (((off_flags & 0x01u) != 0u) ? 255u : 0u);
            out_info->max_v_hz = (uint32_t)desc_ptr[6] + (((off_flags & 0x02u) != 0u) ? 255u : 0u);
            out_info->min_h_khz = (uint32_t)desc_ptr[7] + (((off_flags & 0x04u) != 0u) ? 255u : 0u);
            out_info->max_h_khz = (uint32_t)desc_ptr[8] + (((off_flags & 0x08u) != 0u) ? 255u : 0u);
            out_info->max_pclk_mhz = (uint32_t)desc_ptr[9] * 10u;
        } else if (out_info->dtd_count < EDID_MAX_DTDS) {
            HdmiMode parsed_mode;
            if (parse_dtd_block(desc_ptr, &parsed_mode)) {
                out_info->dtds[out_info->dtd_count++] = parsed_mode;
            }
        }
    }

    uint32_t parsed_blocks = valid_len / 128u;
    for (uint32_t blk_idx = 1u; blk_idx < parsed_blocks; blk_idx++) {
        const uint8_t *blk_ptr = raw_edid + (blk_idx * 128u);
        if (blk_ptr[0] == 0x02u) {
            parse_cta_ext_block(blk_ptr, out_info);
        } else if (blk_ptr[0] == 0x70u) {
            parse_displayid_ext_block(blk_ptr, out_info);
        }
    }
    return true;
}

void phx_edid_print_summary(const EdidInfo *edid_info) {
    if (!edid_info || !edid_info->valid) {
        printf("EDID: invalid\n");
        return;
    }
    uint32_t block_cnt = edid_info->edid_len / 128u;
    printf("== EDID Summary (%u B, %u blocks) ==\n", edid_info->edid_len, block_cnt);
    printf("  mfg=%s prod=0x%04x name=\"%s\" ext_hdr=%u eeodb=%u\n",
           edid_info->mfg, (unsigned)edid_info->product_code, edid_info->mon_name,
           edid_info->ext_count_hdr, edid_info->ext_count_eeodb);
    printf("  range: V=%u..%uHz H=%u..%ukHz MaxPClk=%uMHz | MaxTMDS=%uMHz HF_VSDB=%u SCDC=%u\n",
           edid_info->min_v_hz, edid_info->max_v_hz, edid_info->min_h_khz, edid_info->max_h_khz,
           edid_info->max_pclk_mhz, edid_info->max_tmds_mhz,
           edid_info->has_hf_vsdb ? 1u : 0u, edid_info->scdc_present ? 1u : 0u);
    printf("  SVDs: VIC97=%u VIC63=%u VIC64=%u VIC16=%u | DisplayID=%u (ver=0x%02x)\n",
           edid_info->has_vic97 ? 1u : 0u, edid_info->has_vic63 ? 1u : 0u,
           edid_info->has_vic64 ? 1u : 0u, edid_info->has_vic16 ? 1u : 0u,
           edid_info->has_displayid ? 1u : 0u, (unsigned)edid_info->displayid_ver);
    for (uint32_t blk_idx = 0u; blk_idx < block_cnt; blk_idx++) {
        const uint8_t *blk_ptr = edid_info->raw + (blk_idx * 128u);
        printf("  Block %u: tag=0x%02x rev=0x%02x csum=%s\n",
               blk_idx, (unsigned)blk_ptr[0], (unsigned)blk_ptr[1],
               phx_edid_checksum_ok(blk_ptr) ? "OK" : "BAD");
        if (blk_idx >= 1u && blk_ptr[0] == 0x02u) {
            uint8_t dtd_off = blk_ptr[2];
            uint32_t cta_cur = 4u;
            while (cta_cur < dtd_off && cta_cur < 127u) {
                uint8_t cta_hdr = blk_ptr[cta_cur];
                uint8_t cta_tag = (cta_hdr >> 5) & 0x7u;
                uint8_t cta_len = cta_hdr & 0x1Fu;
                if (cta_cur + 1u + cta_len > dtd_off) {
                    break;
                }
                const uint8_t *cta_pay = blk_ptr + cta_cur + 1u;
                if (cta_tag == 7u && cta_len >= 22u && cta_pay[0] == 0x22u) {
                    printf("    CTA Ext 0x22 (DID TypeVII rev=0x%02x len=%u)\n",
                           (unsigned)cta_pay[1], (unsigned)cta_len);
                    for (uint32_t desc_off = 2u; desc_off + 20u <= (uint32_t)cta_len; desc_off += 20u) {
                        HdmiMode did_mode;
                        if (parse_displayid_timing20(cta_pay + desc_off, true, &did_mode)) {
                            uint32_t h_bp = did_mode.h_total - did_mode.h_active - did_mode.h_fp - did_mode.h_sync;
                            uint32_t v_bp = did_mode.v_total - did_mode.v_active - did_mode.v_fp - did_mode.v_sync;
                            printf("      TypeVII %s: %ux%u@%u.%03uHz pclk=%ukHz H=%u/%u/%u/%u(%c) V=%u/%u/%u/%u(%c) scram=%u tmds_ok=%u\n",
                                   did_mode.name, did_mode.h_active, did_mode.v_active,
                                   did_mode.refresh_mhz / 1000u, did_mode.refresh_mhz % 1000u,
                                   did_mode.pixclk_khz,
                                   did_mode.h_total, did_mode.h_fp, did_mode.h_sync, h_bp,
                                   did_mode.h_pol == 0u ? '+' : '-',
                                   did_mode.v_total, did_mode.v_fp, did_mode.v_sync, v_bp,
                                   did_mode.v_pol == 0u ? '+' : '-',
                                   did_mode.scrambling ? 1u : 0u,
                                   (did_mode.pixclk_khz <= 600000u) ? 1u : 0u);
                        }
                    }
                } else if (cta_tag == 7u && cta_len >= 8u && cta_pay[0] == 0x2Au) {
                    uint32_t desc_stride = 6u + (uint32_t)((cta_pay[1] >> 4) & 0x07u);
                    printf("    CTA Ext 0x2A (DID TypeX rev=0x%02x stride=%u len=%u)\n",
                           (unsigned)cta_pay[1], desc_stride, (unsigned)cta_len);
                    for (uint32_t desc_off = 2u; desc_off + desc_stride <= (uint32_t)cta_len; desc_off += desc_stride) {
                        uint8_t formula_code = cta_pay[desc_off] & 0x07u;
                        HdmiMode did_mode;
                        if (parse_displayid_type10_desc(cta_pay + desc_off, &did_mode)) {
                            uint32_t h_bp = did_mode.h_total - did_mode.h_active - did_mode.h_fp - did_mode.h_sync;
                            uint32_t v_bp = did_mode.v_total - did_mode.v_active - did_mode.v_fp - did_mode.v_sync;
                            printf("      TypeX(f=%u) %s: %ux%u@%u.%03uHz pclk=%ukHz H=%u/%u/%u/%u(%c) V=%u/%u/%u/%u(%c) scram=%u tmds_ok=%u\n",
                                   (unsigned)formula_code, did_mode.name,
                                   did_mode.h_active, did_mode.v_active,
                                   did_mode.refresh_mhz / 1000u, did_mode.refresh_mhz % 1000u,
                                   did_mode.pixclk_khz,
                                   did_mode.h_total, did_mode.h_fp, did_mode.h_sync, h_bp,
                                   did_mode.h_pol == 0u ? '+' : '-',
                                   did_mode.v_total, did_mode.v_fp, did_mode.v_sync, v_bp,
                                   did_mode.v_pol == 0u ? '+' : '-',
                                   did_mode.scrambling ? 1u : 0u,
                                   (did_mode.pixclk_khz <= 600000u) ? 1u : 0u);
                        }
                    }
                }
                cta_cur += 1u + cta_len;
            }
        }
        if (blk_idx >= 1u && blk_ptr[0] == 0x70u) {
            uint8_t sec_len = blk_ptr[2];
            uint8_t prod_type = blk_ptr[3];
            uint8_t ext_cnt = blk_ptr[4];
            uint8_t sec_sum = 0u;
            uint32_t end_off = 5u + (uint32_t)sec_len;
            if (end_off < 127u) {
                for (uint32_t sum_idx = 1u; sum_idx <= end_off; sum_idx++) {
                    sec_sum = (uint8_t)(sec_sum + blk_ptr[sum_idx]);
                }
            }
            printf("    DisplayID ver=%u.%u sec_len=%u prod_use=0x%02x ext=%u sec_csum=%s\n",
                   (unsigned)((blk_ptr[1] >> 4) & 0xFu), (unsigned)(blk_ptr[1] & 0xFu),
                   (unsigned)sec_len, (unsigned)prod_type, (unsigned)ext_cnt,
                   (end_off < 127u && sec_sum == 0u) ? "OK" : "BAD");
            uint32_t cursor = 5u;
            while (end_off <= 126u && cursor + 3u <= end_off) {
                uint8_t db_tag = blk_ptr[cursor];
                uint8_t db_rev = blk_ptr[cursor + 1u];
                uint8_t db_len = blk_ptr[cursor + 2u];
                if (db_tag == 0u && db_rev == 0u && db_len == 0u) {
                    break;
                }
                if (cursor + 3u + (uint32_t)db_len > end_off) {
                    break;
                }
                const uint8_t *pay_ptr = blk_ptr + cursor + 3u;
                printf("    DID DB tag=0x%02x rev=0x%02x len=%u:",
                       (unsigned)db_tag, (unsigned)db_rev, (unsigned)db_len);
                uint32_t show_len = (db_len > 24u) ? 24u : (uint32_t)db_len;
                for (uint32_t hex_idx = 0u; hex_idx < show_len; hex_idx++) {
                    printf(" %02x", (unsigned)pay_ptr[hex_idx]);
                }
                if (db_len > show_len) {
                    printf(" ...");
                }
                printf("\n");
                if (db_tag == 0x03u || db_tag == 0x22u) {
                    bool is_type7 = (db_tag == 0x22u);
                    for (uint32_t desc_off = 0u; desc_off + 20u <= (uint32_t)db_len; desc_off += 20u) {
                        HdmiMode did_mode;
                        if (parse_displayid_timing20(pay_ptr + desc_off, is_type7, &did_mode)) {
                            uint32_t h_bp = did_mode.h_total - did_mode.h_active - did_mode.h_fp - did_mode.h_sync;
                            uint32_t v_bp = did_mode.v_total - did_mode.v_active - did_mode.v_fp - did_mode.v_sync;
                            printf("      Timing(%s) %s: %ux%u@%u.%03uHz pclk=%ukHz H=%u/%u/%u/%u(%c) V=%u/%u/%u/%u(%c) scram=%u tmds_ok=%u\n",
                                   is_type7 ? "TypeVII" : "TypeI", did_mode.name,
                                   did_mode.h_active, did_mode.v_active,
                                   did_mode.refresh_mhz / 1000u, did_mode.refresh_mhz % 1000u,
                                   did_mode.pixclk_khz,
                                   did_mode.h_total, did_mode.h_fp, did_mode.h_sync, h_bp,
                                   did_mode.h_pol == 0u ? '+' : '-',
                                   did_mode.v_total, did_mode.v_fp, did_mode.v_sync, v_bp,
                                   did_mode.v_pol == 0u ? '+' : '-',
                                   did_mode.scrambling ? 1u : 0u,
                                   (did_mode.pixclk_khz <= 600000u) ? 1u : 0u);
                        }
                    }
                }
                cursor += 3u + (uint32_t)db_len;
            }
        }
    }
    printf("== Parsed Timings (%u entries) ==\n", edid_info->dtd_count);
    for (uint32_t dtd_idx = 0u; dtd_idx < edid_info->dtd_count; dtd_idx++) {
        const HdmiMode *mode_ptr = &edid_info->dtds[dtd_idx];
        uint32_t h_bp = mode_ptr->h_total - mode_ptr->h_active - mode_ptr->h_fp - mode_ptr->h_sync;
        uint32_t v_bp = mode_ptr->v_total - mode_ptr->v_active - mode_ptr->v_fp - mode_ptr->v_sync;
        printf("  [%u] %-10s %ux%u@%u.%03uHz pclk=%ukHz H=%u/%u/%u/%u(%c) V=%u/%u/%u/%u(%c) vic=%u scram=%u\n",
               dtd_idx, mode_ptr->name, mode_ptr->h_active, mode_ptr->v_active,
               mode_ptr->refresh_mhz / 1000u, mode_ptr->refresh_mhz % 1000u,
               mode_ptr->pixclk_khz,
               mode_ptr->h_total, mode_ptr->h_fp, mode_ptr->h_sync, h_bp,
               mode_ptr->h_pol == 0u ? '+' : '-',
               mode_ptr->v_total, mode_ptr->v_fp, mode_ptr->v_sync, v_bp,
               mode_ptr->v_pol == 0u ? '+' : '-',
               (unsigned)mode_ptr->vic, mode_ptr->scrambling ? 1u : 0u);
    }
}

const HdmiMode *phx_find_preset_mode(const char *mode_name) {
    if (!mode_name) {
        return NULL;
    }
    if (strcmp(mode_name, "4k60") == 0) {
        return &kMode4k60;
    }
    if (strcmp(mode_name, "2k120") == 0) {
        return &kMode2k120;
    }
    if (strcmp(mode_name, "1080p60") == 0) {
        return &kMode1080p60;
    }
    if (strcmp(mode_name, "1080p120") == 0) {
        return &kMode1080p120;
    }
    if (strcmp(mode_name, "1080p144") == 0) {
        return &kMode1080p144;
    }
    if (strcmp(mode_name, "1080p160") == 0) {
        return &kMode1080p160;
    }
    if (strcmp(mode_name, "1080p240") == 0) {
        return &kMode1080p240;
    }
    return NULL;
}

static uint32_t u32_abs_diff(uint32_t lhs_val, uint32_t rhs_val) {
    return (lhs_val >= rhs_val) ? (lhs_val - rhs_val) : (rhs_val - lhs_val);
}

const char *phx_match_mode_name(uint32_t width, uint32_t height, uint32_t refresh_mhz) {
    typedef struct {
        const char *mode_name;
        uint32_t mode_w;
        uint32_t mode_h;
        uint32_t nom_mhz;
    } ModeMatchEntry;
    static const ModeMatchEntry kMatchTable[] = {
        {"4k60", 3840u, 2160u, 60000u},
        {"2k120", 2560u, 1440u, 120000u},
        {"1080p60", 1920u, 1080u, 60000u},
        {"1080p120", 1920u, 1080u, 120000u},
        {"1080p144", 1920u, 1080u, 144000u},
        {"1080p160", 1920u, 1080u, 160000u},
        {"1080p240", 1920u, 1080u, 240000u},
    };
    const char *best_name = NULL;
    uint32_t best_diff = PHX_HDMI_REFRESH_TOL_MHZ + 1u;
    for (size_t cand_idx = 0u; cand_idx < sizeof(kMatchTable) / sizeof(kMatchTable[0]); cand_idx++) {
        const ModeMatchEntry *entry_ptr = &kMatchTable[cand_idx];
        if (entry_ptr->mode_w == width && entry_ptr->mode_h == height) {
            uint32_t diff_mhz = u32_abs_diff(refresh_mhz, entry_ptr->nom_mhz);
            if (diff_mhz <= PHX_HDMI_REFRESH_TOL_MHZ && diff_mhz < best_diff) {
                best_diff = diff_mhz;
                best_name = entry_ptr->mode_name;
            }
        }
    }
    return best_name;
}

static bool find_edid_dtd_by_name(const EdidInfo *edid_info, const char *mode_name, HdmiMode *out_mode) {
    if (!edid_info || !edid_info->valid) {
        return false;
    }
    for (uint32_t dtd_idx = 0u; dtd_idx < edid_info->dtd_count; dtd_idx++) {
        if (strcmp(edid_info->dtds[dtd_idx].name, mode_name) == 0 &&
            edid_info->dtds[dtd_idx].pixclk_khz <= 600000u) {
            *out_mode = edid_info->dtds[dtd_idx];
            return true;
        }
    }
    return false;
}

bool phx_edid_select_mode(const EdidInfo *edid_info, const char *req_mode_name, HdmiMode *out_mode) {
    if (req_mode_name != NULL && strcmp(req_mode_name, "auto") != 0) {
        if (find_edid_dtd_by_name(edid_info, req_mode_name, out_mode)) {
            return true;
        }
        const HdmiMode *preset_ptr = phx_find_preset_mode(req_mode_name);
        if (preset_ptr != NULL) {
            *out_mode = *preset_ptr;
            return true;
        }
        return false;
    }
    if (edid_info && edid_info->valid) {
        bool hdmi20_ready = (edid_info->max_tmds_mhz >= 594u && edid_info->scdc_present);
        if (hdmi20_ready && find_edid_dtd_by_name(edid_info, "4k60", out_mode)) {
            return true;
        }
        if (edid_info->max_tmds_mhz >= 498u && edid_info->scdc_present &&
            find_edid_dtd_by_name(edid_info, "2k120", out_mode)) {
            return true;
        }
        if (edid_info->dtd_count > 0u) {
            const HdmiMode *first_dtd = &edid_info->dtds[0];
            if (!first_dtd->scrambling ||
                (edid_info->scdc_present && edid_info->max_tmds_mhz * 1000u >= first_dtd->pixclk_khz)) {
                *out_mode = *first_dtd;
                return true;
            }
        }
        if (find_edid_dtd_by_name(edid_info, "1080p60", out_mode)) {
            return true;
        }
    }
    *out_mode = kMode1080p60;
    return true;
}
