/*
 * PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     A behavioural model of the RTL8821CU and the RTL8814AU
 *              (see rtw88_sim.h)
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Register and bit names come from the vendored rtw88 headers, which is
 * where this driver's knowledge of the hardware lives; the behaviour behind
 * them (what clears, what the DMA copies, what the firmware checks) is
 * written from the hardware's side and not from the driver's code.
 */

#include <stdio.h>
#include <string.h>

#include "main.h"
#include "reg.h"
#include "mac.h"
#include "fw.h"
#include "tx.h"
#include "rx.h"
#include "sec.h"
#include "efuse.h"
#include "rtw88_sim.h"

#define SIM_LOG(s, ...) do { if ((s)->verbose) printf("sim: " __VA_ARGS__); } while (0)

static uint32_t rd32(const rtw88_sim *s, uint32_t a)
{
    return (uint32_t)s->reg[a] | ((uint32_t)s->reg[a + 1] << 8) |
           ((uint32_t)s->reg[a + 2] << 16) | ((uint32_t)s->reg[a + 3] << 24);
}

static void wr32(rtw88_sim *s, uint32_t a, uint32_t v)
{
    s->reg[a] = (uint8_t)v;
    s->reg[a + 1] = (uint8_t)(v >> 8);
    s->reg[a + 2] = (uint8_t)(v >> 16);
    s->reg[a + 3] = (uint8_t)(v >> 24);
}

static uint16_t rd16(const rtw88_sim *s, uint32_t a)
{
    return (uint16_t)(s->reg[a] | (s->reg[a + 1] << 8));
}

/* ------------------------------------------------------------------ */
/*  Efuse                                                              */
/* ------------------------------------------------------------------ */

/*
 * The physical format, from the hardware side: a block of 8 logical bytes
 * is a header naming the block and which of its four words follow (a set
 * word_en bit means "word absent"), then those words.  Blocks 0-15 take a
 * one-byte header (block << 4 | word_en); higher ones a two-byte header
 * whose first byte has 0xF in its low five bits.  0xFF ends the map.
 */
int sim_efuse_encode(const uint8_t *logical, unsigned int log_size,
                     uint8_t *phys, unsigned int phys_size)
{
    unsigned int blk, w, p = 0;

    memset(phys, 0xff, phys_size);
    for (blk = 0; blk < log_size / 8; blk++)
    {
        uint8_t word_en = 0xf;

        for (w = 0; w < 4; w++)
        {
            const uint8_t *word = logical + blk * 8 + w * 2;
            if (word[0] != 0xff || word[1] != 0xff)
                word_en &= (uint8_t)~(1u << w);
        }
        if (word_en == 0xf)
            continue;

        if (blk < 16)
        {
            if (p + 1 > phys_size)
                return -1;
            phys[p++] = (uint8_t)((blk << 4) | word_en);
        }
        else
        {
            if (p + 2 > phys_size)
                return -1;
            phys[p++] = (uint8_t)(((blk & 7) << 5) | 0x0f);
            phys[p++] = (uint8_t)(((blk >> 3) << 4) | word_en);
        }

        for (w = 0; w < 4; w++)
        {
            if (word_en & (1u << w))
                continue;
            if (p + 2 > phys_size)
                return -1;
            phys[p++] = logical[blk * 8 + w * 2];
            phys[p++] = logical[blk * 8 + w * 2 + 1];
        }
    }
    return (int)p;
}

/* ------------------------------------------------------------------ */
/*  Construction                                                       */
/* ------------------------------------------------------------------ */

void sim_init(rtw88_sim *s, unsigned int chip, const uint8_t mac[6], uint8_t rfe,
              uint8_t cut)
{
    uint8_t logical[SIM_EFUSE_LOG];
    unsigned int i;

    memset(s, 0, sizeof(*s));
    memset(logical, 0xff, sizeof(logical));
    s->chip = chip;

    /* Both efuse maps start alike: RTL ID, then the power-index tables of
     * four paths, then the board options from 0xb8 on. */
    logical[0x00] = 0x29;
    logical[0x01] = 0x81;
    for (i = 0; i < 4 * 42; i++)
        logical[0x10 + i] = 0x2d;       /* mid-range base power index */
    for (i = 0; i < 4; i++)
    {
        /* the diff bytes of each table: 0 = no difference */
        memset(logical + 0x10 + i * 42 + 12, 0x00, 4);
    }
    logical[0xb8] = 0x20;               /* channel plan: ETSI */
    logical[0xb9] = 0x20;               /* xtal_k */
    logical[0xba] = 0x1c;               /* thermal meter */
    logical[0xbc] = 0x00;               /* pa_type */
    logical[0xbd] = 0x00;
    logical[0xbf] = 0x00;
    logical[0xc1] = 0x00;               /* rf_board_option: no BT */
    logical[0xc3] = 0x00;               /* rf_bt_setting */
    logical[0xca] = rfe;                /* rfe_option */

    if (chip == RTW88_CHIP_8814A)
    {
        /* rtw8814a_efuse: no USB 3 mode switch (usb_mode bit 4), the
         * four-path antenna option, the RTL8814AU's USB section at 0xd0. */
        s->tx_desc_size = 40;
        s->rf_paths = 4;
        s->imem_base = 0x00000000;      /* where the 8821C has its ROM */
        logical[0x0e] = 0x00;           /* usb_mode */
        logical[0xc6] = 0x00;           /* tx_bb_swing_setting_2g */
        logical[0xc7] = 0x00;           /* tx_bb_swing_setting_5g */
        logical[0xc9] = 0xff;           /* trx_antenna_option: 4T4R */
        logical[0xd0] = 0xda;           /* VID 0x0bda, PID 0x8813 */
        logical[0xd1] = 0x0b;
        logical[0xd2] = 0x13;
        logical[0xd3] = 0x88;
        memcpy(logical + 0xd8, mac, 6);
        sim_efuse_encode(logical, sizeof(logical), s->efuse, 1024);
    }
    else
    {
        /* rtw8821c_efuse: the USB section with VID/PID and the MAC. */
        s->tx_desc_size = 48;
        s->rf_paths = 1;
        s->imem_base = OCPBASE_IMEM_88XX;
        logical[0x100] = 0xda;          /* VID 0x0bda, PID 0xc811 */
        logical[0x101] = 0x0b;
        logical[0x102] = 0x11;
        logical[0x103] = 0xc8;
        memcpy(logical + 0x107, mac, 6);
        sim_efuse_encode(logical, sizeof(logical), s->efuse, 512);
    }

    /* Power-off state: REG_CR reads 0xEA until the MAC is powered. */
    s->reg[REG_CR] = 0xea;
    /* REG_SYS_CFG1: MP chip, the given cut; the 8814A reports a 2T2R
     * (or wider) RF, the 8821C 1T1R. */
    wr32(s, REG_SYS_CFG1, ((uint32_t)(cut & 0xf) << BIT_SHIFT_CHIP_VER) |
                          (chip == RTW88_CHIP_8814A ? BIT_RF_TYPE_ID : 0));
    /* Power-ready (polled by the card-emulation flow). */
    s->reg[0x0006] |= BIT(1);
    /* LTE-coex indirect access is always ready. */
    wr32(s, LTECOEX_ACCESS_CTRL, LTECOEX_READY);
}

