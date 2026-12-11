// SPDX-License-Identifier: GPL-2.0
/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * PURPOSE:     The mac80211 and PCI side of rtlwifi, for one station
 *              interface: what rtlwifi's core.c (the mac80211 ops) and
 *              pci.c (probe, rings, interrupt handler) do, minus mac80211
 *              and the Linux PCI layer.  Implements rtl8723be_hw.h.
 * COPYRIGHT:   Copyright(c) 2009-2012  Realtek Corporation (the sequences
 *              transcribed from core.c and pci.c);
 *              Copyright 2026 ReactOS contributors
 *
 * Each Rtl8723Hw* entry point runs the same rtlwifi calls in the same
 * order as the mac80211 op or pci.c function it replaces; where a step is
 * left out the comment says why.  Nothing here touches NDIS: the bus comes
 * in as RTL8723BE_BUS.
 *
 * The rings are pci.c's, with one difference: instead of mapping a fresh
 * sk_buff for every frame (dma_map_single() over arbitrary kernel memory,
 * which a 32-bit DMA engine cannot always reach), every descriptor owns a
 * fixed buffer from the bus's common-buffer allocator, and an sk_buff
 * header that points into it.  Receive buffers are handed back to the
 * hardware after the frame has been delivered; transmit frames are copied
 * into their slot.  rtl_glue_dma_map() translates addresses in those
 * buffers, and bounces anything else (the reserved-page packet rtl8723be
 * builds in fw.c) through a small common buffer of its own.
 */

#include "wifi.h"
#include "core.h"
#include "base.h"
#include "cam.h"
#include "ps.h"
#include "efuse.h"
#include "pci.h"
#include "rtl8723be/reg.h"
#include "rtl8723be/def.h"
#include "btcoexist/rtl_btc.h"
#include "rtl8723be_hw.h"

#ifndef RTW88_HOST_TEST
#include <stdio.h>      /* _vsnprintf, _snprintf: libcntpr */
#define vsnprintf _vsnprintf
#define snprintf _snprintf
#endif

const struct rtl_hal_cfg *rtl8723be_get_hal_cfg(void);

/* Ring sizes.  pci.c uses 128 descriptors per queue (256 for BE) and 512
 * receive descriptors of 9100 bytes, which is several megabytes of memory
 * below 4 GiB; a station that associates without HT needs far less. */
#define GLUE_TX_ENTRIES         64
#define GLUE_TX_SLOT_SIZE       4096
#define GLUE_RX_ENTRIES         64
#define GLUE_RX_BUFFER_SIZE     9100
#define GLUE_BOUNCE_SLOTS       4
#define GLUE_BOUNCE_SIZE        2048
#define GLUE_MAX_REGIONS        (2 * GLUE_TX_ENTRIES + GLUE_RX_ENTRIES + \
                                 RTL_PCI_MAX_TX_QUEUE_COUNT + 2)

/* The queues the station transmits on; the others get descriptor rings
 * only, because rtl8723be_hw_init() programs every ring's address. */
static const u8 glue_tx_queues[] = { MGNT_QUEUE, BE_QUEUE };

struct glue_dma_region {
    u8 *va;
    u64 pa;
    u32 size;
};

struct glue_tx_slot {
    struct sk_buff skb;
    u8 *va;
    u64 pa;
    void *cookie;
};

struct glue_rx_slot {
    struct sk_buff skb;
    u8 *va;
    u64 pa;
};

struct rtl8723be_hw {
    struct ieee80211_hw hw;
    struct wiphy wiphy;
    struct ieee80211_channel chan;
    struct ieee80211_vif *vif;
    struct ieee80211_sta *sta;
    bool sta_added;
    struct pci_dev pdev;
    RTL8723BE_BUS bus;
    struct rtl_mod_params mod_params;
    struct rtl_hal_cfg cfg;
    struct rtl_intf_ops intf_ops;

    /* rtl_fw_cb()'s two candidates */
    struct firmware fw[2];
    const char *fw_taken;
    u32 fw_taken_size;

    /* DMA memory */
    struct glue_dma_region regions[GLUE_MAX_REGIONS];
    unsigned int region_count;
    struct glue_tx_slot *tx_slots[RTL_PCI_MAX_TX_QUEUE_COUNT];
    struct glue_rx_slot rx_slots[GLUE_RX_ENTRIES];
    struct glue_dma_region bounce;
    unsigned int bounce_next;
    spinlock_t bounce_lock;

    bool probed;
    bool started;
    u64 last_watchdog_ms;
    u32 rx_mpdus;

    /* ISR counters */
    volatile long isr_total;
    volatile long isr_rx;
    volatile long isr_tx;

    RTL8723BE_TX_DONE_CALLBACK tx_done_cb;
    RTL8723BE_TX_REPORT_CALLBACK tx_report_cb;
    void *cb_ctx;

    struct ieee80211_key_conf tx_key[4];
};

static inline struct rtl8723be_hw *glue_of(struct ieee80211_hw *hw)
{
    return container_of(hw, struct rtl8723be_hw, hw);
}

/* =====================================================================
 *  DMA memory
 * ===================================================================== */

static void *glue_alloc_dma(struct rtl8723be_hw *h, u32 size, u64 *pa)
{
    unsigned long long phys = 0;
    void *va;

    if (h->region_count == GLUE_MAX_REGIONS)
        return NULL;
    va = h->bus.AllocCommon(h->bus.Context, size, &phys);
    if (!va)
        return NULL;
    if (phys + size > 0x100000000ULL)
    {
        pr_err("DMA buffer at %#llx is beyond 32 bits\n", phys);
        h->bus.FreeCommon(h->bus.Context, size, va, phys);
        return NULL;
    }
    memset(va, 0, size);
    h->regions[h->region_count].va = va;
    h->regions[h->region_count].pa = phys;
    h->regions[h->region_count].size = size;
    h->region_count++;
    *pa = phys;
    return va;
}

static void glue_free_all_dma(struct rtl8723be_hw *h)
{
    while (h->region_count)
    {
        struct glue_dma_region *r = &h->regions[--h->region_count];

        h->bus.FreeCommon(h->bus.Context, r->size, r->va, r->pa);
    }
}

/* dma_map_single() */
static struct rtl8723be_hw *glue_current;

dma_addr_t rtl_glue_dma_map(const void *ptr, size_t size)
{
    struct rtl8723be_hw *h = glue_current;
    const u8 *p = ptr;
    unsigned long flags;
    unsigned int i;
    u8 *slot;

    if (!h)
        return DMA_MAPPING_ERROR;
    for (i = 0; i < h->region_count; i++)
    {
        struct glue_dma_region *r = &h->regions[i];

        if (p >= r->va && p + size <= r->va + r->size)
            return r->pa + (p - r->va);
    }

    /* Not one of ours: a buffer rtlwifi allocated itself (the reserved
     * page packet).  Bounce it; the hardware only ever reads these. */
    if (!h->bounce.va || size > GLUE_BOUNCE_SIZE)
        return DMA_MAPPING_ERROR;
    spin_lock_irqsave(&h->bounce_lock, flags);
    i = h->bounce_next++ % GLUE_BOUNCE_SLOTS;
    spin_unlock_irqrestore(&h->bounce_lock, flags);
    slot = h->bounce.va + i * GLUE_BOUNCE_SIZE;
    memcpy(slot, ptr, size);
    return h->bounce.pa + i * GLUE_BOUNCE_SIZE;
}

/* =====================================================================
 *  Firmware requests (rtl8723be_init_sw_vars, rtl_fw_do_work)
 * ===================================================================== */

static const char *const glue_fw_names[2] = {
    "rtlwifi/rtl8723befw_36.bin",
    "rtlwifi/rtl8723befw.bin",
};

static const struct firmware *glue_find_fw(const char *name)
{
    struct rtl8723be_hw *h = glue_current;
    int i;

    if (!h)
        return NULL;
    for (i = 0; i < 2; i++)
    {
        if (!strcmp(name, glue_fw_names[i]) && h->fw[i].data)
        {
            h->fw_taken = glue_fw_names[i];
            h->fw_taken_size = (u32)h->fw[i].size;
            return &h->fw[i];
        }
    }
    return NULL;
}

int request_firmware_nowait(void *module, int uevent, const char *name,
                            struct device *device, gfp_t gfp, void *context,
                            void (*cont)(const struct firmware *fw, void *context))
{
    /* Answered at once: the miniport read the files before probing. */
    cont(glue_find_fw(name), context);
    return 0;
}

int request_firmware(const struct firmware **fw, const char *name,
                     struct device *device)
{
    *fw = glue_find_fw(name);
    return *fw ? 0 : -ENOENT;
}

void release_firmware(const struct firmware *fw)
{
    /* The images belong to the miniport. */
}

/* =====================================================================
 *  What base.c, core.c and ps.c reference from the parts left out
 * ===================================================================== */

/* There is no watchdog timer or deferred work to stop or start: the
 * miniport's chip worker calls Rtl8723HwService(). */
