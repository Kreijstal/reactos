/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     A behavioural model of the RTL8723BE for the host test
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * See rtl8723be_sim.h.  Register numbers and bit positions are the ones
 * the vendored rtlwifi headers name (rtl8723be/reg.h, trx.h); they are
 * spelled out here so that the model does not share code with what it
 * tests.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rtl8723be_sim.h"

#define R_APS_FSMCO     0x0004
#define R_9346CR        0x000a
#define R_EFUSE_CTRL    0x0030
#define R_MCUFWDL       0x0080
#define R_HIMR          0x00b0
#define R_HISR          0x00b4
#define R_SYS_CFG       0x00f0
#define R_SYS_CFG1      0x00fc
#define R_CR            0x0100
#define R_HMETFR        0x01cc
#define R_HMEBOX0       0x01d0
#define R_LLT_INIT      0x01e0
#define R_TDECTRL       0x0208
#define R_PCIE_CTRL     0x0300
#define R_RX_DESA       0x0340
#define R_GPIO_PIN2     0x0060
#define R_MULTI_FUNC    0x0068
#define R_CAMCMD        0x0670
#define R_CAMWRITE      0x0674
#define R_FW_START      0x1000

#define TXDESC_SIZE     64
#define RXDESC_SIZE     32

static uint32_t rd32(const uint8_t *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* ------------------------------------------------------------------ */
/*  efuse: the physical encoding, as read_efuse() decodes it            */
/* ------------------------------------------------------------------ */

static int efuse_put(uint8_t *phys, int at, int section, const uint8_t *data8)
{
    if (section < 16)
    {
        phys[at++] = (uint8_t)(section << 4);           /* all 4 words */
    }
    else
    {
        phys[at++] = (uint8_t)(((section & 7) << 5) | 0x0f);
        phys[at++] = (uint8_t)(((section >> 3) << 4) | 0x0);
    }
    memcpy(phys + at, data8, 8);
    return at + 8;
}

static void sim_build_efuse(rtl8723be_sim *s, const uint8_t mac[6])
{
    uint8_t logical[512];
    int at = 0, sec;

    memset(logical, 0xff, sizeof(logical));
    logical[0x00] = 0x29;   /* RTL8723BE_EEPROM_ID 0x8129 */
    logical[0x01] = 0x81;
    /* the TX power area (0x10..) left at 0xff: rtlwifi's defaults */
    logical[0xb8] = 0x20;   /* channel plan: world wide 13 */
    logical[0xb9] = 0x20;   /* crystal cap */
    logical[0xba] = 0x18;   /* thermal meter */
    logical[0xc1] = 0x00;   /* board option */
    logical[0xc3] = 0x01;   /* RF/BT setting: BT, 1 antenna  */
    logical[0xc4] = 0x01;   /* version */
    memcpy(logical + 0xd0, mac, 6);
    logical[0xd6] = 0xec; logical[0xd7] = 0x10;   /* VID 10EC */
    logical[0xd8] = 0x23; logical[0xd9] = 0xb7;   /* DID B723 */
    logical[0xda] = 0x3c; logical[0xdb] = 0x10;   /* SVID 103C */
    logical[0xdc] = 0x31; logical[0xdd] = 0x22;   /* SMID 2231 */

    memset(s->efuse, 0xff, sizeof(s->efuse));
    for (sec = 0; sec < 64; sec++)
    {
        static const uint8_t blank[8] = { 0xff, 0xff, 0xff, 0xff,
                                          0xff, 0xff, 0xff, 0xff };
        if (memcmp(logical + sec * 8, blank, 8))
            at = efuse_put(s->efuse, at, sec, logical + sec * 8);
    }
}

/* ------------------------------------------------------------------ */
/*  DMA memory                                                          */
/* ------------------------------------------------------------------ */

void *sim_alloc_dma(rtl8723be_sim *s, uint32_t size, uint32_t *pa)
{
    sim_dma_block *b;
    void *va;

    if (s->dma_count == SIM_MAX_DMA)
        return NULL;
    va = aligned_alloc(4096, (size + 4095) & ~4095u);
    if (!va)
        return NULL;
    b = &s->dma[s->dma_count++];
    b->va = va;
    b->pa = s->next_pa;
    b->size = size;
    s->next_pa += (size + 4095) & ~4095u;
    *pa = b->pa;
    return va;
}

void *sim_pa_to_va(rtl8723be_sim *s, uint64_t pa, uint32_t len)
{
    unsigned int i;

    for (i = 0; i < s->dma_count; i++)
    {
        sim_dma_block *b = &s->dma[i];

        if (b->va && pa >= b->pa && pa + len <= b->pa + b->size)
            return b->va + (pa - b->pa);
    }
    s->bad_dma++;
    return NULL;
}

/* ------------------------------------------------------------------ */
/*  The air: the access point's frames                                  */
/* ------------------------------------------------------------------ */

static const uint8_t *sim_station(rtl8723be_sim *s)
{
    return s->reg + 0x0610;     /* REG_MACID */
}

static uint32_t sim_hdr(rtl8723be_sim *s, uint8_t *f, uint8_t fc0,
                        const uint8_t *da)
{
    memset(f, 0, 24);
    f[0] = fc0;
    memcpy(f + 4, da, 6);
    memcpy(f + 10, s->ap_bssid, 6);
    memcpy(f + 16, s->ap_bssid, 6);
    return 24;
}

static uint32_t sim_bss_body(rtl8723be_sim *s, uint8_t *f, uint32_t n)
{
    static const uint8_t rates[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
    size_t l = strlen(s->ap_ssid);

    memset(f + n, 0, 8); n += 8;            /* timestamp */
    f[n++] = 100; f[n++] = 0;               /* beacon interval */
    f[n++] = 0x01; f[n++] = 0x04;           /* ESS, short slot */
    f[n++] = 0; f[n++] = (uint8_t)l;
    memcpy(f + n, s->ap_ssid, l); n += (uint32_t)l;
    f[n++] = 1; f[n++] = sizeof(rates);
    memcpy(f + n, rates, sizeof(rates)); n += sizeof(rates);
    f[n++] = 3; f[n++] = 1; f[n++] = s->ap_channel;
    return n;
}

void sim_beacon(rtl8723be_sim *s)
{
    static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    uint8_t f[256];
    uint32_t n;

    if (sim_rf_channel(s) != s->ap_channel)
        return;
    n = sim_hdr(s, f, 0x80, bcast);
    n = sim_bss_body(s, f, n);
    sim_rx(s, f, n, 0, 0);
}

/* ------------------------------------------------------------------ */
/*  The AP's network: DHCP, ARP and ICMP echo at 192.168.88.1, as in   */
/*  rtw88's RTL8821CU model                                             */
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

/* A data frame from the AP to the station carrying one Ethernet payload. */
static void sim_ap_send_data(rtl8723be_sim *s, const uint8_t *da, uint16_t ethertype,
                             const uint8_t *payload, unsigned int plen)
{
    uint8_t f[1600];
    unsigned int n;

    if (plen > sizeof(f) - 40)
        return;
    f[0] = 0x08;
    f[1] = 0x02;                                    /* FromDS */
    f[2] = f[3] = 0;
    memcpy(f + 4, da, 6);
    memcpy(f + 10, s->ap_bssid, 6);
    memcpy(f + 16, s->ap_bssid, 6);                 /* SA: the AP's own stack */
    f[22] = (uint8_t)(s->ap_seq << 4);
    f[23] = (uint8_t)(s->ap_seq >> 4);
    s->ap_seq = (s->ap_seq + 1) & 0xfff;
    n = 24;
    memcpy(f + n, "\xaa\xaa\x03\x00\x00\x00", 6);
    f[n + 6] = (uint8_t)(ethertype >> 8);
    f[n + 7] = (uint8_t)ethertype;
    n += 8;
    memcpy(f + n, payload, plen);
    sim_rx(s, f, n + plen, 0, 0);
}

static unsigned int sim_ipv4(uint8_t *ip, const uint8_t *src, const uint8_t *dst,
                             uint8_t proto, unsigned int payload_len)
{
    unsigned int total = 20 + payload_len;
    uint16_t c;

    memset(ip, 0, 20);
    ip[0] = 0x45;
    ip[2] = (uint8_t)(total >> 8);
    ip[3] = (uint8_t)total;
    ip[8] = 64;
    ip[9] = proto;
    memcpy(ip + 12, src, 4);
    memcpy(ip + 16, dst, 4);
    c = sim_ip_checksum(ip, 20);
    ip[10] = (uint8_t)(c >> 8);
    ip[11] = (uint8_t)c;
    return total;
}

static void sim_ap_dhcp(rtl8723be_sim *s, const uint8_t *bootp, unsigned int blen)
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
    sim_ap_send_data(s, Bcast, 0x0800, pkt, 20 + ulen);
    if (mtype == 1)
        s->dhcp_offers++;
    else
        s->dhcp_acks++;
}

/* A data frame left the station for the AP. */
static void sim_ap_hear_data(rtl8723be_sim *s, const uint8_t *f, unsigned int len)
{
    unsigned int hl = 24;
    const uint8_t *llc, *p;
    uint16_t et;
    unsigned int plen;

    if (!s->ap_associated || len < 24 || (f[1] & 0x03) != 0x01 ||
        memcmp(f + 4, s->ap_bssid, 6) || (f[1] & 0x40))
        return;                                     /* protected: no keys here */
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
    s->ap_data_frames++;

    if (et == 0x0806 && plen >= 28 && p[7] == 1 && !memcmp(p + 24, SimApIp, 4))
    {
        uint8_t r[28];

        memcpy(r, p, 6);                            /* htype/ptype/sizes */
        r[6] = 0; r[7] = 2;                         /* reply */
        memcpy(r + 8, s->ap_bssid, 6);
        memcpy(r + 14, SimApIp, 4);
        memcpy(r + 18, p + 8, 10);                  /* sender -> target */
        sim_ap_send_data(s, f + 10, 0x0806, r, sizeof(r));
        s->arp_replies++;
    }
    else if (et == 0x0800 && plen >= 28 && (p[0] >> 4) == 4)
    {
        unsigned int ihl = (p[0] & 0xf) * 4;

        if (p[9] == 17 && plen >= ihl + 8 && p[ihl + 3] == 67)
            sim_ap_dhcp(s, p + ihl + 8, plen - ihl - 8);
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
            sim_ap_send_data(s, f + 10, 0x0800, r, 20 + il);
            s->echo_replies++;
        }
    }
}

