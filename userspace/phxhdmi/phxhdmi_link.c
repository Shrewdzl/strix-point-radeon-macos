#include "phxhdmi_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DMUB_CMD_VBIOS 128u
#define DMUB_SUB_DIGX_ENCODER 0u
#define DMUB_SUB_DIG1_TRANSMITTER 1u
#define DMUB_SUB_SET_PIXEL_CLOCK 2u
#define DMUB_PAYLOAD_ENCODER 12u
#define DMUB_PAYLOAD_TRANSMITTER 60u
#define DMUB_PAYLOAD_PIXEL_CLOCK 16u

#define ATOM_PHY_ID_UNIPHYB 1u
#define ATOM_COMBOPHY_PLL1 21u
#define ATOM_ENC_OBJ_INTERNAL_UNIPHY 0x1Eu
#define ATOM_CONN_OBJ_HDMI_TYPE_A 0x0Cu
#define ATOM_CRTC2 1u
#define ATOM_CRTC_INVALID 0xFFu
#define ATOM_MODE_HDMI 3u
#define ATOM_HPD2_SEL 2u
#define ATOM_ENC_CMD_STREAM_SETUP 0x0Fu
#define ATOM_TX_ACTION_DISABLE 0u
#define ATOM_TX_ACTION_ENABLE 1u
#define ATOM_HPO_INST_TMDS 0xF6u
#define ATOM_ENGINE_DIGB 1u

#define COLD_BRIDGE_POLL_MS 150u
#define COLD_BRIDGE_MIN_MS 1800u
#define COLD_BRIDGE_CAP_MS 4500u
#define PATROL_FIRST_MS 500u
#define PATROL_STEP_MS 300u
#define PATROL_COLD_MIN_MS 2000ull
#define PATROL_RETRAIN_NO_CLK_MS 1800ull
#define TOTAL_HEAL_CAP_MS 10500ull
#define MAX_LINK_RETRAINS 2u
#define DPG1_BLACK_CONTROL 0x00001041u
#define DPG1_COLORBAR_CONTROL 0x00661001u

static uint32_t phx_dpg1_control_value(void) {
    const char *debug_env = getenv("PHX_HDMI_DEBUG_COLORBAR");
    if (debug_env != NULL && strcmp(debug_env, "1") == 0) {
        return DPG1_COLORBAR_CONTROL;
    }
    return DPG1_BLACK_CONTROL;
}

static void build_cmd_set_pixel_clock(uint8_t cmd_buf[64], uint32_t pixclk_khz, bool power_down) {
    const HDMI_PORT_PROFILE *port_prof = phx_get_hdmi_port_profile();
    memset(cmd_buf, 0, 64u);
    uint32_t cmd_hdr = (uint32_t)DMUB_CMD_VBIOS |
                       ((uint32_t)DMUB_SUB_SET_PIXEL_CLOCK << 8) |
                       ((uint32_t)DMUB_PAYLOAD_PIXEL_CLOCK << 24);
    phx_put_le32(cmd_buf, cmd_hdr);
    uint8_t *body_ptr = cmd_buf + 4u;
    if (power_down) {
        phx_put_le32(body_ptr + 0u, 0u);
        body_ptr[4] = port_prof->pll_id;
        body_ptr[5] = 0u;
        body_ptr[6] = 0u;
        body_ptr[7] = 0x01u;
        body_ptr[8] = ATOM_CRTC_INVALID;
        body_ptr[9] = 0u;
    } else {
        phx_put_le32(body_ptr + 0u, pixclk_khz * 10u);
        body_ptr[4] = port_prof->pll_id;
        body_ptr[5] = ATOM_ENC_OBJ_INTERNAL_UNIPHY;
        body_ptr[6] = ATOM_MODE_HDMI;
        body_ptr[7] = 0x00u;
        body_ptr[8] = port_prof->crtc_idx;
        body_ptr[9] = 0x00u;
    }
}

static void build_cmd_digx_encoder_setup(uint8_t cmd_buf[64], uint32_t pixclk_khz) {
    const HDMI_PORT_PROFILE *port_prof = phx_get_hdmi_port_profile();
    memset(cmd_buf, 0, 64u);
    uint32_t cmd_hdr = (uint32_t)DMUB_CMD_VBIOS |
                       ((uint32_t)DMUB_SUB_DIGX_ENCODER << 8) |
                       ((uint32_t)DMUB_PAYLOAD_ENCODER << 24);
    phx_put_le32(cmd_buf, cmd_hdr);
    uint8_t *body_ptr = cmd_buf + 4u;
    body_ptr[0] = port_prof->dig_idx;
    body_ptr[1] = ATOM_ENC_CMD_STREAM_SETUP;
    body_ptr[2] = ATOM_MODE_HDMI;
    body_ptr[3] = 4u;
    phx_put_le32(body_ptr + 4u, pixclk_khz / 10u);
    body_ptr[8] = 0u;
    body_ptr[9] = 0u;
}

static void build_cmd_tx_control(uint8_t cmd_buf[64], bool enable_tx, uint32_t symclk_khz) {
    const HDMI_PORT_PROFILE *port_prof = phx_get_hdmi_port_profile();
    memset(cmd_buf, 0, 64u);
    uint32_t cmd_hdr = (uint32_t)DMUB_CMD_VBIOS |
                       ((uint32_t)DMUB_SUB_DIG1_TRANSMITTER << 8) |
                       ((uint32_t)DMUB_PAYLOAD_TRANSMITTER << 24);
    phx_put_le32(cmd_buf, cmd_hdr);
    uint8_t *body_ptr = cmd_buf + 4u;
    body_ptr[0] = port_prof->phy_id;
    body_ptr[1] = enable_tx ? ATOM_TX_ACTION_ENABLE : ATOM_TX_ACTION_DISABLE;
    body_ptr[2] = ATOM_MODE_HDMI;
    body_ptr[3] = enable_tx ? 4u : 0u;
    phx_put_le32(body_ptr + 4u, enable_tx ? (symclk_khz / 10u) : 0u);
    body_ptr[8] = port_prof->hpd_idx;
    body_ptr[9] = 0u;
    body_ptr[10] = enable_tx ? 0u : ATOM_CONN_OBJ_HDMI_TYPE_A;
    body_ptr[11] = ATOM_HPO_INST_TMDS;
}