void rtl_deinit_deferred_work(struct ieee80211_hw *hw, bool ips_wq)
{
}

void rtl_watch_dog_timer_callback(struct timer_list *t)
{
}

struct ieee80211_sta *rtl_glue_find_sta(struct ieee80211_vif *vif, const u8 *addr)
{
    struct rtl8723be_hw *h = glue_current;

    if (h && h->sta_added && ether_addr_equal(h->sta->addr, addr))
        return h->sta;
    return NULL;
}

void rtl_glue_tx_report(struct ieee80211_hw *hw, u16 sn, bool acked)
{
    struct rtl8723be_hw *h = glue_of(hw);

    if (h->tx_report_cb)
        h->tx_report_cb(h->cb_ctx, sn, acked);
}

void rtl_compat_vprint(const char *fmt, va_list args)
{
    char buf[256];

    vsnprintf(buf, sizeof(buf), fmt, args);
    RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "%s", buf);
}

void print_hex_dump_bytes(const char *prefix, int type, const void *buf,
                          size_t len)
{
    const u8 *p = buf;
    char line[3 * 16 + 1];
    size_t i, n;

    for (i = 0; i < len; i += 16)
    {
        n = 0;
        while (n < 16 && i + n < len)
        {
            snprintf(line + 3 * n, 4, "%02x ", p[i + n]);
            n++;
        }
        line[3 * n] = 0;
        RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "%s%s\n", prefix, line);
    }
}

/* =====================================================================
 *  rtl_intf_ops (pci.c)
 * ===================================================================== */

static void glue_tx_reclaim(struct rtl8723be_hw *h, bool all);

/* rtl_pci_reset_trx_ring(): every receive descriptor back to the hardware
 * with its buffer, and every pending transmit frame dropped. */
static int glue_reset_trx_ring(struct ieee80211_hw *hw)
{
    struct rtl8723be_hw *h = glue_of(hw);
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_pci *rtlpci = rtl_pcidev(rtl_pcipriv(hw));
    struct rtl8192_rx_ring *rx = &rtlpci->rx_ring[RTL_PCI_RX_MPDU_QUEUE];
    u8 tmp_one = 1;
    int i;

    if (rx->desc)
    {
        struct rtl_rx_desc *entry = NULL;

        for (i = 0; i < rtlpci->rxringcount; i++)
        {
            u32 bufferaddress = (u32)h->rx_slots[i].pa;

            entry = &rx->desc[i];
            memset(entry, 0, sizeof(*entry));
            rtlpriv->cfg->ops->set_desc(hw, (u8 *)entry, false,
                                        HW_DESC_RXBUFF_ADDR,
                                        (u8 *)&bufferaddress);
            rtlpriv->cfg->ops->set_desc(hw, (u8 *)entry, false,
                                        HW_DESC_RXPKT_LEN,
                                        (u8 *)&rtlpci->rxbuffersize);
            rtlpriv->cfg->ops->set_desc(hw, (u8 *)entry, false,
                                        HW_DESC_RXOWN, (u8 *)&tmp_one);
        }
        rtlpriv->cfg->ops->set_desc(hw, (u8 *)entry, false,
                                    HW_DESC_RXERO, (u8 *)&tmp_one);
    }
    rx->idx = 0;

    glue_tx_reclaim(h, true);
    for (i = 0; i < RTL_PCI_MAX_TX_QUEUE_COUNT; i++)
    {
        rtlpci->tx_ring[i].idx = 0;
        rtlpci->tx_ring[i].entries = rtlpci->txringcount[i];
    }
    return 0;
}

/* ASPM is left as the firmware (BIOS) configured it: rtlwifi only touches
 * it for power saving, which this driver does not do. */
static void glue_disable_aspm(struct ieee80211_hw *hw)
{
}

static void glue_enable_aspm(struct ieee80211_hw *hw)
{
}

/* =====================================================================
 *  PCI configuration (rtl_pci_probe, _rtl_pci_find_adapter,
 *  rtl_pci_parse_configuration)
 * ===================================================================== */

static int glue_cfg_read(struct rtl8723be_hw *h, u32 off, void *buf, u32 len)
{
    if (!h->bus.ReadConfig)
        return -1;
    return h->bus.ReadConfig(h->bus.Context, off, buf, len);
}

static int glue_cfg_write(struct rtl8723be_hw *h, u32 off, const void *buf, u32 len)
{
    if (!h->bus.WriteConfig)
        return -1;
    return h->bus.WriteConfig(h->bus.Context, off, buf, len);
}

static void glue_cfg_write8(struct rtl8723be_hw *h, u32 off, u8 v)
{
    if (glue_cfg_write(h, off, &v, 1))
        pr_warn("PCI config write %#x failed\n", off);
}

static u8 glue_find_pcie_cap(struct rtl8723be_hw *h)
{
    u8 pos = 0, id = 0;
    int n;

    if (glue_cfg_read(h, 0x34, &pos, 1))
        return 0;
    for (n = 0; n < 48 && pos >= 0x40; n++)
    {
        if (glue_cfg_read(h, pos, &id, 1))
            return 0;
        if (id == 0x10)
            return pos;
        if (glue_cfg_read(h, pos + 1, &pos, 1))
            return 0;
        pos &= ~3;
    }
    return 0;
}

static void glue_pci_configure(struct rtl8723be_hw *h)
{
    struct rtl_priv *rtlpriv = rtl_priv(&h->hw);
    struct rtl_pci_priv *pcipriv = rtl_pcipriv(&h->hw);
    u16 linkctrl = 0, devctl2 = 0;
    u8 cap;

    /* rtl_pci_probe(): disable clock request, leave D3, memory space and
     * bus mastering on. */
    glue_cfg_write8(h, 0x81, 0);
    glue_cfg_write8(h, 0x44, 0);
    glue_cfg_write8(h, 0x04, 0x06);
    glue_cfg_write8(h, 0x04, 0x07);

    /* rtl_pci_parse_configuration() */
    cap = glue_find_pcie_cap(h);
    if (cap)
    {
        glue_cfg_read(h, cap + 0x10, &linkctrl, 2);     /* PCI_EXP_LNKCTL */
        pcipriv->ndis_adapter.linkctrl_reg = (u8)linkctrl;
        if (!glue_cfg_read(h, cap + 0x28, &devctl2, 2)) /* PCI_EXP_DEVCTL2 */
        {
            devctl2 |= 0x0010;                          /* COMP_TMOUT_DIS */
            glue_cfg_write(h, cap + 0x28, &devctl2, 2);
        }
    }
    /* Extended configuration space: not every bus driver reaches it. */
    if (glue_cfg_write(h, 0x70f, (const u8[]){ 0x17 }, 1))
        rtl_dbg(rtlpriv, COMP_INIT, DBG_LOUD, "config 0x70f not writable\n");

    pr_info("PCIe capability at %#x, link control %#06x%s\n", cap, linkctrl,
            (linkctrl & 3) ? " (ASPM enabled by firmware)" : "");
}

/* =====================================================================
 *  Rings (_rtl_pci_init_trx_ring, _rtl_pci_init_one_rxdesc)
 * ===================================================================== */

static void glue_rx_slot_reset(struct glue_rx_slot *s, u16 size)
{
    memset(&s->skb, 0, sizeof(s->skb));
    s->skb.head = s->va;
    s->skb.data = s->va;
    s->skb.truesize = size;
}

