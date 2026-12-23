// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
 * PURPOSE:     The mac80211 and USB-HCI side of rtw88, for one station
 *              interface: what rtw88's mac80211.c and usb.c do, minus
 *              mac80211.  Implements rtw88_hw.h for the RTL8821C and the
 *              RTL8814A.
 * COPYRIGHT:   Copyright(c) 2018-2019  Realtek Corporation (the sequences
 *              transcribed from mac80211.c, main.c and usb.c);
 *              Copyright 2026 ReactOS contributors
 *
 * Each Rtw88Hw* entry point takes rtwdev->mutex the way the mac80211 op it
 * replaces does, and runs the same rtw88 calls in the same order; where a
 * step is left out the comment says why.  Nothing here touches NDIS.
 */

#include "main.h"
#include "mac.h"
#include "reg.h"
#include "fw.h"
#include "phy.h"
#include "efuse.h"
#include "sec.h"
#include "tx.h"
#include "rx.h"
#include "coex.h"
#include "ps.h"
#include "debug.h"
#include "regd.h"
#include "sar.h"
#include "rtw8821c.h"
#include "rtw8814a.h"
#include "usb.h"
#include "rtw88_hw.h"

/* main.c's rate-adaptation masks */
#define RA_MASK_CCK_RATES       0x0000f
#define RA_MASK_OFDM_RATES      0x00ff0
#define RA_MASK_CCK_IN_BG       0x00005

/* USB bulk-out endpoints, from the interface descriptor (usb.h) */
#define TX_DESC_QSEL_MAX        20

struct rtw88_hw {
    struct rtw_dev *rtwdev;
    struct ieee80211_hw hw;
    struct ieee80211_vif *vif;
    struct ieee80211_sta *sta;
    struct ieee80211_channel chan;
    struct firmware firmware;
    RTW88_BUS bus;
    unsigned int usb_speed;
    int qsel_to_ep[TX_DESC_QSEL_MAX];
    unsigned int reg_errors;
    int failed_h2c_pipe;
    void *startup_tx[2];
    unsigned int startup_count;
    u64 last_watchdog_us;
    bool started;
    bool associated;
    RTW88_TX_REPORT_CALLBACK tx_report_cb;
    void *tx_report_ctx;
    spinlock_t tx_lock;
    u16 sw_seq;
};

static inline struct rtw88_hw *rtw_glue(struct rtw_dev *rtwdev)
{
    return (struct rtw88_hw *)rtwdev->hw->priv;
}

static inline struct rtw_vif *rtw_glue_vif(struct rtw88_hw *h)
{
    return (struct rtw_vif *)h->vif->drv_priv;
}

static inline struct rtw_sta_info *rtw_glue_si(struct rtw88_hw *h)
{
    return (struct rtw_sta_info *)h->sta->drv_priv;
}

/* ===================================================================== *
 *  rtw_hci_ops over the miniport's bus (usb.c upstream)
 * ===================================================================== */

/*
 * The "on" section (0x00-0xff, 0x1000-0x10ff) of the 8821C/8822B/8822C needs
 * a dummy write to 0x4e0 after every access there: rtw_usb_reg_sec().  The
 * 8814A has no such section (rtw_usb_read()/rtw_usb_write() skip it).
 */
static void rtw_glue_reg_sec(struct rtw_dev *rtwdev, u32 addr, __le32 *data)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);

    if (rtwdev->chip->id != RTW_CHIP_TYPE_8821C)
        return;
    if (addr <= 0xff || (addr >= 0x1000 && addr <= 0x10ff))
        if (h->bus.WriteReg(h->bus.Context, 0x4e0, data, 1))
            h->reg_errors++;
}

static u32 rtw_glue_read(struct rtw_dev *rtwdev, u32 addr, u16 len)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    __le32 data = 0;

    if (h->bus.ReadReg(h->bus.Context, addr, &data, len))
    {
        if (h->reg_errors++ < 4)
            rtw_err(rtwdev, "read register 0x%x failed\n", addr);
    }
    rtw_glue_reg_sec(rtwdev, addr, &data);
    return le32_to_cpu(data);
}

static void rtw_glue_write(struct rtw_dev *rtwdev, u32 addr, u32 val, int len)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    __le32 data = cpu_to_le32(val);

    if (h->bus.WriteReg(h->bus.Context, addr, &data, len))
    {
        if (h->reg_errors++ < 4)
            rtw_err(rtwdev, "write register 0x%x failed\n", addr);
    }
    rtw_glue_reg_sec(rtwdev, addr, &data);
}

static u8 rtw_glue_read8(struct rtw_dev *rtwdev, u32 addr)
{ return (u8)rtw_glue_read(rtwdev, addr, 1); }
static u16 rtw_glue_read16(struct rtw_dev *rtwdev, u32 addr)
{ return (u16)rtw_glue_read(rtwdev, addr, 2); }
static u32 rtw_glue_read32(struct rtw_dev *rtwdev, u32 addr)
{ return rtw_glue_read(rtwdev, addr, 4); }
static void rtw_glue_write8(struct rtw_dev *rtwdev, u32 addr, u8 val)
{ rtw_glue_write(rtwdev, addr, val, 1); }
static void rtw_glue_write16(struct rtw_dev *rtwdev, u32 addr, u16 val)
{ rtw_glue_write(rtwdev, addr, val, 2); }
static void rtw_glue_write32(struct rtw_dev *rtwdev, u32 addr, u32 val)
{ rtw_glue_write(rtwdev, addr, val, 4); }

/* rtw_usb_write_firmware_page(): the legacy (8051-firmware) download path,
 * through the vendor request in 196-byte blocks. */
static void rtw_glue_write_firmware_page(struct rtw_dev *rtwdev, u32 page,
                                         const u8 *data, u32 size)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    u32 addr = FW_START_ADDR_LEGACY;
    u32 n, block_size = 196;

    rtw_write32_mask(rtwdev, REG_MCUFW_CTRL, BIT_ROM_PGE, page);

    while (size > 0)
    {
        if (size >= block_size)
            n = block_size;
        else if (size >= 8)
            n = 8;
        else
            n = 1;

        if (h->bus.WriteReg(h->bus.Context, addr, data, n))
        {
            rtw_err(rtwdev, "write 0x%x len %d failed\n", addr, n);
            break;
        }

        addr += n;
        data += n;
        size -= n;
    }
}

static int dma_mapping_to_ep(enum rtw_dma_mapping dma_mapping)
{
    switch (dma_mapping)
    {
    case RTW_DMA_MAPPING_HIGH:
        return 0;
    case RTW_DMA_MAPPING_NORMAL:
        return 1;
    case RTW_DMA_MAPPING_LOW:
        return 2;
    case RTW_DMA_MAPPING_EXTRA:
        return 3;
    default:
        return -EINVAL;
    }
}