void phx_build_avi_infoframe(const HdmiMode *mode_ptr, uint32_t out_dwords[9]) {
    uint8_t header_bytes[4] = {0x82u, 0x02u, 0x0Du, 0x00u};
    uint8_t payload_buf[32];
    memset(payload_buf, 0, sizeof(payload_buf));
    payload_buf[1] = (uint8_t)(2u | (3u << 2) | (1u << 4));
    payload_buf[2] = (uint8_t)(8u | (2u << 4));
    payload_buf[3] = (uint8_t)(1u << 7);
    payload_buf[4] = mode_ptr->vic;
    payload_buf[5] = 0u;
    uint32_t bar_bottom = mode_ptr->v_total + 1u;
    uint32_t bar_right = mode_ptr->h_total + 1u;
    payload_buf[8] = (uint8_t)(bar_bottom & 0xFFu);
    payload_buf[9] = (uint8_t)((bar_bottom >> 8) & 0xFFu);
    payload_buf[12] = (uint8_t)(bar_right & 0xFFu);
    payload_buf[13] = (uint8_t)((bar_right >> 8) & 0xFFu);
    uint32_t csum_total = (uint32_t)header_bytes[0] + header_bytes[1] + header_bytes[2];
    for (size_t byte_idx = 1u; byte_idx <= 13u; byte_idx++) {
        csum_total += payload_buf[byte_idx];
    }
    payload_buf[0] = (uint8_t)((0x100u - (csum_total & 0xFFu)) & 0xFFu);
    out_dwords[0] = phx_get_le32(header_bytes);
    for (size_t word_idx = 0u; word_idx < 8u; word_idx++) {
        out_dwords[1u + word_idx] = phx_get_le32(payload_buf + word_idx * 4u);
    }
}

bool phx_verify_avi_checksum(const uint32_t avi_words[9], uint8_t expect_vic) {
    uint32_t csum_val = (avi_words[0] & 0xFFu) +
                        ((avi_words[0] >> 8) & 0xFFu) +
                        ((avi_words[0] >> 16) & 0xFFu);
    for (size_t byte_idx = 0u; byte_idx < 14u; byte_idx++) {
        uint32_t word_val = avi_words[1u + byte_idx / 4u];
        csum_val += (word_val >> ((byte_idx % 4u) * 8u)) & 0xFFu;
    }
    return ((csum_val & 0xFFu) == 0u) && ((avi_words[2] & 0xFFu) == expect_vic);
}

static int dmub_send_cmd(HwOps *ops_ptr, const char *label_str, const uint8_t cmd_buf[64],
                         uint32_t timeout_ms) {
    if (!ops_ptr->allow_pipe_write) {
        fprintf(stderr, "SAFETY BLOCK: dmub_send_cmd without allow_pipe_write\n");
        return -99;
    }
    uint32_t cntl_val = phx_safe_rd(ops_ptr, REG_DMCUB_CNTL);
    uint32_t scratch0_val = phx_safe_rd(ops_ptr, REG_DMCUB_SCRATCH0);
    if ((cntl_val & 0x00010000u) == 0u || (scratch0_val & 2u) == 0u) {
        fprintf(stderr, "DMCUB not ready: CNTL=0x%08x SCRATCH0=0x%08x\n", cntl_val, scratch0_val);
        return -1;
    }
    uint32_t in_base = phx_safe_rd(ops_ptr, REG_DMCUB_INBOX1_BASE);
    uint32_t in_size = phx_safe_rd(ops_ptr, REG_DMCUB_INBOX1_SIZE);
    uint32_t wptr_val = phx_safe_rd(ops_ptr, REG_DMCUB_INBOX1_WPTR);
    uint32_t rptr_val = phx_safe_rd(ops_ptr, REG_DMCUB_INBOX1_RPTR);
    if (in_size < 256u || in_size > 65536u || (in_size % 64u) != 0u ||
        wptr_val >= in_size || rptr_val >= in_size || (wptr_val % 64u) != 0u) {
        fprintf(stderr, "DMCUB bad ring: base=0x%08x size=0x%x wptr=0x%x rptr=0x%x\n",
                in_base, in_size, wptr_val, rptr_val);
        return -2;
    }
    if (in_base < 0x80000000u) {
        fprintf(stderr, "DMCUB unexpected inbox1 base=0x%08x\n", in_base);
        return -3;
    }
    uint64_t r4_mc = ((uint64_t)phx_safe_rd(ops_ptr, REG_DMCUB_R4_OFF_HI) << 32) |
                     (uint64_t)phx_safe_rd(ops_ptr, REG_DMCUB_R4_OFF);
    if (r4_mc < ops_ptr->fb_mc_base) {
        fprintf(stderr, "DMCUB bad r4_mc=0x%llx fb_mc_base=0x%llx\n",
                (unsigned long long)r4_mc, (unsigned long long)ops_ptr->fb_mc_base);
        return -4;
    }
    uint64_t ring_vram_off = (r4_mc - ops_ptr->fb_mc_base) + (uint64_t)(in_base - 0x80000000u);
    if (ring_vram_off + in_size > ops_ptr->fb_size) {
        fprintf(stderr, "DMCUB ring out of carveout: off=0x%llx size=0x%x fb_size=0x%llx\n",
                (unsigned long long)ring_vram_off, in_size, (unsigned long long)ops_ptr->fb_size);
        return -5;
    }
    if (!phx_wait_mask_eq(ops_ptr, REG_DMCUB_INBOX1_RPTR, 0xFFFFFFFFu, wptr_val, 100u, 1000u)) {
        fprintf(stderr, "DMCUB busy before %s: wptr=0x%x rptr=0x%x\n",
                label_str, wptr_val, phx_safe_rd(ops_ptr, REG_DMCUB_INBOX1_RPTR));
        return -6;
    }
    uint64_t slot_off = ring_vram_off + wptr_val;
    for (uint32_t word_idx = 0u; word_idx < 16u; word_idx++) {
        uint32_t word_val = phx_get_le32(cmd_buf + word_idx * 4u);
        if (ops_ptr->vram_wr(ops_ptr->ctx_ptr, slot_off + word_idx * 4u, word_val) != 0) {
            return -7;
        }
    }
    for (uint32_t word_idx = 0u; word_idx < 16u; word_idx++) {
        uint32_t want_val = phx_get_le32(cmd_buf + word_idx * 4u);
        uint32_t got_val = ops_ptr->vram_rd(ops_ptr->ctx_ptr, slot_off + word_idx * 4u);
        if (got_val != want_val) {
            fprintf(stderr, "DMCUB flush mismatch at +0x%x: want=0x%08x got=0x%08x\n",
                    word_idx * 4u, want_val, got_val);
            return -8;
        }
    }
    uint32_t next_wptr = (wptr_val + 64u) % in_size;
    if (phx_safe_wr(ops_ptr, REG_DMCUB_INBOX1_WPTR, next_wptr) != 0) {
        return -9;
    }
    uint32_t max_tries = timeout_ms * 10u;
    bool cmd_ok = phx_wait_mask_eq(ops_ptr, REG_DMCUB_INBOX1_RPTR, 0xFFFFFFFFu, next_wptr, 100u, max_tries);
    if (!cmd_ok) {
        fprintf(stderr, "DMCUB %s timeout wptr=0x%x rptr=0x%x\n",
                label_str, next_wptr, phx_safe_rd(ops_ptr, REG_DMCUB_INBOX1_RPTR));
        return -10;
    }
    return 0;
}