static int glue_init_rings(struct rtl8723be_hw *h)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_pci *rtlpci = rtl_pcidev(rtl_pcipriv(hw));
    unsigned int q, i;
    u64 pa;

    /* _rtl_pci_init_trx_var(), at this driver's sizes */
    for (q = 0; q < RTL_PCI_MAX_TX_QUEUE_COUNT; q++)
        rtlpci->txringcount[q] = GLUE_TX_ENTRIES;
    rtlpci->txringcount[BEACON_QUEUE] = 2;
    rtlpci->rxbuffersize = GLUE_RX_BUFFER_SIZE;
    rtlpci->rxringcount = GLUE_RX_ENTRIES;

    /* _rtl_pci_init_rx_ring(RTL_PCI_RX_MPDU_QUEUE); the 8723BE has no
     * separate command ring (rtl8723be_hw_init programs REG_RX_DESA only). */
    rtlpci->rx_ring[RTL_PCI_RX_MPDU_QUEUE].desc =
        glue_alloc_dma(h, sizeof(struct rtl_rx_desc) * rtlpci->rxringcount, &pa);
    if (!rtlpci->rx_ring[RTL_PCI_RX_MPDU_QUEUE].desc)
    {
        pr_err("Cannot allocate RX ring\n");
        return -ENOMEM;
    }
    rtlpci->rx_ring[RTL_PCI_RX_MPDU_QUEUE].dma = pa;
    for (i = 0; i < (unsigned int)rtlpci->rxringcount; i++)
    {
        struct glue_rx_slot *s = &h->rx_slots[i];

        s->va = glue_alloc_dma(h, rtlpci->rxbuffersize, &s->pa);
        if (!s->va)
        {
            pr_err("Cannot allocate RX buffer %u\n", i);
            return -ENOMEM;
        }
        glue_rx_slot_reset(s, rtlpci->rxbuffersize);
        rtlpci->rx_ring[RTL_PCI_RX_MPDU_QUEUE].rx_buf[i] = &s->skb;
    }

    /* _rtl_pci_init_tx_ring() for every queue */
    for (q = 0; q < RTL_PCI_MAX_TX_QUEUE_COUNT; q++)
    {
        struct rtl8192_tx_ring *ring = &rtlpci->tx_ring[q];
        unsigned int entries = rtlpci->txringcount[q];

        ring->desc = glue_alloc_dma(h, sizeof(*ring->desc) * entries, &pa);
        if (!ring->desc)
        {
            pr_err("Cannot allocate TX ring (prio = %u)\n", q);
            return -ENOMEM;
        }
        ring->dma = pa;
        ring->idx = 0;
        ring->entries = entries;
        skb_queue_head_init(&ring->queue);
        for (i = 0; i < entries; i++)
        {
            u32 nextdescaddress = (u32)pa + ((i + 1) % entries) *
                                  sizeof(*ring->desc);

            rtlpriv->cfg->ops->set_desc(hw, (u8 *)&ring->desc[i], true,
                                        HW_DESC_TX_NEXTDESC_ADDR,
                                        (u8 *)&nextdescaddress);
        }
    }

    for (i = 0; i < ARRAY_SIZE(glue_tx_queues); i++)
    {
        unsigned int q = glue_tx_queues[i], e;
        struct glue_tx_slot *slots;

        slots = kcalloc(rtlpci->txringcount[q], sizeof(*slots), GFP_KERNEL);
        if (!slots)
            return -ENOMEM;
        h->tx_slots[q] = slots;
        for (e = 0; e < (unsigned int)rtlpci->txringcount[q]; e++)
        {
            slots[e].va = glue_alloc_dma(h, GLUE_TX_SLOT_SIZE, &slots[e].pa);
            if (!slots[e].va)
            {
                pr_err("Cannot allocate TX buffer %u/%u\n", q, e);
                return -ENOMEM;
            }
        }
    }

    h->bounce.va = glue_alloc_dma(h, GLUE_BOUNCE_SLOTS * GLUE_BOUNCE_SIZE,
                                  &h->bounce.pa);
    if (!h->bounce.va)
        return -ENOMEM;
    h->bounce.size = GLUE_BOUNCE_SLOTS * GLUE_BOUNCE_SIZE;
    return 0;
}

/* =====================================================================
 *  Lifetime
 * ===================================================================== */

RTL8723BE_HW *Rtl8723HwCreate(const RTL8723BE_BUS *Bus,
                              const RTL8723BE_PCI_ID *Id,
                              const RTL8723BE_PARAMS *Params,
                              const void *Firmware, unsigned int FirmwareLength,
                              const void *AltFirmware,
                              unsigned int AltFirmwareLength)
{
    struct rtl8723be_hw *h;
    struct rtl_priv *rtlpriv;
    struct ieee80211_hw *hw;
    const struct rtl_hal_cfg *cfg = rtl8723be_get_hal_cfg();

    if (glue_current)
        return NULL;    /* one adapter at a time: see rtl_glue_dma_map */

    h = kzalloc(sizeof(*h), GFP_KERNEL);
    if (!h)
        return NULL;
    rtlpriv = kzalloc(sizeof(struct rtl_priv) + sizeof(struct rtl_pci_priv),
                      GFP_KERNEL);
    h->vif = kzalloc(sizeof(*h->vif), GFP_KERNEL);
    h->sta = kzalloc(sizeof(*h->sta) + sizeof(struct rtl_sta_info), GFP_KERNEL);
    if (!rtlpriv || !h->vif || !h->sta)
    {
        kfree(rtlpriv);
        kfree(h->vif);
        kfree(h->sta);
        kfree(h);
        return NULL;
    }

    h->bus = *Bus;
    h->fw[0].data = Firmware;
    h->fw[0].size = Firmware ? FirmwareLength : 0;
    h->fw[1].data = AltFirmware;
    h->fw[1].size = AltFirmware ? AltFirmwareLength : 0;
    spin_lock_init(&h->bounce_lock);

    h->pdev.vendor = Id->VendorId;
    h->pdev.device = Id->DeviceId;
    h->pdev.subsystem_vendor = Id->SubsystemVendorId;
    h->pdev.subsystem_device = Id->SubsystemId;
    h->pdev.revision = Id->RevisionId;

    /* The configuration rtl8723be/sw.c declares, with its module
     * parameters copied so they can be set per adapter: no inactive or
     * leisure power save (the chip stays awake), legacy interrupts. */
    h->mod_params = *cfg->mod_params;
    h->mod_params.inactiveps = false;
    h->mod_params.swctrl_lps = false;
    h->mod_params.fwctrl_lps = false;
    h->mod_params.msi_support = false;
    h->mod_params.aspm_support = 0;
    if (Params)
    {
        h->mod_params.ant_sel = Params->AntSel;
        h->mod_params.debug_level = Params->DebugLevel;
        h->mod_params.debug_mask = Params->DebugMask;
    }
    h->cfg = *cfg;
    h->cfg.mod_params = &h->mod_params;

    h->intf_ops.reset_trx_ring = glue_reset_trx_ring;
    h->intf_ops.disable_aspm = glue_disable_aspm;
    h->intf_ops.enable_aspm = glue_enable_aspm;

    /* ieee80211_alloc_hw() and the start of rtl_pci_probe() */
    hw = &h->hw;
    hw->priv = rtlpriv;
    hw->wiphy = &h->wiphy;
    hw->vif = h->vif;
    hw->sta = h->sta;
    rtlpriv->hw = hw;
    init_completion(&rtlpriv->firmware_loading_complete);
    rtlpriv->proximity.proxim_on = false;
    rtl_pcipriv(hw)->dev.pdev = &h->pdev;
    rtlpriv->rtlhal.interface = INTF_PCI;
    rtlpriv->cfg = &h->cfg;
    rtlpriv->intf_ops = &h->intf_ops;
    rtl_efuse_ops_init(hw);
    rtlpriv->io.pci_mem_start = (uintptr_t)Bus->Mmio;
    rtlpriv->io.pci_mem_end = (uintptr_t)Bus->Mmio + Bus->MmioLength;

    /* rtl_init_core(): locks and lists (the mac80211 registration it also
     * does is ours below). */
    mutex_init(&rtlpriv->locks.conf_mutex);
    mutex_init(&rtlpriv->locks.ips_mutex);
    mutex_init(&rtlpriv->locks.lps_mutex);
    spin_lock_init(&rtlpriv->locks.irq_th_lock);
    spin_lock_init(&rtlpriv->locks.h2c_lock);
    spin_lock_init(&rtlpriv->locks.rf_ps_lock);
    spin_lock_init(&rtlpriv->locks.rf_lock);
    spin_lock_init(&rtlpriv->locks.waitq_lock);
    spin_lock_init(&rtlpriv->locks.entry_list_lock);
    spin_lock_init(&rtlpriv->locks.scan_list_lock);
    spin_lock_init(&rtlpriv->locks.cck_and_rw_pagea_lock);
    spin_lock_init(&rtlpriv->locks.fw_ps_lock);
    spin_lock_init(&rtlpriv->locks.iqk_lock);
    INIT_LIST_HEAD(&rtlpriv->entry_list);
    INIT_LIST_HEAD(&rtlpriv->scan_list.list);
    skb_queue_head_init(&rtlpriv->tx_report.queue);
    skb_queue_head_init(&rtlpriv->c2hcmd_queue);
    rtlpriv->mac80211.link_state = MAC80211_NOLINK;
    rtlpriv->mac80211.hw = hw;
    rtlpriv->works.hw = hw;

    /* _rtl_init_mac80211(), 2.4 GHz only: the band table, the queues. */
    h->wiphy.bands[NL80211_BAND_2GHZ] = rtl_get_band_2ghz();
    hw->queues = AC_MAX;
    hw->max_rx_aggregation_subframes = IEEE80211_MAX_AMPDU_BUF_HT;

    /* hw->conf: channel 1, 20 MHz, until the first Rtl8723HwSetChannel */
    h->chan = h->wiphy.bands[NL80211_BAND_2GHZ]->channels[0];
    hw->conf.chandef.chan = &h->chan;
    hw->conf.chandef.width = NL80211_CHAN_WIDTH_20_NOHT;

    h->vif->type = NL80211_IFTYPE_STATION;

    glue_current = h;
    return h;
}