void sim_ap_init(rtw88_sim *s, unsigned int channel, const uint8_t bssid[6],
                 const char *ssid)
{
    memset(&s->ap, 0, sizeof(s->ap));
    s->ap.present = 1;
    s->ap.channel = channel;
    memcpy(s->ap.bssid, bssid, 6);
    snprintf(s->ap.ssid, sizeof(s->ap.ssid), "%s", ssid);
    s->ap.beacon_interval = 100;
    s->ap.next_beacon_us = s->now_us;
}

unsigned int sim_rf_channel(const rtw88_sim *s)
{
    return s->rf[0][0x18] & 0xff;
}

unsigned int sim_rf_path_channel(const rtw88_sim *s, unsigned int path)
{
    return path < 4 ? s->rf[path][0x18] & 0xff : 0;
}

/* ------------------------------------------------------------------ */
/*  Firmware                                                           */
/* ------------------------------------------------------------------ */

static uint8_t *sim_ocp(rtw88_sim *s, uint32_t addr, uint32_t len)
{
    if (addr >= OCPBASE_TXBUF_88XX && addr - OCPBASE_TXBUF_88XX + len <= SIM_TXBUF_SIZE)
        return s->txbuf + (addr - OCPBASE_TXBUF_88XX);
    if (addr >= OCPBASE_DMEM_88XX && addr - OCPBASE_DMEM_88XX + len <= sizeof(s->dmem))
    {
        if (addr - OCPBASE_DMEM_88XX + len > s->dmem_max)
            s->dmem_max = addr - OCPBASE_DMEM_88XX + len;
        return s->dmem + (addr - OCPBASE_DMEM_88XX);
    }
    if (addr >= OCPBASE_EMEM_88XX && addr - OCPBASE_EMEM_88XX + len <= sizeof(s->emem))
    {
        if (addr - OCPBASE_EMEM_88XX + len > s->emem_max)
            s->emem_max = addr - OCPBASE_EMEM_88XX + len;
        return s->emem + (addr - OCPBASE_EMEM_88XX);
    }
    if (addr >= s->imem_base && addr - s->imem_base + len <= sizeof(s->imem))
    {
        if (addr - s->imem_base + len > s->imem_max)
            s->imem_max = addr - s->imem_base + len;
        return s->imem + (addr - s->imem_base);
    }
    return NULL;
}

/* The DDMA engine: copy, then drop the own bit. */
static void sim_ddma(rtw88_sim *s)
{
    uint32_t ctrl = rd32(s, REG_DDMA_CH0CTRL);
    uint32_t src = rd32(s, REG_DDMA_CH0SA);
    uint32_t dst = rd32(s, REG_DDMA_CH0DA);
    uint32_t len = ctrl & BIT_MASK_DDMACH0_DLEN;
    uint8_t *from, *to;

    if (!(ctrl & BIT_DDMACH0_OWN))
        return;

    from = sim_ocp(s, src, len);
    to = sim_ocp(s, dst & ~BIT(31), len);
    if (from && to)
        memmove(to, from, len);
    else
        SIM_LOG(s, "DDMA out of range: src 0x%08x dst 0x%08x len %u\n", src, dst, len);
    s->ddma_ops++;
    wr32(s, REG_DDMA_CH0CTRL, ctrl & ~(BIT_DDMACH0_OWN | BIT_DDMACH0_CHKSUM_STS));
}

/* At FW_DW_RDY the boot ROM would checksum and start the image; here the
 * memories are compared against the firmware file's sections. */