static int vpg1_write_packet0(const HwOps *ops_ptr, const uint32_t dwords[9]) {
    uint32_t mem_pwr = phx_safe_rd(ops_ptr, REG_VPG1_MEM_PWR);
    if ((mem_pwr & 0x00000100u) != 0u) {
        if (phx_safe_rmw(ops_ptr, REG_VPG1_MEM_PWR, 0x00000011u, 0x00000001u) != 0) {
            return -1;
        }
        if (!phx_wait_mask_eq(ops_ptr, REG_VPG1_MEM_PWR, 0x00000100u, 0u, 100u, 100u)) {
            return -11;
        }
    }
    (void)phx_wait_mask_eq(ops_ptr, REG_VPG1_GENERIC_STATUS, 0x00000002u, 0u, 10u, 50u);
    if (phx_safe_rmw(ops_ptr, REG_VPG1_GENERIC_STATUS, 0x00000010u, 0x00000010u) != 0) {
        return -2;
    }
    for (uint32_t word_idx = 0u; word_idx < 9u; word_idx++) {
        if (phx_safe_rmw(ops_ptr, REG_VPG1_PACKET_ACCESS_CTRL, 0x000000FFu, word_idx) != 0) {
            return -3;
        }
        if (phx_safe_wr(ops_ptr, REG_VPG1_PACKET_DATA, dwords[word_idx]) != 0) {
            return -4;
        }
    }
    if (phx_safe_rmw(ops_ptr, REG_VPG1_GSP_IMMED_UPDATE, 0x00000001u, 0x00000001u) != 0) {
        return -7;
    }
    return 0;
}

static int hdmi1_update_info_packets(const HwOps *ops_ptr, const uint32_t avi_dwords[9]) {
    if (phx_safe_rmw(ops_ptr, REG_DIG1_HDMI_DB_CONTROL, 0x00001000u, 0x00001000u) != 0) {
        return -1;
    }
    if (phx_safe_rmw(ops_ptr, REG_DIG1_AFMT_CNTL, 0x00000001u, 0x00000001u) != 0) {
        return -2;
    }
    if (vpg1_write_packet0(ops_ptr, avi_dwords) != 0) {
        return -3;
    }
    if (phx_safe_wr(ops_ptr, REG_DIG1_HDMI_GEN_PKT_CTRL0, 0x00000003u) != 0) {
        return -4;
    }
    if (phx_safe_wr(ops_ptr, REG_DIG1_HDMI_GEN_PKT_CTRL1, 0x00000002u) != 0) {
        return -5;
    }
    static const uint32_t kClearRegs[] = {
        REG_DIG1_HDMI_GEN_PKT_CTRL2,
        REG_DIG1_HDMI_GEN_PKT_CTRL3,
        REG_DIG1_HDMI_GEN_PKT_CTRL4,
        REG_DIG1_HDMI_GEN_PKT_CTRL6,
        REG_DIG1_HDMI_GEN_PKT_CTRL7,
        REG_DIG1_HDMI_GEN_PKT_CTRL8,
        REG_DIG1_HDMI_GEN_PKT_CTRL9,
        REG_DIG1_HDMI_GEN_PKT_CTRL10,
    };
    for (size_t reg_idx = 0u; reg_idx < sizeof(kClearRegs) / sizeof(kClearRegs[0]); reg_idx++) {
        if (phx_safe_wr(ops_ptr, kClearRegs[reg_idx], 0u) != 0) {
            return -6;
        }
    }
    return 0;
}

static int dig1_reset_fifo(const HwOps *ops_ptr, bool reset_assert) {
    uint32_t want_bit = reset_assert ? 1u : 0u;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_FIFO_CTRL0, 0x00000002u, want_bit << 1) != 0) {
        return -1;
    }
    uint32_t fe_clk = phx_safe_rd(ops_ptr, REG_DIG1_FE_CLK_CNTL);
    if ((fe_clk & 0x00000800u) != 0u) {
        (void)phx_wait_mask_eq(ops_ptr, REG_DIG1_FIFO_CTRL0, 0x00100000u, want_bit << 20, 10u, 5000u);
    } else {
        ops_ptr->delay_us(ops_ptr->ctx_ptr, 10u);
    }
    return 0;
}

static int dig1_setup_stream_encoder(const HwOps *ops_ptr) {
    if (phx_safe_rmw(ops_ptr, REG_DIG1_BE_CNTL, 0x00000200u, 0x00000200u) != 0) return -1;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_FE_CLK_CNTL, 0x00000007u, ATOM_MODE_HDMI) != 0) return -2;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_STREAM_MAPPER_CONTROL, 0x00000007u, 1u) != 0) return -3;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_FIFO_CTRL0, 0x00000100u, 0u) != 0) return -4;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_FIFO_CTRL0, 0x0000007Cu, 7u << 2) != 0) return -5;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_FE_CLK_CNTL, 0x00000010u, 0x00000010u) != 0) return -6;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_FE_EN_CNTL, 0x00000001u, 0x00000001u) != 0) return -7;
    if (dig1_reset_fifo(ops_ptr, true) != 0) return -8;
    if (dig1_reset_fifo(ops_ptr, false) != 0) return -9;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_FIFO_CTRL0, 0x00000001u, 0x00000001u) != 0) return -10;
    return 0;
}