void Rtl8723HwDestroy(RTL8723BE_HW *h)
{
    struct ieee80211_hw *hw;
    struct rtl_priv *rtlpriv;
    unsigned int q;

    if (!h)
        return;
    hw = &h->hw;
    rtlpriv = rtl_priv(hw);

    if (h->started)
        Rtl8723HwStop(h);

    /* rtl_pci_disconnect() */
    if (h->probed)
        rtlpriv->cfg->ops->disable_interrupt(hw);
    rtl_deinit_core(hw);
    if (rtlpriv->rtlhal.pfirmware)
        rtlpriv->cfg->ops->deinit_sw_vars(hw);
    /* _rtl_pci_free_tx_ring(): what rtlwifi queued itself (the reserved
     * page on the beacon queue) is its own sk_buffs; the station's queues
     * were drained by Rtl8723HwStop. */
    for (q = 0; q < RTL_PCI_MAX_TX_QUEUE_COUNT; q++)
    {
        if (!h->tx_slots[q] && rtl_pcidev(rtl_pcipriv(hw))->tx_ring[q].desc)
            skb_queue_purge(&rtl_pcidev(rtl_pcipriv(hw))->tx_ring[q].queue);
        kfree(h->tx_slots[q]);
    }
    glue_free_all_dma(h);
    glue_current = NULL;
    kfree(h->sta);
    kfree(h->vif);
    kfree(rtlpriv);
    kfree(h);
}

int Rtl8723HwProbe(RTL8723BE_HW *h, RTL8723BE_HW_INFO *Info)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_hal *rtlhal = rtl_hal(rtlpriv);
    struct rtl_mac *mac = rtl_mac(rtlpriv);
    struct rtl_pci *rtlpci = rtl_pcidev(rtl_pcipriv(hw));
    bool radio_on;
    u8 valid = 0;
    int err;

    glue_pci_configure(h);

    /* _rtl_pci_find_adapter() for 10EC:B723 */
    rtlhal->hw_type = HARDWARE_TYPE_RTL8723BE;
    rtlpriv->use_new_trx_flow = false;
    rtl_pcipriv(hw)->ndis_adapter.pcibridge_vendor = PCI_BRIDGE_VENDOR_UNKNOWN;

    /* _rtl_pci_io_handler_init() */
    rtlpriv->io.dev = &h->pdev.dev;
    rtlpriv->io.write8 = pci_write8_async;
    rtlpriv->io.write16 = pci_write16_async;
    rtlpriv->io.write32 = pci_write32_async;
    rtlpriv->io.read8 = pci_read8_sync;
    rtlpriv->io.read16 = pci_read16_sync;
    rtlpriv->io.read32 = pci_read32_sync;

    /* A dead link reads all ones. */
    if (rtl_read_dword(rtlpriv, REG_SYS_CFG) == 0xffffffff)
    {
        pr_err("registers read 0xffffffff: device not responding\n");
        return -ENODEV;
    }

    /* like read eeprom and so on */
    rtlpriv->cfg->ops->read_eeprom_info(hw);

    if (rtlpriv->cfg->ops->init_sw_vars(hw))
    {
        pr_err("Can't init_sw_vars\n");
        return -ENODEV;
    }
    /* init_sw_vars set them from the module parameters; we want none of
     * the power saving (see Rtl8723HwCreate). */
    rtlpriv->psc.inactiveps = false;
    rtlpriv->psc.swctrl_lps = false;
    rtlpriv->psc.fwctrl_lps = false;
    rtlpci->msi_support = false;
    rtl_init_sw_leds(hw);

    if (!rtlpriv->max_fw_size || !rtlhal->fwsize)
    {
        pr_err("no firmware image (rtl8723befw_36.bin / rtl8723befw.bin)\n");
        return -ENOENT;
    }

    /* rtl_pci_init(): _rtl_pci_init_struct() and the rings */
    rtlpci->up_first_time = true;
    rtlpci->being_init_adapter = false;
    rtlhal->hw = hw;
    mac->beacon_interval = 100;
    mac->min_space_cfg = 0;
    mac->max_mss_density = 0;
    mac->current_ampdu_density = 7;
    mac->current_ampdu_factor = 3;
    mac->retry_short = 7;
    mac->retry_long = 7;
    rtlpci->acm_method = EACMWAY2_SW;
    err = glue_init_rings(h);
    if (err)
    {
        pr_err("tx ring initialization failed\n");
        return err;
    }

    /* rtl_init_rfkill() */
    rtlpriv->rfkill.rfkill_state = true;
    radio_on = rtlpriv->cfg->ops->radio_onoff_checking(hw, &valid);
    if (valid)
        rtlpriv->rfkill.rfkill_state = radio_on;

    set_bit(RTL_STATUS_INTERFACE_START, &rtlpriv->status);
    h->probed = true;
    Rtl8723HwGetInfo(h, Info);
    return 0;
}

void Rtl8723HwGetInfo(RTL8723BE_HW *h, RTL8723BE_HW_INFO *Info)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_hal *rtlhal = rtl_hal(rtlpriv);
    struct rtl_efuse *rtlefuse = rtl_efuse(rtlpriv);
    struct rtlwifi_firmware_header *fwh;

    memset(Info, 0, sizeof(*Info));
    Info->ChipVersion = rtlhal->version;
    Info->CutVersion = (u8)((rtlhal->version & CHIP_VER_RTL_MASK) >> 12);
    Info->Smic = !!(rtlhal->version & CHIP_VENDOR_SMIC);
    Info->AutoloadOk = !rtlefuse->autoload_failflag;
    memcpy(Info->MacAddress, rtlefuse->dev_addr, ETH_ALEN);
    Info->MacValid = is_valid_ether_addr(rtlefuse->dev_addr);
    Info->EepromVid = rtlefuse->eeprom_vid;
    Info->EepromDid = rtlefuse->eeprom_did;
    Info->EepromSvid = rtlefuse->eeprom_svid;
    Info->EepromSmid = rtlefuse->eeprom_smid;
    Info->EepromVersion = rtlefuse->eeprom_version;
    Info->ChannelPlan = rtlefuse->channel_plan;
    Info->CrystalCap = rtlefuse->crystalcap;
    Info->BoardType = rtlefuse->board_type;
    Info->ThermalMeter = rtlefuse->eeprom_thermalmeter;
    Info->BtCoexist = rtlpriv->btcoexist.btc_info.btcoexist;
    Info->BtAntNum = rtlpriv->btcoexist.btc_info.ant_num == ANT_X1 ? 1 : 2;
    Info->BtSingleAntPath = rtlpriv->btcoexist.btc_info.single_ant_path;
    Info->AntSel = (u8)rtlpriv->cfg->mod_params->ant_sel;
    Info->FirmwareName = h->fw_taken;
    Info->FirmwareSize = h->fw_taken_size;
    if (rtlhal->pfirmware && rtlhal->fwsize >= sizeof(*fwh))
    {
        fwh = (struct rtlwifi_firmware_header *)rtlhal->pfirmware;
        Info->FwVersion = le16_to_cpu(fwh->version);
        Info->FwSubVersion = fwh->subversion;
    }
}

void Rtl8723HwSetCallbacks(RTL8723BE_HW *h, RTL8723BE_TX_DONE_CALLBACK TxDone,
                           RTL8723BE_TX_REPORT_CALLBACK TxReport, void *Context)
{
    h->tx_done_cb = TxDone;
    h->tx_report_cb = TxReport;
    h->cb_ctx = Context;
}

/* rtl_op_config(IEEE80211_CONF_CHANGE_CHANNEL) at 20 MHz, no HT */
static void glue_config_channel(struct rtl8723be_hw *h, unsigned int channel)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_phy *rtlphy = &rtlpriv->phy;
    struct rtl_mac *mac = rtl_mac(rtlpriv);
    struct ieee80211_supported_band *sband = h->wiphy.bands[NL80211_BAND_2GHZ];

    if (channel < 1 || channel > (unsigned int)sband->n_channels)
        return;
    h->chan = sband->channels[channel - 1];
    hw->conf.chandef.chan = &h->chan;
    hw->conf.chandef.width = NL80211_CHAN_WIDTH_20_NOHT;

    if (mac->act_scanning)
        mac->n_channels++;
    mac->cur_40_prime_sc = PRIME_CHNL_OFFSET_DONT_CARE;
    rtlphy->current_chan_bw = HT_CHANNEL_WIDTH_20;
    mac->bw_40 = false;
    mac->bw_80 = false;

    if (rtlpriv->mac80211.offchan_delay)
    {
        rtlpriv->mac80211.offchan_delay = false;
        mdelay(50);
    }

    rtlphy->current_channel = (u8)channel;
    rtlpriv->cfg->ops->switch_channel(hw);
    rtlpriv->cfg->ops->set_channel_access(hw);
    rtlpriv->cfg->ops->set_bw_mode(hw, NL80211_CHAN_NO_HT);
}

