#include "phxhdmi_common.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MOCK_REG_SLOTS 220u
#define MOCK_VRAM_BASE 0x7FC00000ull
#define MOCK_VRAM_BYTES 0x00010000u
#define PHX_LOCK_TIMEOUT_NORMAL_MS 15000u
#define PHX_LOCK_TIMEOUT_PAUSE_MS 500u
#define DAEMON_TICK_MS 100u
#define DAEMON_HPD_DIVIDER 5u
#define DAEMON_WAKE_BACKOFF_NS 8000000000ull
#define DAEMON_PLUG_VERIFY_MS 1500u
#define MOCK_EVENT_MAX 32u

static volatile sig_atomic_t g_daemon_stop = 0;

typedef enum {
    MOCK_EV_STATE_ONLINE = 1,
    MOCK_EV_STATE_OFFLINE = 2,
    MOCK_EV_REQ_ACK_OK = 3,
    MOCK_EV_REQ_ACK_FAIL = 4,
    MOCK_EV_EXT_REFRESH_1 = 5,
    MOCK_EV_EXT_REFRESH_2 = 6,
    MOCK_EV_EXT_REFRESH_3 = 7
} MockEventKind;

typedef struct {
    uint32_t reg_addr;
    uint32_t reg_val;
} MockRegSlot;

typedef struct {
    MockRegSlot regs[MOCK_REG_SLOTS];
    size_t reg_count;
    uint8_t vram[MOCK_VRAM_BYTES];
    uint32_t vpg_mem[64];
    uint32_t vpg_cursor;
    uint32_t dmub_cmds_seen;
    uint8_t dmub_cmds[40][64];
    uint64_t clock_ns;
    uint8_t edid_rom[EDID_MAX_BYTES];
    uint32_t edid_rom_len;
    uint8_t scdc_regs[256];
    bool i2c_prev_scl;
    bool i2c_prev_sda;
    bool i2c_active;
    bool i2c_started_low;
    uint32_t i2c_bit_idx;
    uint8_t i2c_shift_in;
    uint8_t i2c_shift_out;
    uint8_t i2c_cur_slave;
    bool i2c_read_mode;
    uint32_t i2c_byte_phase;
    uint8_t i2c_reg_ptr;
    uint8_t i2c_edid_seg;
    bool i2c_drive_sda_low;
    bool simulate_rx_reset;
    bool rx_reset_fired;
    uint32_t fail_4k_tx_remaining;
    uint32_t tx_4k_count;
    uint64_t tx_4k_ns;
    bool det1_written_under_lock;
    bool det1_written_unlocked;
    uint32_t wr_count;
    struct phx_hdmi_state kern_state;
    struct phx_hdmi_mode_req kern_mode_req;
    bool mode_req_unsupported;
    MockEventKind events[MOCK_EVENT_MAX];
    uint32_t event_count;
    uint32_t offline_pub_count;
    uint32_t refresh1_count;
    uint32_t refresh3_count;
    uint32_t last_ack_seq;
    uint32_t last_ack_flags;
} MockHw;

static uint32_t *mock_slot(MockHw *mock_hw, uint32_t reg_addr) {
    for (size_t slot_idx = 0u; slot_idx < mock_hw->reg_count; slot_idx++) {
        if (mock_hw->regs[slot_idx].reg_addr == reg_addr) {
            return &mock_hw->regs[slot_idx].reg_val;
        }
    }
    if (mock_hw->reg_count < MOCK_REG_SLOTS) {
        mock_hw->regs[mock_hw->reg_count].reg_addr = reg_addr;
        mock_hw->regs[mock_hw->reg_count].reg_val = 0u;
        return &mock_hw->regs[mock_hw->reg_count++].reg_val;
    }
    return NULL;
}

static uint8_t mock_i2c_read_slave_byte(MockHw *mock_hw) {
    uint8_t byte_val = 0xFFu;
    if (mock_hw->i2c_cur_slave == 0x54u) {
        byte_val = mock_hw->scdc_regs[mock_hw->i2c_reg_ptr];
        mock_hw->i2c_reg_ptr++;
    } else if (mock_hw->i2c_cur_slave == 0x50u) {
        uint32_t rom_off = ((uint32_t)mock_hw->i2c_edid_seg * 256u) + (uint32_t)mock_hw->i2c_reg_ptr;
        if (rom_off < mock_hw->edid_rom_len) {
            byte_val = mock_hw->edid_rom[rom_off];
        }
        mock_hw->i2c_reg_ptr++;
    }
    return byte_val;
}

static void mock_i2c_step(MockHw *mock_hw, uint32_t en_val) {
    bool scl_high = (en_val & DDC2_CLK_BIT) == 0u;
    bool master_sda_high = (en_val & DDC2_DATA_BIT) == 0u;
    if (mock_hw->i2c_prev_scl && scl_high) {
        if (mock_hw->i2c_prev_sda && !master_sda_high) {
            mock_hw->i2c_active = true;
            mock_hw->i2c_started_low = false;
            mock_hw->i2c_bit_idx = 0u;
            mock_hw->i2c_byte_phase = 0u;
            mock_hw->i2c_shift_in = 0u;
            mock_hw->i2c_read_mode = false;
            mock_hw->i2c_drive_sda_low = false;
        } else if (!mock_hw->i2c_prev_sda && master_sda_high) {
            mock_hw->i2c_active = false;
            mock_hw->i2c_started_low = false;
            mock_hw->i2c_drive_sda_low = false;
            mock_hw->i2c_edid_seg = 0u;
        }
    }
    if (mock_hw->i2c_active) {
        if (!mock_hw->i2c_prev_scl && scl_high) {
            if (!mock_hw->i2c_read_mode || mock_hw->i2c_byte_phase == 0u) {
                if (mock_hw->i2c_bit_idx < 8u) {
                    mock_hw->i2c_shift_in = (uint8_t)((mock_hw->i2c_shift_in << 1) |
                                                      (master_sda_high ? 1u : 0u));
                }
            }
        } else if (mock_hw->i2c_prev_scl && !scl_high) {
            if (!mock_hw->i2c_started_low) {
                mock_hw->i2c_started_low = true;
            } else if (!mock_hw->i2c_read_mode || mock_hw->i2c_byte_phase == 0u) {
                mock_hw->i2c_bit_idx++;
                if (mock_hw->i2c_bit_idx == 8u) {
                    bool ack_ok = false;
                    if (mock_hw->i2c_byte_phase == 0u) {
                        uint8_t slave7 = mock_hw->i2c_shift_in >> 1;
                        if (slave7 == 0x54u || slave7 == 0x50u || slave7 == 0x30u) {
                            ack_ok = true;
                            mock_hw->i2c_cur_slave = slave7;
                            mock_hw->i2c_read_mode = (mock_hw->i2c_shift_in & 1u) != 0u;
                        }
                    } else if (mock_hw->i2c_byte_phase == 1u) {
                        if (mock_hw->i2c_cur_slave == 0x30u) {
                            mock_hw->i2c_edid_seg = mock_hw->i2c_shift_in;
                        } else {
                            mock_hw->i2c_reg_ptr = mock_hw->i2c_shift_in;
                        }
                        ack_ok = true;
                    } else if (mock_hw->i2c_cur_slave == 0x54u) {
                        mock_hw->scdc_regs[mock_hw->i2c_reg_ptr] = mock_hw->i2c_shift_in;
                        if (mock_hw->i2c_reg_ptr == 0x20u) {
                            mock_hw->scdc_regs[0x21u] = mock_hw->i2c_shift_in & 1u;
                        }
                        mock_hw->i2c_reg_ptr++;
                        ack_ok = true;
                    }
                    mock_hw->i2c_drive_sda_low = ack_ok;
                } else if (mock_hw->i2c_bit_idx == 9u) {
                    mock_hw->i2c_bit_idx = 0u;
                    mock_hw->i2c_shift_in = 0u;
                    mock_hw->i2c_byte_phase++;
                    if (mock_hw->i2c_read_mode && mock_hw->i2c_byte_phase >= 1u) {
                        mock_hw->i2c_shift_out = mock_i2c_read_slave_byte(mock_hw);
                        mock_hw->i2c_drive_sda_low = ((mock_hw->i2c_shift_out & 0x80u) == 0u);
                    } else {
                        mock_hw->i2c_drive_sda_low = false;
                    }
                }
            } else {
                mock_hw->i2c_bit_idx++;
                if (mock_hw->i2c_bit_idx < 8u) {
                    uint8_t bit_val = (uint8_t)((mock_hw->i2c_shift_out >> (7u - mock_hw->i2c_bit_idx)) & 1u);
                    mock_hw->i2c_drive_sda_low = (bit_val == 0u);
                } else if (mock_hw->i2c_bit_idx == 8u) {
                    mock_hw->i2c_drive_sda_low = false;
                } else if (mock_hw->i2c_bit_idx == 9u) {
                    mock_hw->i2c_bit_idx = 0u;
                    mock_hw->i2c_shift_out = mock_i2c_read_slave_byte(mock_hw);
                    mock_hw->i2c_drive_sda_low = ((mock_hw->i2c_shift_out & 0x80u) == 0u);
                }
            }
        }
    }
    mock_hw->i2c_prev_scl = scl_high;
    mock_hw->i2c_prev_sda = master_sda_high;
    bool bus_sda_high = master_sda_high && !mock_hw->i2c_drive_sda_low;
    uint32_t reg_y = (scl_high ? DDC2_CLK_BIT : 0u) | (bus_sda_high ? DDC2_DATA_BIT : 0u);
    *mock_slot(mock_hw, REG_DC_GPIO_DDC2_Y) = reg_y;
}

static uint32_t mock_rd(void *vctx_ptr, uint32_t reg_addr) {
    MockHw *mock_hw = (MockHw *)vctx_ptr;
    uint32_t *slot_ptr = mock_slot(mock_hw, reg_addr);
    return slot_ptr ? *slot_ptr : 0u;
}

static int mock_wr(void *vctx_ptr, uint32_t reg_addr, uint32_t reg_val) {
    MockHw *mock_hw = (MockHw *)vctx_ptr;
    mock_hw->wr_count++;
    if (reg_addr == REG_VPG1_PACKET_ACCESS_CTRL) {
        mock_hw->vpg_cursor = reg_val & 0xFFu;
        *mock_slot(mock_hw, reg_addr) = reg_val;
        return 0;
    }
    if (reg_addr == REG_VPG1_PACKET_DATA) {
        uint32_t cur_idx = mock_hw->vpg_cursor & 63u;
        mock_hw->vpg_mem[cur_idx] = reg_val;
        mock_hw->vpg_cursor = (cur_idx + 1u) & 63u;
        return 0;
    }
    if (reg_addr == REG_DCHUBBUB_DET1_CTRL) {
        uint32_t lock_val = *mock_slot(mock_hw, REG_OTG1_MASTER_UPDATE_LOCK);
        if (reg_val > 0u) {
            if ((lock_val & 1u) != 0u) {
                mock_hw->det1_written_under_lock = true;
            } else {
                mock_hw->det1_written_unlocked = true;
            }
        }
        *mock_slot(mock_hw, reg_addr) = reg_val & 0x1Fu;
        if (reg_val == 0u) {
            *mock_slot(mock_hw, reg_addr) = 0u;
        }
        return 0;
    }
    *mock_slot(mock_hw, reg_addr) = reg_val;
    if (reg_addr == REG_OTG1_MASTER_UPDATE_LOCK && reg_val == 0u) {
        uint32_t det1_tgt = *mock_slot(mock_hw, REG_DCHUBBUB_DET1_CTRL) & 0x1Fu;
        *mock_slot(mock_hw, REG_DCHUBBUB_DET1_CTRL) = (det1_tgt << 8) | det1_tgt;
    } else if (reg_addr == REG_HUBP1_DCHUBP_CNTL && (reg_val & 1u) != 0u) {
        *mock_slot(mock_hw, reg_addr) = reg_val | 0x0000000Au;
    } else if (reg_addr == REG_DC_GPIO_DDC2_EN) {
        mock_i2c_step(mock_hw, reg_val);
    } else if (reg_addr == REG_ODM1_INPUT_CLOCK_CONTROL) {
        if ((reg_val & 2u) != 0u) {
            *mock_slot(mock_hw, reg_addr) |= 4u;
        } else {
            *mock_slot(mock_hw, reg_addr) &= ~4u;
        }
    } else if (reg_addr == REG_ODM1_INPUT_GLOBAL_CONTROL) {
        if ((reg_val & 0x00001000u) != 0u) {
            *mock_slot(mock_hw, reg_addr) = reg_val & ~0x00000400u;
        }
    } else if (reg_addr == REG_OTG1_CLOCK_CONTROL) {
        if ((reg_val & 1u) != 0u) {
            *mock_slot(mock_hw, reg_addr) |= 0x100u;
        } else {
            *mock_slot(mock_hw, reg_addr) &= ~0x100u;
        }
    } else if (reg_addr == REG_OTG1_CONTROL) {
        if ((reg_val & 1u) != 0u) {
            *mock_slot(mock_hw, REG_OTG1_CLOCK_CONTROL) |= 0x10000u;
            *mock_slot(mock_hw, REG_OTG1_CONTROL) |= 0x10000u;
            *mock_slot(mock_hw, REG_OTG1_MASTER_EN) = 1u;
        } else {
            *mock_slot(mock_hw, REG_OTG1_CLOCK_CONTROL) &= ~0x10000u;
            *mock_slot(mock_hw, REG_OTG1_CONTROL) &= ~0x10000u;
        }
    } else if (reg_addr == REG_DIG1_FIFO_CTRL0) {
        if ((reg_val & 2u) != 0u) {
            *mock_slot(mock_hw, reg_addr) |= 0x00100000u;
        } else {
            *mock_slot(mock_hw, reg_addr) &= ~0x00100000u;
        }
    } else if (reg_addr == REG_DMCUB_INBOX1_WPTR) {
        uint32_t old_rptr = *mock_slot(mock_hw, REG_DMCUB_INBOX1_RPTR);
        if (old_rptr != reg_val && mock_hw->dmub_cmds_seen < 40u && old_rptr + 64u <= 0x2000u) {
            memcpy(mock_hw->dmub_cmds[mock_hw->dmub_cmds_seen], mock_hw->vram + old_rptr, 64u);
            uint8_t sub_cmd = mock_hw->dmub_cmds[mock_hw->dmub_cmds_seen][1];
            if (sub_cmd == 1u) {
                uint8_t tx_act = mock_hw->dmub_cmds[mock_hw->dmub_cmds_seen][5];
                uint32_t tx_clk = phx_get_le32(mock_hw->dmub_cmds[mock_hw->dmub_cmds_seen] + 8u);
                *mock_slot(mock_hw, REG_DIG1_BE_EN_CNTL) = (tx_act == 1u) ? 1u : 0u;
                if (tx_act == 1u && tx_clk > 0u && tx_clk <= 34000u) {
                    mock_hw->scdc_regs[0x40u] = 0x4Fu;
                } else if (tx_act == 1u && tx_clk > 34000u) {
                    mock_hw->tx_4k_ns = mock_hw->clock_ns;
                    mock_hw->tx_4k_count++;
                    if (mock_hw->fail_4k_tx_remaining > 0u) {
                        mock_hw->fail_4k_tx_remaining--;
                        mock_hw->scdc_regs[0x40u] = 0x40u;
                        mock_hw->scdc_regs[0x21u] = 0x00u;
                    } else {
                        mock_hw->scdc_regs[0x40u] = 0x4Fu;
                    }
                }
            }
            mock_hw->dmub_cmds_seen++;
        }
        *mock_slot(mock_hw, REG_DMCUB_INBOX1_RPTR) = reg_val;
    }
    return 0;
}