static void sim_check_firmware(rtw88_sim *s)
{
    const struct rtw_fw_hdr *hdr;
    uint32_t dmem_size, imem_size, emem_size;

    s->fw_ok = 1;
    if (!s->expect_fw)
        return;

    hdr = (const struct rtw_fw_hdr *)s->expect_fw;
    dmem_size = le32_to_cpu(hdr->dmem_size) + FW_HDR_CHKSUM_SIZE;
    imem_size = le32_to_cpu(hdr->imem_size) + FW_HDR_CHKSUM_SIZE;
    emem_size = (hdr->mem_usage & BIT(4)) ?
                le32_to_cpu(hdr->emem_size) + FW_HDR_CHKSUM_SIZE : 0;

    if (FW_HDR_SIZE + dmem_size + imem_size > s->expect_fw_len ||
        memcmp(s->dmem + ((le32_to_cpu(hdr->dmem_addr) & ~BIT(31)) - OCPBASE_DMEM_88XX),
               s->expect_fw + FW_HDR_SIZE, dmem_size) ||
        memcmp(s->imem + ((le32_to_cpu(hdr->imem_addr) & ~BIT(31)) - s->imem_base),
               s->expect_fw + FW_HDR_SIZE + dmem_size, imem_size) ||
        (emem_size &&
         memcmp(s->emem + ((le32_to_cpu(hdr->emem_addr) & ~BIT(31)) - OCPBASE_EMEM_88XX),
                s->expect_fw + FW_HDR_SIZE + dmem_size + imem_size, emem_size)))
    {
        s->fw_ok = 0;
        SIM_LOG(s, "firmware image in DMEM/IMEM does not match the file\n");
    }
}

/* ------------------------------------------------------------------ */
/*  Register file                                                      */
/* ------------------------------------------------------------------ */

int sim_reg_read(rtw88_sim *s, uint32_t addr, void *buf, unsigned int len)
{
    uint8_t *out = buf;
    unsigned int i;

    if (len == 0 || len > 254 || addr + len > SIM_REG_SIZE)
        return -1;
    s->reg_reads++;
    if (s->mac_asleep && s->fw_running && addr == REG_CR && len == 2)
    {
        memset(out, 0xea, len);
        return 0;
    }

    if (addr == REG_H2C_PKT_WRITEADDR && len == 4 && s->queue_busy &&
        s->startup_info == 1)
    {
        ++s->busy_reads;
        --s->queue_busy;
        wr32(s, addr, (RSVD_PG_H2CQ_NUM * TX_PAGE_SIZE) - 32);
    }
    else if (addr == REG_H2C_PKT_WRITEADDR && len == 4)
        wr32(s, addr, 0);

    if (addr >= 0x8000 && addr < 0x9000 && len == 4)
    {
        uint32_t page = rd16(s, REG_PKTBUF_DBG_CTRL) & 0xfff;
        if (page >= 0x780 && page < 0x790)
        {
            uint32_t at = ((page - 0x780) << 12) + addr - 0x8000;
            ++s->fifo_reads;
            if (!(s->reg[REG_RCR + 2] & 8))
                return -1;
            if (s->hide_fifo)
            {
                --s->hide_fifo;
                memset(out, 0, len);
            }
            else
            {
                memcpy(out, s->txbuf + at, len);
                out[0] ^= s->fifo_header_xor;
            }
            return 0;
        }
    }

    /* Firmware running: report init-ready alongside download-ready. */
    if (s->fw_running && s->fw_ok)
        s->reg[REG_MCUFW_CTRL + 1] |= (uint8_t)(BIT_FW_INIT_RDY >> 8);

    /* The H2C mailboxes are always free: the firmware takes each command
     * as it lands. */
    s->reg[REG_HMETFR] = 0;
    /* The LTE-coex indirect port is always ready. */
    s->reg[LTECOEX_ACCESS_CTRL + 3] |= (uint8_t)(LTECOEX_READY >> 24);

    for (i = 0; i < len; i++)
        out[i] = s->reg[addr + i];
    return 0;
}

static void sim_rf_write(rtw88_sim *s, unsigned int path, uint32_t v)
{
    static const uint32_t window[4] = {0x2800, 0x2c00, 0x3800, 0x3c00};
    uint32_t a = (v >> 20) & 0xff;
    uint32_t d = v & 0xfffff;

    s->rf[path][a] = d;
    /* Direct-mapped read window: 0x2800 (A), 0x2c00 (B), and on the
     * 8814A 0x3800 (C), 0x3c00 (D); 4 bytes a register. */
    wr32(s, window[path] + a * 4, d);
}

/*
 * The 8814A's IQK engine (NCTL).  Writing 0x1b00 with bit 0 set fires one
 * calibration shot -- LO leakage, TX or RX IQ, on the path in bits 7:4 --
 * which the hardware runs and then drops bit 0.  0x1b08 bit 26 set would
 * mean the shot failed; the results come back as an identity matrix
 * (TX in 0x1b38, RX read through 0x1b3c).
 */
static void sim_iqk_shot(rtw88_sim *s)
{
    uint32_t cmd = rd32(s, 0x1b00);

    uint32_t paths = (cmd >> 4) & 0xf;

    /* A shot names one path; 0xf8000ef1/0xf8000ff1 (all paths) only set
     * the engine up for the band. */
    if ((cmd & 0xff000000) != 0xf8000000 || !(cmd & 1) || !paths ||
        (paths & (paths - 1)))
        return;
    s->iqk_shots++;
    wr32(s, 0x1b08, rd32(s, 0x1b08) & ~(1u << 26));
    wr32(s, 0x1b38, 0x20000000);
    wr32(s, 0x1b00, cmd & ~1u);
}