int phx_link_off(HwOps *ops_ptr, bool reset_scdc) {
    if (reset_scdc && phx_hpd2_connected(ops_ptr)) {
        (void)phx_scdc_write_config(ops_ptr, false, false);
    }
    (void)phx_safe_rmw(ops_ptr, REG_DIG1_HDMI_GC, 0x00000001u, 0x00000001u);
    static const uint32_t kGenRegs[] = {
        REG_DIG1_HDMI_GEN_PKT_CTRL0, REG_DIG1_HDMI_GEN_PKT_CTRL1,
        REG_DIG1_HDMI_GEN_PKT_CTRL2, REG_DIG1_HDMI_GEN_PKT_CTRL3,
        REG_DIG1_HDMI_GEN_PKT_CTRL4, REG_DIG1_HDMI_GEN_PKT_CTRL6,
        REG_DIG1_HDMI_GEN_PKT_CTRL7, REG_DIG1_HDMI_GEN_PKT_CTRL8,
        REG_DIG1_HDMI_GEN_PKT_CTRL9, REG_DIG1_HDMI_GEN_PKT_CTRL10,
    };
    for (size_t reg_idx = 0u; reg_idx < sizeof(kGenRegs) / sizeof(kGenRegs[0]); reg_idx++) {
        (void)phx_safe_wr(ops_ptr, kGenRegs[reg_idx], 0u);
    }
    (void)phx_safe_rmw(ops_ptr, REG_DIG1_HDMI_CONTROL, 0x01000017u, 0x00000011u);
    (void)phx_safe_rmw(ops_ptr, REG_DIG1_FIFO_CTRL0, 0x00000001u, 0u);
    (void)phx_safe_rmw(ops_ptr, REG_DIG1_FE_EN_CNTL, 0x00000001u, 0u);
    (void)phx_safe_rmw(ops_ptr, REG_DIG1_FE_CLK_CNTL, 0x00000010u, 0u);
    (void)phx_safe_rmw(ops_ptr, REG_DIG1_FIFO_CTRL0, 0x00000100u, 0u);
    (void)phx_safe_rmw(ops_ptr, REG_DIG1_BE_CNTL, 0x00000200u, 0u);

    (void)phx_safe_wr(ops_ptr, REG_ODM1_DATA_SOURCE_SELECT, 0xFFFF0000u);
    (void)phx_safe_wr(ops_ptr, REG_ODM1_MEMORY_CONFIG, 0u);
    (void)phx_safe_rmw(ops_ptr, REG_OTG1_CONTROL, 0x00000001u, 0u);
    (void)phx_safe_rmw(ops_ptr, REG_VTG1_CONTROL, 0x80000000u, 0u);
    (void)phx_wait_mask_eq(ops_ptr, REG_OTG1_CLOCK_CONTROL, 0x00010000u, 0u, 10u, 10000u);
    if ((phx_safe_rd(ops_ptr, REG_ODM1_INPUT_GLOBAL_CONTROL) & 0x00000400u) != 0u) {
        (void)phx_safe_rmw(ops_ptr, REG_ODM1_INPUT_GLOBAL_CONTROL, 0x00001000u, 0x00001000u);
    }
    (void)phx_safe_rmw(ops_ptr, REG_OTG1_CLOCK_CONTROL, 0x00000003u, 0u);
    (void)phx_safe_rmw(ops_ptr, REG_ODM1_INPUT_CLOCK_CONTROL, 0x00000003u, 0u);
    (void)phx_safe_wr(ops_ptr, REG_DPG1_CONTROL, 0u);
    (void)phx_safe_wr(ops_ptr, REG_DPG1_COLOUR_R_CR, 0u);
    (void)phx_safe_wr(ops_ptr, REG_DPG1_COLOUR_G_Y, 0u);
    (void)phx_safe_wr(ops_ptr, REG_DPG1_COLOUR_B_CB, 0u);
    (void)phx_safe_wr(ops_ptr, REG_DPG1_RAMP_CONTROL, 0u);
    (void)phx_safe_rmw(ops_ptr, REG_OPP_PIPE1_CONTROL, 0x00000001u, 0u);

    uint32_t be_en = phx_safe_rd(ops_ptr, REG_DIG1_BE_EN_CNTL);
    uint32_t be_clk = phx_safe_rd(ops_ptr, REG_DIG1_BE_CLK_CNTL);
    if ((be_en & 0x00000001u) != 0u || (be_clk & 0x00000010u) != 0u) {
        uint8_t cmd_tx_off[64];
        build_cmd_tx_control(cmd_tx_off, false, 0u);
        (void)dmub_send_cmd(ops_ptr, "TX_DISABLE", cmd_tx_off, 500u);
    }
    (void)phx_safe_rmw(ops_ptr, REG_DIG1_BE_CLK_CNTL, 0x00000010u, 0u);
    (void)phx_safe_rmw(ops_ptr, REG_SYMCLKB_CLOCK_ENABLE, 0x00000711u, 0u);

    uint8_t cmd_pll_off[64];
    build_cmd_set_pixel_clock(cmd_pll_off, 0u, true);
    (void)dmub_send_cmd(ops_ptr, "SET_PIXEL_CLOCK_OFF", cmd_pll_off, 500u);
    return 0;
}