static uint32_t mock_vram_rd(void *vctx_ptr, uint64_t byte_off) {
    MockHw *mock_hw = (MockHw *)vctx_ptr;
    if (byte_off < MOCK_VRAM_BASE || byte_off + 4u > MOCK_VRAM_BASE + MOCK_VRAM_BYTES) {
        return 0xFFFFFFFFu;
    }
    return phx_get_le32(mock_hw->vram + (byte_off - MOCK_VRAM_BASE));
}

static int mock_vram_wr(void *vctx_ptr, uint64_t byte_off, uint32_t reg_val) {
    MockHw *mock_hw = (MockHw *)vctx_ptr;
    if (byte_off < MOCK_VRAM_BASE || byte_off + 4u > MOCK_VRAM_BASE + MOCK_VRAM_BYTES) {
        return -1;
    }
    phx_put_le32(mock_hw->vram + (byte_off - MOCK_VRAM_BASE), reg_val);
    return 0;
}

static void mock_delay_us(void *vctx_ptr, uint32_t delay_usec) {
    MockHw *mock_hw = (MockHw *)vctx_ptr;
    mock_hw->clock_ns += (uint64_t)delay_usec * 1000ull;
    if (mock_hw->simulate_rx_reset && !mock_hw->rx_reset_fired && mock_hw->tx_4k_ns > 0ull) {
        uint64_t since_tx_ms = (mock_hw->clock_ns - mock_hw->tx_4k_ns) / 1000000ull;
        if (since_tx_ms >= 1300ull) {
            mock_hw->scdc_regs[0x20u] = 0x00u;
            mock_hw->scdc_regs[0x21u] = 0x00u;
            mock_hw->rx_reset_fired = true;
        }
    }
}

static uint64_t mock_now_ns(void *vctx_ptr) {
    MockHw *mock_hw = (MockHw *)vctx_ptr;
    return mock_hw->clock_ns;
}

static void mock_record_event(MockHw *mock_hw, MockEventKind ev_kind) {
    if (mock_hw->event_count < MOCK_EVENT_MAX) {
        mock_hw->events[mock_hw->event_count++] = ev_kind;
    }
}

static int mock_hdmi_state_io(void *vctx_ptr, const struct phx_hdmi_state *in_state,
                              struct phx_hdmi_state *out_state) {
    MockHw *mock_hw = (MockHw *)vctx_ptr;
    if (in_state) {
        uint64_t next_gen = mock_hw->kern_state.generation + 1ull;
        mock_hw->kern_state = *in_state;
        mock_hw->kern_state.generation = next_gen;
        if ((in_state->flags & PHX_HDMI_F_ONLINE) == 0u) {
            mock_hw->offline_pub_count++;
            mock_record_event(mock_hw, MOCK_EV_STATE_OFFLINE);
        } else {
            mock_record_event(mock_hw, MOCK_EV_STATE_ONLINE);
        }
    }
    if (out_state) {
        *out_state = mock_hw->kern_state;
    }
    return 0;
}

static int mock_hdmi_mode_req_io(void *vctx_ptr, const struct phx_hdmi_mode_req *in_req,
                                 struct phx_hdmi_mode_req *out_req) {
    MockHw *mock_hw = (MockHw *)vctx_ptr;
    if (mock_hw->mode_req_unsupported) {
        return 1;
    }
    if (!in_req || in_req->version != PHX_HDMI_REQ_VER) {
        return -1;
    }
    if (in_req->op == PHX_HDMI_REQ_OP_QUERY) {
        if (out_req) {
            *out_req = mock_hw->kern_mode_req;
        }
        return 0;
    }
    if (in_req->op == PHX_HDMI_REQ_OP_ACK) {
        mock_hw->last_ack_seq = in_req->ack_seq;
        mock_hw->last_ack_flags = in_req->flags;
        mock_hw->kern_mode_req.ack_seq = in_req->ack_seq;
        mock_hw->kern_mode_req.flags &= ~PHX_HDMI_REQ_F_SWITCHING;
        mock_hw->kern_mode_req.flags &= ~(PHX_HDMI_REQ_F_ACK_OK | PHX_HDMI_REQ_F_ACK_FAIL);
        mock_hw->kern_mode_req.flags |= (in_req->flags & (PHX_HDMI_REQ_F_ACK_OK | PHX_HDMI_REQ_F_ACK_FAIL));
        if ((in_req->flags & PHX_HDMI_REQ_F_ACK_OK) != 0u) {
            mock_record_event(mock_hw, MOCK_EV_REQ_ACK_OK);
        } else {
            mock_record_event(mock_hw, MOCK_EV_REQ_ACK_FAIL);
        }
        if (out_req) {
            *out_req = mock_hw->kern_mode_req;
        }
        return 0;
    }
    return -1;
}

static void mock_ext_refresh_notify(void *vctx_ptr, int refresh_val) {
    MockHw *mock_hw = (MockHw *)vctx_ptr;
    if (refresh_val == 1) {
        mock_hw->refresh1_count++;
        mock_record_event(mock_hw, MOCK_EV_EXT_REFRESH_1);
    } else if (refresh_val == 2) {
        mock_record_event(mock_hw, MOCK_EV_EXT_REFRESH_2);
    } else if (refresh_val == 3) {
        mock_hw->refresh3_count++;
        mock_record_event(mock_hw, MOCK_EV_EXT_REFRESH_3);
    }
}

static int read_or_reuse_edid(const HwOps *ops_ptr, const struct phx_hdmi_state *prev_state,
                              EdidInfo *out_edid) {
    memset(out_edid, 0, sizeof(*out_edid));
    uint8_t raw_edid[EDID_MAX_BYTES];
    uint32_t edid_len = 0u;
    SwResult edid_rc = phx_ddc2_read_edid(ops_ptr, raw_edid, &edid_len);
    if (edid_rc != SW_OK) {
        ops_ptr->delay_us(ops_ptr->ctx_ptr, 50000u);
        edid_rc = phx_ddc2_read_edid(ops_ptr, raw_edid, &edid_len);
    }
    if (edid_rc == SW_OK && phx_edid_parse(raw_edid, edid_len, out_edid)) {
        printf("phxhdmi: EDID %u B mfg=%s name=\"%s\" max_tmds=%uMHz scdc=%u\n",
               out_edid->edid_len, out_edid->mfg, out_edid->mon_name,
               out_edid->max_tmds_mhz, out_edid->scdc_present ? 1u : 0u);
        return 0;
    }
    if (prev_state && prev_state->edid_len >= 128u && prev_state->edid_len <= EDID_MAX_BYTES &&
        (prev_state->edid_len % 128u) == 0u &&
        phx_edid_parse(prev_state->edid, prev_state->edid_len, out_edid)) {
        printf("phxhdmi: DDC2 EDID read failed (%s); reused cached %u B EDID (%s \"%s\")\n",
               phx_sw_res_name(edid_rc), out_edid->edid_len, out_edid->mfg, out_edid->mon_name);
        return 0;
    }
    printf("phxhdmi: EDID read failed (%s), using fallback timing\n", phx_sw_res_name(edid_rc));
    return -1;
}

static int exec_pause_on_ops(const HwOps *ops_ptr, struct phx_hdmi_state *out_rb) {
    struct phx_hdmi_state off_state;
    phx_build_offline_state(&off_state);
    return phx_hdmi_state_publish(ops_ptr, &off_state, out_rb);
}

static bool hubp1_appears_active(const HwOps *ops_ptr) {
    uint32_t clk_val = phx_safe_rd(ops_ptr, REG_HUBP1_HUBP_CLK_CNTL);
    uint32_t det1_val = phx_safe_rd(ops_ptr, REG_DCHUBBUB_DET1_CTRL);
    if (clk_val != 0xFFFFFFFFu && (clk_val & 1u) != 0u) {
        return true;
    }
    if (det1_val != 0xFFFFFFFFu && (det1_val & 0x1F1Fu) != 0u) {
        return true;
    }
    return false;
}

static int exec_bringup_on_ops(HwOps *ops_ptr, const char *req_mode_name,
                               bool pause_first, uint32_t pause_wait_ms,
                               bool notify_live, bool *out_online,
                               struct phx_hdmi_state *out_rb) {
    if (out_online) {
        *out_online = false;
    }
    struct phx_hdmi_state prev_state;
    bool has_prev_state = (phx_hdmi_state_read(ops_ptr, &prev_state) == 0);
    if (pause_first) {
        (void)exec_pause_on_ops(ops_ptr, NULL);
        if (notify_live) {
            phx_notify_ext_refresh_val(1);
        }
        if (pause_wait_ms > 0u) {
            ops_ptr->delay_us(ops_ptr->ctx_ptr, pause_wait_ms * 1000u);
        }
    }
    if (!phx_hpd2_connected(ops_ptr)) {
        if (!pause_first) {
            (void)exec_pause_on_ops(ops_ptr, out_rb);
        }
        if (hubp1_appears_active(ops_ptr)) {
            (void)phx_hubp1_disable(ops_ptr);
        }
        (void)phx_link_off(ops_ptr, false);
        if (notify_live) {
            phx_notify_ext_refresh_val(1);
        }
        printf("phxhdmi: HPD2=0 (unplugged), published offline\n");
        return 0;
    }

    EdidInfo edid_info;
    (void)read_or_reuse_edid(ops_ptr, has_prev_state ? &prev_state : NULL, &edid_info);

    HdmiMode target_mode;
    if (!phx_edid_select_mode(&edid_info, req_mode_name, &target_mode)) {
        fprintf(stderr, "phxhdmi: unsupported mode %s\n", req_mode_name ? req_mode_name : "(null)");
        return 3;
    }

    if (hubp1_appears_active(ops_ptr)) {
        (void)phx_hubp1_disable(ops_ptr);
    }

    bool scdc_ok = false;
    int link_rc = phx_link_bringup_with_heal(ops_ptr, &target_mode, &scdc_ok);
    if (link_rc != 0) {
        fprintf(stderr, "phxhdmi: link bringup failed rc=%d\n", link_rc);
        return 4;
    }

    uint32_t pitch_px = 0u;
    int hubp_rc = phx_hubp1_enable(ops_ptr, &target_mode, VRAM_HDMI_STATIC_OFF, &pitch_px);
    if (hubp_rc != 0) {
        fprintf(stderr, "phxhdmi: HUBP1 attach failed rc=%d\n", hubp_rc);
        return 5;
    }

    struct phx_hdmi_state pub_state;
    struct phx_hdmi_state rb_state;
    memset(&rb_state, 0, sizeof(rb_state));
    phx_build_online_state(&pub_state, &target_mode, &edid_info, pitch_px, scdc_ok, true);
    int pub_rc = phx_hdmi_state_publish(ops_ptr, &pub_state, &rb_state);
    if (pub_rc == 0) {
        printf("phxhdmi: published online %ux%u@%uHz (%umHz) gen=%llu edid=%uB scdc_ok=%u\n",
               rb_state.width, rb_state.height, (rb_state.refresh_mhz + 500u) / 1000u,
               rb_state.refresh_mhz, (unsigned long long)rb_state.generation,
               rb_state.edid_len, scdc_ok ? 1u : 0u);
    }
    if (out_rb) {
        *out_rb = rb_state;
    }
    if (out_online) {
        *out_online = true;
    }
    return 0;
}