/* The qsel -> pipe table of rtw_usb_parse(). */
static void rtw_glue_map_queues(struct rtw88_hw *h, unsigned int pipes)
{
    const struct rtw_rqpn *rqpn = &h->rtwdev->chip->rqpn_table[pipes];
    int i;

    for (i = 0; i < TX_DESC_QSEL_MAX; i++)
        h->qsel_to_ep[i] = -EINVAL;

    h->qsel_to_ep[TX_DESC_QSEL_TID0] = dma_mapping_to_ep(rqpn->dma_map_be);
    h->qsel_to_ep[TX_DESC_QSEL_TID1] = dma_mapping_to_ep(rqpn->dma_map_bk);
    h->qsel_to_ep[TX_DESC_QSEL_TID2] = dma_mapping_to_ep(rqpn->dma_map_bk);
    h->qsel_to_ep[TX_DESC_QSEL_TID3] = dma_mapping_to_ep(rqpn->dma_map_be);
    h->qsel_to_ep[TX_DESC_QSEL_TID4] = dma_mapping_to_ep(rqpn->dma_map_vi);
    h->qsel_to_ep[TX_DESC_QSEL_TID5] = dma_mapping_to_ep(rqpn->dma_map_vi);
    h->qsel_to_ep[TX_DESC_QSEL_TID6] = dma_mapping_to_ep(rqpn->dma_map_vo);
    h->qsel_to_ep[TX_DESC_QSEL_TID7] = dma_mapping_to_ep(rqpn->dma_map_vo);
    h->qsel_to_ep[TX_DESC_QSEL_BEACON] = dma_mapping_to_ep(rqpn->dma_map_hi);
    h->qsel_to_ep[TX_DESC_QSEL_HIGH] = dma_mapping_to_ep(rqpn->dma_map_hi);
    h->qsel_to_ep[TX_DESC_QSEL_MGMT] = dma_mapping_to_ep(rqpn->dma_map_mg);
    h->qsel_to_ep[TX_DESC_QSEL_H2C] = dma_mapping_to_ep(rqpn->dma_map_hi);

    /* rqpn_table_8821c[1] names the EXTRA queue (pipe 3) for management
     * frames, a pipe a one-endpoint interface does not have; upstream would
     * submit to endpoint 0 there.  Keep every queue on a pipe that exists. */
    for (i = 0; i < TX_DESC_QSEL_MAX; i++)
        if (h->qsel_to_ep[i] >= (int)pipes)
            h->qsel_to_ep[i] = (int)pipes - 1;
}

/* The 8821CU queue is a byte ring. Leave one slot unoccupied so
 * equal pointers continue to mean empty. Both endpoints may wrap. */
static int rtw_glue_startup_space(struct rtw_dev *rtwdev)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    unsigned int errors = h->reg_errors;
    const u32 capacity = RSVD_PG_H2CQ_NUM << TX_PAGE_SIZE_SHIFT;
    u32 wp, rp, space;
    unsigned int i;

    for (i = 0; i < 100; ++i)
    {
        wp = rtw_read32(rtwdev, REG_H2C_PKT_WRITEADDR);
        rp = rtw_read32(rtwdev, REG_H2C_PKT_READADDR);
        if (h->reg_errors != errors || wp == 0xeaeaeaea || rp == 0xeaeaeaea)
            break;

        wp &= 0x3ffff;
        rp &= 0x3ffff;
        if ((wp >= rp ? wp - rp : rp - wp) > capacity)
            break;
        space = wp >= rp ? capacity - (wp - rp) : rp - wp;
        if (space > H2C_PKT_SIZE)
            return 0;
    }
    rtw_err(rtwdev, "8821CU H2C queue unavailable WP=%08x RP=%08x\n", wp, rp);
    return -EIO;
}

/* The USB completion alone cannot show whether the command reached
 * TX RAM. Read the first word of the reserved H2C queue via the 8821C
 * packet buffer window. Bit 7 is the optional acknowledgement flag.
 * This runs under the startup mutex before PHY programming or traffic. */
static int rtw_glue_verify_startup_fifo(struct rtw_dev *rtwdev)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    unsigned int errors = h->reg_errors;
    u32 offset = rtwdev->fifo.rsvd_h2cq_addr << TX_PAGE_SIZE_SHIFT;
    u32 addr = FIFO_DUMP_ADDR + (offset & (FIFO_PAGE_SIZE - 1));
    u16 page = 0x780 + (offset >> FIFO_PAGE_SIZE_SHIFT);
    u16 saved;
    u8 clock;
    u32 word = 0;
    unsigned int i;

    if (offset + sizeof(word) > rtwdev->chip->txff_size)
        return -EINVAL;
    saved = rtw_read16(rtwdev, REG_PKTBUF_DBG_CTRL);
    clock = rtw_read8(rtwdev, REG_RCR + 2);
    if (errors != h->reg_errors || saved == 0xeaea)
        return -EIO;

    rtw_write8(rtwdev, REG_RCR + 2, clock | (BIT_DISGCLK >> 16));
    rtw_write16(rtwdev, REG_PKTBUF_DBG_CTRL, (saved & 0xf000) | page);
    for (i = 0; i < 100 && errors == h->reg_errors; ++i)
    {
        word = rtw_read32(rtwdev, addr);
        if ((word & 0xff7f) == ((H2C_PKT_CMD_ID << 8) | H2C_PKT_CATEGORY))
            break;
        udelay(5);
    }
    rtw_write16(rtwdev, REG_PKTBUF_DBG_CTRL, saved);
    rtw_write8(rtwdev, REG_RCR + 2, clock);
    if (errors != h->reg_errors || i == 100)
    {
        rtw_err(rtwdev, "8821CU H2C FIFO missing at %04x, header=%08x\n", offset, word);
        return -EIO;
    }
    rtw_info(rtwdev, "8821CU H2C FIFO verified at %04x after %u reads\n", offset, i + 1);
    return 0;
}

/* rtw_usb_write_data(): descriptor + payload, one bulk-out transfer. */
static int rtw_glue_write_data(struct rtw_dev *rtwdev,
                               struct rtw_tx_pkt_info *pkt_info, u8 *buf)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    const struct rtw_chip_info *chip = rtwdev->chip;
    u32 size = pkt_info->tx_pkt_size;
    struct sk_buff *skb;
    int ep = (pkt_info->qsel < TX_DESC_QSEL_MAX) ? h->qsel_to_ep[pkt_info->qsel]
                                                 : -EINVAL;
    int ret;

    if (ep < 0)
        return ep;

    skb = dev_alloc_skb(chip->tx_pkt_desc_sz + size);
    if (unlikely(!skb))
        return -ENOMEM;

    skb_reserve(skb, chip->tx_pkt_desc_sz);
    skb_put_data(skb, buf, size);
    skb_push(skb, chip->tx_pkt_desc_sz);
    memset(skb->data, 0, chip->tx_pkt_desc_sz);
    rtw_tx_fill_tx_desc(rtwdev, pkt_info, skb);
    rtw_tx_fill_txdesc_checksum(rtwdev, pkt_info, skb->data);

    if (rtwdev->hci.queue_startup_h2c && pkt_info->qsel == TX_DESC_QSEL_H2C &&
        h->bus.BeginStartupTx && h->bus.FinishStartupTx)
    {
        void *token = NULL;
        unsigned int attempt;

        if (h->startup_count < ARRAY_SIZE(h->startup_tx) &&
            !rtw_glue_startup_space(rtwdev))
        {
            /* Only retry a rejected submission. Once USB owns the request
             * it must be drained even if FIFO verification fails. */
            for (attempt = 0; attempt < 100; ++attempt)
            {
                token = h->bus.BeginStartupTx(h->bus.Context, ep, skb->data, skb->len);
                if (token)
                    break;
                udelay(5);
            }
        }
        ret = -EIO;
        if (token)
        {
            h->startup_tx[h->startup_count++] = token;
            ret = h->startup_count == ARRAY_SIZE(h->startup_tx) ?
                  rtw_glue_verify_startup_fifo(rtwdev) : 0;
        }
    }
    else
        ret = h->bus.BulkOutSync(h->bus.Context, ep, skb->data, skb->len) ? -EIO : 0;
    if (ret)
    {
        if (pkt_info->qsel == TX_DESC_QSEL_H2C && !h->started)
            h->failed_h2c_pipe = ep;
        rtw_err(rtwdev, "failed to do USB write, qsel %u\n", pkt_info->qsel);
    }

    kfree_skb(skb);
    return ret;
}