int phx_link_program_single(HwOps *ops_ptr, const HdmiMode *mode_ptr) {
    if (!phx_hpd2_connected(ops_ptr)) {
        return 2;
    }
    uint32_t dom1_pg = phx_safe_rd(ops_ptr, REG_DOMAIN1_PG_STATUS);
    if ((dom1_pg & 0xC0000000u) != 0u) {
        fprintf(stderr, "DOMAIN1 not powered on (0x%08x)\n", dom1_pg);
        return 3;
    }

    (void)phx_link_off(ops_ptr, true);
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 150000u);

    if (mode_ptr->scrambling) {
        if (phx_scdc_write_config(ops_ptr, true, true) != 0) {
            fprintf(stderr, "WARN: pre-TX SCDC 0x20=0x03 write failed for %s\n", mode_ptr->name);
        }
    } else {
        (void)phx_scdc_write_config(ops_ptr, false, false);
    }

    if (phx_safe_rmw(ops_ptr, REG_OTG_PIXEL_RATE_DIV, MASK_OTG_PIXEL_RATE_DIV_OTG1, (3u << 4)) != 0) return 10;
    if (phx_safe_rmw(ops_ptr, REG_ODM1_INPUT_CLOCK_CONTROL, 0x00000003u, 0x00000003u) != 0) return 11;
    (void)phx_wait_mask_eq(ops_ptr, REG_ODM1_INPUT_CLOCK_CONTROL, 0x00000004u, 0x00000004u, 10u, 200u);
    if (phx_safe_rmw(ops_ptr, REG_OTG1_CLOCK_CONTROL, 0x00000003u, 0x00000003u) != 0) return 12;
    (void)phx_wait_mask_eq(ops_ptr, REG_OTG1_CLOCK_CONTROL, 0x00000100u, 0x00000100u, 10u, 200u);

    if (phx_safe_rmw(ops_ptr, REG_OTG1_PIXEL_RATE_CNTL, 0x00003018u, 0u) != 0) return 13;
    uint8_t cmd_pixclk[64];
    build_cmd_set_pixel_clock(cmd_pixclk, mode_ptr->pixclk_khz, false);
    if (dmub_send_cmd(ops_ptr, "SET_PIXEL_CLOCK", cmd_pixclk, 500u) != 0) return 14;
    if (phx_safe_rmw(ops_ptr, REG_PHYPLLB_PIXCLK_RESYNC_CNTL, 0x00000030u, 0u) != 0) return 15;

    uint32_t h_blank_start = mode_ptr->h_total - mode_ptr->h_fp;
    uint32_t h_blank_end = h_blank_start - mode_ptr->h_active;
    uint32_t v_blank_start = mode_ptr->v_total - mode_ptr->v_fp;
    uint32_t v_blank_end = v_blank_start - mode_ptr->v_active;
    uint32_t v_fp2 = (mode_ptr->vstartup > v_blank_end + 1u)
                         ? (mode_ptr->vstartup - v_blank_end - 1u)
                         : 0u;

    if (phx_safe_wr(ops_ptr, REG_OTG1_H_TOTAL, mode_ptr->h_total - 1u) != 0) return 20;
    if (phx_safe_rmw(ops_ptr, REG_OTG1_H_SYNC_A, 0x7FFF7FFFu, mode_ptr->h_sync << 16) != 0) return 21;
    if (phx_safe_rmw(ops_ptr, REG_OTG1_H_BLANK_START_END, 0x7FFF7FFFu,
                     h_blank_start | (h_blank_end << 16)) != 0) return 22;
    if (phx_safe_rmw(ops_ptr, REG_OTG1_H_SYNC_A_CNTL, 0x00000001u, mode_ptr->h_pol & 1u) != 0) return 23;

    if (phx_safe_wr(ops_ptr, REG_OTG1_V_TOTAL, mode_ptr->v_total - 1u) != 0) return 24;
    if (phx_safe_wr(ops_ptr, REG_OTG1_V_TOTAL_MAX, mode_ptr->v_total - 1u) != 0) return 25;
    if (phx_safe_wr(ops_ptr, REG_OTG1_V_TOTAL_MIN, mode_ptr->v_total - 1u) != 0) return 26;
    if (phx_safe_rmw(ops_ptr, REG_OTG1_V_SYNC_A, 0x7FFF7FFFu, mode_ptr->v_sync << 16) != 0) return 27;
    if (phx_safe_rmw(ops_ptr, REG_OTG1_V_BLANK_START_END, 0x7FFF7FFFu,
                     v_blank_start | (v_blank_end << 16)) != 0) return 28;
    if (phx_safe_rmw(ops_ptr, REG_OTG1_V_SYNC_A_CNTL, 0x00000001u, mode_ptr->v_pol & 1u) != 0) return 29;

    if (phx_safe_rmw(ops_ptr, REG_OTG1_INTERLACE_CONTROL, 0x00000001u, 0u) != 0) return 30;
    if (phx_safe_wr(ops_ptr, REG_OTG1_STEREO_CONTROL, 0u) != 0) return 31;
    if (phx_safe_wr(ops_ptr, REG_OTG1_3D_STRUCTURE_CONTROL, 0u) != 0) return 32;
    if (phx_safe_rmw(ops_ptr, REG_VTG1_CONTROL, 0x80000000u, 0u) != 0) return 33;
    if (phx_safe_rmw(ops_ptr, REG_OTG1_CONTROL, 0x00003000u, 0u) != 0) return 34;
    if (phx_safe_wr(ops_ptr, REG_OTG1_VSTARTUP_PARAM, mode_ptr->vstartup) != 0) return 35;
    if (phx_safe_wr(ops_ptr, REG_OTG1_VUPDATE_PARAM,
                    mode_ptr->vupdate_off | (mode_ptr->vupdate_width << 16)) != 0) return 36;
    if (phx_safe_wr(ops_ptr, REG_OTG1_VREADY_PARAM, mode_ptr->vready_off) != 0) return 37;
    if (phx_safe_rmw(ops_ptr, REG_VTG1_CONTROL, 0x7FFF7FFFu,
                     (v_blank_start << 16) | (v_fp2 & 0x7FFFu)) != 0) return 38;
    if (phx_safe_rmw(ops_ptr, REG_ODM1_DATA_FORMAT_CONTROL, 0x00000033u, 0u) != 0) return 39;
    if (phx_safe_rmw(ops_ptr, REG_OTG1_H_TIMING_CNTL, 0x00000003u, 0u) != 0) return 40;
    if (phx_safe_wr(ops_ptr, REG_ODM1_MEMORY_CONFIG, 0u) != 0) return 41;
    if (phx_safe_wr(ops_ptr, REG_ODM1_DATA_SOURCE_SELECT, 0xFFF10000u) != 0) return 42;

    if (phx_safe_rmw(ops_ptr, REG_MPC_OUT1_MUX, 0x00000300u, 0x00000100u) != 0) return 43;
    if (phx_safe_rmw(ops_ptr, REG_OPP_PIPE1_CONTROL, 0x00000001u, 0x00000001u) != 0) return 44;
    if (phx_safe_wr(ops_ptr, REG_FMT1_DYNAMIC_EXP_CNTL, 0u) != 0) return 45;
    if (phx_safe_wr(ops_ptr, REG_FMT1_BIT_DEPTH_CONTROL, 0u) != 0) return 46;
    if (phx_safe_wr(ops_ptr, REG_FMT1_CONTROL, 0u) != 0) return 47;
    if (phx_safe_wr(ops_ptr, REG_FMT1_CLAMP_CNTL, 0x00000001u) != 0) return 48;
    if (phx_safe_wr(ops_ptr, REG_FMT1_422_CONTROL, 0u) != 0) return 49;
    if (phx_safe_rmw(ops_ptr, REG_OPPBUF1_CONTROL, 0x0FFF3FFFu, mode_ptr->h_active) != 0) return 50;

    uint32_t dpg_dims = ((mode_ptr->h_active & 0x3FFFu) << 16) | (mode_ptr->v_active & 0x3FFFu);
    if (phx_safe_wr(ops_ptr, REG_DPG1_DIMENSIONS, dpg_dims) != 0) return 51;
    if (phx_safe_wr(ops_ptr, REG_DPG1_OFFSET_SEGMENT, 0u) != 0) return 51;
    if (phx_safe_wr(ops_ptr, REG_DPG1_RAMP_CONTROL, 0u) != 0) return 51;
    if (phx_safe_wr(ops_ptr, REG_DPG1_COLOUR_R_CR, 0u) != 0) return 51;
    if (phx_safe_wr(ops_ptr, REG_DPG1_COLOUR_G_Y, 0u) != 0) return 51;
    if (phx_safe_wr(ops_ptr, REG_DPG1_COLOUR_B_CB, 0u) != 0) return 51;
    if (phx_safe_wr(ops_ptr, REG_DPG1_CONTROL, phx_dpg1_control_value()) != 0) return 51;

    if (phx_safe_rmw(ops_ptr, REG_VTG1_CONTROL, 0x80000000u, 0x80000000u) != 0) return 52;
    if (phx_safe_rmw(ops_ptr, REG_OTG1_CONTROL, 0x00300301u, 0x00000201u) != 0) return 53;
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 20000u);
    if (phx_safe_rmw(ops_ptr, REG_OTG1_V_TOTAL_CONTROL, 0xFFFF0013u, 0u) != 0) return 54;
    if (phx_safe_wr(ops_ptr, REG_OTG1_V_TOTAL_MAX, 0u) != 0) return 55;
    if (phx_safe_wr(ops_ptr, REG_OTG1_V_TOTAL_MIN, 0u) != 0) return 56;
    if (phx_safe_wr(ops_ptr, REG_OTG1_V_COUNT_STOP_CONTROL, 0x00007FFFu) != 0) return 57;
    if (phx_safe_wr(ops_ptr, REG_OTG1_V_COUNT_STOP_CONTROL2, 0u) != 0) return 58;
    if (phx_safe_wr(ops_ptr, REG_OTG1_STATIC_SCREEN_CONTROL, 0x00020000u) != 0) return 59;
    ops_ptr->delay_us(ops_ptr->ctx_ptr, 50000u);

    if (phx_safe_rmw(ops_ptr, REG_DIG1_FE_CNTL, 0x00000177u, 0x00000111u) != 0) return 60;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_BE_CLK_CNTL, 0x00000017u, 0x00000013u) != 0) return 61;

    uint8_t cmd_enc[64];
    build_cmd_digx_encoder_setup(cmd_enc, mode_ptr->pixclk_khz);
    if (dmub_send_cmd(ops_ptr, "DIGX_ENCODER_SETUP", cmd_enc, 500u) != 0) {
        (void)phx_link_off(ops_ptr, false);
        return 62;
    }
    if (phx_safe_rmw(ops_ptr, REG_DIG1_CLOCK_PATTERN, 0x000003FFu, 0x0000001Fu) != 0) return 63;

    uint32_t target_hdmi_ctrl = mode_ptr->scrambling ? HDMI_CTRL_GT_340 : HDMI_CTRL_LTE_340;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_HDMI_CONTROL, HDMI_CTRL_MASK, target_hdmi_ctrl) != 0) return 64;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_HDMI_VBI_PKT_CTRL, 0x00001031u, 0x00000031u) != 0) return 65;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_HDMI_INFO_CTRL0, 0x00000010u, 0x00000010u) != 0) return 66;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_AFMT_CNTL, 0x00000001u, 0x00000001u) != 0) return 66;
    if ((phx_safe_rd(ops_ptr, REG_AFMT1_MEM_PWR) & 0x00000300u) != 0u) {
        if (phx_safe_rmw(ops_ptr, REG_AFMT1_MEM_PWR, 0x00000031u, 0x00000001u) != 0) return 67;
        if (!phx_wait_mask_eq(ops_ptr, REG_AFMT1_MEM_PWR, 0x00000300u, 0u, 100u, 100u)) {
            (void)phx_link_off(ops_ptr, false);
            return 67;
        }
    }
    if (phx_safe_rmw(ops_ptr, REG_AFMT1_INFOFRAME_CONTROL0, 0x00000080u, 0x00000080u) != 0) return 67;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_HDMI_INFO_CTRL1, 0x00003F00u, 2u << 8) != 0) return 68;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_HDMI_GC, 0x00000005u, 0x00000004u) != 0) return 69;

    uint32_t avi_dwords[9];
    phx_build_avi_infoframe(mode_ptr, avi_dwords);
    if (hdmi1_update_info_packets(ops_ptr, avi_dwords) != 0) {
        (void)phx_link_off(ops_ptr, false);
        return 70;
    }

    if (phx_safe_rmw(ops_ptr, REG_DCCG_GATE_DISABLE_CNTL5,
                     MASK_DCCG_CNTL5_SYMCLKB, MASK_DCCG_CNTL5_SYMCLKB) != 0) return 71;
    if (phx_safe_rmw(ops_ptr, REG_SYMCLKB_CLOCK_ENABLE, 0x00000711u, 0x00000111u) != 0) return 72;
    if (dig1_setup_stream_encoder(ops_ptr) != 0) return 73;

    uint8_t cmd_tx_on[64];
    build_cmd_tx_control(cmd_tx_on, true, mode_ptr->pixclk_khz);
    if (dmub_send_cmd(ops_ptr, "TX_ENABLE", cmd_tx_on, 500u) != 0) {
        (void)phx_link_off(ops_ptr, false);
        return 74;
    }

    if (phx_safe_rmw(ops_ptr, REG_DIG1_BE_CLK_CNTL, 0x00000017u, 0x00000013u) != 0) return 75;
    if (phx_safe_rmw(ops_ptr, REG_OTG_PIXEL_RATE_DIV, MASK_OTG_PIXEL_RATE_DIV_OTG1, (3u << 4)) != 0) return 76;
    if (dig1_setup_stream_encoder(ops_ptr) != 0) return 77;
    if (phx_safe_rmw(ops_ptr, REG_DME1_CONTROL, 0x00000010u, 0u) != 0) return 78;
    if (phx_safe_rmw(ops_ptr, REG_DIG1_HDMI_CONTROL, HDMI_CTRL_MASK, target_hdmi_ctrl) != 0) return 79;
    if (hdmi1_update_info_packets(ops_ptr, avi_dwords) != 0) return 80;
    return 0;
}