static int phx_switch_phys_only(HwOps *ops_ptr, const char *lock_path,
                                uint32_t req_seq, uint32_t width,
                                uint32_t height, uint32_t refresh_mhz,
                                bool persist_mode,
                                struct phx_hdmi_state *out_rb) {
    if (!ops_ptr) {
        return 1;
    }
    int lock_fd = -1;
    if (lock_path != NULL) {
        lock_fd = phx_lock_acquire(lock_path, PHX_LOCK_TIMEOUT_NORMAL_MS);
        if (lock_fd < 0) {
            (void)phx_hdmi_mode_req_ack(ops_ptr, req_seq, false, NULL);
            return 6;
        }
    }

    const char *mode_name = phx_match_mode_name(width, height, refresh_mhz);
    if (!mode_name) {
        fprintf(stderr, "phxhdmi: phys_only unsupported target %ux%u@%umHz seq=%u\n",
                width, height, refresh_mhz, req_seq);
        (void)phx_hdmi_mode_req_ack(ops_ptr, req_seq, false, NULL);
        phx_lock_release(lock_fd);
        return 1;
    }

    if (!phx_hpd2_connected(ops_ptr)) {
        fprintf(stderr, "phxhdmi: phys_only aborted for %s seq=%u because HPD2=0\n",
                mode_name, req_seq);
        (void)phx_hdmi_mode_req_ack(ops_ptr, req_seq, false, NULL);
        phx_lock_release(lock_fd);
        return 3;
    }

    struct phx_hdmi_state prev_state;
    bool has_prev_state = (phx_hdmi_state_read(ops_ptr, &prev_state) == 0);
    EdidInfo edid_info;
    (void)read_or_reuse_edid(ops_ptr, has_prev_state ? &prev_state : NULL, &edid_info);

    HdmiMode target_mode;
    if (!phx_edid_select_mode(&edid_info, mode_name, &target_mode)) {
        fprintf(stderr, "phxhdmi: phys_only mode select failed for %s seq=%u\n",
                mode_name, req_seq);
        (void)phx_hdmi_mode_req_ack(ops_ptr, req_seq, false, NULL);
        phx_lock_release(lock_fd);
        return 3;
    }

    if (hubp1_appears_active(ops_ptr)) {
        (void)phx_hubp1_disable(ops_ptr);
    }

    bool scdc_ok = false;
    int link_rc = phx_link_bringup_with_heal(ops_ptr, &target_mode, &scdc_ok);
    if (link_rc != 0) {
        fprintf(stderr, "phxhdmi: phys_only link bringup failed rc=%d seq=%u\n",
                link_rc, req_seq);
        (void)phx_hdmi_mode_req_ack(ops_ptr, req_seq, false, NULL);
        phx_lock_release(lock_fd);
        return 4;
    }

    uint32_t pitch_px = 0u;
    int hubp_rc = phx_hubp1_enable(ops_ptr, &target_mode, VRAM_HDMI_STATIC_OFF, &pitch_px);
    if (hubp_rc != 0) {
        fprintf(stderr, "phxhdmi: phys_only HUBP1 attach failed rc=%d seq=%u\n",
                hubp_rc, req_seq);
        (void)phx_hdmi_mode_req_ack(ops_ptr, req_seq, false, NULL);
        phx_lock_release(lock_fd);
        return 5;
    }

    if (persist_mode && !phx_mode_save(mode_name)) {
        char mode_path[1024];
        phx_build_home_path(mode_path, sizeof(mode_path), "phxhdmi.mode");
        fprintf(stderr, "phxhdmi: WARN failed to save preferred mode %s to %s\n",
                mode_name, mode_path);
    }

    struct phx_hdmi_state pub_state;
    struct phx_hdmi_state rb_state;
    memset(&rb_state, 0, sizeof(rb_state));
    phx_build_online_state(&pub_state, &target_mode, &edid_info, pitch_px, scdc_ok, true);
    int pub_rc = phx_hdmi_state_publish(ops_ptr, &pub_state, &rb_state);
    if (pub_rc != 0 && pub_rc != 1) {
        fprintf(stderr, "phxhdmi: phys_only state publish failed rc=%d seq=%u\n",
                pub_rc, req_seq);
        (void)phx_hdmi_mode_req_ack(ops_ptr, req_seq, false, NULL);
        phx_lock_release(lock_fd);
        return 7;
    }
    if (out_rb) {
        *out_rb = rb_state;
    }

    int ack_rc = phx_hdmi_mode_req_ack(ops_ptr, req_seq, true, NULL);
    if (ack_rc != 0 && ack_rc != 1) {
        fprintf(stderr, "phxhdmi: WARN mode_req ack failed rc=%d seq=%u\n", ack_rc, req_seq);
    }

    if (ops_ptr->ext_refresh_notify) {
        ops_ptr->ext_refresh_notify(ops_ptr->ctx_ptr, 3);
    }

    printf("phxhdmi: phys_only switched to %s (%ux%u@%umHz seq=%u gen=%llu edid=%uB scdc_ok=%u)\n",
           mode_name, rb_state.width, rb_state.height, rb_state.refresh_mhz,
           req_seq, (unsigned long long)rb_state.generation,
           rb_state.edid_len, scdc_ok ? 1u : 0u);
    phx_lock_release(lock_fd);
    return 0;
}

static void build_synthetic_hdmi20_edid(uint8_t out_edid[256]) {
    memset(out_edid, 0, 256u);
    static const uint8_t kEdidHdr[8] = {0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u};
    memcpy(out_edid, kEdidHdr, sizeof(kEdidHdr));
    out_edid[8] = 0x4Eu;
    out_edid[9] = 0x92u;
    out_edid[10] = 0x01u;
    out_edid[11] = 0x00u;
    out_edid[16] = 0x01u;
    out_edid[17] = 0x24u;
    out_edid[18] = 0x01u;
    out_edid[19] = 0x04u;
    out_edid[20] = 0xA5u;
    out_edid[21] = 0x3Cu;
    out_edid[22] = 0x22u;
    out_edid[23] = 0x78u;
    out_edid[24] = 0x0Au;

    static const uint8_t kDtd4k60[18] = {
        0x08u, 0xE8u, 0x00u, 0x30u, 0xF2u, 0x70u, 0x5Au, 0x80u, 0xB0u,
        0x58u, 0x8Au, 0x00u, 0x58u, 0x54u, 0x21u, 0x00u, 0x00u, 0x1Eu
    };
    static const uint8_t kDtd2k120[18] = {
        0x6Fu, 0xC2u, 0x00u, 0xA0u, 0xA0u, 0xA0u, 0x55u, 0x50u, 0x30u,
        0x20u, 0x35u, 0x00u, 0x58u, 0x54u, 0x21u, 0x00u, 0x00u, 0x1Au
    };
    static const uint8_t kDescName[18] = {
        0x00u, 0x00u, 0x00u, 0xFCu, 0x00u, 'G', 'e', 'n', 'e', 'r', 'i', 'c', ' ', 'H', 'D', 'M', 'I', 0x0Au
    };
    static const uint8_t kDescRange[18] = {
        0x00u, 0x00u, 0x00u, 0xFDu, 0x00u, 0x30u, 0xA0u, 0x1Eu, 0xF0u,
        0x3Cu, 0x00u, 0x0Au, 0x20u, 0x20u, 0x20u, 0x20u, 0x20u, 0x20u
    };
    memcpy(out_edid + 54u, kDtd4k60, sizeof(kDtd4k60));
    memcpy(out_edid + 72u, kDtd2k120, sizeof(kDtd2k120));
    memcpy(out_edid + 90u, kDescName, sizeof(kDescName));
    memcpy(out_edid + 108u, kDescRange, sizeof(kDescRange));
    out_edid[126] = 0x01u;
    uint8_t sum_blk0 = 0u;
    for (uint32_t byte_idx = 0u; byte_idx < 127u; byte_idx++) {
        sum_blk0 = (uint8_t)(sum_blk0 + out_edid[byte_idx]);
    }
    out_edid[127] = (uint8_t)(0x100u - sum_blk0);

    uint8_t *blk1_ptr = out_edid + 128u;
    static const uint8_t kCtaPayload[] = {
        0x02u, 0x03u, 0x13u, 0xF1u,
        0xE2u, 0x78u, 0x02u,
        0x43u, 0x61u, 0x3Fu, 0x10u,
        0x67u, 0xD8u, 0x5Du, 0xC4u, 0x01u, 0x78u, 0x80u, 0x00u
    };
    memcpy(blk1_ptr, kCtaPayload, sizeof(kCtaPayload));
    uint8_t sum_blk1 = 0u;
    for (uint32_t byte_idx = 0u; byte_idx < 127u; byte_idx++) {
        sum_blk1 = (uint8_t)(sum_blk1 + blk1_ptr[byte_idx]);
    }
    blk1_ptr[127] = (uint8_t)(0x100u - sum_blk1);
}