static void sim_ap_react(rtl8723be_sim *s, const sim_tx_frame *t)
{
    uint8_t f[256];
    uint32_t n;
    uint8_t fc0 = t->data[0];

    if (t->len < 24)
        return;

    /* firmware TX report (C2H_TX_REPORT, V1 layout) for frames that ask */
    if (t->spe_rpt)
    {
        uint8_t c2h[16] = { 0 };

        c2h[0] = 0x03;                      /* C2H_TX_REPORT */
        c2h[2 + 0] = 0x00;                  /* status: acked */
        c2h[2 + 6] = (uint8_t)t->sw_define; /* sn */
        sim_rx(s, c2h, sizeof(c2h), 1, 0);
    }

    if (sim_rf_channel(s) != s->ap_channel)
        return;

    if (fc0 == 0x40)                        /* probe request */
    {
        n = sim_hdr(s, f, 0x50, sim_station(s));
        n = sim_bss_body(s, f, n);
        sim_rx(s, f, n, 0, 0);
    }
    else if (fc0 == 0xb0 && !memcmp(t->data + 4, s->ap_bssid, 6))
    {
        s->ap_auth_seen++;
        n = sim_hdr(s, f, 0xb0, sim_station(s));
        f[n++] = 0; f[n++] = 0;             /* open system */
        f[n++] = 2; f[n++] = 0;             /* sequence 2 */
        f[n++] = 0; f[n++] = 0;             /* success */
        sim_rx(s, f, n, 0, 0);
    }
    else if (fc0 == 0x00 && !memcmp(t->data + 4, s->ap_bssid, 6))
    {
        static const uint8_t rates[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };

        s->ap_assoc_seen++;
        s->ap_associated = 1;
        memcpy(s->ap_sta, t->data + 10, 6);
        n = sim_hdr(s, f, 0x10, sim_station(s));
        f[n++] = 0x01; f[n++] = 0x04;       /* capabilities */
        f[n++] = 0; f[n++] = 0;             /* success */
        f[n++] = 0x01; f[n++] = 0xc0;       /* AID 1 */
        f[n++] = 1; f[n++] = sizeof(rates);
        memcpy(f + n, rates, sizeof(rates)); n += sizeof(rates);
        sim_rx(s, f, n, 0, 0);
    }
    else if ((fc0 & 0x0c) == 0x08)
    {
        sim_ap_hear_data(s, t->data, t->len);
    }
}