int Rtl8723HwStart(RTL8723BE_HW *h, const unsigned char *MacAddress)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_hal *rtlhal = rtl_hal(rtlpriv);
    struct rtl_pci *rtlpci = rtl_pcidev(rtl_pcipriv(hw));
    struct rtl_ps_ctl *ppsc = rtl_psc(rtlpriv);
    struct rtl_mac *mac = rtl_mac(rtlpriv);
    struct rtl_btc_ops *btc_ops = rtlpriv->btcoexist.btc_ops;
    u8 retry_limit = 0x30;
    int err;

    if (!h->probed)
        return -ENODEV;
    if (!is_hal_stop(rtlhal))
        return 0;

    /* rtl_op_start() -> rtl_pci_start() */
    glue_reset_trx_ring(hw);
    rtlpci->driver_is_goingto_unload = false;
    if (rtlpriv->cfg->ops->get_btc_status &&
        rtlpriv->cfg->ops->get_btc_status())
    {
        rtlpriv->btcoexist.btc_info.ap_num = 36;
        btc_ops->btc_init_variables(rtlpriv);
        btc_ops->btc_init_hal_vars(rtlpriv);
    }
    else if (btc_ops)
    {
        btc_ops->btc_init_variables_wifi_only(rtlpriv);
    }

    err = rtlpriv->cfg->ops->hw_init(hw);
    if (err)
    {
        pr_err("hw_init failed (%d): power-on, firmware download or MAC "
               "init did not complete\n", err);
        return -EIO;
    }
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_RETRY_LIMIT,
                                  &mac->retry_long);

    rtlpriv->cfg->ops->enable_interrupt(hw);
    rtl_init_rx_config(hw);
    set_hal_start(rtlhal);
    RT_CLEAR_PS_LEVEL(ppsc, RT_RF_OFF_LEVL_HALT_NIC);
    rtlpci->up_first_time = false;
    h->started = true;

    /* rtl_op_add_interface(NL80211_IFTYPE_STATION) */
    memcpy(h->vif->addr, MacAddress, ETH_ALEN);
    if (mac->beacon_enabled == 1)
    {
        mac->beacon_enabled = 0;
        rtlpriv->cfg->ops->update_interrupt_mask(hw, 0,
                    rtlpriv->cfg->maps[RTL_IBSS_INT_MASKS]);
    }
    mac->vif = h->vif;
    mac->opmode = NL80211_IFTYPE_STATION;
    rtlpriv->cfg->ops->set_network_type(hw, NL80211_IFTYPE_STATION);
    memcpy(mac->mac_addr, MacAddress, ETH_ALEN);
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_ETHER_ADDR, mac->mac_addr);
    mac->retry_long = retry_limit;
    mac->retry_short = retry_limit;
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_RETRY_LIMIT, &retry_limit);

    /* mac80211's first config: the channel */
    glue_config_channel(h, 1);

    h->last_watchdog_ms = jiffies_to_msecs(jiffies);
    return 0;
}

void Rtl8723HwStop(RTL8723BE_HW *h)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_hal *rtlhal = rtl_hal(rtlpriv);
    struct rtl_pci *rtlpci = rtl_pcidev(rtl_pcipriv(hw));
    struct rtl_ps_ctl *ppsc = rtl_psc(rtlpriv);
    struct rtl_mac *mac = rtl_mac(rtlpriv);
    unsigned long flags;

    if (!h->started || is_hal_stop(rtlhal))
        return;

    /* rtl_op_remove_interface() */
    mac->p2p = 0;
    mac->vif = NULL;
    mac->link_state = MAC80211_NOLINK;
    eth_zero_addr(mac->bssid);
    mac->vendor = PEER_UNKNOWN;
    mac->opmode = NL80211_IFTYPE_UNSPECIFIED;
    rtlpriv->cfg->ops->set_network_type(hw, mac->opmode);

    /* rtl_op_stop() */
    rtl_cam_reset_sec_info(hw);

    /* rtl_pci_stop() */
    if (rtlpriv->cfg->ops->get_btc_status())
        rtlpriv->btcoexist.btc_ops->btc_halt_notify(rtlpriv);
    if (rtlpriv->btcoexist.btc_ops)
        rtlpriv->btcoexist.btc_ops->btc_deinit_variables(rtlpriv);
    set_hal_stop(rtlhal);
    rtlpci->driver_is_goingto_unload = true;
    rtlpriv->cfg->ops->disable_interrupt(hw);

    spin_lock_irqsave(&rtlpriv->locks.rf_ps_lock, flags);
    ppsc->rfchange_inprogress = true;
    spin_unlock_irqrestore(&rtlpriv->locks.rf_ps_lock, flags);

    rtlpriv->cfg->ops->hw_disable(hw);
    rtlpriv->cfg->ops->led_control(hw, LED_CTL_POWER_OFF);

    spin_lock_irqsave(&rtlpriv->locks.rf_ps_lock, flags);
    ppsc->rfchange_inprogress = false;
    spin_unlock_irqrestore(&rtlpriv->locks.rf_ps_lock, flags);

    h->started = false;
    /* What was still queued will never be sent. */
    glue_tx_reclaim(h, true);
}

/* =====================================================================
 *  Interrupts (_rtl_pci_interrupt)
 * ===================================================================== */

int Rtl8723HwIsr(RTL8723BE_HW *h)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_pci *rtlpci = rtl_pcidev(rtl_pcipriv(hw));
    struct rtl_int intvec = { 0 };

    if (!h->started || !rtlpci->irq_enabled)
        return 0;

    rtlpriv->cfg->ops->interrupt_recognized(hw, &intvec);

    /* Shared IRQ or HW disappeared */
    if (!intvec.inta && !intvec.intb)
        return 0;
    if (intvec.inta == 0xffffffff)
        return 0;

    h->isr_total++;
    if (intvec.inta & (rtlpriv->cfg->maps[RTL_IMR_ROK] |
                       rtlpriv->cfg->maps[RTL_IMR_RDU]) ||
        intvec.intb & rtlpriv->cfg->maps[RTL_IMR_RXFOVW])
        h->isr_rx++;
    if (intvec.inta & (rtlpriv->cfg->maps[RTL_IMR_MGNTDOK] |
                       rtlpriv->cfg->maps[RTL_IMR_BEDOK]))
        h->isr_tx++;

    /* _rtl_pci_hs_interrupt(): the 8723BE's system interrupts */
    if (intvec.inta & rtlpriv->cfg->maps[RTL_IMR_HSISR_IND])
        rtl_write_byte(rtlpriv, rtlpriv->cfg->maps[MAC_HSISR],
                       rtl_read_byte(rtlpriv, rtlpriv->cfg->maps[MAC_HSISR]) |
                       rtlpci->sys_irq_mask);

    /* Receive, transmit completion and C2H are all handled on the chip
     * worker (Rtl8723HwReceive / Rtl8723HwService). */
    return 1;
}

void Rtl8723HwInterruptCounts(RTL8723BE_HW *h, unsigned int *Total,
                              unsigned int *Rx, unsigned int *Tx)
{
    *Total = (unsigned int)h->isr_total;
    *Rx = (unsigned int)h->isr_rx;
    *Tx = (unsigned int)h->isr_tx;
}

/* =====================================================================
 *  Radio
 * ===================================================================== */

void Rtl8723HwSetChannel(RTL8723BE_HW *h, unsigned int Channel)
{
    if (h->started)
        glue_config_channel(h, Channel);
}

/* rtl_op_sw_scan_start() */
void Rtl8723HwScanStart(RTL8723BE_HW *h)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_mac *mac = rtl_mac(rtlpriv);

    mac->act_scanning = true;
    if (rtlpriv->link_info.higher_busytraffic)
    {
        mac->skip_scan = true;
        return;
    }

    if (rtlpriv->cfg->ops->get_btc_status())
        rtlpriv->btcoexist.btc_ops->btc_scan_notify(rtlpriv, 1);
    else if (rtlpriv->btcoexist.btc_ops)
        rtlpriv->btcoexist.btc_ops->btc_scan_notify_wifi_only(rtlpriv, 1);

    if (mac->link_state == MAC80211_LINKED)
    {
        rtl_lps_leave(hw, true);
        mac->link_state = MAC80211_LINKED_SCANNING;
    }
    /* else rtl_ips_nic_on(): inactive power save is off */

    rtlpriv->rtlhal.load_imrandiqk_setting_for2g = false;
    rtlpriv->cfg->ops->led_control(hw, LED_CTL_SITE_SURVEY);
    rtlpriv->cfg->ops->scan_operation_backup(hw, SCAN_OPT_BACKUP_BAND0);
}

/* rtl_op_sw_scan_complete() */
void Rtl8723HwScanComplete(RTL8723BE_HW *h)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_mac *mac = rtl_mac(rtlpriv);

    mac->act_scanning = false;
    mac->skip_scan = false;
    rtlpriv->btcoexist.btc_info.ap_num = rtlpriv->scan_list.num;

    if (rtlpriv->link_info.higher_busytraffic)
        return;

    mac->p2p_in_use = false;
    mac->n_channels = 0;
    rtlpriv->rtlhal.load_imrandiqk_setting_for2g = false;

    if (mac->link_state == MAC80211_LINKED_SCANNING)
    {
        mac->link_state = MAC80211_LINKED;
        rtlpriv->cfg->ops->set_network_type(hw, mac->opmode);
    }

    rtlpriv->cfg->ops->scan_operation_backup(hw, SCAN_OPT_RESTORE);
    if (rtlpriv->cfg->ops->get_btc_status())
        rtlpriv->btcoexist.btc_ops->btc_scan_notify(rtlpriv, 0);
    else if (rtlpriv->btcoexist.btc_ops)
        rtlpriv->btcoexist.btc_ops->btc_scan_notify_wifi_only(rtlpriv, 0);
}