static int run_selftest(void) {
    printf("== phxhdmi Offline Selftest ==\n");
    bool abi_ok = (sizeof(struct phx_hdmi_state) == 576u) &&
                  (PHX_HDMI_STATE_VER == 2u) &&
                  (offsetof(struct phx_hdmi_state, version) == 0u) &&
                  (offsetof(struct phx_hdmi_state, flags) == 4u) &&
                  (offsetof(struct phx_hdmi_state, width) == 8u) &&
                  (offsetof(struct phx_hdmi_state, height) == 12u) &&
                  (offsetof(struct phx_hdmi_state, refresh_mhz) == 16u) &&
                  (offsetof(struct phx_hdmi_state, h_total) == 20u) &&
                  (offsetof(struct phx_hdmi_state, v_total) == 24u) &&
                  (offsetof(struct phx_hdmi_state, h_sync_off) == 28u) &&
                  (offsetof(struct phx_hdmi_state, h_sync_width) == 32u) &&
                  (offsetof(struct phx_hdmi_state, v_sync_off) == 36u) &&
                  (offsetof(struct phx_hdmi_state, v_sync_width) == 40u) &&
                  (offsetof(struct phx_hdmi_state, pitch_px) == 44u) &&
                  (offsetof(struct phx_hdmi_state, fb_bar_off) == 48u) &&
                  (offsetof(struct phx_hdmi_state, edid_len) == 52u) &&
                  (offsetof(struct phx_hdmi_state, generation) == 56u) &&
                  (offsetof(struct phx_hdmi_state, edid) == 64u);
    if (!abi_ok) {
        fprintf(stderr, "[FAIL] struct phx_hdmi_state ABI layout mismatch\n");
        return 1;
    }
    printf("[PASS] 1. ABI layout verified: sizeof(struct phx_hdmi_state)=576, version=2, all 16 field offsets exact\n");

    MockHw *mock_hw = (MockHw *)calloc(1u, sizeof(MockHw));
    if (!mock_hw) {
        return 2;
    }
    *mock_slot(mock_hw, REG_DC_GPIO_HPD_Y) = 0x00000101u;
    *mock_slot(mock_hw, REG_HPD1_INT_STATUS) = 0xFF0FF013u;
    *mock_slot(mock_hw, REG_DOMAIN1_PG_STATUS) = 0x10000000u;
    *mock_slot(mock_hw, REG_DMCUB_CNTL) = 0x001900C6u;
    *mock_slot(mock_hw, REG_DMCUB_SCRATCH0) = 0x00000082u;
    *mock_slot(mock_hw, REG_DMCUB_R4_OFF) = 0x7FC00000u;
    *mock_slot(mock_hw, REG_DMCUB_R4_OFF_HI) = 0x00000080u;
    *mock_slot(mock_hw, REG_DMCUB_INBOX1_BASE) = 0x80000000u;
    *mock_slot(mock_hw, REG_DMCUB_INBOX1_SIZE) = 0x00002000u;
    *mock_slot(mock_hw, REG_DMCUB_INBOX1_WPTR) = 0x00000100u;
    *mock_slot(mock_hw, REG_DMCUB_INBOX1_RPTR) = 0x00000100u;
    *mock_slot(mock_hw, REG_OTG_PIXEL_RATE_DIV) = 0x00000DB2u;
    *mock_slot(mock_hw, REG_DCCG_GATE_DISABLE_CNTL5) = 0x1F7C1540u;
    *mock_slot(mock_hw, REG_DIG1_FE_CLK_CNTL) = 0x00007C13u;
    *mock_slot(mock_hw, REG_UNIPHYB_XBAR_CNTL) = 0xF3000102u;
    *mock_slot(mock_hw, REG_DC_GPIO_DDC2_MASK) = 0x00000000u;
    *mock_slot(mock_hw, REG_DC_GPIO_DDC2_A) = 0x00000000u;
    *mock_slot(mock_hw, REG_DC_GPIO_DDC2_EN) = 0x00000000u;
    *mock_slot(mock_hw, REG_DC_GPIO_DDC2_Y) = DDC2_BOTH_BITS;
    *mock_slot(mock_hw, REG_DCN_VM_FB_LOCATION_BASE) = 0x00008000u;
    *mock_slot(mock_hw, REG_DCN_VM_FB_LOCATION_TOP) = 0x0000807Fu;
    *mock_slot(mock_hw, REG_DCHUBBUB_COMPBUF_CTRL) = 0x00000B0Bu;
    *mock_slot(mock_hw, REG_DCHUBBUB_DET0_CTRL) = 0x00000A0Au;
    *mock_slot(mock_hw, REG_HUBP0_DCSURF_ADDR_CONFIG) = 0x00000000u;
    *mock_slot(mock_hw, REG_HUBP0_DCHUBP_REQ_SIZE_CONFIG) = 0x055D0300u;
    *mock_slot(mock_hw, REG_DPPCLK_CTRL) = 0x00000001u;
    mock_hw->i2c_prev_scl = true;
    mock_hw->i2c_prev_sda = true;
    mock_hw->scdc_regs[0x01u] = 0x01u;
    mock_hw->scdc_regs[0x40u] = 0x00u;
    mock_hw->scdc_regs[0x51u] = 0x80u;
    mock_hw->scdc_regs[0x53u] = 0x80u;
    mock_hw->scdc_regs[0x55u] = 0x80u;
    mock_hw->scdc_regs[0x56u] = 0x80u;
    mock_hw->simulate_rx_reset = true;

    HwOps ops_tbl;
    memset(&ops_tbl, 0, sizeof(ops_tbl));
    ops_tbl.rd = mock_rd;
    ops_tbl.wr = mock_wr;
    ops_tbl.vram_rd = mock_vram_rd;
    ops_tbl.vram_wr = mock_vram_wr;
    ops_tbl.delay_us = mock_delay_us;
    ops_tbl.now_ns = mock_now_ns;
    ops_tbl.hdmi_state_io = mock_hdmi_state_io;
    ops_tbl.hdmi_mode_req_io = mock_hdmi_mode_req_io;
    ops_tbl.ext_refresh_notify = mock_ext_refresh_notify;
    ops_tbl.ctx_ptr = mock_hw;
    ops_tbl.fb_mc_base = 0x8000000000ull;
    ops_tbl.fb_size = 0x80000000ull;
    ops_tbl.allow_pipe_write = true;
    ops_tbl.allow_diag_write = true;

    static const uint32_t kBlacklistProbes[] = {
        0x05DDDu, 0x05DDEu, 0x05358u, 0x05365u, 0x05372u,
        0x053A0u, 0x0539Eu, 0x053A4u, 0x00124u, 0x094DDu,
        0x0397Bu, 0x0397Au, 0x05D30u, 0x05D90u, 0x05D92u,
        0x03AA6u, 0x04185u, 0x04FEAu, 0x04FEFu, 0x09000u,
    };
    for (size_t probe_idx = 0u; probe_idx < sizeof(kBlacklistProbes) / sizeof(kBlacklistProbes[0]); probe_idx++) {
        uint32_t bad_reg = kBlacklistProbes[probe_idx];
        if (!phx_is_blacklisted_reg(bad_reg) ||
            phx_safe_wr(&ops_tbl, bad_reg, 0u) == 0 ||
            phx_safe_rmw(&ops_tbl, bad_reg, 1u, 0u) == 0) {
            fprintf(stderr, "[FAIL] blacklist did not block reg 0x%05x\n", bad_reg);
            free(mock_hw);
            return 3;
        }
    }
    if (phx_safe_rmw(&ops_tbl, REG_OTG_PIXEL_RATE_DIV, 0x00000007u, 0u) == 0 ||
        phx_safe_rmw(&ops_tbl, REG_DPPCLK_CTRL, 0x00000001u, 0u) == 0 ||
        phx_safe_rmw(&ops_tbl, REG_DC_GPIO_DDC2_MASK, DDC2_AUX_PAD2_MODE, 0u) == 0) {
        fprintf(stderr, "[FAIL] bitmask guard failed on shared register\n");
        free(mock_hw);
        return 4;
    }
    printf("[PASS] 2. Blacklist & shared-register bitmask interception verified (20/20 blocked)\n");

    uint8_t file_edid[256];
    build_synthetic_hdmi20_edid(file_edid);
    memcpy(mock_hw->edid_rom, file_edid, 256u);
    mock_hw->edid_rom_len = 256u;

    uint8_t bus_edid[EDID_MAX_BYTES];
    uint32_t bus_edid_len = 0u;
    if (phx_ddc2_read_edid(&ops_tbl, bus_edid, &bus_edid_len) != SW_OK ||
        bus_edid_len != 256u || memcmp(bus_edid, file_edid, 256u) != 0) {
        fprintf(stderr, "[FAIL] DDC2 bit-bang EDID readback mismatch\n");
        free(mock_hw);
        return 7;
    }
    EdidInfo edid_info;
    if (!phx_edid_parse(bus_edid, bus_edid_len, &edid_info) ||
        !edid_info.has_hf_vsdb || !edid_info.scdc_present ||
        edid_info.max_tmds_mhz < 594u || !edid_info.has_vic97 || !edid_info.has_vic16) {
        fprintf(stderr, "[FAIL] EDID parse failed on edid_live_hdmi.bin\n");
        free(mock_hw);
        return 8;
    }
    HdmiMode mode_auto;
    HdmiMode mode_2k;
    HdmiMode mode_1080;
    if (!phx_edid_select_mode(&edid_info, NULL, &mode_auto) ||
        mode_auto.h_active != 3840u || mode_auto.v_active != 2160u ||
        mode_auto.pixclk_khz != 594000u || mode_auto.h_total != 4400u ||
        mode_auto.v_total != 2250u || mode_auto.h_pol != 0u || mode_auto.v_pol != 0u ||
        mode_auto.vic != 97u || !mode_auto.scrambling) {
        fprintf(stderr, "[FAIL] EDID auto mode did not select 4K@60Hz\n");
        free(mock_hw);
        return 9;
    }
    if (!phx_edid_select_mode(&edid_info, "2k120", &mode_2k) ||
        mode_2k.h_active != 2560u || mode_2k.v_active != 1440u ||
        mode_2k.pixclk_khz != 497750u || mode_2k.h_total != 2720u ||
        mode_2k.v_total != 1525u || mode_2k.h_pol != 0u || mode_2k.v_pol != 1u ||
        !mode_2k.scrambling) {
        fprintf(stderr, "[FAIL] EDID 2k120 mode mismatch\n");
        free(mock_hw);
        return 10;
    }
    if (!phx_edid_select_mode(&edid_info, "1080p60", &mode_1080) ||
        mode_1080.h_active != 1920u || mode_1080.v_active != 1080u ||
        mode_1080.pixclk_khz != 148500u || mode_1080.h_total != 2200u ||
        mode_1080.v_total != 1125u || mode_1080.vic != 16u || mode_1080.scrambling) {
        fprintf(stderr, "[FAIL] EDID 1080p60 mode mismatch\n");
        free(mock_hw);
        return 11;
    }
    bus_edid[127] ^= 0xFFu;
    EdidInfo bad_edid_info;
    if (phx_edid_parse(bus_edid, 256u, &bad_edid_info)) {
        fprintf(stderr, "[FAIL] corrupted EDID checksum was not rejected\n");
        free(mock_hw);
        return 12;
    }
    printf("[PASS] 3. EDID live bin parsed: mfg=%s name=\"%s\" max_tmds=%uMHz -> 4k60/2k120/1080p60 exact\n",
           edid_info.mfg, edid_info.mon_name, edid_info.max_tmds_mhz);

    uint32_t avi_4k[9];
    uint32_t avi_2k[9];
    uint32_t avi_1080[9];
    phx_build_avi_infoframe(&mode_auto, avi_4k);
    phx_build_avi_infoframe(&mode_2k, avi_2k);
    phx_build_avi_infoframe(&mode_1080, avi_1080);
    if (!phx_verify_avi_checksum(avi_4k, 97u) || avi_4k[1] != 0x80281E33u ||
        avi_4k[3] != 0x000008CBu || avi_4k[4] != 0x00001131u ||
        !phx_verify_avi_checksum(avi_2k, 0u) || avi_2k[1] != 0x80281E03u ||
        avi_2k[3] != 0x000005F6u || avi_2k[4] != 0x00000AA1u ||
        !phx_verify_avi_checksum(avi_1080, 16u)) {
        fprintf(stderr, "[FAIL] AVI InfoFrame checksum or payload mismatch\n");
        free(mock_hw);
        return 13;
    }
    printf("[PASS] 4. AVI InfoFrame checksums verified (4k60=0x%08x 2k120=0x%08x 1080p60=0x%08x)\n",
           avi_4k[1], avi_2k[1], avi_1080[1]);

    uint32_t expect_dpg_dims = ((mode_auto.h_active & 0x3FFFu) << 16) | (mode_auto.v_active & 0x3FFFu);
    bool scdc_ok = false;
    if (phx_link_bringup_with_heal(&ops_tbl, &mode_auto, &scdc_ok) != 0 ||
        !scdc_ok || !mock_hw->rx_reset_fired ||
        mock_hw->scdc_regs[0x02u] != 0x01u || mock_hw->scdc_regs[0x20u] != 0x03u ||
        mock_hw->scdc_regs[0x21u] != 0x01u ||
        mock_rd(mock_hw, REG_DPG1_DIMENSIONS) != expect_dpg_dims ||
        mock_rd(mock_hw, REG_DPG1_CONTROL) != 0x00001041u ||
        mock_rd(mock_hw, REG_DIG1_HDMI_CONTROL) != HDMI_CTRL_GT_340) {
        fprintf(stderr, "[FAIL] Cold-wake SCDC self-heal simulation failed\n");
        free(mock_hw);
        return 14;
    }
    uint32_t last_cmd = mock_hw->dmub_cmds_seen;
    if (last_cmd < 3u ||
        phx_get_le32(mock_hw->dmub_cmds[last_cmd - 3u] + 4u) != 5940000u ||
        phx_get_le32(mock_hw->dmub_cmds[last_cmd - 2u] + 8u) != 59400u ||
        phx_get_le32(mock_hw->dmub_cmds[last_cmd - 1u] + 8u) != 59400u) {
        fprintf(stderr, "[FAIL] DMCUB 4K60 clock payload mismatch\n");
        free(mock_hw);
        return 15;
    }
    printf("[PASS] 5. Cold-wake SCDC self-heal + 1080p60 bridge + DMCUB(5940000/59400/59400) verified\n");

    uint32_t pitch_px = 0u;
    if (phx_hubp1_enable(&ops_tbl, &mode_auto, VRAM_HDMI_STATIC_OFF, &pitch_px) != 0 ||
        pitch_px != 3840u || !mock_hw->det1_written_under_lock || mock_hw->det1_written_unlocked ||
        ((mock_rd(mock_hw, REG_DCHUBBUB_DET1_CTRL) >> 8) & 0x1Fu) != DET1_TARGET_SEGS ||
        (mock_rd(mock_hw, REG_HUBP1_DCHUBP_CNTL) & 1u) != 0u ||
        mock_rd(mock_hw, REG_DPG1_CONTROL) != 0u ||
        mock_rd(mock_hw, REG_DCHUBBUB_DET0_CTRL) != 0x00000A0Au ||
        mock_rd(mock_hw, REG_DCHUBBUB_COMPBUF_CTRL) != 0x00000B0Bu) {
        fprintf(stderr, "[FAIL] HUBP1 attach simulation failed\n");
        free(mock_hw);
        return 16;
    }
    struct phx_hdmi_state pub_state;
    struct phx_hdmi_state rb_state;
    phx_build_online_state(&pub_state, &mode_auto, &edid_info, pitch_px, scdc_ok, true);
    if (phx_hdmi_state_publish(&ops_tbl, &pub_state, &rb_state) != 0 ||
        rb_state.generation != 1ull || rb_state.edid_len != 256u ||
        (rb_state.flags & (PHX_HDMI_F_ONLINE | PHX_HDMI_F_SCDC_OK | PHX_HDMI_F_HUBP_READY)) !=
            (PHX_HDMI_F_ONLINE | PHX_HDMI_F_SCDC_OK | PHX_HDMI_F_HUBP_READY)) {
        fprintf(stderr, "[FAIL] PHXN_SEL_DBG_HDMI_STATE publish simulation failed\n");
        free(mock_hw);
        return 17;
    }
    if (phx_hubp1_disable(&ops_tbl) != 0 || phx_link_off(&ops_tbl, true) != 0) {
        fprintf(stderr, "[FAIL] Off teardown simulation failed\n");
        free(mock_hw);
        return 18;
    }
    struct phx_hdmi_state off_state;
    phx_build_offline_state(&off_state);
    if (phx_hdmi_state_publish(&ops_tbl, &off_state, &rb_state) != 0 ||
        rb_state.generation != 2ull || (rb_state.flags & PHX_HDMI_F_ONLINE) != 0u ||
        mock_rd(mock_hw, REG_DCHUBBUB_DET1_CTRL) != 0u) {
        fprintf(stderr, "[FAIL] Offline state publish or DET1 cleanup failed\n");
        free(mock_hw);
        return 19;
    }
    printf("[PASS] 6. HUBP1 attach(DET1=6 locked) + selector 115 publish/readback + clean off teardown verified\n");

    mock_hw->scdc_regs[0x40u] = 0x40u;
    mock_hw->scdc_regs[0x20u] = 0x00u;
    mock_hw->scdc_regs[0x21u] = 0x00u;
    mock_hw->simulate_rx_reset = false;
    mock_hw->rx_reset_fired = false;
    mock_hw->fail_4k_tx_remaining = 1u;
    mock_hw->tx_4k_count = 0u;
    bool retrain_ok = false;
    if (phx_link_bringup_with_heal(&ops_tbl, &mode_auto, &retrain_ok) != 0 ||
        !retrain_ok || mock_hw->tx_4k_count != 2u ||
        mock_hw->scdc_regs[0x40u] != 0x4Fu || mock_hw->scdc_regs[0x21u] != 0x01u) {
        fprintf(stderr, "[FAIL] Physical link retrain on st40=0x40 simulation failed\n");
        free(mock_hw);
        return 20;
    }
    printf("[PASS] 7. Physical link retrain on Clock_Detected=0 (st40=0x40 -> 0x4f) verified\n");

    const char *test_lock_path = "/tmp/phxhdmi_selftest.lock";
    int lock_fd_one = phx_lock_acquire(test_lock_path, 500u);
    if (lock_fd_one < 0) {
        fprintf(stderr, "[FAIL] flock acquire failed\n");
        free(mock_hw);
        return 21;
    }
    int lock_fd_two = phx_lock_acquire(test_lock_path, 30u);
    phx_lock_release(lock_fd_one);
    if (lock_fd_two >= 0) {
        phx_lock_release(lock_fd_two);
        fprintf(stderr, "[FAIL] second flock acquire unexpectedly succeeded\n");
        free(mock_hw);
        return 22;
    }
    uint32_t wr_before_pause = mock_hw->wr_count;
    struct phx_hdmi_state pause_rb;
    if (exec_pause_on_ops(&ops_tbl, &pause_rb) != 0 ||
        (pause_rb.flags & PHX_HDMI_F_ONLINE) != 0u ||
        mock_hw->wr_count != wr_before_pause) {
        fprintf(stderr, "[FAIL] pause touched MMIO or failed offline publish\n");
        free(mock_hw);
        return 23;
    }
    bool sw_online = false;
    struct phx_hdmi_state sw_rb;
    if (exec_bringup_on_ops(&ops_tbl, "2k120", true, 100u, false, &sw_online, &sw_rb) != 0 ||
        !sw_online || sw_rb.width != 2560u || sw_rb.height != 1440u ||
        sw_rb.pitch_px != 2560u || sw_rb.refresh_mhz != 119998u ||
        mock_rd(mock_hw, REG_OTG1_H_TOTAL) != 2719u ||
        mock_rd(mock_hw, REG_OTG1_V_TOTAL) != 1524u ||
        mock_rd(mock_hw, REG_DPG1_CONTROL) != 0u ||
        ((mock_rd(mock_hw, REG_DCHUBBUB_DET1_CTRL) >> 8) & 0x1Fu) != DET1_TARGET_SEGS) {
        fprintf(stderr, "[FAIL] switch 2k120 simulation failed\n");
        free(mock_hw);
        return 24;
    }
    if (exec_bringup_on_ops(&ops_tbl, "4k60", true, 100u, false, &sw_online, &sw_rb) != 0 ||
        !sw_online || sw_rb.width != 3840u || sw_rb.height != 2160u ||
        sw_rb.pitch_px != 3840u || sw_rb.refresh_mhz != 60000u ||
        mock_rd(mock_hw, REG_OTG1_H_TOTAL) != 4399u ||
        mock_rd(mock_hw, REG_OTG1_V_TOTAL) != 2249u ||
        mock_rd(mock_hw, REG_DPG1_CONTROL) != 0u) {
        fprintf(stderr, "[FAIL] switch 4k60 simulation failed\n");
        free(mock_hw);
        return 25;
    }
    printf("[PASS] 8. flock exclusion + zero-MMIO pause + switch 2k120<->4k60 simulation verified\n");

    uint8_t synth_edid[384];
    memset(synth_edid, 0, sizeof(synth_edid));
    memcpy(synth_edid, file_edid, 256u);
    uint8_t *blk2_ptr = synth_edid + 256u;
    blk2_ptr[0] = 0x70u;
    blk2_ptr[1] = 0x20u;
    blk2_ptr[2] = 43u;
    blk2_ptr[3] = 0x03u;
    blk2_ptr[4] = 0x00u;
    blk2_ptr[5] = 0x22u;
    blk2_ptr[6] = 0x00u;
    blk2_ptr[7] = 40u;
    uint8_t *t144_ptr = blk2_ptr + 8u;
    uint32_t p144_enc = 329472u - 1u;
    t144_ptr[0] = (uint8_t)(p144_enc & 0xFFu);
    t144_ptr[1] = (uint8_t)((p144_enc >> 8) & 0xFFu);
    t144_ptr[2] = (uint8_t)((p144_enc >> 16) & 0xFFu);
    t144_ptr[3] = 0x03u;
    t144_ptr[4] = (uint8_t)((1919u) & 0xFFu);
    t144_ptr[5] = (uint8_t)((1919u >> 8) & 0xFFu);
    t144_ptr[6] = (uint8_t)(79u);
    t144_ptr[7] = 0u;
    t144_ptr[8] = (uint8_t)(7u);
    t144_ptr[9] = 0x80u;
    t144_ptr[10] = (uint8_t)(31u);
    t144_ptr[11] = 0u;
    t144_ptr[12] = (uint8_t)((1079u) & 0xFFu);
    t144_ptr[13] = (uint8_t)((1079u >> 8) & 0xFFu);
    t144_ptr[14] = (uint8_t)(63u);
    t144_ptr[15] = 0u;
    t144_ptr[16] = (uint8_t)(49u);
    t144_ptr[17] = 0x00u;
    t144_ptr[18] = (uint8_t)(7u);
    t144_ptr[19] = 0u;
    uint8_t *t160_ptr = blk2_ptr + 28u;
    uint32_t p160_enc = 368640u - 1u;
    t160_ptr[0] = (uint8_t)(p160_enc & 0xFFu);
    t160_ptr[1] = (uint8_t)((p160_enc >> 8) & 0xFFu);
    t160_ptr[2] = (uint8_t)((p160_enc >> 16) & 0xFFu);
    t160_ptr[3] = 0x03u;
    t160_ptr[4] = (uint8_t)((1919u) & 0xFFu);
    t160_ptr[5] = (uint8_t)((1919u >> 8) & 0xFFu);
    t160_ptr[6] = (uint8_t)(79u);
    t160_ptr[7] = 0u;
    t160_ptr[8] = (uint8_t)(7u);
    t160_ptr[9] = 0x80u;
    t160_ptr[10] = (uint8_t)(31u);
    t160_ptr[11] = 0u;
    t160_ptr[12] = (uint8_t)((1079u) & 0xFFu);
    t160_ptr[13] = (uint8_t)((1079u >> 8) & 0xFFu);
    t160_ptr[14] = (uint8_t)(71u);
    t160_ptr[15] = 0u;
    t160_ptr[16] = (uint8_t)(57u);
    t160_ptr[17] = 0x00u;
    t160_ptr[18] = (uint8_t)(7u);
    t160_ptr[19] = 0u;
    uint8_t did_sum = 0u;
    for (uint32_t sum_idx = 1u; sum_idx < 48u; sum_idx++) {
        did_sum = (uint8_t)(did_sum + blk2_ptr[sum_idx]);
    }
    blk2_ptr[48] = (uint8_t)(0x100u - did_sum);
    uint8_t blk2_sum = 0u;
    for (uint32_t sum_idx = 0u; sum_idx < 127u; sum_idx++) {
        blk2_sum = (uint8_t)(blk2_sum + blk2_ptr[sum_idx]);
    }
    blk2_ptr[127] = (uint8_t)(0x100u - blk2_sum);

    memcpy(mock_hw->edid_rom, synth_edid, 384u);
    mock_hw->edid_rom_len = 384u;
    uint8_t bus_edid3[EDID_MAX_BYTES];
    uint32_t bus_edid3_len = 0u;
    EdidInfo edid3_info;
    HdmiMode mode_120;
    HdmiMode mode_144;
    HdmiMode mode_160;
    struct phx_hdmi_state state_384;
    if (phx_ddc2_read_edid(&ops_tbl, bus_edid3, &bus_edid3_len) != SW_OK ||
        bus_edid3_len != 384u || memcmp(bus_edid3, synth_edid, 384u) != 0 ||
        !phx_edid_parse(bus_edid3, bus_edid3_len, &edid3_info) ||
        !edid3_info.has_displayid || !edid3_info.has_vic63 ||
        edid3_info.ext_count_eeodb != 2u || edid3_info.max_v_hz != 160u ||
        !phx_edid_select_mode(&edid3_info, "1080p120", &mode_120) ||
        mode_120.pixclk_khz != 297000u || mode_120.scrambling || mode_120.vic != 63u ||
        !phx_edid_select_mode(&edid3_info, "1080p144", &mode_144) ||
        mode_144.pixclk_khz != 329472u || mode_144.scrambling ||
        !phx_edid_select_mode(&edid3_info, "1080p160", &mode_160) ||
        mode_160.pixclk_khz != 368640u || !mode_160.scrambling) {
        fprintf(stderr, "[FAIL] 384B E-DDC segment 0x30 / DisplayID / 1080p high-refresh check failed\n");
        free(mock_hw);
        return 26;
    }
    phx_build_online_state(&state_384, &mode_120, &edid3_info, 1920u, true, true);
    if (state_384.edid_len != 384u || memcmp(state_384.edid, synth_edid, 384u) != 0) {
        fprintf(stderr, "[FAIL] 384B EDID kernel state passthrough failed\n");
        free(mock_hw);
        return 27;
    }
    printf("[PASS] 9. E-DDC seg 0x30 (384B) + DisplayID TypeVII + 1080p120/144/160 + 512B ABI passthrough verified\n");

    uint8_t cta_edid[384];
    memset(cta_edid, 0, sizeof(cta_edid));
    memcpy(cta_edid, file_edid, 256u);
    static const uint8_t kCtaBlk2Prefix[] = {
        0x02u, 0x03u, 0x3Fu, 0xF1u,
        0xF6u, 0x22u, 0x02u, 0xFFu, 0xAFu, 0x16u, 0x04u, 0xFFu, 0x0Eu, 0x7Fu, 0x01u,
        0x2Fu, 0x80u, 0x1Fu, 0x00u, 0x6Fu, 0x08u, 0x27u, 0x00u, 0x02u, 0x00u, 0x04u, 0x00u,
        0xF4u, 0x2Au, 0x00u, 0x01u, 0xFFu, 0x0Eu, 0x6Fu, 0x08u, 0x8Fu,
        0x01u, 0xFFu, 0x09u, 0x9Fu, 0x05u, 0x9Fu,
        0x01u, 0xFFu, 0x09u, 0x9Fu, 0x05u, 0x8Fu,
        0xEEu, 0x2Au, 0x00u, 0x01u, 0x7Fu, 0x07u, 0x37u, 0x04u, 0x9Fu,
        0x01u, 0x7Fu, 0x07u, 0x37u, 0x04u, 0x8Fu
    };
    memcpy(cta_edid + 256u, kCtaBlk2Prefix, sizeof(kCtaBlk2Prefix));
    uint8_t cta_sum = 0u;
    for (uint32_t sum_idx = 0u; sum_idx < 127u; sum_idx++) {
        cta_sum = (uint8_t)(cta_sum + cta_edid[256u + sum_idx]);
    }
    cta_edid[383] = (uint8_t)(0x100u - cta_sum);
    memcpy(mock_hw->edid_rom, cta_edid, 384u);
    mock_hw->edid_rom_len = 384u;
    uint8_t cta_bus[EDID_MAX_BYTES];
    uint32_t cta_len = 0u;
    EdidInfo cta_info;
    HdmiMode cta_144;
    HdmiMode cta_160;
    HdmiMode cta_120;
    if (phx_ddc2_read_edid(&ops_tbl, cta_bus, &cta_len) != SW_OK || cta_len != 384u ||
        !phx_edid_parse(cta_bus, cta_len, &cta_info) ||
        !phx_edid_select_mode(&cta_info, "1080p120", &cta_120) ||
        cta_120.pixclk_khz != 297000u || cta_120.scrambling || cta_120.vic != 63u ||
        !phx_edid_select_mode(&cta_info, "1080p144", &cta_144) ||
        cta_144.pixclk_khz != 346500u || !cta_144.scrambling || cta_144.h_total != 2080u || cta_144.v_total != 1157u ||
        !phx_edid_select_mode(&cta_info, "1080p160", &cta_160) ||
        cta_160.pixclk_khz != 388000u || !cta_160.scrambling || cta_160.h_total != 2080u || cta_160.v_total != 1166u) {
        fprintf(stderr, "[FAIL] CTA-861-H Block 2 TypeVII/TypeX parsing failed\n");
        free(mock_hw);
        return 28;
    }
    if (exec_bringup_on_ops(&ops_tbl, "1080p120", true, 50u, false, &sw_online, &sw_rb) != 0 ||
        !sw_online || sw_rb.width != 1920u || sw_rb.height != 1080u || sw_rb.refresh_mhz != 120000u ||
        mock_rd(mock_hw, REG_DIG1_HDMI_CONTROL) != HDMI_CTRL_LTE_340 ||
        exec_bringup_on_ops(&ops_tbl, "1080p144", true, 50u, false, &sw_online, &sw_rb) != 0 ||
        !sw_online || sw_rb.width != 1920u || sw_rb.height != 1080u || sw_rb.refresh_mhz != 143981u ||
        mock_rd(mock_hw, REG_DIG1_HDMI_CONTROL) != HDMI_CTRL_GT_340 ||
        exec_bringup_on_ops(&ops_tbl, "1080p160", true, 50u, false, &sw_online, &sw_rb) != 0 ||
        !sw_online || sw_rb.width != 1920u || sw_rb.height != 1080u || sw_rb.refresh_mhz != 159982u ||
        mock_rd(mock_hw, REG_DIG1_HDMI_CONTROL) != HDMI_CTRL_GT_340) {
        fprintf(stderr, "[FAIL] switch 1080p120/144/160 simulation failed\n");
        free(mock_hw);
        return 29;
    }
    printf("[PASS] 10. CTA-861-H Block 2 TypeVII/TypeX + 1080p120(297M)/144(346.5M)/160(388M) switch verified\n");

    bool req_abi_ok = (PHXN_SEL_DBG_HDMI_MODE_REQ == 116u) &&
                      (PHX_HDMI_REQ_VER == 1u) &&
                      (PHX_HDMI_REQ_OP_QUERY == 0u) &&
                      (PHX_HDMI_REQ_OP_ACK == 1u) &&
                      (PHX_HDMI_REQ_OP_SET == 2u) &&
                      (PHX_HDMI_REQ_F_SWITCHING == 1u) &&
                      (PHX_HDMI_REQ_F_ACK_OK == 2u) &&
                      (PHX_HDMI_REQ_F_ACK_FAIL == 4u) &&
                      (sizeof(struct phx_hdmi_mode_req) == 32u) &&
                      (offsetof(struct phx_hdmi_mode_req, version) == 0u) &&
                      (offsetof(struct phx_hdmi_mode_req, op) == 4u) &&
                      (offsetof(struct phx_hdmi_mode_req, req_seq) == 8u) &&
                      (offsetof(struct phx_hdmi_mode_req, ack_seq) == 12u) &&
                      (offsetof(struct phx_hdmi_mode_req, width) == 16u) &&
                      (offsetof(struct phx_hdmi_mode_req, height) == 20u) &&
                      (offsetof(struct phx_hdmi_mode_req, refresh_mhz) == 24u) &&
                      (offsetof(struct phx_hdmi_mode_req, flags) == 28u);
    if (!req_abi_ok) {
        fprintf(stderr, "[FAIL] struct phx_hdmi_mode_req ABI layout mismatch\n");
        free(mock_hw);
        return 30;
    }
    printf("[PASS] 11. ABI layout verified: sizeof(struct phx_hdmi_mode_req)=32, sel=116, all 8 field offsets exact\n");

    typedef struct {
        uint32_t width;
        uint32_t height;
        uint32_t refresh_mhz;
        const char *expect_name;
    } ModeMatchCase;
    static const ModeMatchCase kMatchCases[] = {
        {3840u, 2160u, 60000u, "4k60"},
        {3840u, 2160u, 59940u, "4k60"},
        {2560u, 1440u, 119998u, "2k120"},
        {2560u, 1440u, 120000u, "2k120"},
        {1920u, 1080u, 60000u, "1080p60"},
        {1920u, 1080u, 120000u, "1080p120"},
        {1920u, 1080u, 119998u, "1080p120"},
        {1920u, 1080u, 143981u, "1080p144"},
        {1920u, 1080u, 144000u, "1080p144"},
        {1920u, 1080u, 141000u, "1080p144"},
        {1920u, 1080u, 147000u, "1080p144"},
        {1920u, 1080u, 159982u, "1080p160"},
        {1920u, 1080u, 160000u, "1080p160"},
        {1920u, 1080u, 240000u, "1080p240"},
        {1920u, 1080u, 239760u, "1080p240"},
        {1920u, 1080u, 140999u, NULL},
        {1920u, 1080u, 147001u, NULL},
        {1920u, 1080u, 75000u, NULL},
        {1280u, 720u, 60000u, NULL},
        {3840u, 2160u, 120000u, NULL},
    };
    for (size_t case_idx = 0u; case_idx < sizeof(kMatchCases) / sizeof(kMatchCases[0]); case_idx++) {
        const ModeMatchCase *case_ptr = &kMatchCases[case_idx];
        const char *got_name = phx_match_mode_name(case_ptr->width, case_ptr->height, case_ptr->refresh_mhz);
        bool matched = (case_ptr->expect_name == NULL)
                           ? (got_name == NULL)
                           : (got_name != NULL && strcmp(got_name, case_ptr->expect_name) == 0);
        if (!matched) {
            fprintf(stderr, "[FAIL] mode match case %zu (%ux%u@%umHz) got=%s expect=%s\n",
                    case_idx, case_ptr->width, case_ptr->height, case_ptr->refresh_mhz,
                    got_name ? got_name : "(null)",
                    case_ptr->expect_name ? case_ptr->expect_name : "(null)");
            free(mock_hw);
            return 31;
        }
    }
    printf("[PASS] 12. 7-mode (w,h,mHz) +/-3000mHz tolerance mapping verified (119998/143981/159982 + rejects)\n");

    struct phx_hdmi_mode_req queried_req;
    mock_hw->mode_req_unsupported = true;
    if (phx_hdmi_mode_req_query(&ops_tbl, &queried_req) != 1) {
        fprintf(stderr, "[FAIL] unsupported selector 116 did not return 1 safely\n");
        free(mock_hw);
        return 32;
    }
    mock_hw->mode_req_unsupported = false;

    memset(&mock_hw->kern_mode_req, 0, sizeof(mock_hw->kern_mode_req));
    mock_hw->kern_mode_req.version = PHX_HDMI_REQ_VER;
    mock_hw->kern_mode_req.op = PHX_HDMI_REQ_OP_SET;
    mock_hw->kern_mode_req.req_seq = 7u;
    mock_hw->kern_mode_req.ack_seq = 6u;
    mock_hw->kern_mode_req.width = 1920u;
    mock_hw->kern_mode_req.height = 1080u;
    mock_hw->kern_mode_req.refresh_mhz = 143981u;
    mock_hw->kern_mode_req.flags = PHX_HDMI_REQ_F_SWITCHING;
    mock_hw->event_count = 0u;
    mock_hw->offline_pub_count = 0u;
    mock_hw->refresh1_count = 0u;
    mock_hw->refresh3_count = 0u;
    *mock_slot(mock_hw, REG_ODM1_INPUT_GLOBAL_CONTROL) = 0x00000400u;

    if (phx_hdmi_mode_req_query(&ops_tbl, &queried_req) != 0 ||
        queried_req.req_seq != 7u || queried_req.ack_seq != 6u ||
        (queried_req.flags & PHX_HDMI_REQ_F_SWITCHING) == 0u) {
        fprintf(stderr, "[FAIL] mode_req query simulation mismatch\n");
        free(mock_hw);
        return 33;
    }
    struct phx_hdmi_state phys_rb;
    memset(&phys_rb, 0, sizeof(phys_rb));
    if (phx_switch_phys_only(&ops_tbl, test_lock_path, queried_req.req_seq,
                             queried_req.width, queried_req.height, queried_req.refresh_mhz,
                             false, &phys_rb) != 0 ||
        mock_hw->offline_pub_count != 0u || mock_hw->refresh1_count != 0u ||
        mock_hw->refresh3_count != 1u || mock_hw->event_count != 3u ||
        mock_hw->events[0] != MOCK_EV_STATE_ONLINE ||
        mock_hw->events[1] != MOCK_EV_REQ_ACK_OK ||
        mock_hw->events[2] != MOCK_EV_EXT_REFRESH_3 ||
        phys_rb.width != 1920u || phys_rb.height != 1080u ||
        phys_rb.refresh_mhz != 143981u || phys_rb.edid_len != 384u ||
        (phys_rb.flags & PHX_HDMI_F_ONLINE) == 0u ||
        mock_rd(mock_hw, REG_DPG1_CONTROL) != 0u ||
        (mock_rd(mock_hw, REG_ODM1_INPUT_GLOBAL_CONTROL) & 0x00001000u) == 0u ||
        (mock_rd(mock_hw, REG_ODM1_INPUT_GLOBAL_CONTROL) & 0x00000400u) != 0u ||
        ((mock_rd(mock_hw, REG_DCHUBBUB_DET1_CTRL) >> 8) & 0x1Fu) != DET1_TARGET_SEGS ||
        mock_hw->kern_mode_req.ack_seq != 7u ||
        (mock_hw->kern_mode_req.flags & PHX_HDMI_REQ_F_SWITCHING) != 0u ||
        (mock_hw->kern_mode_req.flags & PHX_HDMI_REQ_F_ACK_OK) == 0u) {
        fprintf(stderr, "[FAIL] phx_switch_phys_only 1080p144 simulation failed\n");
        free(mock_hw);
        return 34;
    }

    mock_hw->kern_mode_req.req_seq = 8u;
    mock_hw->kern_mode_req.width = 2560u;
    mock_hw->kern_mode_req.height = 1440u;
    mock_hw->kern_mode_req.refresh_mhz = 119998u;
    mock_hw->kern_mode_req.flags = PHX_HDMI_REQ_F_SWITCHING;
    mock_hw->event_count = 0u;
    mock_hw->offline_pub_count = 0u;
    mock_hw->refresh1_count = 0u;
    mock_hw->refresh3_count = 0u;
    if (phx_switch_phys_only(&ops_tbl, test_lock_path, 8u, 2560u, 1440u, 119998u,
                             false, &phys_rb) != 0 ||
        mock_hw->offline_pub_count != 0u || mock_hw->refresh1_count != 0u ||
        mock_hw->refresh3_count != 1u || mock_hw->event_count != 3u ||
        mock_hw->events[0] != MOCK_EV_STATE_ONLINE ||
        mock_hw->events[1] != MOCK_EV_REQ_ACK_OK ||
        mock_hw->events[2] != MOCK_EV_EXT_REFRESH_3 ||
        phys_rb.width != 2560u || phys_rb.height != 1440u ||
        phys_rb.refresh_mhz != 119998u ||
        mock_hw->kern_mode_req.ack_seq != 8u ||
        (mock_hw->kern_mode_req.flags & PHX_HDMI_REQ_F_SWITCHING) != 0u) {
        fprintf(stderr, "[FAIL] phx_switch_phys_only 2k120 simulation failed\n");
        free(mock_hw);
        return 35;
    }

    mock_hw->kern_mode_req.req_seq = 9u;
    mock_hw->kern_mode_req.width = 1280u;
    mock_hw->kern_mode_req.height = 720u;
    mock_hw->kern_mode_req.refresh_mhz = 60000u;
    mock_hw->kern_mode_req.flags = PHX_HDMI_REQ_F_SWITCHING;
    mock_hw->event_count = 0u;
    mock_hw->offline_pub_count = 0u;
    mock_hw->refresh1_count = 0u;
    mock_hw->refresh3_count = 0u;
    if (phx_switch_phys_only(&ops_tbl, test_lock_path, 9u, 1280u, 720u, 60000u,
                             false, &phys_rb) == 0 ||
        mock_hw->offline_pub_count != 0u || mock_hw->refresh1_count != 0u ||
        mock_hw->refresh3_count != 0u || mock_hw->event_count != 1u ||
        mock_hw->events[0] != MOCK_EV_REQ_ACK_FAIL ||
        mock_hw->kern_mode_req.ack_seq != 9u ||
        (mock_hw->kern_mode_req.flags & PHX_HDMI_REQ_F_SWITCHING) != 0u ||
        (mock_hw->kern_mode_req.flags & PHX_HDMI_REQ_F_ACK_FAIL) == 0u) {
        fprintf(stderr, "[FAIL] phx_switch_phys_only ACK_FAIL fallback simulation failed\n");
        free(mock_hw);
        return 36;
    }
    printf("[PASS] 13. phx_switch_phys_only zero-online0 + sel115->sel116(ACK_OK/ACK_FAIL)->refresh=3 + build77 fallback verified\n");

    bool v1_abi_ok = (sizeof(struct phx_hdmi_state_v1) == 320u) &&
                     (PHX_HDMI_STATE_VER_V1 == 1u) &&
                     (PHX_HDMI_EDID_MAX_V1 == 256u) &&
                     (offsetof(struct phx_hdmi_state_v1, version) == offsetof(struct phx_hdmi_state, version)) &&
                     (offsetof(struct phx_hdmi_state_v1, flags) == offsetof(struct phx_hdmi_state, flags)) &&
                     (offsetof(struct phx_hdmi_state_v1, width) == offsetof(struct phx_hdmi_state, width)) &&
                     (offsetof(struct phx_hdmi_state_v1, height) == offsetof(struct phx_hdmi_state, height)) &&
                     (offsetof(struct phx_hdmi_state_v1, refresh_mhz) == offsetof(struct phx_hdmi_state, refresh_mhz)) &&
                     (offsetof(struct phx_hdmi_state_v1, h_total) == offsetof(struct phx_hdmi_state, h_total)) &&
                     (offsetof(struct phx_hdmi_state_v1, v_total) == offsetof(struct phx_hdmi_state, v_total)) &&
                     (offsetof(struct phx_hdmi_state_v1, h_sync_off) == offsetof(struct phx_hdmi_state, h_sync_off)) &&
                     (offsetof(struct phx_hdmi_state_v1, h_sync_width) == offsetof(struct phx_hdmi_state, h_sync_width)) &&
                     (offsetof(struct phx_hdmi_state_v1, v_sync_off) == offsetof(struct phx_hdmi_state, v_sync_off)) &&
                     (offsetof(struct phx_hdmi_state_v1, v_sync_width) == offsetof(struct phx_hdmi_state, v_sync_width)) &&
                     (offsetof(struct phx_hdmi_state_v1, pitch_px) == offsetof(struct phx_hdmi_state, pitch_px)) &&
                     (offsetof(struct phx_hdmi_state_v1, fb_bar_off) == offsetof(struct phx_hdmi_state, fb_bar_off)) &&
                     (offsetof(struct phx_hdmi_state_v1, edid_len) == offsetof(struct phx_hdmi_state, edid_len)) &&
                     (offsetof(struct phx_hdmi_state_v1, generation) == offsetof(struct phx_hdmi_state, generation)) &&
                     (offsetof(struct phx_hdmi_state_v1, edid) == offsetof(struct phx_hdmi_state, edid)) &&
                     (offsetof(struct phx_hdmi_state_v1, edid) == 64u);
    if (!v1_abi_ok) {
        fprintf(stderr, "[FAIL] struct phx_hdmi_state_v1 ABI layout mismatch\n");
        free(mock_hw);
        return 37;
    }

    struct phx_hdmi_state v2_case;
    struct phx_hdmi_state_v1 v1_out;
    memset(&v2_case, 0, sizeof(v2_case));
    v2_case.version = PHX_HDMI_STATE_VER;
    v2_case.flags = PHX_HDMI_F_ONLINE | PHX_HDMI_F_SCDC_OK;
    v2_case.width = 3840u;
    v2_case.height = 2160u;
    v2_case.refresh_mhz = 60000u;
    v2_case.pitch_px = 3840u;
    v2_case.fb_bar_off = VRAM_HDMI_STATIC_OFF;
    v2_case.generation = 42ull;
    v2_case.edid_len = 384u;
    memcpy(v2_case.edid, synth_edid, 384u);
    v2_case.edid[126] = 2u;
    uint32_t orig_sum = 0u;
    for (uint32_t sum_idx = 0u; sum_idx < 127u; sum_idx++) {
        orig_sum += v2_case.edid[sum_idx];
    }
    v2_case.edid[127] = (uint8_t)((256u - (orig_sum & 0xFFu)) & 0xFFu);
    memset(&v1_out, 0xA5, sizeof(v1_out));
    phx_hdmi_state_v2_to_v1(&v2_case, &v1_out);
    if (v1_out.version != PHX_HDMI_STATE_VER_V1 ||
        v1_out.flags != v2_case.flags ||
        v1_out.width != 3840u || v1_out.height != 2160u ||
        v1_out.generation != 42ull ||
        v1_out.edid_len != 256u ||
        v1_out.edid[126] != 1u ||
        !phx_edid_checksum_ok(v1_out.edid) ||
        memcmp(v1_out.edid, v2_case.edid, 126u) != 0 ||
        memcmp(v1_out.edid + 128u, v2_case.edid + 128u, 128u) != 0) {
        fprintf(stderr, "[FAIL] phx_hdmi_state_v2_to_v1 384B truncation + checksum fixup failed\n");
        free(mock_hw);
        return 38;
    }

    v2_case.edid_len = 128u;
    memset(&v1_out, 0x5Au, sizeof(v1_out));
    phx_hdmi_state_v2_to_v1(&v2_case, &v1_out);
    bool tail_zero = true;
    for (uint32_t tail_idx = 128u; tail_idx < 256u; tail_idx++) {
        if (v1_out.edid[tail_idx] != 0u) {
            tail_zero = false;
            break;
        }
    }
    if (v1_out.version != PHX_HDMI_STATE_VER_V1 ||
        v1_out.edid_len != 128u ||
        v1_out.edid[126] != 2u ||
        memcmp(v1_out.edid, v2_case.edid, 128u) != 0 ||
        !tail_zero) {
        fprintf(stderr, "[FAIL] phx_hdmi_state_v2_to_v1 128B non-truncation tail zero check failed\n");
        free(mock_hw);
        return 39;
    }
    printf("[PASS] 14. phx_hdmi_state_v1(320B) layout alignment + v2->v1 EDID truncation/checksum fixup verified\n");
    printf("== ALL PHXHDMI SELFTEST PASS ==\n");
    free(mock_hw);
    return 0;
}