static int rtw_glue_finish_startup_h2c(struct rtw_dev *rtwdev)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    unsigned int i;
    int ret = 0;

    /* Drain both even when the first failed. Reset can only follow drain. */
    for (i = 0; i < h->startup_count; ++i)
    {
        if (h->bus.FinishStartupTx(h->startup_tx[i]))
        {
            h->failed_h2c_pipe = h->qsel_to_ep[TX_DESC_QSEL_H2C];
            rtw_err(rtwdev, "startup H2C %u failed on pipe %d\n", i, h->failed_h2c_pipe);
            ret = -EIO;
        }
        h->startup_tx[i] = NULL;
    }
    h->startup_count = 0;
    return ret;
}

static int rtw_glue_write_data_rsvd_page(struct rtw_dev *rtwdev, u8 *buf, u32 size)
{
    const struct rtw_chip_info *chip = rtwdev->chip;
    struct rtw_tx_pkt_info pkt_info = {0};

    pkt_info.tx_pkt_size = size;
    pkt_info.qsel = TX_DESC_QSEL_BEACON;
    pkt_info.offset = chip->tx_pkt_desc_sz;
    pkt_info.ls = true;

    return rtw_glue_write_data(rtwdev, &pkt_info, buf);
}

static int rtw_glue_write_data_h2c(struct rtw_dev *rtwdev, u8 *buf, u32 size)
{
    struct rtw_tx_pkt_info pkt_info = {0};

    pkt_info.tx_pkt_size = size;
    pkt_info.qsel = TX_DESC_QSEL_H2C;

    return rtw_glue_write_data(rtwdev, &pkt_info, buf);
}

/* Data never goes through rtw_hci_tx_write(): the miniport builds the
 * descriptor with Rtw88HwFillTxDesc() and submits the transfer itself. */
static int rtw_glue_tx_write(struct rtw_dev *rtwdev,
                             struct rtw_tx_pkt_info *pkt_info,
                             struct sk_buff *skb)
{
    return -EOPNOTSUPP;
}

static void rtw_glue_tx_kick_off(struct rtw_dev *rtwdev)
{
}

static int rtw_glue_setup(struct rtw_dev *rtwdev)
{
    return 0;
}

static int rtw_glue_start(struct rtw_dev *rtwdev)
{
    return 0;
}

static void rtw_glue_stop(struct rtw_dev *rtwdev)
{
}

static void rtw_glue_deep_ps(struct rtw_dev *rtwdev, bool enter)
{
}

static void rtw_glue_link_ps(struct rtw_dev *rtwdev, bool enter)
{
}

/* rtw_usb_init_burst_pkt_len() */
static void rtw_glue_interface_cfg(struct rtw_dev *rtwdev)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    u8 rxdma, burst_size;

    rxdma = BIT_DMA_BURST_CNT | BIT_DMA_MODE;

    if (h->usb_speed == RTW88_USB_SPEED_SUPER)
        burst_size = BIT_DMA_BURST_SIZE_1024;
    else
        burst_size = BIT_DMA_BURST_SIZE_512;

    u8p_replace_bits(&rxdma, burst_size, BIT_DMA_BURST_SIZE);

    rtw_write8(rtwdev, REG_RXDMA_MODE, rxdma);
    rtw_write16_set(rtwdev, REG_TXDMA_OFFSET_CHK, BIT_DROP_DATA_EN);
}

/* rtw_usb_dynamic_rx_agg_v1(), the flavour of the 8821C and the 8814A. */
static void rtw_glue_dynamic_rx_agg(struct rtw_dev *rtwdev, bool enable)
{
    u8 size, timeout;
    u16 val16;

    rtw_write8_set(rtwdev, REG_TXDMA_PQ_MAP, BIT_RXDMA_AGG_EN);
    rtw_write8_clr(rtwdev, REG_RXDMA_AGG_PG_TH + 3, BIT(7));

    if (enable)
    {
        size = 0x5;
        timeout = 0x20;
    }
    else
    {
        size = 0x0;
        timeout = 0x1;
    }
    val16 = u16_encode_bits(size, BIT_RXDMA_AGG_PG_TH) |
            u16_encode_bits(timeout, BIT_DMA_AGG_TO_V1);

    rtw_write16(rtwdev, REG_RXDMA_AGG_PG_TH, val16);
}

static const struct rtw_hci_ops rtw_glue_hci_ops = {
    .tx_write = rtw_glue_tx_write,
    .tx_kick_off = rtw_glue_tx_kick_off,
    .setup = rtw_glue_setup,
    .start = rtw_glue_start,
    .stop = rtw_glue_stop,
    .deep_ps = rtw_glue_deep_ps,
    .link_ps = rtw_glue_link_ps,
    .interface_cfg = rtw_glue_interface_cfg,
    .dynamic_rx_agg = rtw_glue_dynamic_rx_agg,
    .write_firmware_page = rtw_glue_write_firmware_page,

    .write8 = rtw_glue_write8,
    .write16 = rtw_glue_write16,
    .write32 = rtw_glue_write32,
    .read8 = rtw_glue_read8,
    .read16 = rtw_glue_read16,
    .read32 = rtw_glue_read32,

    .write_data_rsvd_page = rtw_glue_write_data_rsvd_page,
    .write_data_h2c = rtw_glue_write_data_h2c,
    .finish_startup_h2c = rtw_glue_finish_startup_h2c,
};

/* ===================================================================== *
 *  The one vif and the one station, for upstream's iterators
 * ===================================================================== */

void rtw_iterate_vifs(struct rtw_dev *rtwdev,
                      void (*iterator)(void *data, struct ieee80211_vif *vif),
                      void *data)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);

    if (h->started)
        iterator(data, h->vif);
}

void rtw_iterate_vifs_atomic(struct rtw_dev *rtwdev,
                             void (*iterator)(void *data, u8 *mac,
                                              struct ieee80211_vif *vif),
                             void *data)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);

    if (h->started)
        iterator(data, h->vif->addr, h->vif);
}

void rtw_iterate_stas(struct rtw_dev *rtwdev,
                      void (*iterator)(void *data, struct ieee80211_sta *sta),
                      void *data)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);

    if (h->associated)
        iterator(data, h->sta);
}

/* rx.c's rtw_rx_addr_match(): attribute a frame to our vif when it came
 * from the BSS we are in, so the PHY statistics feed the dynamic
 * mechanisms (DIG, CFO tracking) with our AP's signal only. */
void rtw_rx_addr_match(struct rtw_dev *rtwdev, struct rtw_rx_pkt_stat *pkt_stat,
                       struct ieee80211_hdr *hdr)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    struct rtw_vif *rtwvif;

    if (!h->started || pkt_stat->crc_err || pkt_stat->icv_err)
        return;

    rtwvif = rtw_glue_vif(h);
    if (rtwvif->net_type != RTW_NET_MGD_LINKED ||
        !ether_addr_equal(rtwvif->bssid, get_hdr_bssid(hdr)))
        return;

    pkt_stat->vif = h->vif;
    if (h->associated && ether_addr_equal(hdr->addr2, h->sta->addr))
    {
        struct rtw_sta_info *si = rtw_glue_si(h);

        pkt_stat->si = si;
        if (pkt_stat->phy_status)
        {
            ewma_rssi_add(&si->avg_rssi, pkt_stat->rssi);
            rtwdev->dm_info.cur_pkt_count.num_bcn_pkt +=
                ieee80211_is_beacon(hdr->frame_control);
        }
    }
}