/* ------------------------------------------------------------------ */
/*  DMA engines                                                         */
/* ------------------------------------------------------------------ */

static void sim_tx_queue(rtl8723be_sim *s, unsigned int q)
{
    static const uint16_t desa[8] = {
        0x0338, 0x0330, 0x0328, 0x0320, 0x0308, 0, 0x0318, 0x0310
    };
    uint32_t base;
    unsigned int n;

    if (q >= 8 || !desa[q])
        return;
    base = rd32(s->reg + desa[q]);

    for (n = 0; n < 64; n++)
    {
        unsigned int idx = q == 4 ? 0 : s->tx_hw_idx[q];
        uint8_t *d = sim_pa_to_va(s, base + idx * TXDESC_SIZE, TXDESC_SIZE);
        uint32_t w0, w1, w2, w3, w4, w6, w7, buf, len;
        uint8_t *frame;
        sim_tx_frame *t;

        if (!d)
            return;
        w0 = rd32(d);
        if (!(w0 & (1u << 31)))
            break;
        w1 = rd32(d + 4); w2 = rd32(d + 8); w3 = rd32(d + 12);
        w4 = rd32(d + 16); w6 = rd32(d + 24); w7 = rd32(d + 28);
        buf = rd32(d + 40);
        len = w0 & 0xffff;
        frame = sim_pa_to_va(s, buf, len);
        wr32(d, w0 & ~(1u << 31));                  /* give it back */

        if (q == 4)                                 /* reserved page */
        {
            s->rsvd_pages++;
            s->reg[R_TDECTRL + 2] |= 0x01;          /* BCN_VALID */
            break;
        }
        s->tx_hw_idx[q] = (idx + 1) % 64;
        if (!frame || len > sizeof(t->data) || (w7 & 0xffff) < len)
        {
            s->bad_dma++;
            continue;
        }
        t = &s->tx[s->tx_count++ % SIM_MAX_TX_LOG];
        t->queue = (uint8_t)q;
        t->macid = w1 & 0x7f;
        t->qsel = (w1 >> 8) & 0x1f;
        t->rate_id = (w1 >> 16) & 0x1f;
        t->sec = (w1 >> 22) & 3;
        t->spe_rpt = (w2 >> 19) & 1;
        t->use_rate = (w3 >> 8) & 1;
        t->rate = w4 & 0x7f;
        t->sw_define = w6 & 0xfff;
        t->len = (uint16_t)len;
        memcpy(t->data, frame, len);
        /* HISR: MGNTDOK / BEDOK */
        s->reg[R_HISR] |= q == 6 ? 0x40 : 0x10;
        sim_ap_react(s, t);
    }
}