static bool scdc_snapshot_locked_clean(const ScdcSnapshot *snap_ptr) {
    if (!snap_ptr->ack_ok || !snap_ptr->err_ok) {
        return false;
    }
    if (snap_ptr->tmds_cfg != 0x03u || (snap_ptr->scram_status & 0x01u) == 0u) {
        return false;
    }
    if ((snap_ptr->status_flags0 & 0x0Fu) != 0x0Fu) {
        return false;
    }
    if (snap_ptr->err_ch0 != 0u || snap_ptr->err_ch1 != 0u || snap_ptr->err_ch2 != 0u) {
        return false;
    }
    return true;
}

static void run_cold_1080p60_bridge(HwOps *ops_ptr) {
    int bridge_rc = phx_link_program_single(ops_ptr, &kMode1080p60);
    if (bridge_rc != 0) {
        printf("phxhdmi: cold 1080p60 bridge program rc=%d\n", bridge_rc);
        return;
    }
    uint32_t waited_ms = 0u;
    uint32_t stable_4f_streak = 0u;
    bool ever_locked = false;
    bool saw_reset_cycle = false;
    ScdcSnapshot bridge_snap;
    memset(&bridge_snap, 0, sizeof(bridge_snap));

    while (waited_ms < COLD_BRIDGE_CAP_MS) {
        ops_ptr->delay_us(ops_ptr->ctx_ptr, COLD_BRIDGE_POLL_MS * 1000u);
        waited_ms += COLD_BRIDGE_POLL_MS;
        (void)phx_scdc_read_snapshot(ops_ptr, &bridge_snap);
        if (!bridge_snap.ack_ok) {
            stable_4f_streak = 0u;
            saw_reset_cycle = true;
            continue;
        }
        if (bridge_snap.status_flags0 == 0x4Fu) {
            ever_locked = true;
            stable_4f_streak++;
            if (stable_4f_streak >= 2u && (waited_ms >= COLD_BRIDGE_MIN_MS || saw_reset_cycle)) {
                printf("phxhdmi: cold 1080p60 bridge steady in %u ms (st40=0x%02x reset_seen=%u)\n",
                       waited_ms, (unsigned)bridge_snap.status_flags0, saw_reset_cycle ? 1u : 0u);
                return;
            }
        } else if ((bridge_snap.status_flags0 & 0x0Fu) == 0x0Fu) {
            ever_locked = true;
            stable_4f_streak = 0u;
        } else {
            stable_4f_streak = 0u;
            if (ever_locked) {
                saw_reset_cycle = true;
            }
        }
    }
    printf("phxhdmi: cold 1080p60 bridge reached %u ms cap (ack=%u st40=0x%02x reset_seen=%u)\n",
           waited_ms, bridge_snap.ack_ok ? 1u : 0u,
           (unsigned)bridge_snap.status_flags0, saw_reset_cycle ? 1u : 0u);
}