/* fw.c: C2H_CCX_TX_RPT, the firmware's verdict on a frame sent with a
 * report requested (rtw_tx_report_handle()). */
void rtw_glue_tx_report(struct rtw_dev *rtwdev, u8 *payload, u8 len)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    u8 sn = GET_CCX_REPORT_SEQNUM_V0(payload);
    u8 st = GET_CCX_REPORT_STATUS_V0(payload);

    if (h->tx_report_cb)
        h->tx_report_cb(h->tx_report_ctx, sn, st == 0);
}

/* fw.c: C2H_RA_RPT.  Upstream feeds the rate the firmware settled on to
 * mac80211's rate statistics; there is nothing here to feed. */
void rtw_glue_ra_report(struct rtw_dev *rtwdev, u8 *payload, u8 len)
{
}

/* ===================================================================== *
 *  Lifetime
 * ===================================================================== */

RTW88_HW *Rtw88HwCreate(const RTW88_BUS *Bus, unsigned int Chip,
                        unsigned int BulkOutPipes, unsigned int UsbSpeed,
                        const void *Firmware, unsigned int FirmwareLength)
{
    const struct rtw_chip_info *chip;
    struct rtw88_hw *h;
    struct rtw_dev *rtwdev;
    struct rtw_usb *rtwusb;
    union
    {
        u32 word;
        struct rtw_phy_cond cond;
    } tile = { .word = 0x80000000 };

    /* rtw_parse_tbl_phy_cond() reads the PHY tables through main.h's
     * bitfields, whose order depends on __LITTLE_ENDIAN (rtw_compat.h).
     * Laid out the other way, every condition word of a table becomes a
     * register write: zeros to 0x0000, which switches the chip off. */
    if (!tile.cond.pos || tile.cond.neg)
    {
        RtwDbgPrint("rtw88: struct rtw_phy_cond has the wrong bit order\n");
        return NULL;
    }

    switch (Chip)
    {
    case RTW88_CHIP_8821C:
        chip = &rtw8821c_hw_spec;
        break;
    case RTW88_CHIP_8814A:
        chip = &rtw8814a_hw_spec;
        break;
    default:
        RtwDbgPrint("rtw88: unknown chip %u\n", Chip);
        return NULL;
    }

    if (BulkOutPipes < 1 || BulkOutPipes > 4)
    {
        RtwDbgPrint("rtw88: invalid number of bulk-out pipes %u\n", BulkOutPipes);
        return NULL;
    }

    h = kzalloc(sizeof(*h), GFP_KERNEL);
    if (!h)
        return NULL;

    /* rtw_usb_probe(): struct rtw_usb follows struct rtw_dev. */
    rtwdev = kzalloc(sizeof(*rtwdev) + sizeof(struct rtw_usb), GFP_KERNEL);
    h->vif = kzalloc(sizeof(*h->vif) + sizeof(struct rtw_vif), GFP_KERNEL);
    h->sta = kzalloc(sizeof(*h->sta) + sizeof(struct rtw_sta_info), GFP_KERNEL);
    if (!rtwdev || !h->vif || !h->sta)
    {
        kfree(rtwdev);
        kfree(h->vif);
        kfree(h->sta);
        kfree(h);
        return NULL;
    }

    h->rtwdev = rtwdev;
    h->bus = *Bus;
    h->usb_speed = UsbSpeed;
    h->firmware.data = Firmware;
    h->firmware.size = FirmwareLength;
    spin_lock_init(&h->tx_lock);

    h->hw.priv = h;
    h->hw.queues = IEEE80211_NUM_ACS;
    h->hw.vif = h->vif;
    h->hw.sta = h->sta;
    h->hw.conf.chandef.chan = &h->chan;
    h->chan.band = NL80211_BAND_2GHZ;
    h->chan.hw_value = 1;
    h->chan.center_freq = 2412;

    rtwdev->hw = &h->hw;
    rtwdev->chip = chip;
    rtwdev->hci.ops = &rtw_glue_hci_ops;
    rtwdev->hci.type = RTW_HCI_TYPE_USB;
    rtwdev->hci.bulkout_num = (u8)BulkOutPipes;

    rtwusb = rtw_get_usb_priv(rtwdev);
    rtwusb->rtwdev = rtwdev;
    rtwusb->udev = &rtwusb->dev;
    rtwusb->dev.speed = UsbSpeed == RTW88_USB_SPEED_SUPER ? USB_SPEED_SUPER
                                                          : USB_SPEED_HIGH;

    rtw_glue_map_queues(h, BulkOutPipes);

    /* Worldwide until the efuse has named a country (Rtw88HwProbe). */
    rtw_regd_init(rtwdev);

    if (rtw_core_init(rtwdev, &h->firmware))
    {
        Rtw88HwDestroy(h);
        return NULL;
    }

    return h;
}

void Rtw88HwDestroy(RTW88_HW *h)
{
    if (!h)
        return;
    if (h->rtwdev)
    {
        if (h->rtwdev->fw.rtwdev)
            rtw_core_deinit(h->rtwdev);
        kfree(h->rtwdev);
    }
    kfree(h->vif);
    kfree(h->sta);
    kfree(h);
}

void Rtw88HwSetTxReportCallback(RTW88_HW *h, RTW88_TX_REPORT_CALLBACK Callback,
                                void *Context)
{
    h->tx_report_ctx = Context;
    h->tx_report_cb = Callback;
}

unsigned int Rtw88HwRegisterErrors(RTW88_HW *h)
{
    return h->reg_errors;
}

unsigned int Rtw88HwTxDescSize(RTW88_HW *h)
{
    return h->rtwdev->chip->tx_pkt_desc_sz;
}

#define USB_REG_PAGE    0xf4
#define USB_PHY_PAGE0   0x9b
#define USB_PHY_PAGE1   0xbb

/* rtw_usb_phy_write() / rtw_usb_page_switch() / rtw_usb_phy_cfg() */
static void rtw_glue_usb_phy_write(struct rtw_dev *rtwdev, u8 addr, u16 data,
                                   unsigned int speed)
{
    if (speed == RTW88_USB_SPEED_SUPER)
    {
        rtw_write8(rtwdev, REG_USB3_PHY_DAT_L, data & 0xff);
        rtw_write8(rtwdev, REG_USB3_PHY_DAT_H, data >> 8);
        rtw_write8(rtwdev, REG_USB3_PHY_ADR, addr | BIT_USB3_PHY_ADR_WR);
    }
    else
    {
        rtw_write8(rtwdev, REG_USB2_PHY_DAT, data);
        rtw_write8(rtwdev, REG_USB2_PHY_ADR, addr);
        rtw_write8(rtwdev, REG_USB2_PHY_CMD, BIT_USB2_PHY_CMD_TRG);
    }
}

static void rtw_glue_usb_phy_cfg(struct rtw_dev *rtwdev, unsigned int speed)
{
    const struct rtw_intf_phy_para *para = NULL;
    u16 offset;

    if (!rtwdev->chip->intf_table)
        return;

    if (speed == RTW88_USB_SPEED_SUPER)
        para = rtwdev->chip->intf_table->usb3_para;
    else
        para = rtwdev->chip->intf_table->usb2_para;

    if (!para)
        return;

    for ( ; para->offset != 0xffff; para++)
    {
        if (!(para->cut_mask & BIT(rtwdev->hal.cut_version)))
            continue;

        offset = para->offset;

        if (para->ip_sel == RTW_IP_SEL_MAC)
        {
            rtw_write8(rtwdev, offset, para->value);
        }
        else
        {
            if (speed != RTW88_USB_SPEED_SUPER)
                rtw_glue_usb_phy_write(rtwdev, USB_REG_PAGE,
                                       offset > 0x100 ? USB_PHY_PAGE1
                                                      : USB_PHY_PAGE0,
                                       speed);
            offset &= 0xff;
            rtw_glue_usb_phy_write(rtwdev, offset, para->value, speed);
        }
    }
}