int Rtl8723HwRadioSwitch(RTL8723BE_HW *h)
{
    struct rtl_priv *rtlpriv = rtl_priv(&h->hw);
    bool on;
    u8 valid = 0;

    if (!h->probed)
        return -1;
    on = rtlpriv->cfg->ops->radio_onoff_checking(&h->hw, &valid);
    if (!valid)
        return -1;
    return on ? 1 : 0;
}

/* =====================================================================
 *  Link
 * ===================================================================== */

/* bss_info_changed(BSS_CHANGED_BSSID) */
void Rtl8723HwSetBssid(RTL8723BE_HW *h, const unsigned char *Bssid)
{
    static const u8 zero[ETH_ALEN];
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_mac *mac = rtl_mac(rtlpriv);
    const u8 *bssid = Bssid ? Bssid : zero;

    if (!h->started)
        return;
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_BSSID, (u8 *)bssid);
    mac->vendor = PEER_UNKNOWN;
    memcpy(mac->bssid, bssid, ETH_ALEN);
}

/* rtl_tx_mgmt_proc() does this when it sees the authentication frame go
 * out; doing it here as well makes the IQ calibration need explicit. */
void Rtl8723HwPrepareJoin(RTL8723BE_HW *h)
{
    struct rtl_priv *rtlpriv = rtl_priv(&h->hw);

    rtlpriv->mac80211.link_state = MAC80211_LINKING;
    rtlpriv->phy.need_iqk = true;
}

/* The 2.4 GHz rate table's index for a rate in 500 kbit/s units. */
static int glue_rate_index(struct rtl8723be_hw *h, u8 rate)
{
    struct ieee80211_supported_band *sband = h->wiphy.bands[NL80211_BAND_2GHZ];
    int i;

    for (i = 0; i < sband->n_bitrates; i++)
        if (sband->bitrates[i].bitrate == (rate & 0x7f) * 5)
            return i;
    return -1;
}

void Rtl8723HwAssociated(RTL8723BE_HW *h, const unsigned char *Bssid,
                         unsigned short Aid, unsigned short Capability,
                         const unsigned char *Rates, unsigned int RateCount)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_hal *rtlhal = rtl_hal(rtlpriv);
    struct rtl_mac *mac = rtl_mac(rtlpriv);
    struct rtl_ps_ctl *ppsc = rtl_psc(rtlpriv);
    struct ieee80211_sta *sta = h->sta;
    struct rtl_sta_info *sta_entry = (struct rtl_sta_info *)sta->drv_priv;
    u32 supp = 0, basic = 0;
    u8 keep_alive = 10;
    u8 mstatus = RT_MEDIA_CONNECT;
    unsigned int i;

    if (!h->started)
        return;

    for (i = 0; i < RateCount; i++)
    {
        int idx = glue_rate_index(h, Rates[i]);

        if (idx < 0)
            continue;
        supp |= BIT(idx);
        if (Rates[i] & 0x80)
            basic |= BIT(idx);
    }
    if (!supp)
        supp = 0xfff;
    if (!basic)
        basic = supp & 0xf ? supp & 0xf : supp & 0x150;

    /* The AP as mac80211 would describe it to us: no HT, since this
     * station associates as an 11b/g one. */
    memset(sta, 0, sizeof(*sta) + sizeof(struct rtl_sta_info));
    memcpy(sta->addr, Bssid, ETH_ALEN);
    sta->aid = Aid;
    sta->deflink.supp_rates[NL80211_BAND_2GHZ] = supp;
    h->sta_added = true;

    h->vif->cfg.assoc = true;
    h->vif->cfg.aid = Aid;
    h->vif->bss_conf.bssid = sta->addr;
    h->vif->bss_conf.use_short_preamble = !!(Capability & BIT(5));
    h->vif->bss_conf.use_short_slot = !!(Capability & BIT(10));
    h->vif->bss_conf.basic_rates = basic;

    /* rtl_op_sta_add() */
    spin_lock_bh(&rtlpriv->locks.entry_list_lock);
    list_add_tail(&sta_entry->list, &rtlpriv->entry_list);
    spin_unlock_bh(&rtlpriv->locks.entry_list_lock);
    sta_entry->wireless_mode = WIRELESS_MODE_G;
    if (sta->deflink.supp_rates[0] <= 0xf)
        sta_entry->wireless_mode = WIRELESS_MODE_B;
    memcpy(sta_entry->mac_addr, sta->addr, ETH_ALEN);
    rtlpriv->cfg->ops->update_rate_tbl(hw, sta, 0, true);

    /* rtl_op_bss_info_changed(BSS_CHANGED_ASSOC), associated */
    rtl_cam_reset_sec_info(hw);
    rtl_cam_reset_all_entry(hw);
    mac->link_state = MAC80211_LINKED;
    mac->cnt_after_linked = 0;
    mac->assoc_id = Aid;
    memcpy(mac->bssid, Bssid, ETH_ALEN);
    if (rtlpriv->cfg->ops->linked_set_reg)
        rtlpriv->cfg->ops->linked_set_reg(hw);
    if (rtlhal->current_bandtype == BAND_ON_5G)
        mac->mode = WIRELESS_MODE_A;
    else if (sta->deflink.supp_rates[0] <= 0xf)
        mac->mode = WIRELESS_MODE_B;
    else
        mac->mode = WIRELESS_MODE_G;
    rtlpriv->cfg->ops->update_rate_tbl(hw, sta, 0, true);
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_KEEP_ALIVE, &keep_alive);
    rtlpriv->cfg->ops->set_network_type(hw, NL80211_IFTYPE_STATION);
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_H2C_FW_JOINBSSRPT, &mstatus);
    ppsc->report_linked = true;
    if (rtlpriv->cfg->ops->get_btc_status())
        rtlpriv->btcoexist.btc_ops->btc_mediastatus_notify(rtlpriv, mstatus);

    /* BSS_CHANGED_ERP_PREAMBLE, BSS_CHANGED_ERP_SLOT */
    mac->short_preamble = h->vif->bss_conf.use_short_preamble;
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_ACK_PREAMBLE,
                                  (u8 *)&mac->short_preamble);
    mac->slot_time = h->vif->bss_conf.use_short_slot ? RTL_SLOT_TIME_9
                                                     : RTL_SLOT_TIME_20;
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_SLOT_TIME, &mac->slot_time);

    /* BSS_CHANGED_BSSID with BSS_CHANGED_BASIC_RATES */
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_BSSID, (u8 *)Bssid);
    sta_entry->wireless_mode = mac->mode;
    mac->basic_rates = basic;
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_BASIC_RATE, (u8 *)&basic);

    /* The security engine follows the keys the 4-way handshake installs
     * (rtl_op_set_key); until then frames go in the clear. */
    memset(h->tx_key, 0, sizeof(h->tx_key));
    h->tx_key[RTL8723BE_SEC_TKIP].cipher = WLAN_CIPHER_SUITE_TKIP;
    h->tx_key[RTL8723BE_SEC_CCMP].cipher = WLAN_CIPHER_SUITE_CCMP;
}

void Rtl8723HwDisassociated(RTL8723BE_HW *h)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_mac *mac = rtl_mac(rtlpriv);
    struct rtl_ps_ctl *ppsc = rtl_psc(rtlpriv);
    struct rtl_sta_info *sta_entry = (struct rtl_sta_info *)h->sta->drv_priv;
    u8 mstatus = RT_MEDIA_DISCONNECT;

    if (!h->started)
        return;

    /* rtl_op_bss_info_changed(BSS_CHANGED_ASSOC), disassociated */
    if (mac->link_state == MAC80211_LINKED)
        rtl_lps_leave(hw, true);
    mac->link_state = MAC80211_NOLINK;
    eth_zero_addr(mac->bssid);
    mac->vendor = PEER_UNKNOWN;
    mac->mode = 0;
    rtlpriv->cfg->ops->set_network_type(hw, NL80211_IFTYPE_STATION);
    rtlpriv->cfg->ops->set_hw_reg(hw, HW_VAR_H2C_FW_JOINBSSRPT, &mstatus);
    ppsc->report_linked = false;
    if (rtlpriv->cfg->ops->get_btc_status())
        rtlpriv->btcoexist.btc_ops->btc_mediastatus_notify(rtlpriv, mstatus);
    h->vif->cfg.assoc = false;

    /* rtl_op_sta_remove() */
    if (h->sta_added)
    {
        sta_entry->wireless_mode = 0;
        sta_entry->ratr_index = 0;
        spin_lock_bh(&rtlpriv->locks.entry_list_lock);
        list_del(&sta_entry->list);
        spin_unlock_bh(&rtlpriv->locks.entry_list_lock);
        h->sta_added = false;
    }
}