int phx_link_bringup_with_heal(HwOps *ops_ptr, const HdmiMode *mode_ptr, bool *out_scdc_ok) {
    *out_scdc_ok = false;
    uint64_t start_ns = ops_ptr->now_ns(ops_ptr->ctx_ptr);
    ScdcSnapshot pre_snap;
    (void)phx_scdc_read_snapshot(ops_ptr, &pre_snap);
    bool cold_hint = (!pre_snap.ack_ok) || ((pre_snap.status_flags0 & 0x0Fu) == 0u);
    bool did_cold_bridge = false;
    printf("phxhdmi: link target=%s (%ux%u pclk=%u kHz scram=%u) pre_scdc=(ack=%u st40=0x%02x) cold=%u\n",
           mode_ptr->name, mode_ptr->h_active, mode_ptr->v_active, mode_ptr->pixclk_khz,
           mode_ptr->scrambling ? 1u : 0u, pre_snap.ack_ok ? 1u : 0u,
           (unsigned)pre_snap.status_flags0, cold_hint ? 1u : 0u);

    if (mode_ptr->scrambling && cold_hint) {
        run_cold_1080p60_bridge(ops_ptr);
        did_cold_bridge = true;
    }

    int link_rc = phx_link_program_single(ops_ptr, mode_ptr);
    if (link_rc != 0) {
        return link_rc;
    }

    if (!mode_ptr->scrambling) {
        ops_ptr->delay_us(ops_ptr->ctx_ptr, 500000u);
        if (pre_snap.ack_ok) {
            ScdcSnapshot unscr_snap;
            memset(&unscr_snap, 0, sizeof(unscr_snap));
            uint32_t waited_ms = 500u;
            for (;;) {
                (void)phx_scdc_read_snapshot(ops_ptr, &unscr_snap);
                if (unscr_snap.ack_ok && (unscr_snap.status_flags0 & 0x0Fu) == 0x0Fu) {
                    printf("phxhdmi: SCDC unscrambled locked (post_tx=%ums 0x20=0x%02x 0x40=0x%02x err=%u/%u/%u)\n",
                           waited_ms, (unsigned)unscr_snap.tmds_cfg,
                           (unsigned)unscr_snap.status_flags0,
                           (unsigned)unscr_snap.err_ch0, (unsigned)unscr_snap.err_ch1,
                           (unsigned)unscr_snap.err_ch2);
                    break;
                }
                if (waited_ms >= 1400u) {
                    printf("phxhdmi: SCDC unscrambled wait cap (%ums ack=%u 0x40=0x%02x)\n",
                           waited_ms, unscr_snap.ack_ok ? 1u : 0u,
                           (unsigned)unscr_snap.status_flags0);
                    break;
                }
                ops_ptr->delay_us(ops_ptr->ctx_ptr, 150000u);
                waited_ms += 150u;
            }
        }
        *out_scdc_ok = true;
        return 0;
    }

    uint64_t tx_done_ns = ops_ptr->now_ns(ops_ptr->ctx_ptr);
    uint32_t clean_streak = 0u;
    uint32_t heal_writes = 0u;
    uint32_t retrain_count = 0u;
    ScdcSnapshot last_snap;
    memset(&last_snap, 0, sizeof(last_snap));

    ops_ptr->delay_us(ops_ptr->ctx_ptr, PATROL_FIRST_MS * 1000u);
    for (;;) {
        (void)phx_scdc_read_snapshot(ops_ptr, &last_snap);
        uint64_t now_ns = ops_ptr->now_ns(ops_ptr->ctx_ptr);
        uint64_t total_ms = (now_ns > start_ns) ? ((now_ns - start_ns) / 1000000ull) : 0ull;
        uint64_t post_tx_ms = (now_ns > tx_done_ns) ? ((now_ns - tx_done_ns) / 1000000ull) : 0ull;

        if (scdc_snapshot_locked_clean(&last_snap)) {
            clean_streak++;
            bool min_window_met = (!cold_hint) || (retrain_count > 0u) || (post_tx_ms >= PATROL_COLD_MIN_MS);
            if (min_window_met && clean_streak >= 2u) {
                *out_scdc_ok = true;
                printf("phxhdmi: SCDC locked clean (total=%llums post_tx=%llums retrains=%u heals=%u 0x20=0x%02x 0x21=0x%02x 0x40=0x%02x err=%u/%u/%u)\n",
                       (unsigned long long)total_ms, (unsigned long long)post_tx_ms,
                       retrain_count, heal_writes,
                       (unsigned)last_snap.tmds_cfg, (unsigned)last_snap.scram_status,
                       (unsigned)last_snap.status_flags0,
                       (unsigned)last_snap.err_ch0, (unsigned)last_snap.err_ch1, (unsigned)last_snap.err_ch2);
                return 0;
            }
        } else {
            clean_streak = 0u;
            bool no_clock_lock = (!last_snap.ack_ok) || ((last_snap.status_flags0 & 0x0Fu) == 0u);
            if (no_clock_lock && post_tx_ms >= PATROL_RETRAIN_NO_CLK_MS &&
                retrain_count < MAX_LINK_RETRAINS && (total_ms + 1500ull) < TOTAL_HEAL_CAP_MS) {
                retrain_count++;
                printf("phxhdmi: SCDC no clock after %llums (ack=%u 0x20=0x%02x 0x21=0x%02x 0x40=0x%02x); full physical retrain #%u\n",
                       (unsigned long long)post_tx_ms, last_snap.ack_ok ? 1u : 0u,
                       (unsigned)last_snap.tmds_cfg, (unsigned)last_snap.scram_status,
                       (unsigned)last_snap.status_flags0, retrain_count);
                if (!did_cold_bridge) {
                    run_cold_1080p60_bridge(ops_ptr);
                    did_cold_bridge = true;
                }
                int retrain_rc = phx_link_program_single(ops_ptr, mode_ptr);
                if (retrain_rc != 0) {
                    return retrain_rc;
                }
                tx_done_ns = ops_ptr->now_ns(ops_ptr->ctx_ptr);
                ops_ptr->delay_us(ops_ptr->ctx_ptr, PATROL_FIRST_MS * 1000u);
                continue;
            }
            if (!last_snap.ack_ok || last_snap.tmds_cfg != 0x03u || (last_snap.scram_status & 0x01u) == 0u) {
                heal_writes++;
                (void)phx_scdc_write_config(ops_ptr, true, false);
            }
        }

        if (total_ms >= TOTAL_HEAL_CAP_MS) {
            *out_scdc_ok = scdc_snapshot_locked_clean(&last_snap);
            printf("phxhdmi: SCDC patrol reached %llums cap (retrains=%u heals=%u scdc_ok=%u 0x20=0x%02x 0x21=0x%02x 0x40=0x%02x err=%u/%u/%u)\n",
                   (unsigned long long)total_ms, retrain_count, heal_writes,
                   *out_scdc_ok ? 1u : 0u,
                   (unsigned)last_snap.tmds_cfg, (unsigned)last_snap.scram_status,
                   (unsigned)last_snap.status_flags0,
                   (unsigned)last_snap.err_ch0, (unsigned)last_snap.err_ch1, (unsigned)last_snap.err_ch2);
            if (!*out_scdc_ok) {
                fprintf(stderr, "phxhdmi: WARN SCDC lock incomplete (0x20=0x%02x 0x21=0x%02x 0x40=0x%02x err=%u/%u/%u)\n",
                        (unsigned)last_snap.tmds_cfg, (unsigned)last_snap.scram_status,
                        (unsigned)last_snap.status_flags0,
                        (unsigned)last_snap.err_ch0, (unsigned)last_snap.err_ch1, (unsigned)last_snap.err_ch2);
            }
            return 0;
        }
        ops_ptr->delay_us(ops_ptr->ctx_ptr, PATROL_STEP_MS * 1000u);
    }
}