static uint64_t monotonic_now_ns(void) {
    struct timespec ts_now;
    clock_gettime(CLOCK_MONOTONIC, &ts_now);
    return (uint64_t)ts_now.tv_sec * 1000000000ull + (uint64_t)ts_now.tv_nsec;
}

static int run_pause_cmd(void) {
    if (phx_bootargs_has_noext()) {
        printf("phxhdmi: -strixnoext active; skipping pause\n");
        return 0;
    }
    uint64_t start_ns = monotonic_now_ns();
    int lock_fd = phx_lock_acquire(PHX_HDMI_LOCK_PATH, PHX_LOCK_TIMEOUT_PAUSE_MS);
    if (lock_fd < 0) {
        return 6;
    }
    LiveCtx live_ctx;
    HwOps ops_tbl;
    if (phx_live_open(&live_ctx, &ops_tbl, false) != 0) {
        phx_lock_release(lock_fd);
        return 2;
    }
    struct phx_hdmi_state rb_state;
    memset(&rb_state, 0, sizeof(rb_state));
    int pub_rc = exec_pause_on_ops(&ops_tbl, &rb_state);
    phx_notify_ext_refresh_val(1);
    phx_live_close(&live_ctx);
    phx_lock_release(lock_fd);
    uint64_t elapsed_us = (monotonic_now_ns() - start_ns) / 1000ull;
    printf("phxhdmi: paused (online=0 gen=%llu rc=%d in %llu.%03llu ms)\n",
           (unsigned long long)rb_state.generation, pub_rc,
           (unsigned long long)(elapsed_us / 1000ull),
           (unsigned long long)(elapsed_us % 1000ull));
    return (pub_rc == 0 || pub_rc == 1) ? 0 : 4;
}