/* =====================================================================
 *  Keys (rtl_op_set_key)
 * ===================================================================== */

int Rtl8723HwSetKey(RTL8723BE_HW *h, int Pairwise, unsigned int KeyId,
                    unsigned int Cipher, const unsigned char *Key,
                    unsigned int KeyLength, const unsigned char *PeerAddress)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    u8 key_type, key_idx = (u8)KeyId;
    bool group_key = !Pairwise, wep_only = false;
    u8 mac_addr[ETH_ALEN];
    int handle;

    if (!h->started || KeyLength > MAX_KEY_LEN || key_idx > 3)
        return -1;
    rtlpriv->btcoexist.btc_info.in_4way = false;

    switch (Cipher)
    {
    case RTL8723BE_CIPHER_WEP40:
        key_type = WEP40_ENCRYPTION;
        break;
    case RTL8723BE_CIPHER_WEP104:
        key_type = WEP104_ENCRYPTION;
        break;
    case RTL8723BE_CIPHER_TKIP:
        key_type = TKIP_ENCRYPTION;
        break;
    case RTL8723BE_CIPHER_CCMP:
        key_type = AESCCMP_ENCRYPTION;
        break;
    default:
        return -1;
    }
    if (Pairwise)
        key_idx = 0;    /* mac80211's keyidx for the PTK */

    rtlpriv->sec.being_setkey = true;
    if (key_type == WEP40_ENCRYPTION || key_type == WEP104_ENCRYPTION)
        rtlpriv->sec.use_defaultkey = true;

    if (!group_key || rtlpriv->sec.pairwise_enc_algorithm == NO_ENCRYPTION)
    {
        if (rtlpriv->sec.pairwise_enc_algorithm == NO_ENCRYPTION &&
            (key_type == WEP40_ENCRYPTION || key_type == WEP104_ENCRYPTION))
            wep_only = true;
        rtlpriv->sec.pairwise_enc_algorithm = key_type;
        rtlpriv->cfg->ops->enable_hw_sec(hw);
    }

    if (wep_only)
    {
        rtlpriv->sec.pairwise_enc_algorithm = key_type;
        rtlpriv->sec.group_enc_algorithm = key_type;
        memcpy(rtlpriv->sec.key_buf[key_idx], Key, KeyLength);
        rtlpriv->sec.key_len[key_idx] = (u8)KeyLength;
        eth_zero_addr(mac_addr);
        handle = key_idx;
    }
    else if (group_key)
    {
        rtlpriv->sec.group_enc_algorithm = key_type;
        memcpy(rtlpriv->sec.key_buf[key_idx], Key, KeyLength);
        rtlpriv->sec.key_len[key_idx] = (u8)KeyLength;
        eth_broadcast_addr(mac_addr);
        handle = key_idx;
    }
    else
    {
        if (!PeerAddress)
        {
            rtlpriv->sec.being_setkey = false;
            return -1;
        }
        rtlpriv->sec.pairwise_enc_algorithm = key_type;
        memcpy(rtlpriv->sec.key_buf[PAIRWISE_KEYIDX], Key, KeyLength);
        rtlpriv->sec.key_len[PAIRWISE_KEYIDX] = (u8)KeyLength;
        rtlpriv->sec.pairwise_key = rtlpriv->sec.key_buf[PAIRWISE_KEYIDX];
        memcpy(mac_addr, PeerAddress, ETH_ALEN);
        handle = CAM_PAIRWISE_KEY_POSITION;
    }
    rtlpriv->cfg->ops->set_key(hw, key_idx, mac_addr, group_key, key_type,
                               wep_only, false);
    rtlpriv->sec.being_setkey = false;
    return handle;
}

/* rtl_op_set_key(DISABLE_KEY) */
void Rtl8723HwClearKey(RTL8723BE_HW *h, int Handle)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    u8 mac_addr[ETH_ALEN];
    u8 key_idx;

    if (!h->started || Handle < 0 || Handle >= TOTAL_CAM_ENTRY)
        return;
    key_idx = Handle == CAM_PAIRWISE_KEY_POSITION ? PAIRWISE_KEYIDX : (u8)Handle;
    rtlpriv->sec.being_setkey = true;
    memset(rtlpriv->sec.key_buf[key_idx], 0, MAX_KEY_LEN);
    rtlpriv->sec.key_len[key_idx] = 0;
    eth_zero_addr(mac_addr);
    rtl_wait_tx_report_acked(hw, 500);
    /* Upstream passes the key index, which for a pairwise key is 0; the
     * pairwise key's CAM entry is CAM_PAIRWISE_KEY_POSITION. */
    rtl_cam_delete_one_entry(hw, mac_addr, (u32)Handle);
    if (Handle == CAM_PAIRWISE_KEY_POSITION)
        rtlpriv->sec.pairwise_enc_algorithm = NO_ENCRYPTION;
    rtlpriv->sec.being_setkey = false;
}

/* =====================================================================
 *  Transmit (rtl_op_tx -> rtl_pci_tx; _rtl_pci_tx_isr)
 * ===================================================================== */

int Rtl8723HwTransmit(RTL8723BE_HW *h, const unsigned char *Frame,
                      unsigned int Length, unsigned int Kind,
                      unsigned int Security, void *Cookie,
                      unsigned short *ReportSn)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_pci *rtlpci = rtl_pcidev(rtl_pcipriv(hw));
    u8 hw_queue = Kind == RTL8723BE_TX_MGMT ? MGNT_QUEUE : BE_QUEUE;
    struct rtl8192_tx_ring *ring = &rtlpci->tx_ring[hw_queue];
    struct ieee80211_tx_info *info;
    struct ieee80211_sta *sta = NULL;
    struct ieee80211_hdr *hdr;
    struct rtl_tcb_desc tcb_desc;
    struct glue_tx_slot *slot;
    struct rtl_tx_desc *pdesc;
    struct sk_buff *skb;
    unsigned long flags;
    u8 temp_one = 1;
    u8 special_rate = 0;
    u16 idx;
    __le16 fc;

    if (ReportSn)
        *ReportSn = 0xffff;
    if (!h->started || Length < 24 || Length > RTL8723BE_MAX_TX_FRAME)
        return -1;

    fc = (__le16)(Frame[0] | (Frame[1] << 8));

    spin_lock_irqsave(&rtlpriv->locks.irq_th_lock, flags);
    if (skb_queue_len(&ring->queue) >= ring->entries - 1)
        goto full;
    idx = (ring->idx + skb_queue_len(&ring->queue)) % ring->entries;
    pdesc = &ring->desc[idx];
    if (rtlpriv->cfg->ops->get_desc(hw, (u8 *)pdesc, true, HW_DESC_OWN))
        goto full;

    slot = &h->tx_slots[hw_queue][idx];
    skb = &slot->skb;
    memset(skb, 0, sizeof(*skb));
    skb->head = slot->va;
    skb->data = slot->va;
    skb->truesize = GLUE_TX_SLOT_SIZE;
    skb_put_data(skb, Frame, Length);
    skb->priority = 0;              /* TID 0: QSLT_BE */
    skb->queue_mapping = hw_queue == MGNT_QUEUE ? IEEE80211_AC_VO : IEEE80211_AC_BE;
    slot->cookie = Cookie;
    hdr = (struct ieee80211_hdr *)skb->data;

    if (h->sta_added && ether_addr_equal(hdr->addr1, h->sta->addr))
        sta = h->sta;

    /* mac80211's rate control (rtlwifi's rc.c): management frames and
     * special data (EAPOL, DHCP, ARP) at the lowest rate, the rest at the
     * rate the firmware's adaptation picks.  rtl_is_special_data() also
     * tells the Bluetooth coexistence about those frames. */
    if (Kind != RTL8723BE_TX_MGMT)
        special_rate = rtl_is_special_data(hw, skb, true,
                                           Security != RTL8723BE_SEC_NONE);
    info = IEEE80211_SKB_CB(skb);
    info->band = NL80211_BAND_2GHZ;
    info->control.rates[0].idx =
        (Kind == RTL8723BE_TX_DATA && !special_rate) ? 1 : 0;
    info->control.rates[0].count = 1;
    info->control.rates[1].idx = -1;
    if (Security == RTL8723BE_SEC_CCMP || Security == RTL8723BE_SEC_TKIP)
        info->control.hw_key = &h->tx_key[Security];

    if (ieee80211_is_mgmt(fc))
        rtl_tx_mgmt_proc(hw, skb);

    if (is_multicast_ether_addr(hdr->addr1))
        rtlpriv->stats.txbytesmulticast += skb->len;
    else if (is_broadcast_ether_addr(hdr->addr1))
        rtlpriv->stats.txbytesbroadcast += skb->len;
    else
        rtlpriv->stats.txbytesunicast += skb->len;

    if (ieee80211_is_data(fc))
        rtlpriv->cfg->ops->led_control(hw, LED_CTL_TX);

    memset(&tcb_desc, 0, sizeof(tcb_desc));
    rtlpriv->cfg->ops->fill_tx_desc(hw, hdr, (u8 *)pdesc, NULL, info, sta,
                                    skb, hw_queue, &tcb_desc);
    if (tcb_desc.use_spe_rpt && ReportSn)
        *ReportSn = rtl_tx_skb_cb_info(skb)->sn;

    __skb_queue_tail(&ring->queue, skb);
    rtlpriv->cfg->ops->set_desc(hw, (u8 *)pdesc, true, HW_DESC_OWN, &temp_one);
    spin_unlock_irqrestore(&rtlpriv->locks.irq_th_lock, flags);

    rtlpriv->cfg->ops->tx_polling(hw, hw_queue);
    if (Kind != RTL8723BE_TX_MGMT)
        rtlpriv->link_info.num_tx_inperiod++;
    return 0;