void phx_link_print_status(const HwOps *ops_ptr) {
    uint32_t hpd_y = phx_safe_rd(ops_ptr, REG_DC_GPIO_HPD_Y);
    uint32_t hpd1_st = phx_safe_rd(ops_ptr, REG_HPD1_INT_STATUS);
    uint32_t hdmi_ctl = phx_safe_rd(ops_ptr, REG_DIG1_HDMI_CONTROL);
    uint32_t fifo0 = phx_safe_rd(ops_ptr, REG_DIG1_FIFO_CTRL0);
    printf("== Link / OTG1 / DIG1 / SCDC ==\n");
    printf("  HPD2=%u HPD1_SENSE=%u | OTG1_CTL=0x%08x HTOT=%u VTOT=%u\n",
           (hpd_y >> 8) & 1u, (hpd1_st >> 1) & 1u,
           phx_safe_rd(ops_ptr, REG_OTG1_CONTROL),
           (phx_safe_rd(ops_ptr, REG_OTG1_H_TOTAL) & 0x7FFFu) + 1u,
           (phx_safe_rd(ops_ptr, REG_OTG1_V_TOTAL) & 0x7FFFu) + 1u);
    printf("  DIG1 BE_EN=0x%08x FE_EN=0x%08x HDMI_CTL=0x%08x FIFO0=0x%08x (err=%u)\n",
           phx_safe_rd(ops_ptr, REG_DIG1_BE_EN_CNTL),
           phx_safe_rd(ops_ptr, REG_DIG1_FE_EN_CNTL),
           hdmi_ctl, fifo0, (fifo0 >> 28) & 3u);
    if (((hpd_y >> 8) & 1u) != 0u) {
        ScdcSnapshot snap_val;
        (void)phx_scdc_read_snapshot(ops_ptr, &snap_val);
        printf("  SCDC ack=%u 0x01=0x%02x 0x20=0x%02x 0x21=0x%02x 0x40=0x%02x err=%u/%u/%u\n",
               snap_val.ack_ok ? 1u : 0u, (unsigned)snap_val.sink_ver,
               (unsigned)snap_val.tmds_cfg, (unsigned)snap_val.scram_status,
               (unsigned)snap_val.status_flags0,
               (unsigned)snap_val.err_ch0, (unsigned)snap_val.err_ch1, (unsigned)snap_val.err_ch2);
    }
}