int Rtw88HwProbe(RTW88_HW *h, RTW88_HW_INFO *Info)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    struct rtw_efuse *efuse = &rtwdev->efuse;
    struct rtw_fw_state *fw = &rtwdev->fw;
    int ret;

    memset(Info, 0, sizeof(*Info));

    ret = rtw_chip_info_setup(rtwdev);

    Info->ChipVersion = rtwdev->hal.chip_version;
    Info->CutVersion = rtwdev->hal.cut_version;
    Info->RfPathNum = rtwdev->hal.rf_path_num;
    Info->RfeOption = efuse->rfe_option;
    Info->PackageType = rtwdev->hal.pkg_type;
    Info->CrystalCap = efuse->crystal_cap;
    Info->ChannelPlan = efuse->channel_plan;
    Info->Regd = efuse->regd;
    Info->BtCoex = efuse->btcoex;
    Info->HwCapNss = efuse->hw_cap.nss;
    Info->HwCapBw = efuse->hw_cap.bw;
    Info->HwCapPtcl = efuse->hw_cap.ptcl;
    memcpy(Info->MacAddress, efuse->addr, ETH_ALEN);
    Info->MacValid = is_valid_ether_addr(efuse->addr);
    Info->FwVersion = fw->version;
    Info->FwSubVersion = fw->sub_version;
    Info->FwSubIndex = fw->sub_index;
    Info->FwH2cVersion = fw->h2c_version;
    Info->FwFeature = fw->feature;
    Info->BulkOutPipes = rtwdev->hci.bulkout_num;

    if (ret)
        return ret;

    rtw_glue_usb_phy_cfg(rtwdev, RTW88_USB_SPEED_HIGH);
    rtw_glue_usb_phy_cfg(rtwdev, RTW88_USB_SPEED_SUPER);

    /* rtw_usb_switch_mode() is left out: on a USB 3 port an 8814AU whose
     * efuse allows it would disconnect and come back as a SuperSpeed
     * device.  This driver keeps the speed the adapter enumerated at (USB
     * 2: the 8814A then runs 2T2R, rtw8814a_read_rf_type()). */

    /* rtw_register_hw(): the regulatory hint comes from the efuse
     * channel plan; transmit power limits are looked up by it. */
    rtw_regd_init(rtwdev);

    return 0;
}

static const struct rtw_vif_port rtw_glue_port0 = {
    .mac_addr = {.addr = 0x0610},
    .bssid = {.addr = 0x0618},
    .net_type = {.addr = 0x0100, .mask = 0x30000},
    .aid = {.addr = 0x06a8, .mask = 0x7ff},
    .bcn_ctrl = {.addr = 0x0550, .mask = 0xff},
};

/* configure_filter() with the flags mac80211 asks a station for: no
 * control frames, all multicast, no FCS-failed frames. */
static void rtw_glue_configure_filter(struct rtw_dev *rtwdev, bool scanning)
{
    rtw_write16(rtwdev, REG_RXFLTMAP1, rtwdev->hal.rxfltmap1);

    rtwdev->hal.rcr |= BIT_AM;
    rtwdev->hal.rcr &= ~(BIT_ACRC32 | BIT_AAP);

    /* FIF_BCN_PRBRESP_PROMISC is what mac80211 sets while scanning. */
    if (scanning)
        rtwdev->hal.rcr &= ~(BIT_CBSSID_BCN | BIT_CBSSID_DATA);
    else
        rtwdev->hal.rcr |= BIT_CBSSID_BCN;

    rtw_write32(rtwdev, REG_RCR, rtwdev->hal.rcr);
}

int Rtw88HwStart(RTW88_HW *h, const unsigned char *MacAddress)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    struct rtw_vif *rtwvif = rtw_glue_vif(h);
    u8 port;
    int ret;

    mutex_lock(&rtwdev->mutex);

    h->failed_h2c_pipe = -1;
    /* rtw_ops_start() */
    ret = rtw_core_start(rtwdev);
    if (ret)
        goto out;

    /* rtw_ops_add_interface(), NL80211_IFTYPE_STATION */
    h->vif->type = NL80211_IFTYPE_STATION;
    memcpy(h->vif->addr, MacAddress, ETH_ALEN);
    memset(rtwvif, 0, sizeof(*rtwvif));
    INIT_LIST_HEAD(&rtwvif->rsvd_page_list);

    rtwvif->mac_id = rtw_acquire_macid(rtwdev);
    port = find_first_zero_bit(rtwdev->hw_port, RTW_PORT_NUM);
    set_bit(port, rtwdev->hw_port);
    rtwvif->port = port;
    rtwvif->conf = &rtw_glue_port0;

    ether_addr_copy(rtwvif->mac_addr, h->vif->addr);
    rtwvif->net_type = RTW_NET_NO_LINK;
    rtwvif->bcn_ctrl = BIT_EN_BCN_FUNCTION;
    rtw_vif_port_config(rtwdev, rtwvif,
                        PORT_SET_MAC_ADDR | PORT_SET_NET_TYPE | PORT_SET_BCN_CTRL);
    h->started = true;

    rtw_glue_configure_filter(rtwdev, false);

out:
    mutex_unlock(&rtwdev->mutex);

    if (!ret)
        Rtw88HwSetChannel(h, 1);

    return ret;
}

int Rtw88HwFailedStartupPipe(RTW88_HW *h)
{
    return h->failed_h2c_pipe;
}

void Rtw88HwStop(RTW88_HW *h)
{
    struct rtw_dev *rtwdev = h->rtwdev;

    if (!h->started)
        return;

    mutex_lock(&rtwdev->mutex);
    h->associated = false;
    h->started = false;
    clear_bit(rtw_glue_vif(h)->port, rtwdev->hw_port);
    rtw_release_macid(rtwdev, rtw_glue_vif(h)->mac_id);
    rtw_core_stop(rtwdev);
    mutex_unlock(&rtwdev->mutex);
}

/* ===================================================================== *
 *  Radio
 * ===================================================================== */

unsigned int Rtw88HwChannelToFrequency(unsigned int Channel)
{
    return ieee80211_channel_to_frequency(Channel, Channel > 14 ?
                                                   NL80211_BAND_5GHZ :
                                                   NL80211_BAND_2GHZ);
}

/* rtw_set_channel() for a 20 MHz channel definition. */
void Rtw88HwSetChannel(RTW88_HW *h, unsigned int Channel)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    const struct rtw_chip_info *chip = rtwdev->chip;
    struct rtw_hal *hal = &rtwdev->hal;
    u8 band = Channel > 14 ? RTW_BAND_5G : RTW_BAND_2G;

    mutex_lock(&rtwdev->mutex);

    h->chan.hw_value = Channel;
    h->chan.band = Channel > 14 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
    h->chan.center_freq = Rtw88HwChannelToFrequency(Channel);

    rtw_update_channel(rtwdev, Channel, Channel, band, RTW_CHANNEL_WIDTH_20);

    chip->ops->set_channel(rtwdev, Channel, RTW_CHANNEL_WIDTH_20,
                           hal->current_primary_channel_index);

    if (hal->current_band_type == RTW_BAND_5G)
        rtw_coex_switchband_notify(rtwdev, COEX_SWITCH_TO_5G);
    else if (test_bit(RTW_FLAG_SCANNING, rtwdev->flags))
        rtw_coex_switchband_notify(rtwdev, COEX_SWITCH_TO_24G);
    else
        rtw_coex_switchband_notify(rtwdev, COEX_SWITCH_TO_24G_NOFORSCAN);

    rtw_phy_set_tx_power_level(rtwdev, Channel);

    if (!test_bit(RTW_FLAG_SCANNING, rtwdev->flags))
        rtwdev->need_rfk = true;

    mutex_unlock(&rtwdev->mutex);
}