static int run_bringup_flow(bool is_wake, const char *req_mode_name) {
    if (phx_bootargs_has_noext()) {
        printf("phxhdmi: -strixnoext active; skipping\n");
        return 0;
    }
    char saved_mode[32];
    const char *use_mode = req_mode_name;
    if (!use_mode && phx_mode_load_saved(saved_mode, sizeof(saved_mode))) {
        use_mode = saved_mode;
    }
    int lock_fd = phx_lock_acquire(PHX_HDMI_LOCK_PATH, PHX_LOCK_TIMEOUT_NORMAL_MS);
    if (lock_fd < 0) {
        return 6;
    }
    LiveCtx live_ctx;
    HwOps ops_tbl;
    if (phx_live_open(&live_ctx, &ops_tbl, true) != 0) {
        phx_lock_release(lock_fd);
        return 2;
    }
    int cur_ext_online = 0;
    bool was_online = phx_sysctl_get_int("debug.strix_ext_online", &cur_ext_online) &&
                      (cur_ext_online != 0);
    bool is_online = false;
    struct phx_hdmi_state rb_state;
    int run_rc = exec_bringup_on_ops(&ops_tbl, use_mode, was_online, was_online ? 100u : 0u,
                                     true, &is_online, &rb_state);
    if (run_rc == 0 && (is_wake || was_online) && is_online) {
        phx_notify_ext_refresh_val(1);
    }
    phx_live_close(&live_ctx);
    phx_lock_release(lock_fd);
    return run_rc;
}