int sim_reg_write(rtw88_sim *s, uint32_t addr, const void *buf, unsigned int len)
{
    const uint8_t *in = buf;
    unsigned int i;
    uint32_t a;

    if (len == 0 || len > 254 || addr + len > SIM_REG_SIZE)
        return -1;
    s->reg_writes++;

    for (i = 0; i < len; i++)
    {
        a = addr + i;

        /* BCN_VALID_V1 (REG_FIFOPAGE_CTRL_2 bit 15) is write-one-to-clear;
         * the rest of the register is the reserved-page head. */
        if (a == REG_FIFOPAGE_CTRL_2 + 1)
        {
            uint8_t v = in[i];
            uint8_t keep = s->reg[a] & 0x80;
            if (v & 0x80)
                keep = 0;
            s->reg[a] = (uint8_t)((v & 0x7f) | keep);
            continue;
        }
        s->reg[a] = in[i];
    }

    /* Side effects, by the registers this write touched. */
    for (a = addr; a < addr + len; a++)
    {
        switch (a)
        {
        case REG_RCR + 2:
            if (s->startup_info == 2 && s->reg[a] == s->saved_clock &&
                rd16(s, REG_PKTBUF_DBG_CTRL) == s->saved_window)
                s->window_restored = 1;
            break;
        case REG_RF_CTRL:
            if (s->fw_running && (s->reg[a] & BIT_RF_EN))
                s->info_at_rf_enable = s->startup_info;
            break;
        case REG_USB_HRPWM:
            if (s->mac_asleep && (s->reg[a] & BIT(6)))
            {
                ++s->wake_requests;
                if (!s->ignore_wake)
                {
                    s->mac_asleep = 0;
                    s->reg[0xfe57] ^= BIT_RPWM_TOGGLE;
                }
            }
            break;
        case 0x0005:
            /* APFM_ONMAC / APFM_OFF: the power FSM finishes at once.  With
             * the MAC off, REG_CR reads 0xEA and the CPU is gone. */
            if (s->reg[0x0005] & BIT(1))
            {
                s->reg[REG_CR] = 0xea;
                s->fw_running = 0;
                s->startup_info = 0;
            }
            else if ((s->reg[0x0005] & BIT(0)) && s->reg[REG_CR] == 0xea)
                s->reg[REG_CR] = 0;
            s->reg[0x0005] &= (uint8_t)~(BIT(0) | BIT(1));
            break;
        case REG_EFUSE_CTRL + 3:
        {
            uint32_t ctl = rd32(s, REG_EFUSE_CTRL);
            if (!(ctl & BIT_EF_FLAG))
            {
                uint32_t ea = (ctl >> BIT_SHIFT_EF_ADDR) & BIT_MASK_EF_ADDR;
                uint8_t d = ea < SIM_EFUSE_PHYS ? s->efuse[ea] : 0xff;
                wr32(s, REG_EFUSE_CTRL, (ctl & ~0xffu) | d | BIT_EF_FLAG);
            }
            break;
        }
        case REG_AUTO_LLT_V1:
            s->reg[REG_AUTO_LLT_V1] &= (uint8_t)~BIT_AUTO_INIT_LLT_V1;
            break;
        case REG_DDMA_CH0CTRL + 3:
            sim_ddma(s);
            break;
        case 0x0c90 + 3:
            sim_rf_write(s, 0, rd32(s, 0x0c90));
            break;
        case 0x0e90 + 3:
            sim_rf_write(s, 1, rd32(s, 0x0e90));
            break;
        case 0x1890 + 3:
            if (s->chip == RTW88_CHIP_8814A)
                sim_rf_write(s, 2, rd32(s, 0x1890));
            break;
        case 0x1a90 + 3:
            if (s->chip == RTW88_CHIP_8814A)
                sim_rf_write(s, 3, rd32(s, 0x1a90));
            break;
        case 0x1b00 + 3:
            if (s->chip == RTW88_CHIP_8814A)
                sim_iqk_shot(s);
            break;
        case RTW_SEC_CMD_REG + 3:
        {
            uint32_t cmd = rd32(s, RTW_SEC_CMD_REG);
            if (cmd & RTW_SEC_CMD_WRITE_ENABLE)
            {
                uint32_t idx = cmd & 0xff;
                s->cam[(idx >> 3) & 31][idx & 7] = rd32(s, RTW_SEC_WRITE_REG);
            }
            wr32(s, RTW_SEC_CMD_REG, cmd & ~RTW_SEC_CMD_POLLING);
            break;
        }
        case REG_HMEBOX0:
        case REG_HMEBOX1:
        case REG_HMEBOX2:
        case REG_HMEBOX3:
            s->h2c_box_writes++;
            if (s->h2c_id_count < SIM_MAX_H2C)
                s->h2c_ids[s->h2c_id_count++] = s->reg[a];
            break;
        default:
            break;
        }
    }

    if (addr <= REG_MCUFW_CTRL + 1 && addr + len > REG_MCUFW_CTRL)
        SIM_LOG(s, "MCUFW_CTRL <- %04x\n", rd16(s, REG_MCUFW_CTRL));
    if (addr <= REG_SYS_FUNC_EN + 1 && addr + len > REG_SYS_FUNC_EN + 1)
        SIM_LOG(s, "SYS_FUNC_EN+1 <- %02x\n", s->reg[REG_SYS_FUNC_EN + 1]);

    /* The CPU runs the image once the download is declared done and the CPU
     * is enabled; disabling the CPU or reopening the download stops it. */
    {
        int cpu = !!(s->reg[REG_SYS_FUNC_EN + 1] & BIT_FEN_CPUEN);
        int dl = !!(s->reg[REG_MCUFW_CTRL] & BIT_MCUFWDL_EN);
        int rdy = !!(s->reg[REG_MCUFW_CTRL + 1] & (BIT_FW_DW_RDY >> 8));

        if (!cpu || dl)
            s->fw_running = 0;
        else if (rdy && !s->fw_running)
        {
            sim_check_firmware(s);
            s->fw_running = 1;

            /* rtw_chip_efuse_enable() asked for the hardware feature
             * report before the download: 80 MHz, one stream, one
             * antenna, VHT, USB.  The 8814A's firmware has no such
             * report (hw_feature_report = false). */
            if (s->fw_ok && s->chip == RTW88_CHIP_8821C &&
                s->reg[REG_C2HEVT] == C2H_HW_FEATURE_DUMP)
            {
                uint32_t cap1 = 2u | (EFUSE_HW_CAP_SUPP_BW80 << 16) |
                                (1u << 19) | (1u << 21) |
                                ((uint32_t)EFUSE_HW_CAP_PTCL_VHT << 26);
                memset(s->reg + REG_C2HEVT + 2, 0, 13);
                wr32(s, REG_C2HEVT + 2 + 4, cap1);
                s->reg[REG_C2HEVT] = C2H_HW_FEATURE_REPORT;
            }
            SIM_LOG(s, "firmware started (%s)\n", s->fw_ok ? "image OK" : "image BAD");
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/*  The air                                                            */
/* ------------------------------------------------------------------ */

static void sim_rx_queue(rtw88_sim *s, const uint8_t *frame, unsigned int len,
                         int rssi_dbm)
{
    unsigned int need = 24 + 32 + len + 4;
    uint32_t w0, w3;
    uint8_t *p;

    if (s->rxq_len + ((need + 7) & ~7u) > SIM_RXQ_SIZE)
    {
        s->rx_dropped++;
        return;
    }

    p = s->rxq + s->rxq_len;
    memset(p, 0, need);

    w0 = ((len + 4) & 0x3fff) |                 /* PKT_LEN, FCS included */
         (4u << 16) |                           /* DRV_INFO_SIZE: 4 x 8 */
         BIT(26);                               /* PHYST */
    w3 = s->ap.channel > 14 ? DESC_RATE6M : DESC_RATE1M;
    p[0] = (uint8_t)w0; p[1] = (uint8_t)(w0 >> 8);
    p[2] = (uint8_t)(w0 >> 16); p[3] = (uint8_t)(w0 >> 24);
    p[12] = (uint8_t)w3;

    if (s->chip == RTW88_CHIP_8814A)
    {
        /* The Jaguar PHY status (rtw88xxa.h).  CCK frames report the AGC's
         * LNA and VGA indices (w1 15:13 and 12:8): LNA 7 is -38 dBm less
         * 2 dB a VGA step.  OFDM frames report a gain per path (w0 6:0,
         * 14:8; w5 30:24; w6 6:0) of dBm + 110.  RF mode and subchannel
         * zero: 20 MHz. */
        uint8_t *ps = p + 24;
        uint8_t gain = (uint8_t)(rssi_dbm + 110);
        int vga = (-38 - rssi_dbm) / 2;

        if (vga < 0)
            vga = 0;
        ps[0] = gain;
        ps[1] = gain;
        ps[4 + 1] = (uint8_t)((7 << 5) | (vga & 0x1f));
        ps[20 + 3] = gain;
        ps[24 + 0] = gain;
    }
    else
    {
        /* PHY status, page 1 (OFDM), path A power: PWDB = dBm + 110. */
        p[24 + 0] = 1;
        p[24 + 1] = (uint8_t)(rssi_dbm + 110);
        p[24 + 4] = 1 << 0;                    /* L-RXSC 0 -> 20 MHz via RF mode */
    }

    memcpy(p + 24 + 32, frame, len);
    /* FCS left zero: the driver must strip it, not check it. */

    s->rxq_len += (need + 7) & ~7u;
    s->rx_packets++;
}

/*
 * The firmware's transmit report (C2H_CCX_TX_RPT) for a frame sent with
 * SPE_RPT: a C2H packet on the bulk-in pipe, the report sequence number
 * from the descriptor's SW_DEFINE in payload byte 6, the status in byte 0
 * (zero = acknowledged).
 */
static void sim_c2h_tx_report(rtw88_sim *s, uint8_t sn, int acked)
{
    unsigned int len = 2 + 10;
    uint8_t *p;

    if (s->rxq_len + ((24 + len + 7) & ~7u) > SIM_RXQ_SIZE)
    {
        s->rx_dropped++;
        return;
    }
    p = s->rxq + s->rxq_len;
    memset(p, 0, 24 + len);
    p[0] = (uint8_t)len;                    /* PKT_LEN, no PHY status */
    p[8 + 3] = 0x10;                        /* w2 bit 28: C2H */
    p[24 + 0] = C2H_CCX_TX_RPT;
    p[24 + 1] = 0;                          /* seq */
    p[24 + 2 + 0] = acked ? 0x00 : 0x40;    /* status: 0 = OK */
    p[24 + 2 + 6] = sn;
    s->rxq_len += (24 + len + 7) & ~7u;
    s->tx_reports++;
}

static unsigned int sim_put_ies(rtw88_sim *s, uint8_t *p)
{
    static const uint8_t rates_2g[] = {0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24};
    static const uint8_t rates_5g[] = {0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c};
    unsigned int n = 0, sl = (unsigned int)strlen(s->ap.ssid);

    p[n++] = 0;
    p[n++] = (uint8_t)sl;
    memcpy(p + n, s->ap.ssid, sl);
    n += sl;
    p[n++] = 1;
    p[n++] = 8;
    memcpy(p + n, s->ap.channel > 14 ? rates_5g : rates_2g, 8);
    n += 8;
    if (s->ap.channel <= 14)
    {
        p[n++] = 3;
        p[n++] = 1;
        p[n++] = (uint8_t)s->ap.channel;
    }
    return n;
}

static unsigned int sim_mgmt_header(rtw88_sim *s, uint8_t *f, uint8_t subtype,
                                    const uint8_t *da)
{
    f[0] = subtype;
    f[1] = 0;
    f[2] = f[3] = 0;
    memcpy(f + 4, da, 6);
    memcpy(f + 10, s->ap.bssid, 6);
    memcpy(f + 16, s->ap.bssid, 6);
    f[22] = (uint8_t)(s->ap.seq << 4);
    f[23] = (uint8_t)(s->ap.seq >> 4);
    s->ap.seq = (s->ap.seq + 1) & 0xfff;
    return 24;
}

static void sim_ap_beacon(rtw88_sim *s, uint8_t subtype, const uint8_t *da)
{
    uint8_t f[256];
    unsigned int n = sim_mgmt_header(s, f, subtype, da);

    memset(f + n, 0, 8);                        /* timestamp */
    n += 8;
    f[n++] = (uint8_t)s->ap.beacon_interval;
    f[n++] = (uint8_t)(s->ap.beacon_interval >> 8);
    f[n++] = 0x01;                              /* ESS */
    f[n++] = 0x00;
    n += sim_put_ies(s, f + n);
    sim_rx_queue(s, f, n, -42);
}

static int sim_on_ap_channel(const rtw88_sim *s)
{
    return s->ap.present && sim_rf_channel(s) == s->ap.channel;
}

void sim_advance(rtw88_sim *s, uint64_t us)
{
    static const uint8_t bcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

    s->now_us += us;
    if (!s->ap.present)
        return;
    while (s->ap.next_beacon_us <= s->now_us)
    {
        if (sim_on_ap_channel(s) && s->fw_running)
        {
            sim_ap_beacon(s, 0x80, bcast);
            s->ap.beacons_sent++;
        }
        s->ap.next_beacon_us += (uint64_t)s->ap.beacon_interval * 1024;
    }
}

/* A management frame left the station: let the AP answer it. */
static void sim_ap_hear(rtw88_sim *s, const uint8_t *f, unsigned int len)
{
    uint8_t r[128];
    unsigned int n;
    uint8_t subtype = f[0] & 0xfc;

    if (len < 24 || !sim_on_ap_channel(s))
        return;

    if (subtype == 0x40)            /* probe request */
    {
        sim_ap_beacon(s, 0x50, f + 10);
        s->ap.probe_responses++;
        return;
    }

    if (memcmp(f + 4, s->ap.bssid, 6))
        return;

    if (subtype == 0xb0 && len >= 30)       /* authentication */
    {
        n = sim_mgmt_header(s, r, 0xb0, f + 10);
        r[n++] = f[24];                     /* algorithm (open = 0) */
        r[n++] = f[25];
        r[n++] = 2;                         /* transaction 2 */
        r[n++] = 0;
        r[n++] = (f[24] | f[25]) ? 13 : 0;  /* status: unsupported alg */
        r[n++] = 0;
        sim_rx_queue(s, r, n, -42);
        s->ap.auth_responses++;
    }
    else if (subtype == 0x00 && len >= 28)  /* association request */
    {
        n = sim_mgmt_header(s, r, 0x10, f + 10);
        r[n++] = 0x01;                      /* capability */
        r[n++] = 0x00;
        r[n++] = 0;                         /* status success */
        r[n++] = 0;
        r[n++] = 0x01;                      /* AID 1 */
        r[n++] = 0xc0;
        n += sim_put_ies(s, r + n) - 0;
        sim_rx_queue(s, r, n, -42);
        s->ap.assoc_responses++;
        s->ap.associated = 1;
        memcpy(s->ap.sta, f + 10, 6);
    }
}

/* ------------------------------------------------------------------ */
/*  The AP's network: DHCP, ARP and ICMP echo at 192.168.88.1          */
/* ------------------------------------------------------------------ */

static const uint8_t SimApIp[4] = {192, 168, 88, 1};
static const uint8_t SimStaIp[4] = {192, 168, 88, 100};

static uint16_t sim_ip_checksum(const uint8_t *p, unsigned int n)
{
    uint32_t sum = 0;
    unsigned int i;

    for (i = 0; i + 1 < n; i += 2)
        sum += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (n & 1)
        sum += (uint32_t)p[n - 1] << 8;
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

/* A data frame from the AP to the station carrying one Ethernet payload;
 * Qos selects the QoS data subtype (with a QoS control field), as a WMM
 * AP sends it. */
static void sim_ap_send_data(rtw88_sim *s, const uint8_t *da, uint16_t ethertype,
                             const uint8_t *payload, unsigned int plen, int qos)
{
    uint8_t f[1600];
    unsigned int n;

    if (plen > sizeof(f) - 40)
        return;
    f[0] = qos ? 0x88 : 0x08;
    f[1] = 0x02;                                    /* FromDS */
    f[2] = f[3] = 0;
    memcpy(f + 4, da, 6);
    memcpy(f + 10, s->ap.bssid, 6);
    memcpy(f + 16, s->ap.bssid, 6);                 /* SA: the AP's own stack */
    f[22] = (uint8_t)(s->ap.seq << 4);
    f[23] = (uint8_t)(s->ap.seq >> 4);
    s->ap.seq = (s->ap.seq + 1) & 0xfff;
    n = 24;
    if (qos)
    {
        f[n++] = 0;
        f[n++] = 0;
    }
    memcpy(f + n, "\xaa\xaa\x03\x00\x00\x00", 6);
    f[n + 6] = (uint8_t)(ethertype >> 8);
    f[n + 7] = (uint8_t)ethertype;
    n += 8;
    memcpy(f + n, payload, plen);
    sim_rx_queue(s, f, n + plen, -42);
}

static unsigned int sim_ipv4(uint8_t *ip, const uint8_t *src, const uint8_t *dst,
                             uint8_t proto, unsigned int payload_len)
{
    unsigned int total = 20 + payload_len;

    memset(ip, 0, 20);
    ip[0] = 0x45;
    ip[2] = (uint8_t)(total >> 8);
    ip[3] = (uint8_t)total;
    ip[8] = 64;
    ip[9] = proto;
    memcpy(ip + 12, src, 4);
    memcpy(ip + 16, dst, 4);
    {
        uint16_t c = sim_ip_checksum(ip, 20);
        ip[10] = (uint8_t)(c >> 8);
        ip[11] = (uint8_t)c;
    }
    return total;
}

static void sim_ap_dhcp(rtw88_sim *s, const uint8_t *sta, const uint8_t *bootp,
                        unsigned int blen)
{
    static const uint8_t Bcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    static const uint8_t BcastIp[4] = {255, 255, 255, 255};
    uint8_t pkt[20 + 8 + 300];
    uint8_t *udp = pkt + 20, *b = pkt + 28, *o;
    unsigned int i, mtype = 0, ulen;

    if (blen < 240 || bootp[0] != 1 || memcmp(bootp + 236, "\x63\x82\x53\x63", 4))
        return;
    for (i = 240; i + 2 < blen && bootp[i] != 0xff; i += (bootp[i] ? 2 + bootp[i + 1] : 1))
        if (bootp[i] == 53 && bootp[i + 1] == 1)
            mtype = bootp[i + 2];
    if (mtype != 1 && mtype != 3)
        return;

    memset(b, 0, 300);
    b[0] = 2;                                       /* BOOTREPLY */
    b[1] = 1;
    b[2] = 6;
    memcpy(b + 4, bootp + 4, 4);                    /* xid */
    memcpy(b + 10, bootp + 10, 2);                  /* flags */
    memcpy(b + 16, SimStaIp, 4);                    /* yiaddr */
    memcpy(b + 20, SimApIp, 4);                     /* siaddr */
    memcpy(b + 28, bootp + 28, 16);                 /* chaddr */
    memcpy(b + 236, "\x63\x82\x53\x63", 4);
    o = b + 240;
    *o++ = 53; *o++ = 1; *o++ = (mtype == 1) ? 2 : 5;       /* OFFER / ACK */
    *o++ = 54; *o++ = 4; memcpy(o, SimApIp, 4); o += 4;      /* server id */
    *o++ = 51; *o++ = 4; *o++ = 0; *o++ = 0; *o++ = 0x0e; *o++ = 0x10; /* 3600 s */
    *o++ = 1; *o++ = 4; *o++ = 255; *o++ = 255; *o++ = 255; *o++ = 0;
    *o++ = 3; *o++ = 4; memcpy(o, SimApIp, 4); o += 4;      /* router */
    *o++ = 0xff;

    ulen = 8 + 300;
    udp[0] = 0; udp[1] = 67; udp[2] = 0; udp[3] = 68;
    udp[4] = (uint8_t)(ulen >> 8); udp[5] = (uint8_t)ulen;
    udp[6] = udp[7] = 0;                            /* no UDP checksum */
    sim_ipv4(pkt, SimApIp, BcastIp, 17, ulen);
    sim_ap_send_data(s, Bcast, 0x0800, pkt, 20 + ulen, 0);
    if (mtype == 1)
        s->ap.dhcp_offers++;
    else
        s->ap.dhcp_acks++;
    (void)sta;
}

/* A data frame left the station for the AP. */
static void sim_ap_hear_data(rtw88_sim *s, const uint8_t *f, unsigned int len)
{
    unsigned int hl = 24;
    const uint8_t *llc, *p;
    uint16_t et;
    unsigned int plen;

    if (!s->ap.associated || !sim_on_ap_channel(s) || len < 24 ||
        (f[1] & 0x03) != 0x01 || memcmp(f + 4, s->ap.bssid, 6) ||
        (f[1] & 0x40))                              /* protected: no keys here */
        return;
    if (f[0] & 0x80)
        hl += 2;                                    /* QoS control */
    if ((f[0] & 0x40) || len < hl + 8)
        return;                                     /* null data */
    llc = f + hl;
    if (memcmp(llc, "\xaa\xaa\x03\x00\x00\x00", 6))
        return;
    et = (uint16_t)(llc[6] << 8 | llc[7]);
    p = llc + 8;
    plen = len - hl - 8;
    s->ap.data_frames++;

    if (et == 0x0806 && plen >= 28 && p[7] == 1 && !memcmp(p + 24, SimApIp, 4))
    {
        uint8_t r[28];

        memcpy(r, p, 6);                            /* htype/ptype/sizes */
        r[6] = 0; r[7] = 2;                         /* reply */
        memcpy(r + 8, s->ap.bssid, 6);
        memcpy(r + 14, SimApIp, 4);
        memcpy(r + 18, p + 8, 10);                  /* sender -> target */
        sim_ap_send_data(s, f + 10, 0x0806, r, sizeof(r), 1);
        s->ap.arp_replies++;
    }
    else if (et == 0x0800 && plen >= 28 && (p[0] >> 4) == 4)
    {
        unsigned int ihl = (p[0] & 0xf) * 4;

        if (p[9] == 17 && plen >= ihl + 8 && p[ihl + 3] == 67)
            sim_ap_dhcp(s, f + 10, p + ihl + 8, plen - ihl - 8);
        else if (p[9] == 1 && plen >= ihl + 8 && p[ihl] == 8 &&
                 !memcmp(p + 16, SimApIp, 4) && plen <= 1500)
        {
            uint8_t r[1500];
            unsigned int il = plen - ihl;
            uint16_t c;

            memcpy(r + 20, p + ihl, il);
            r[20] = 0;                              /* echo reply */
            r[22] = r[23] = 0;
            c = sim_ip_checksum(r + 20, il);
            r[22] = (uint8_t)(c >> 8);
            r[23] = (uint8_t)c;
            sim_ipv4(r, SimApIp, p + 12, 1, il);
            sim_ap_send_data(s, f + 10, 0x0800, r, 20 + il, 1);
            s->ap.echo_replies++;
        }
    }
}

int sim_bulk_out(rtw88_sim *s, unsigned int pipe, const uint8_t *buf,
                 unsigned int len)
{
    const unsigned int d = s->tx_desc_size;
    uint32_t w[12];
    uint16_t x = 0;
    unsigned int i, size, offset, qsel;

    if (pipe < 4)
        s->bulk_out[pipe]++;
    if (len < d)
    {
        s->tx_bad_desc++;
        return -1;
    }

    memset(w, 0, sizeof(w));
    for (i = 0; i < d / 4; i++)
        w[i] = (uint32_t)buf[i * 4] | ((uint32_t)buf[i * 4 + 1] << 8) |
               ((uint32_t)buf[i * 4 + 2] << 16) | ((uint32_t)buf[i * 4 + 3] << 24);
    for (i = 0; i < 16; i++)
        x ^= (uint16_t)(buf[i * 2] | (buf[i * 2 + 1] << 8));

    size = w[0] & 0xffff;
    offset = (w[0] >> 16) & 0xff;
    qsel = (w[1] >> 8) & 0x1f;

    /* The DMA engine refuses a descriptor whose checksum is off or whose
     * lengths do not add up to the transfer. */
    /* H2C packets go out with a zero offset (rtw_usb_write_data_h2c()
     * leaves it unset); the payload still follows the descriptor. */
    if (qsel == TX_DESC_QSEL_H2C && offset == 0)
        offset = d;
    if (x != 0 || offset != d || offset + size > len)
    {
        s->tx_bad_desc++;
        SIM_LOG(s, "bad TX descriptor: xor %04x offset %u size %u len %u\n",
                x, offset, size, len);
        return -1;
    }

    switch (qsel)
    {
    case TX_DESC_QSEL_BEACON:
    {
        /* Reserved page: the whole packet, descriptor included, lands at
         * the BCNQ head page, and BCN_VALID goes up. */
        uint32_t page = rd16(s, REG_FIFOPAGE_CTRL_2) & 0xfff;
        uint32_t at = page * TX_PAGE_SIZE;

        if (at + len <= SIM_TXBUF_SIZE)
            memcpy(s->txbuf + at, buf, len);
        s->reg[REG_FIFOPAGE_CTRL_2 + 1] |= 0x80;
        s->rsvd_pages++;
        break;
    }
    case TX_DESC_QSEL_H2C:
        if (s->fail_h2c)
        {
            --s->fail_h2c;
            return -1;
        }
        if (size >= 4 && buf[d + 3] == 0)
        {
            if (buf[d + 2] == H2C_PKT_GENERAL_INFO)
            {
                uint32_t head = rd32(s, REG_H2C_HEAD) & 0x3ffff;
                if (head + size > SIM_TXBUF_SIZE)
                    return -1;
                memcpy(s->txbuf + head, buf + d, size);
                s->saved_window = rd16(s, REG_PKTBUF_DBG_CTRL);
                s->saved_clock = s->reg[REG_RCR + 2];
                s->startup_info = 1;
            }
            else if (buf[d + 2] == H2C_PKT_PHYDM_INFO && s->startup_info == 1)
                s->startup_info = 2;
        }
        s->h2c_pkts++;
        memcpy(s->h2c_last, buf + d, size < sizeof(s->h2c_last) ? size : sizeof(s->h2c_last));
        /* The IQK the firmware runs on request: it signals completion by
         * writing 0xabcde to RF 0x08 (rtw8821c_do_iqk() polls for it). */
        if (size >= 4 && (buf[d + 2] | (buf[d + 3] << 8)) == H2C_PKT_IQK && s->fw_running &&
            s->chip == RTW88_CHIP_8821C)
            sim_rf_write(s, 0, (0x08u << 20) | 0xabcde);
        break;
    default:
        s->tx_frames++;
        memcpy(s->last_tx_desc, w, sizeof(w));
        s->last_tx_len = size < sizeof(s->last_tx) ? size : sizeof(s->last_tx);
        memcpy(s->last_tx, buf + d, s->last_tx_len);
        if ((buf[d] & 0x0c) == 0)
        {
            s->tx_mgmt++;
            sim_ap_hear(s, buf + d, size);
        }
        else if ((buf[d] & 0x0c) == 0x08)
            sim_ap_hear_data(s, buf + d, size);
        /* SPE_RPT: report the frame's fate.  The AP acknowledges what is
         * addressed to it while the radio is on its channel. */
        if (w[2] & (1u << 19))
            sim_c2h_tx_report(s, (uint8_t)(w[6] & 0xff),
                              sim_on_ap_channel(s) &&
                              size >= 10 && !memcmp(buf + d + 4, s->ap.bssid, 6));
        break;
    }
    return 0;
}

unsigned int sim_bulk_in(rtw88_sim *s, uint8_t *buf, unsigned int maxlen)
{
    unsigned int n = 0;

    /* Whole packets only, in order, as many as fit. */
    while (n < s->rxq_len)
    {
        uint32_t w0 = (uint32_t)s->rxq[n] | ((uint32_t)s->rxq[n + 1] << 8) |
                      ((uint32_t)s->rxq[n + 2] << 16) | ((uint32_t)s->rxq[n + 3] << 24);
        unsigned int plen = 24 + ((w0 >> 16) & 0xf) * 8 + (w0 & 0x3fff);
        unsigned int step = (plen + 7) & ~7u;

        if (n + plen > maxlen)
            break;
        n += step;
        if (n > s->rxq_len)
            n = s->rxq_len;
    }
    if (n > maxlen)
        n = maxlen;

    memcpy(buf, s->rxq, n);
    memmove(s->rxq, s->rxq + n, s->rxq_len - n);
    s->rxq_len -= n;
    return n;
}