/* rtw_core_scan_start(hw_scan = false) */
void Rtw88HwScanStart(RTW88_HW *h)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    struct rtw_vif *rtwvif = rtw_glue_vif(h);

    if (!h->started)
        return;

    mutex_lock(&rtwdev->mutex);

    rtw_vif_port_config(rtwdev, rtwvif, PORT_SET_MAC_ADDR);

    rtw_coex_scan_notify(rtwdev, COEX_SCAN_START);
    rtw_core_fw_scan_notify(rtwdev, true);

    set_bit(RTW_FLAG_DIG_DISABLE, rtwdev->flags);
    set_bit(RTW_FLAG_SCANNING, rtwdev->flags);

    rtw_phy_dig_set_max_coverage(rtwdev);

    rtw_glue_configure_filter(rtwdev, true);

    mutex_unlock(&rtwdev->mutex);
}

/* rtw_core_scan_complete(hw_scan = false) */
void Rtw88HwScanComplete(RTW88_HW *h)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    struct rtw_vif *rtwvif = rtw_glue_vif(h);

    if (!h->started)
        return;

    mutex_lock(&rtwdev->mutex);

    rtw_phy_dig_reset(rtwdev);
    clear_bit(RTW_FLAG_SCANNING, rtwdev->flags);
    clear_bit(RTW_FLAG_DIG_DISABLE, rtwdev->flags);

    /* rtw_core_fw_scan_notify(false) would now wait for the firmware's
     * density report -- which arrives on the receive path, and that runs
     * on this very thread.  Send the notification and let the report land
     * whenever it does. */
    if (rtw_fw_feature_check(&rtwdev->fw, FW_FEATURE_NOTIFY_SCAN))
        rtw_fw_scan_notify(rtwdev, false);

    rtw_vif_port_config(rtwdev, rtwvif, PORT_SET_MAC_ADDR);
    rtw_coex_scan_notify(rtwdev, COEX_SCAN_FINISH);
    rtw_glue_configure_filter(rtwdev, false);

    mutex_unlock(&rtwdev->mutex);
}

/* ===================================================================== *
 *  Link
 * ===================================================================== */

void Rtw88HwSetBssid(RTW88_HW *h, const unsigned char *Bssid)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    struct rtw_vif *rtwvif = rtw_glue_vif(h);

    if (!h->started)
        return;

    mutex_lock(&rtwdev->mutex);
    if (Bssid)
        ether_addr_copy(rtwvif->bssid, Bssid);
    else
        eth_zero_addr(rtwvif->bssid);
    h->vif->bss_conf.bssid = rtwvif->bssid;
    rtw_vif_port_config(rtwdev, rtwvif, PORT_SET_BSSID);
    mutex_unlock(&rtwdev->mutex);
}

/* rtw_ops_mgd_prepare_tx() */
void Rtw88HwPrepareJoin(RTW88_HW *h)
{
    struct rtw_dev *rtwdev = h->rtwdev;

    mutex_lock(&rtwdev->mutex);
    rtw_coex_connect_notify(rtwdev, COEX_ASSOCIATE_START);
    rtw_chip_prepare_tx(rtwdev);
    mutex_unlock(&rtwdev->mutex);
}

/*
 * rtw_update_sta_info() for a legacy (non-HT) peer: this station
 * associates without HT/VHT elements, the way the ar9485 driver does, so
 * the AP sends plain non-QoS data that nwifi's translator understands.
 * The supported-rates bitmap is mac80211's supp_rates[] layout: bit n is
 * the n-th entry of the band's rate table (2.4 GHz: 1, 2, 5.5, 11, 6, 9,
 * 12, 18, 24, 36, 48, 54; 5 GHz: the eight OFDM rates).
 */
static u32 rtw_glue_supp_rates(const unsigned char *Rates, unsigned int Count,
                               bool band_5g)
{
    static const u8 table_2g[] = {2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108};
    const u8 *table = band_5g ? table_2g + 4 : table_2g;
    unsigned int n = band_5g ? 8 : 12;
    unsigned int i, j;
    u32 mask = 0;

    for (i = 0; i < Count; i++)
        for (j = 0; j < n; j++)
            if ((Rates[i] & 0x7f) == table[j])
                mask |= BIT(j);
    return mask;
}

static u8 rtw_glue_rate_id(u8 wireless_set)
{
    /* get_rate_id() for 20 MHz, one spatial stream, legacy sets. */
    switch (wireless_set)
    {
    case WIRELESS_CCK:
        return RTW_RATEID_B_20M;
    case WIRELESS_OFDM:
        return RTW_RATEID_G;
    default:
        return RTW_RATEID_BG;
    }
}

void Rtw88HwAssociated(RTW88_HW *h, unsigned short Aid,
                       const unsigned char *Rates, unsigned int RateCount)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    struct rtw_vif *rtwvif = rtw_glue_vif(h);
    struct rtw_sta_info *si = rtw_glue_si(h);
    struct rtw_dm_info *dm_info = &rtwdev->dm_info;
    bool band_5g = rtwdev->hal.current_band_type == RTW_BAND_5G;
    u32 supp = rtw_glue_supp_rates(Rates, RateCount, band_5g);
    u8 wireless_set;
    u64 ra_mask;

    if (!h->started)
        return;

    mutex_lock(&rtwdev->mutex);

    /* sta_add: the AP is the station, on the vif's own MAC ID. */
    memset(h->sta, 0, sizeof(*h->sta) + sizeof(*si));
    ether_addr_copy(h->sta->addr, rtwvif->bssid);
    h->sta->aid = Aid;
    si->mac_id = rtwvif->mac_id;
    si->rtwdev = rtwdev;
    si->sta = h->sta;
    si->vif = h->vif;
    si->init_ra_lv = 1;
    ewma_rssi_init(&si->avg_rssi);

    if (band_5g)
    {
        ra_mask = (u64)supp << 4;
        wireless_set = WIRELESS_OFDM;
        dm_info->rrsr_val_init = RRSR_INIT_5G;
    }
    else
    {
        ra_mask = supp;
        if (supp <= 0xf)
            wireless_set = WIRELESS_CCK;
        else
        {
            ra_mask &= RA_MASK_OFDM_RATES | RA_MASK_CCK_IN_BG;
            wireless_set = WIRELESS_CCK | WIRELESS_OFDM;
        }
        dm_info->rrsr_val_init = RRSR_INIT_2G;
    }
    if (!ra_mask)
        ra_mask = band_5g ? RA_MASK_OFDM_RATES : (RA_MASK_OFDM_RATES | RA_MASK_CCK_RATES);

    si->bw_mode = RTW_CHANNEL_WIDTH_20;
    si->rate_id = rtw_glue_rate_id(wireless_set);
    si->ra_mask = ra_mask;
    rtw_fw_send_ra_info(rtwdev, si, true);
    rtw_fw_media_status_report(rtwdev, si->mac_id, true);
    rtwdev->sta_cnt++;
    rtwdev->beacon_loss = false;
    h->associated = true;

    /* bss_info_changed(BSS_CHANGED_ASSOC), assoc = true.  No reserved
     * pages: they carry the templates the firmware needs for power save,
     * which this driver does not enter. */
    rtwvif->aid = Aid;
    rtwvif->net_type = RTW_NET_MGD_LINKED;
    rtw_coex_connect_notify(rtwdev, COEX_ASSOCIATE_FINISH);
    rtw_fw_default_port(rtwdev, rtwvif);
    rtw_coex_media_status_notify(rtwdev, true);
    rtw_vif_port_config(rtwdev, rtwvif, PORT_SET_NET_TYPE | PORT_SET_AID);

    /* Data from our BSS only, now that there is one. */
    rtwdev->hal.rcr |= BIT_CBSSID_DATA | BIT_CBSSID_BCN;
    rtw_write32(rtwdev, REG_RCR, rtwdev->hal.rcr);

    mutex_unlock(&rtwdev->mutex);
}