static int run_switch_cmd(const char *mode_name) {
    if (!mode_name || phx_find_preset_mode(mode_name) == NULL) {
        fprintf(stderr, "phxhdmi: switch requires mode 4k60|2k120|1080p60|1080p120|1080p144|1080p160|1080p240\n");
        return 1;
    }
    if (phx_bootargs_has_noext()) {
        printf("phxhdmi: -strixnoext active; skipping switch\n");
        return 0;
    }
    uint64_t start_ns = monotonic_now_ns();
    int lock_fd = phx_lock_acquire(PHX_HDMI_LOCK_PATH, PHX_LOCK_TIMEOUT_NORMAL_MS);
    if (lock_fd < 0) {
        return 6;
    }
    LiveCtx live_ctx;
    HwOps ops_tbl;
    if (phx_live_open(&live_ctx, &ops_tbl, true) != 0) {
        phx_lock_release(lock_fd);
        return 2;
    }
    bool is_online = false;
    struct phx_hdmi_state rb_state;
    int run_rc = exec_bringup_on_ops(&ops_tbl, mode_name, true, 250u, true, &is_online, &rb_state);
    if (run_rc != 0) {
        phx_live_close(&live_ctx);
        phx_lock_release(lock_fd);
        return run_rc;
    }
    if (!is_online) {
        fprintf(stderr, "phxhdmi: switch %s aborted because HPD2=0\n", mode_name);
        phx_live_close(&live_ctx);
        phx_lock_release(lock_fd);
        return 3;
    }
    if (!phx_mode_save(mode_name)) {
        char mode_path[1024];
        phx_build_home_path(mode_path, sizeof(mode_path), "phxhdmi.mode");
        fprintf(stderr, "phxhdmi: WARN failed to save preferred mode %s to %s\n",
                mode_name, mode_path);
    }
    phx_notify_ext_refresh_val(1);
    phx_live_close(&live_ctx);
    phx_lock_release(lock_fd);
    uint64_t elapsed_ms = (monotonic_now_ns() - start_ns) / 1000000ull;
    printf("phxhdmi: switched to %s (%ux%u@%umHz gen=%llu in %llu ms)\n",
           mode_name, rb_state.width, rb_state.height, rb_state.refresh_mhz,
           (unsigned long long)rb_state.generation, (unsigned long long)elapsed_ms);
    return 0;
}

static int run_off_cmd(void) {
    if (phx_bootargs_has_noext()) {
        printf("phxhdmi: -strixnoext active; skipping off\n");
        return 0;
    }
    int lock_fd = phx_lock_acquire(PHX_HDMI_LOCK_PATH, PHX_LOCK_TIMEOUT_NORMAL_MS);
    if (lock_fd < 0) {
        return 6;
    }
    LiveCtx live_ctx;
    HwOps ops_tbl;
    if (phx_live_open(&live_ctx, &ops_tbl, true) != 0) {
        phx_lock_release(lock_fd);
        return 2;
    }
    int cur_ext_online = 0;
    bool was_online = phx_sysctl_get_int("debug.strix_ext_online", &cur_ext_online) &&
                      (cur_ext_online != 0);
    (void)exec_pause_on_ops(&ops_tbl, NULL);
    phx_notify_ext_refresh_val(1);
    if (was_online) {
        ops_tbl.delay_us(ops_tbl.ctx_ptr, 100000u);
    }
    (void)phx_hubp1_disable(&ops_tbl);
    (void)phx_link_off(&ops_tbl, true);
    phx_notify_ext_refresh_val(1);
    printf("phxhdmi: Pipe 1 and HDMI link turned off, published offline\n");
    phx_live_close(&live_ctx);
    phx_lock_release(lock_fd);
    return 0;
}

static void daemon_signal_handler(int sig_num) {
    (void)sig_num;
    g_daemon_stop = 1;
}

static void install_daemon_signals(void) {
    struct sigaction sig_act;
    memset(&sig_act, 0, sizeof(sig_act));
    sig_act.sa_handler = daemon_signal_handler;
    sigemptyset(&sig_act.sa_mask);
    sig_act.sa_flags = 0;
    (void)sigaction(SIGTERM, &sig_act, NULL);
    (void)sigaction(SIGINT, &sig_act, NULL);
}

static bool sleep_interruptible_ms(uint32_t total_ms) {
    uint32_t remain_ms = total_ms;
    while (remain_ms > 0u && !g_daemon_stop) {
        uint32_t slice_ms = (remain_ms > 100u) ? 100u : remain_ms;
        struct timespec req_ts;
        req_ts.tv_sec = (time_t)(slice_ms / 1000u);
        req_ts.tv_nsec = (long)((slice_ms % 1000u) * 1000000u);
        if (nanosleep(&req_ts, NULL) != 0 && errno == EINTR) {
            if (g_daemon_stop) {
                return false;
            }
        }
        remain_ms -= slice_ms;
    }
    return !g_daemon_stop;
}

static bool daemon_should_skip_poll(void) {
    char off_flag_path[1024];
    phx_build_home_path(off_flag_path, sizeof(off_flag_path), "phxhdmi-off");
    if (access(off_flag_path, F_OK) == 0) {
        return true;
    }
    if (access(PHX_BOOT_PENDING_PATH, F_OK) == 0) {
        return true;
    }
    int hold_val = 0;
    if (phx_sysctl_get_int("debug.phxfb_hold", &hold_val) && hold_val != 0) {
        return true;
    }
    int susp_val = 0;
    if (phx_sysctl_get_int("debug.phx_suspended", &susp_val) && (susp_val & 1) != 0) {
        return true;
    }
    return false;
}