int sim_rx(rtl8723be_sim *s, const uint8_t *frame, uint32_t len, int c2h,
           int decrypted)
{
    uint32_t base = rd32(s->reg + R_RX_DESA);
    uint32_t w0, buf, room, total = c2h ? len : len + 4;
    uint8_t *d, *b;

    /* Nothing is received while the driver has the chip down: no ring, or
     * the interrupt mask cleared (rtl8723be_disable_interrupt at stop),
     * after which the ring's memory may already be someone else's. */
    if (!base || !rd32(s->reg + R_HIMR))
        return -1;
    d = sim_pa_to_va(s, base + s->rx_hw_idx * RXDESC_SIZE, RXDESC_SIZE);
    if (!d)
        return -1;
    w0 = rd32(d);
    if (!(w0 & (1u << 31)))
    {
        s->rx_dropped++;
        return -1;
    }
    room = w0 & 0x3fff;
    buf = rd32(d + 24);
    b = sim_pa_to_va(s, buf, room);
    if (!b || total > room)
    {
        s->rx_dropped++;
        return -1;
    }
    memcpy(b, frame, len);
    if (!c2h)
        memset(b + len, 0x5a, 4);                   /* FCS */

    /* own clear, keep EOR, length, no PHY status; swdec set only for a
     * protected frame the MAC did not decrypt */
    w0 = (w0 & (1u << 30)) | (total & 0x3fff);
    if (!c2h && (frame[1] & 0x40) && !decrypted)
        w0 |= 1u << 27;
    wr32(d + 4, 0);
    wr32(d + 8, c2h ? (1u << 28) : 0);              /* RPT_SEL */
    wr32(d + 12, frame[0] == 0x80 ? 0 : 4);         /* rate: CCK 1M / OFDM 6M */
    wr32(d + 16, 0);
    wr32(d + 20, (uint32_t)s->now_us);              /* TSFL */
    wr32(d, w0);

    s->rx_hw_idx = (w0 & (1u << 30)) ? 0 : s->rx_hw_idx + 1;
    s->reg[R_HISR] |= 0x01;                         /* ROK */
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Register file                                                       */
/* ------------------------------------------------------------------ */

uint8_t sim_rf_channel(rtl8723be_sim *s)
{
    return (uint8_t)(s->rf[0][0x18] & 0xff);
}

void sim_init(rtl8723be_sim *s, const uint8_t mac[6])
{
    memset(s, 0, sizeof(*s));
    s->next_pa = 0x10000000;
    sim_build_efuse(s, mac);
    s->reg[R_9346CR] = 0x20;                /* autoload from efuse */
    wr32(s->reg + R_SYS_CFG, 0x00001000);   /* B cut */
    wr32(s->reg + R_SYS_CFG1, 0x00000006);  /* CHIP_8723B */
    s->reg[R_CR] = 0xea;                    /* MAC off */
    s->reg[R_GPIO_PIN2] = 0x02;             /* radio switch on */
    s->reg[R_MULTI_FUNC + 2] = 0x04;        /* BT function enabled (bit 18) */
    s->rf[0][0x18] = 0x00001;
}

void sim_advance(rtl8723be_sim *s, uint64_t us)
{
    s->now_us += us ? us : 1;
}

uint32_t sim_read(rtl8723be_sim *s, uint32_t addr, int len)
{
    uint32_t v = 0;
    int i;

    if (addr + len > SIM_REG_SIZE)
        return 0xffffffff;

    /* status bits that are never stuck in the model */
    s->reg[0x0006] |= 0x02;                             /* power ready */
    if (!(s->reg[R_MCUFWDL] & 0x01) && s->fw_bytes_written)
        s->reg[R_MCUFWDL] |= 0x04;                      /* FWDL_CHKSUM_RPT */
    memset(s->reg + R_HMETFR, 0, 4);                    /* mailboxes read */

    /* RF read back (LSSI), path A 0x8a0/0x8b8, path B 0x8a4/0x8bc */
    if (addr == 0x8a0 || addr == 0x8b8)
        wr32(s->reg + addr, s->rf[0][s->rf_read_addr[0]]);
    if (addr == 0x8a4 || addr == 0x8bc)
        wr32(s->reg + addr, s->rf[1][s->rf_read_addr[1]]);

    for (i = 0; i < len; i++)
        v |= (uint32_t)s->reg[addr + i] << (8 * i);
    return v;
}

void sim_write(rtl8723be_sim *s, uint32_t addr, uint32_t val, int len)
{
    uint32_t a;
    int i;

    if (addr + len > SIM_REG_SIZE)
        return;
    for (i = 0; i < len; i++)
        s->reg[addr + i] = (uint8_t)(val >> (8 * i));
    a = addr & ~3u;

    /* firmware download window */
    if (addr >= R_FW_START && addr < R_FW_START + 0x1000)
    {
        unsigned int page = s->reg[R_MCUFWDL + 2] & 7;

        for (i = 0; i < len; i++)
            s->fwmem[page * 4096 + addr - R_FW_START + i] = (uint8_t)(val >> (8 * i));
        s->fw_bytes_written += len;
        return;
    }

    switch (a)
    {
    case R_APS_FSMCO:
        /* APFM_ONMAC / APFM_OFF complete at once */
        s->reg[0x0005] &= ~0x03;
        break;
    case R_EFUSE_CTRL:
        if (addr + len > R_EFUSE_CTRL + 3 && !(s->reg[R_EFUSE_CTRL + 3] & 0x80))
        {
            unsigned int ea = s->reg[R_EFUSE_CTRL + 1] |
                              ((s->reg[R_EFUSE_CTRL + 2] & 3) << 8);

            s->reg[R_EFUSE_CTRL] = ea < sizeof(s->efuse) ? s->efuse[ea] : 0xff;
            s->reg[R_EFUSE_CTRL + 3] |= 0x80;
        }
        break;
    case R_MCUFWDL:
        if (addr <= R_MCUFWDL && (s->reg[R_MCUFWDL] & 0x01))
            s->fw_bytes_written = 0;            /* download (re)started */
        if (addr <= R_MCUFWDL && (s->reg[R_MCUFWDL] & 0x02) && s->fw_bytes_written)
        {
            s->reg[R_MCUFWDL] |= 0x40;          /* WINTINI_RDY */
            s->fw_running = 1;
        }
        break;
    case R_HMEBOX0: case R_HMEBOX0 + 4: case R_HMEBOX0 + 8: case R_HMEBOX0 + 12:
        s->h2c_count++;
        break;
    case R_LLT_INIT:
        s->reg[R_LLT_INIT + 3] &= 0x3f;         /* LLT_OP done */
        break;
    case R_TDECTRL:
        if (addr <= R_TDECTRL + 2 && addr + len > R_TDECTRL + 2 &&
            (val >> (8 * (R_TDECTRL + 2 - addr))) & 1)
            s->reg[R_TDECTRL + 2] &= ~0x01;     /* BCN_VALID: write 1 to clear */
        break;
    case R_PCIE_CTRL:
    {
        unsigned int q;
        uint8_t kick = s->reg[R_PCIE_CTRL];

        s->reg[R_PCIE_CTRL] = 0;
        for (q = 0; q < 8; q++)
            if (kick & (1u << q))
                sim_tx_queue(s, q);
        break;
    }
    case R_HISR:
    case 0x00bc:    /* HISRE */
        /* write 1 to clear: the bytes just written were the bits to clear */
        for (i = 0; i < len; i++)
            s->reg[addr + i] = 0;
        break;
    case R_CAMCMD:
    {
        uint32_t cmd = rd32(s->reg + R_CAMCMD);

        if (cmd & (1u << 16))
        {
            unsigned int ca = cmd & 0xff;

            if (ca < 32 * 8)
                s->cam[ca / 8][ca % 8] = rd32(s->reg + R_CAMWRITE);
        }
        if (cmd & (1u << 30))                   /* clear all */
            memset(s->cam, 0, sizeof(s->cam));
        s->reg[R_CAMCMD + 3] &= 0x7f;
        break;
    }
    case 0x0840: case 0x0844:                   /* LSSI write, path A/B */
    {
        uint32_t v = rd32(s->reg + a);

        s->rf[a == 0x844][(v >> 20) & 0xff] = v & 0xfffff;
        break;
    }
    case 0x0824: case 0x082c:                   /* HSSI parameter 2 */
    {
        /* the read address is taken on the rising edge of LSSI_READ_EDGE */
        uint32_t v = rd32(s->reg + a);
        int p = a == 0x82c;

        if ((v & (1u << 31)) && !s->rf_read_edge[p])
            s->rf_read_addr[p] = (v >> 23) & 0xff;
        s->rf_read_edge[p] = !!(v & (1u << 31));
        break;
    }
    default:
        break;
    }
}