void Rtw88HwDisassociated(RTW88_HW *h)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    struct rtw_vif *rtwvif = rtw_glue_vif(h);

    if (!h->started)
        return;

    mutex_lock(&rtwdev->mutex);

    if (h->associated)
    {
        /* sta_remove */
        rtw_fw_media_status_report(rtwdev, rtw_glue_si(h)->mac_id, false);
        rtwdev->sta_cnt--;
        h->associated = false;
        rtw_coex_media_status_notify(rtwdev, false);
    }

    rtwvif->aid = 0;
    rtwvif->net_type = RTW_NET_NO_LINK;
    rtw_vif_port_config(rtwdev, rtwvif, PORT_SET_NET_TYPE | PORT_SET_AID);

    rtwdev->hal.rcr &= ~BIT_CBSSID_DATA;
    rtw_write32(rtwdev, REG_RCR, rtwdev->hal.rcr);

    mutex_unlock(&rtwdev->mutex);
}

/* ===================================================================== *
 *  Keys: rtw_ops_set_key()
 * ===================================================================== */

int Rtw88HwSetKey(RTW88_HW *h, int Pairwise, unsigned int KeyId,
                  unsigned int Cipher, const unsigned char *Key,
                  unsigned int KeyLength, const unsigned char *PeerAddress)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    struct rtw_sec_desc *sec = &rtwdev->sec;
    struct ieee80211_key_conf key;
    struct ieee80211_sta peer;
    u8 hw_key_type;
    int hw_key_idx;

    switch (Cipher)
    {
    case RTW88_CIPHER_WEP40:
        hw_key_type = RTW_CAM_WEP40;
        break;
    case RTW88_CIPHER_WEP104:
        hw_key_type = RTW_CAM_WEP104;
        break;
    case RTW88_CIPHER_TKIP:
        hw_key_type = RTW_CAM_TKIP;
        break;
    case RTW88_CIPHER_CCMP:
        hw_key_type = RTW_CAM_AES;
        break;
    default:
        return -1;
    }

    if (KeyLength > sizeof(key.key) || KeyId > 3)
        return -1;

    memset(&key, 0, sizeof(key));
    key.keyidx = (s8)KeyId;
    key.keylen = (u8)KeyLength;
    memcpy(key.key, Key, KeyLength);
    if (Pairwise)
        key.flags |= IEEE80211_KEY_FLAG_PAIRWISE;

    mutex_lock(&rtwdev->mutex);

    hw_key_idx = Pairwise ? rtw_sec_get_free_cam(sec) : (int)KeyId;
    if (hw_key_idx >= (int)sec->total_cam_num)
    {
        mutex_unlock(&rtwdev->mutex);
        return -1;
    }

    key.hw_key_idx = (u8)hw_key_idx;
    if (Pairwise && PeerAddress)
        memcpy(peer.addr, PeerAddress, ETH_ALEN);
    rtw_sec_write_cam(rtwdev, sec, (Pairwise && PeerAddress) ? &peer : NULL,
                      &key, hw_key_type, (u8)hw_key_idx);
    /* rtw_sec_write_cam() keeps the key pointer for PG backup only. */
    sec->cam_table[hw_key_idx].key = NULL;

    mutex_unlock(&rtwdev->mutex);
    return hw_key_idx;
}

void Rtw88HwClearKey(RTW88_HW *h, int CamIndex)
{
    struct rtw_dev *rtwdev = h->rtwdev;

    if (CamIndex < 0 || CamIndex >= RTW_MAX_SEC_CAM_NUM)
        return;

    mutex_lock(&rtwdev->mutex);
    rtw_sec_clear_cam(rtwdev, &rtwdev->sec, (u8)CamIndex);
    mutex_unlock(&rtwdev->mutex);
}

/* ===================================================================== *
 *  Data path
 * ===================================================================== */

int Rtw88HwFillTxDesc(RTW88_HW *h, unsigned char *Desc,
                      const unsigned char *Frame, unsigned int Length,
                      unsigned int Kind, unsigned int Security,
                      int Report, unsigned char *Sn)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    const struct rtw_chip_info *chip = rtwdev->chip;
    const struct ieee80211_hdr *hdr = (const struct ieee80211_hdr *)Frame;
    struct rtw_tx_pkt_info pkt_info = {0};
    struct sk_buff skb;
    bool bmc;
    int ep;

    if (Length < 24)
        return -1;

    bmc = is_multicast_ether_addr(hdr->addr1);

    pkt_info.mac_id = h->started ? rtw_glue_vif(h)->mac_id : 0;

    if (Kind == RTW88_TX_DATA && !bmc && h->associated)
    {
        /* rtw_tx_data_pkt_info_update(): the firmware's rate adaptation
         * picks the rate for this MAC ID; the descriptor only names a
         * starting point and the rate set. */
        struct rtw_sta_info *si = rtw_glue_si(h);

        pkt_info.qsel = TX_DESC_QSEL_TID0;
        pkt_info.mac_id = si->mac_id;
        pkt_info.rate_id = si->rate_id;
        pkt_info.rate = rtwdev->hal.current_band_type == RTW_BAND_2G ?
                        DESC_RATE54M : DESC_RATE54M;
        pkt_info.bw = RTW_CHANNEL_WIDTH_20;
    }
    else
    {
        /* rtw_tx_pkt_info_update_rate(ignore_rate): the lowest rate of the
         * band, fixed, no fallback -- management frames, broadcast data and
         * the frames whose delivery matters more than their speed. */
        if (rtwdev->hal.current_band_type == RTW_BAND_2G)
        {
            pkt_info.rate_id = RTW_RATEID_B_20M;
            pkt_info.rate = DESC_RATE1M;
        }
        else
        {
            pkt_info.rate_id = RTW_RATEID_G;
            pkt_info.rate = DESC_RATE6M;
        }
        pkt_info.use_rate = true;
        pkt_info.dis_rate_fallback = true;
        pkt_info.qsel = (Kind == RTW88_TX_MGMT) ? TX_DESC_QSEL_MGMT
                                                : TX_DESC_QSEL_TID0;
    }

    /* The sequence number is the caller's, already in the header: one
     * counter for every frame this station sends, like ar9485. */
    pkt_info.seq = (le16_to_cpu(hdr->seq_ctrl) & 0xfff0) >> 4;
    pkt_info.en_hwseq = false;

    if (Report)
    {
        /* rtw_tx_report_enable() */
        unsigned long flags;

        spin_lock_irqsave(&h->tx_lock, flags);
        pkt_info.sn = (u8)((++h->sw_seq << 2) & 0xfc);
        spin_unlock_irqrestore(&h->tx_lock, flags);
        pkt_info.report = true;
        if (Sn)
            *Sn = pkt_info.sn;
    }

    pkt_info.bmc = bmc;
    pkt_info.sec_type = (u8)Security;
    pkt_info.tx_pkt_size = Length;
    pkt_info.offset = chip->tx_pkt_desc_sz;
    pkt_info.ls = true;

    ep = h->qsel_to_ep[pkt_info.qsel];
    if (ep < 0)
        return -1;

    memset(Desc, 0, chip->tx_pkt_desc_sz);
    memset(&skb, 0, sizeof(skb));
    skb.data = Desc;
    skb.head = Desc;
    skb.len = chip->tx_pkt_desc_sz + Length;
    rtw_tx_fill_tx_desc(rtwdev, &pkt_info, &skb);
    rtw_tx_fill_txdesc_checksum(rtwdev, &pkt_info, Desc);

    return ep;
}