static int run_daemon_cmd(void) {
    setvbuf(stdout, NULL, _IOLBF, 0u);
    setvbuf(stderr, NULL, _IOLBF, 0u);
    install_daemon_signals();
    if (phx_bootargs_has_noext()) {
        printf("phxhdmid: -strixnoext active; idling until signal\n");
        while (!g_daemon_stop) {
            (void)sleep_interruptible_ms(1000u);
        }
        _exit(0);
    }

    LiveCtx live_ctx;
    HwOps ops_tbl;
    memset(&live_ctx, 0, sizeof(live_ctx));
    memset(&ops_tbl, 0, sizeof(ops_tbl));
    while (!g_daemon_stop) {
        if (phx_live_open(&live_ctx, &ops_tbl, true) == 0) {
            break;
        }
        (void)sleep_interruptible_ms(1000u);
    }
    if (g_daemon_stop) {
        phx_live_close(&live_ctx);
        _exit(0);
    }

    uint64_t last_wake_count = 0ull;
    bool has_wake_count = phx_sysctl_get_u64("debug.phx_wake_count", &last_wake_count);
    uint64_t quiet_until_ns = 0ull;
    bool in_wake_backoff = false;
    bool hpd_inited = false;
    bool stable_hpd = false;
    bool pending_target = false;
    uint32_t pending_cnt = 0u;
    uint32_t hpd_tick_cnt = 0u;

    printf("phxhdmid: started (pid=%ld kext_build=%u tick=%ums hpd_poll=%ums wake_count=%llu)\n",
           (long)getpid(), live_ctx.kext_build, DAEMON_TICK_MS,
           DAEMON_TICK_MS * DAEMON_HPD_DIVIDER,
           (unsigned long long)last_wake_count);

    while (!g_daemon_stop) {
        uint64_t cur_wake_count = 0ull;
        if (phx_sysctl_get_u64("debug.phx_wake_count", &cur_wake_count)) {
            if (!has_wake_count) {
                last_wake_count = cur_wake_count;
                has_wake_count = true;
            } else if (cur_wake_count != last_wake_count) {
                last_wake_count = cur_wake_count;
                quiet_until_ns = monotonic_now_ns() + DAEMON_WAKE_BACKOFF_NS;
                in_wake_backoff = true;
                pending_cnt = 0u;
                hpd_tick_cnt = 0u;
                printf("phxhdmid: S4 wake_count=%llu detected; backing off 8s\n",
                       (unsigned long long)cur_wake_count);
            }
        }

        if (daemon_should_skip_poll()) {
            pending_cnt = 0u;
            hpd_tick_cnt = 0u;
            if (!sleep_interruptible_ms(DAEMON_TICK_MS)) {
                break;
            }
            continue;
        }

        uint64_t now_ns = monotonic_now_ns();
        if (now_ns < quiet_until_ns) {
            pending_cnt = 0u;
            hpd_tick_cnt = 0u;
            if (!sleep_interruptible_ms(DAEMON_TICK_MS)) {
                break;
            }
            continue;
        }

        struct phx_hdmi_mode_req mode_req;
        int req_rc = phx_hdmi_mode_req_query(&ops_tbl, &mode_req);
        if (req_rc == 0 && mode_req.req_seq != mode_req.ack_seq &&
            (mode_req.flags & PHX_HDMI_REQ_F_SWITCHING) != 0u) {
            printf("phxhdmid: mode_req seq=%u (%ux%u@%umHz flags=0x%x); executing phys_only switch\n",
                   mode_req.req_seq, mode_req.width, mode_req.height,
                   mode_req.refresh_mhz, mode_req.flags);
            struct phx_hdmi_state sw_rb;
            (void)phx_switch_phys_only(&ops_tbl, PHX_HDMI_LOCK_PATH, mode_req.req_seq,
                                       mode_req.width, mode_req.height, mode_req.refresh_mhz,
                                       true, &sw_rb);
            pending_cnt = 0u;
            hpd_tick_cnt = 1u;
            if (!sleep_interruptible_ms(DAEMON_TICK_MS)) {
                break;
            }
            continue;
        }

        bool run_hpd_now = (hpd_tick_cnt == 0u);
        hpd_tick_cnt = (hpd_tick_cnt + 1u) % DAEMON_HPD_DIVIDER;
        if (!run_hpd_now) {
            if (!sleep_interruptible_ms(DAEMON_TICK_MS)) {
                break;
            }
            continue;
        }

        uint32_t hpd_reg = phx_safe_rd(&ops_tbl, REG_DC_GPIO_HPD_Y);
        if (hpd_reg == 0xFFFFFFFFu) {
            pending_cnt = 0u;
            if (!sleep_interruptible_ms(DAEMON_TICK_MS)) {
                break;
            }
            continue;
        }
        bool cur_hpd = ((hpd_reg >> 8) & 1u) != 0u;

        if (!hpd_inited || in_wake_backoff) {
            stable_hpd = cur_hpd;
            hpd_inited = true;
            in_wake_backoff = false;
            pending_cnt = 0u;
            printf("phxhdmid: synced baseline HPD2=%u\n", stable_hpd ? 1u : 0u);
            if (!sleep_interruptible_ms(DAEMON_TICK_MS)) {
                break;
            }
            continue;
        }

        if (cur_hpd == stable_hpd) {
            pending_cnt = 0u;
            if (!sleep_interruptible_ms(DAEMON_TICK_MS)) {
                break;
            }
            continue;
        }

        if (pending_cnt == 0u || pending_target != cur_hpd) {
            pending_target = cur_hpd;
            pending_cnt = 1u;
        } else {
            pending_cnt++;
        }

        if (pending_cnt >= 2u) {
            int lock_fd = phx_lock_acquire(PHX_HDMI_LOCK_PATH, PHX_LOCK_TIMEOUT_NORMAL_MS);
            if (lock_fd < 0) {
                pending_cnt = 0u;
                if (!sleep_interruptible_ms(DAEMON_TICK_MS)) {
                    break;
                }
                continue;
            }
            uint64_t check_wake_count = 0ull;
            bool wake_changed = phx_sysctl_get_u64("debug.phx_wake_count", &check_wake_count) &&
                                has_wake_count && (check_wake_count != last_wake_count);
            uint32_t recheck_reg = phx_safe_rd(&ops_tbl, REG_DC_GPIO_HPD_Y);
            bool recheck_hpd = (recheck_reg != 0xFFFFFFFFu) && (((recheck_reg >> 8) & 1u) != 0u);
            if (daemon_should_skip_poll() || wake_changed || recheck_reg == 0xFFFFFFFFu ||
                recheck_hpd != pending_target) {
                phx_lock_release(lock_fd);
                pending_cnt = 0u;
                if (!sleep_interruptible_ms(DAEMON_TICK_MS)) {
                    break;
                }
                continue;
            }

            if (!pending_target) {
                printf("phxhdmid: hot-unplug confirmed (HPD2 1->0); tearing down Pipe 1\n");
                (void)exec_pause_on_ops(&ops_tbl, NULL);
                phx_notify_ext_refresh_val(1);
                ops_tbl.delay_us(ops_tbl.ctx_ptr, 150000u);
                (void)phx_hubp1_disable(&ops_tbl);
                (void)phx_link_off(&ops_tbl, false);
                phx_notify_ext_refresh_val(1);
                stable_hpd = false;
                pending_cnt = 0u;
                printf("phxhdmid: hot-unplug teardown complete\n");
                phx_lock_release(lock_fd);
            } else {
                uint64_t copies_before = 0ull;
                (void)phx_sysctl_get_u64("debug.phxscanout_p1_copies", &copies_before);
                char saved_mode[32];
                const char *use_mode = phx_mode_load_saved(saved_mode, sizeof(saved_mode))
                                           ? saved_mode
                                           : NULL;
                printf("phxhdmid: hot-plug confirmed (HPD2 0->1); bringing up mode=%s\n",
                       use_mode ? use_mode : "auto");
                bool is_online = false;
                struct phx_hdmi_state rb_state;
                int up_rc = exec_bringup_on_ops(&ops_tbl, use_mode, true, 100u,
                                                true, &is_online, &rb_state);
                if (up_rc == 0 && is_online) {
                    phx_notify_ext_refresh_val(1);
                }
                stable_hpd = true;
                pending_cnt = 0u;
                phx_lock_release(lock_fd);

                if (up_rc == 0 && is_online && sleep_interruptible_ms(DAEMON_PLUG_VERIFY_MS)) {
                    int ext_online_now = 0;
                    uint64_t copies_after = copies_before;
                    bool online_ok = phx_sysctl_get_int("debug.strix_ext_online", &ext_online_now) &&
                                     (ext_online_now != 0);
                    (void)phx_sysctl_get_u64("debug.phxscanout_p1_copies", &copies_after);
                    if (!online_ok || copies_after <= copies_before) {
                        printf("phxhdmid: hot-plug fallback refresh=2 (online=%d copies=%llu->%llu)\n",
                               ext_online_now, (unsigned long long)copies_before,
                               (unsigned long long)copies_after);
                        phx_notify_ext_refresh_val(2);
                    } else {
                        printf("phxhdmid: hot-plug active (%ux%u@%umHz copies=%llu->%llu)\n",
                               rb_state.width, rb_state.height, rb_state.refresh_mhz,
                               (unsigned long long)copies_before,
                               (unsigned long long)copies_after);
                    }
                }
            }
        }

        if (!sleep_interruptible_ms(DAEMON_TICK_MS)) {
            break;
        }
    }

    phx_live_close(&live_ctx);
    _exit(0);
    return 0;
}

static int run_status_cmd(void) {
    LiveCtx live_ctx;
    HwOps ops_tbl;
    if (phx_live_open(&live_ctx, &ops_tbl, false) != 0) {
        return 2;
    }
    struct phx_hdmi_state kern_state;
    int read_rc = phx_hdmi_state_read(&ops_tbl, &kern_state);
    printf("== Kernel HDMI State (build %u) ==\n", live_ctx.kext_build);
    if (read_rc == 0) {
        printf("  ver=%u flags=0x%x online=%u %ux%u@%uHz pitch=%u off=0x%08x edid=%uB gen=%llu\n",
               kern_state.version, kern_state.flags,
               (kern_state.flags & PHX_HDMI_F_ONLINE) ? 1u : 0u,
               kern_state.width, kern_state.height, (kern_state.refresh_mhz + 500u) / 1000u,
               kern_state.pitch_px, kern_state.fb_bar_off, kern_state.edid_len,
               (unsigned long long)kern_state.generation);
    } else {
        printf("  unavailable (rc=%d)\n", read_rc);
    }
    phx_link_print_status(&ops_tbl);
    phx_hubp1_print_status(&ops_tbl);
    phx_live_close(&live_ctx);
    return 0;
}

static int run_hpd_cmd(void) {
    if (phx_bootargs_has_noext()) {
        return 1;
    }
    LiveCtx live_ctx;
    HwOps ops_tbl;
    if (phx_live_open(&live_ctx, &ops_tbl, false) != 0) {
        return 2;
    }
    bool connected = phx_hpd2_connected(&ops_tbl);
    phx_live_close(&live_ctx);
    printf("HPD2=%u\n", connected ? 1u : 0u);
    return connected ? 0 : 1;
}

static int run_edid_cmd(const char *dump_path) {
    if (phx_bootargs_has_noext()) {
        printf("phxhdmi: -strixnoext active; skipping edid\n");
        return 0;
    }
    int lock_fd = phx_lock_acquire(PHX_HDMI_LOCK_PATH, PHX_LOCK_TIMEOUT_NORMAL_MS);
    if (lock_fd < 0) {
        return 6;
    }
    LiveCtx live_ctx;
    HwOps ops_tbl;
    if (phx_live_open(&live_ctx, &ops_tbl, false) != 0) {
        phx_lock_release(lock_fd);
        return 2;
    }
    if (!phx_hpd2_connected(&ops_tbl)) {
        fprintf(stderr, "phxhdmi: HPD2=0 (no HDMI display connected)\n");
        phx_live_close(&live_ctx);
        phx_lock_release(lock_fd);
        return 3;
    }
    uint8_t raw_edid[EDID_MAX_BYTES];
    uint32_t edid_len = 0u;
    SwResult read_rc = phx_ddc2_read_edid(&ops_tbl, raw_edid, &edid_len);
    if (read_rc != SW_OK) {
        ops_tbl.delay_us(ops_tbl.ctx_ptr, 50000u);
        read_rc = phx_ddc2_read_edid(&ops_tbl, raw_edid, &edid_len);
    }
    phx_live_close(&live_ctx);
    phx_lock_release(lock_fd);
    if (read_rc != SW_OK || edid_len < 128u) {
        fprintf(stderr, "phxhdmi: DDC2 EDID read failed (%s len=%u)\n",
                phx_sw_res_name(read_rc), edid_len);
        return 4;
    }
    EdidInfo edid_info;
    if (!phx_edid_parse(raw_edid, edid_len, &edid_info)) {
        fprintf(stderr, "phxhdmi: EDID parse failed (len=%u)\n", edid_len);
        return 5;
    }
    phx_edid_print_summary(&edid_info);
    char default_dump_path[1024];
    phx_build_home_path(default_dump_path, sizeof(default_dump_path), "logs/edid_live_hdmi.bin");
    const char *out_path = dump_path ? dump_path : default_dump_path;
    FILE *dump_fp = fopen(out_path, "wb");
    if (!dump_fp) {
        fprintf(stderr, "phxhdmi: WARN failed to open dump path %s: %s\n", out_path, strerror(errno));
        return 0;
    }
    size_t written_cnt = fwrite(raw_edid, 1u, edid_len, dump_fp);
    int close_rc = fclose(dump_fp);
    if (written_cnt == edid_len && close_rc == 0) {
        printf("phxhdmi: dumped %u B EDID to %s\n", edid_len, out_path);
    } else {
        fprintf(stderr, "phxhdmi: WARN short write dumping EDID to %s\n", out_path);
    }
    return 0;
}

static void print_usage(const char *prog_name) {
    fprintf(stderr, "Usage:\n");
    fprintf(stderr, "  %s selftest\n", prog_name);
    fprintf(stderr, "  %s status\n", prog_name);
    fprintf(stderr, "  %s hpd\n", prog_name);
    fprintf(stderr, "  %s edid [--dump <path>]\n", prog_name);
    fprintf(stderr, "  %s pause\n", prog_name);
    fprintf(stderr, "  %s init [--mode 4k60|2k120|1080p60|1080p120|1080p144|1080p160|1080p240]\n", prog_name);
    fprintf(stderr, "  %s wake [--mode 4k60|2k120|1080p60|1080p120|1080p144|1080p160|1080p240]\n", prog_name);
    fprintf(stderr, "  %s switch <4k60|2k120|1080p60|1080p120|1080p144|1080p160|1080p240>\n", prog_name);
    fprintf(stderr, "  %s off\n", prog_name);
    fprintf(stderr, "  %s daemon\n", prog_name);
}

int main(int argc_cnt, char **argv_list) {
    if (argc_cnt < 2) {
        print_usage(argv_list[0]);
        return 1;
    }
    const char *sub_cmd = argv_list[1];
    if (strcmp(sub_cmd, "selftest") == 0) {
        return run_selftest();
    }
    if (strcmp(sub_cmd, "status") == 0) {
        return run_status_cmd();
    }
    if (strcmp(sub_cmd, "hpd") == 0) {
        return run_hpd_cmd();
    }
    if (strcmp(sub_cmd, "edid") == 0) {
        const char *dump_path = NULL;
        if (argc_cnt == 2) {
            dump_path = NULL;
        } else if (argc_cnt == 4 && strcmp(argv_list[2], "--dump") == 0) {
            dump_path = argv_list[3];
        } else {
            print_usage(argv_list[0]);
            return 1;
        }
        return run_edid_cmd(dump_path);
    }
    if (strcmp(sub_cmd, "off") == 0) {
        return run_off_cmd();
    }
    if (strcmp(sub_cmd, "pause") == 0) {
        return run_pause_cmd();
    }
    if (strcmp(sub_cmd, "daemon") == 0) {
        return run_daemon_cmd();
    }
    if (strcmp(sub_cmd, "switch") == 0) {
        const char *mode_arg = NULL;
        if (argc_cnt == 3) {
            mode_arg = argv_list[2];
        } else if (argc_cnt == 4 && strcmp(argv_list[2], "--mode") == 0) {
            mode_arg = argv_list[3];
        } else {
            print_usage(argv_list[0]);
            return 1;
        }
        return run_switch_cmd(mode_arg);
    }
    if (strcmp(sub_cmd, "init") == 0 || strcmp(sub_cmd, "wake") == 0) {
        const char *req_mode = NULL;
        for (int arg_idx = 2; arg_idx < argc_cnt; arg_idx++) {
            if (strcmp(argv_list[arg_idx], "--mode") == 0 && (arg_idx + 1) < argc_cnt) {
                req_mode = argv_list[++arg_idx];
            } else {
                print_usage(argv_list[0]);
                return 1;
            }
        }
        return run_bringup_flow(strcmp(sub_cmd, "wake") == 0, req_mode);
    }
    print_usage(argv_list[0]);
    return 1;
}