full:
    spin_unlock_irqrestore(&rtlpriv->locks.irq_th_lock, flags);
    rtl_dbg(rtlpriv, COMP_ERR, DBG_WARNING, "No more TX desc@%d\n", hw_queue);
    return -1;
}

unsigned int Rtl8723HwTxPending(RTL8723BE_HW *h)
{
    struct rtl_pci *rtlpci = rtl_pcidev(rtl_pcipriv(&h->hw));
    unsigned int i, n = 0;

    for (i = 0; i < ARRAY_SIZE(glue_tx_queues); i++)
        n += skb_queue_len(&rtlpci->tx_ring[glue_tx_queues[i]].queue);
    return n;
}

/* _rtl_pci_tx_isr() for the station's queues; with all set, everything
 * queued is given back whether the hardware is done with it or not. */
static void glue_tx_reclaim(struct rtl8723be_hw *h, bool all)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_pci *rtlpci = rtl_pcidev(rtl_pcipriv(hw));
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(glue_tx_queues); i++)
    {
        u8 prio = glue_tx_queues[i];
        struct rtl8192_tx_ring *ring = &rtlpci->tx_ring[prio];

        if (!ring->desc || !h->tx_slots[prio])
            continue;
        for (;;)
        {
            unsigned long flags;
            struct sk_buff *skb;
            void *cookie;
            unsigned int slot;

            spin_lock_irqsave(&rtlpriv->locks.irq_th_lock, flags);
            if (!skb_queue_len(&ring->queue) ||
                (!all && !rtlpriv->cfg->ops->is_tx_desc_closed(hw, prio,
                                                               ring->idx)))
            {
                spin_unlock_irqrestore(&rtlpriv->locks.irq_th_lock, flags);
                break;
            }
            slot = ring->idx;
            ring->idx = (ring->idx + 1) % ring->entries;
            skb = __skb_dequeue(&ring->queue);
            cookie = h->tx_slots[prio][slot].cookie;
            h->tx_slots[prio][slot].cookie = NULL;
            spin_unlock_irqrestore(&rtlpriv->locks.irq_th_lock, flags);

            if (skb && ieee80211_is_nullfunc(rtl_get_fc(skb)))
            {
                /* for sw LPS (pci.c): the null frame told the AP whether
                 * we are asleep */
                rtlpriv->psc.state_inap =
                    ieee80211_has_pm(rtl_get_fc(skb));
            }
            if (h->tx_done_cb)
                h->tx_done_cb(h->cb_ctx, cookie);
        }
    }
}

/* =====================================================================
 *  Receive (_rtl_pci_rx_interrupt)
 * ===================================================================== */

unsigned int Rtl8723HwReceive(RTL8723BE_HW *h,
                              RTL8723BE_RX_FRAME_CALLBACK Callback,
                              void *Context)
{
    struct ieee80211_hw *hw = &h->hw;
    struct rtl_priv *rtlpriv = rtl_priv(hw);
    struct rtl_pci *rtlpci = rtl_pcidev(rtl_pcipriv(hw));
    struct rtl8192_rx_ring *rx = &rtlpci->rx_ring[RTL_PCI_RX_MPDU_QUEUE];
    unsigned int count = rtlpci->rxringcount;
    unsigned int delivered = 0;
    u8 tmp_one = 1;

    if (!h->started)
        return 0;

    while (count--)
    {
        struct ieee80211_rx_status rx_status;
        struct rtl_stats stats;
        struct rtl_rx_desc *pdesc = &rx->desc[rx->idx];
        struct glue_rx_slot *s = &h->rx_slots[rx->idx];
        struct sk_buff *skb = &s->skb;
        struct ieee80211_hdr *hdr;
        u32 bufferaddress;
        __le16 fc;
        u16 len;

        if (rtlpriv->cfg->ops->get_desc(hw, (u8 *)pdesc, false, HW_DESC_OWN))
            break;      /* wait data to be filled by hardware */

        glue_rx_slot_reset(s, rtlpci->rxbuffersize);
        memset(&rx_status, 0, sizeof(rx_status));
        memset(&stats, 0, sizeof(stats));
        rtlpriv->cfg->ops->query_rx_desc(hw, &stats, &rx_status, (u8 *)pdesc,
                                         skb);
        len = rtlpriv->cfg->ops->get_desc(hw, (u8 *)pdesc, false,
                                          HW_DESC_RXPKT_LEN);

        if (skb_tailroom(skb) > len + stats.rx_drvinfo_size + stats.rx_bufshift)
        {
            skb_put(skb, len);
            skb_reserve(skb, stats.rx_drvinfo_size + stats.rx_bufshift);
        }
        else
        {
            rtl_dbg(rtlpriv, COMP_ERR, DBG_WARNING,
                    "rx length %d does not fit the buffer\n", len);
            goto rearm;
        }

        if (stats.packet_report_type == C2H_PACKET)
        {
            /* rtl_c2hcmd_enqueue() keeps the sk_buff until the worker
             * runs it; this one belongs to the ring. */
            struct sk_buff *c2h = alloc_skb(skb->len, GFP_ATOMIC);

            if (c2h)
            {
                skb_put_data(c2h, skb->data, skb->len);
                rtl_c2hcmd_enqueue(hw, c2h);
            }
            goto rearm;
        }

        hdr = rtl_get_hdr(skb);
        fc = rtl_get_fc(skb);
        if (!stats.crc && !stats.hwerror && skb->len > FCS_LEN)
        {
            RTL8723BE_RX_INFO ri;
            bool unicast = false;

            if (!is_broadcast_ether_addr(hdr->addr1) &&
                !is_multicast_ether_addr(hdr->addr1))
            {
                unicast = true;
                rtlpriv->stats.rxbytesunicast += skb->len;
            }
            rtl_is_special_data(hw, skb, false, true);
            if (ieee80211_is_data(fc))
            {
                rtlpriv->cfg->ops->led_control(hw, LED_CTL_RX);
                if (unicast)
                    rtlpriv->link_info.num_rx_inperiod++;
            }
            rtl_collect_scan_list(hw, skb);
            rtl_beacon_statistic(hw, skb);
            rtl_recognize_peer(hw, skb->data, skb->len);

            ri.Frequency = rx_status.freq;
            ri.Rssi = rx_status.signal;
            ri.Rate = stats.rate;
            ri.Decrypted = !!(rx_status.flag & RX_FLAG_DECRYPTED);
            ri.IcvError = (u8)stats.icv;
            ri.CrcError = (u8)stats.crc;
            h->rx_mpdus++;
            delivered++;
            if (Callback)
                Callback(Context, skb->data, skb->len, &ri);
        }

rearm:
        bufferaddress = (u32)s->pa;
        rtlpriv->cfg->ops->set_desc(hw, (u8 *)pdesc, false,
                                    HW_DESC_RXBUFF_ADDR, (u8 *)&bufferaddress);
        rtlpriv->cfg->ops->set_desc(hw, (u8 *)pdesc, false,
                                    HW_DESC_RXPKT_LEN,
                                    (u8 *)&rtlpci->rxbuffersize);
        rtlpriv->cfg->ops->set_desc(hw, (u8 *)pdesc, false, HW_DESC_RXOWN,
                                    &tmp_one);
        if (rx->idx == (unsigned int)rtlpci->rxringcount - 1)
            rtlpriv->cfg->ops->set_desc(hw, (u8 *)pdesc, false,
                                        HW_DESC_RXERO, &tmp_one);
        rx->idx = (rx->idx + 1) % rtlpci->rxringcount;
    }

    glue_tx_reclaim(h, false);
    return delivered;
}

/* =====================================================================
 *  Housekeeping (rtl_c2hcmd_wq_callback, rtl_watchdog_wq_callback)
 * ===================================================================== */

void Rtl8723HwService(RTL8723BE_HW *h)
{
    struct ieee80211_hw *hw = &h->hw;
    u64 now;

    if (!h->started)
        return;

    rtl_c2hcmd_launcher(hw, 1);

    now = jiffies_to_msecs(jiffies);
    if (now - h->last_watchdog_ms >= RTL_WATCH_DOG_TIME)
    {
        h->last_watchdog_ms = now;
        rtl_watchdog(hw);
    }
}