unsigned int Rtw88HwReceive(RTW88_HW *h, unsigned char *Buffer,
                            unsigned int Length,
                            RTW88_RX_FRAME_CALLBACK Callback, void *Context)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    u32 pkt_desc_sz = rtwdev->chip->rx_pkt_desc_sz;
    u32 max_skb_len = pkt_desc_sz + PHY_STATUS_SIZE * 8 +
                      IEEE80211_MAX_MPDU_LEN_VHT_11454;
    unsigned char *rx_desc = Buffer;
    unsigned char *end = Buffer + Length;
    unsigned int delivered = 0;

    /* rtw_usb_rx_handler(): walk the aggregate, 8-byte aligned packets. */
    while (rx_desc + pkt_desc_sz < end)
    {
        struct rtw_rx_pkt_stat pkt_stat;
        struct ieee80211_rx_status rx_status;
        u32 pkt_offset, skb_len;

        if (rtw_rx_query_rx_desc(rtwdev, rx_desc, &pkt_stat, &rx_status))
            break;

        pkt_offset = pkt_desc_sz + pkt_stat.drv_info_sz + pkt_stat.shift;
        skb_len = pkt_stat.pkt_len + pkt_offset;
        if (skb_len > max_skb_len || rx_desc + skb_len > end)
            break;

        if (pkt_stat.is_c2h)
        {
            struct sk_buff *skb = alloc_skb(skb_len, GFP_ATOMIC);

            if (skb)
            {
                skb_put_data(skb, rx_desc, skb_len);
                rtw_fw_c2h_cmd_rx_irqsafe(rtwdev, pkt_offset, skb);
            }
        }
        else
        {
            RTW88_RX_INFO info;

            info.Frequency = h->chan.center_freq;
            info.Rssi = (rx_status.flag & RX_FLAG_NO_SIGNAL_VAL) ?
                        -100 : rx_status.signal;
            info.Rate = pkt_stat.rate;
            info.Decrypted = pkt_stat.decrypted;
            info.IcvError = pkt_stat.icv_err;
            info.CrcError = pkt_stat.crc_err;

            rtwdev->stats.rx_cnt++;
            Callback(Context, rx_desc + pkt_offset, pkt_stat.pkt_len, &info);
            delivered++;
        }

        rx_desc += round_up(skb_len, 8);
    }

    return delivered;
}

/* rtw_c2h_work() and the parts of rtw_watch_dog_work() that apply. */
void Rtw88HwService(RTW88_HW *h)
{
    struct rtw_dev *rtwdev = h->rtwdev;
    struct sk_buff *skb, *tmp;
    u64 now = rtw_compat_now_us();

    skb_queue_walk_safe(&rtwdev->c2h_queue, skb, tmp)
    {
        skb_unlink(skb, &rtwdev->c2h_queue);
        rtw_fw_c2h_cmd_handle(rtwdev, skb);
        dev_kfree_skb_any(skb);
    }

    if (!h->started || now - h->last_watchdog_us < 2000000)
        return;
    h->last_watchdog_us = now;

    mutex_lock(&rtwdev->mutex);

    if (rtwdev->stats.tx_cnt > 100 || rtwdev->stats.rx_cnt > 100)
        set_bit(RTW_FLAG_BUSY_TRAFFIC, rtwdev->flags);
    else
        clear_bit(RTW_FLAG_BUSY_TRAFFIC, rtwdev->flags);
    rtwdev->stats.tx_unicast = 0;
    rtwdev->stats.rx_unicast = 0;
    rtwdev->stats.tx_cnt = 0;
    rtwdev->stats.rx_cnt = 0;

    if (!test_bit(RTW_FLAG_SCANNING, rtwdev->flags))
    {
        rtw_coex_wl_status_check(rtwdev);
        rtw_phy_dynamic_mechanism(rtwdev);
        rtwdev->dm_info.cur_pkt_count.num_bcn_pkt = 0;
        rtwdev->watch_dog_cnt++;
    }

    mutex_unlock(&rtwdev->mutex);
}

/* ===================================================================== *
 *  Upstream entry points the retained code still names
 * ===================================================================== */

/* ps.c: this driver never enters leisure power save, so there is nothing
 * to leave. */
void rtw_leave_lps(struct rtw_dev *rtwdev)
{
}

/* main.c: phy.c's rate-adaptation update re-sends the station's RA info
 * when its RSSI level moves; the masks set at association still hold. */
void rtw_update_sta_info(struct rtw_dev *rtwdev, struct rtw_sta_info *si,
                         bool reset_ra_mask)
{
    rtw_fw_send_ra_info(rtwdev, si, reset_ra_mask);
}

/* tx.c: the extended (C2H_HALMAC) transmit report. */
void rtw_tx_report_handle(struct rtw_dev *rtwdev, struct sk_buff *skb, int src)
{
    struct rtw88_hw *h = rtw_glue(rtwdev);
    struct rtw_c2h_cmd *c2h = get_c2h_from_skb(skb);
    u8 sn, st;

    if (src == C2H_CCX_TX_RPT)
    {
        sn = GET_CCX_REPORT_SEQNUM_V0(c2h->payload);
        st = GET_CCX_REPORT_STATUS_V0(c2h->payload);
    }
    else
    {
        sn = GET_CCX_REPORT_SEQNUM_V1(c2h->payload);
        st = GET_CCX_REPORT_STATUS_V1(c2h->payload);
    }

    if (h->tx_report_cb)
        h->tx_report_cb(h->tx_report_ctx, sn, st == 0);
}

/* main.c: coex asks a 2T2R part to drop to one stream when Bluetooth
 * shares its antenna (wl_mimo_ps_support); neither the 8821C (1T1R) nor
 * the 8814A (no Bluetooth) is such a part. */
void rtw_set_txrx_1ss(struct rtw_dev *rtwdev, bool txrx_1ss)
{
}

/* sar.c: no SAR limits are configured. */
s8 rtw_query_sar(struct rtw_dev *rtwdev, const struct rtw_sar_arg *arg)
{
    return (s8)rtwdev->chip->max_power_index;
}

/* fw.c: hardware scan offload is not used (scans are software). */
void rtw_hw_scan_status_report(struct rtw_dev *rtwdev, struct sk_buff *skb)
{
}

void rtw_hw_scan_chan_switch(struct rtw_dev *rtwdev, struct sk_buff *skb)
{
}

/* main.c: firmware crash recovery restarts mac80211; here the firmware
 * says it crashed and the log says so. */
void rtw_fw_recovery(struct rtw_dev *rtwdev)
{
    rtw_err(rtwdev, "firmware reported a fatal error (no recovery)\n");
}

/* bf.c: MU-MIMO group tables are only written on BSS_CHANGED_MU_GROUPS. */
void rtw_bf_set_gid_table(struct rtw_dev *rtwdev, struct ieee80211_vif *vif,
                          struct ieee80211_bss_conf *conf)
{
}
