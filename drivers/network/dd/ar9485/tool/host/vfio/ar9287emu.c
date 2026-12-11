/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     A PCI AR9227 (AR9287 PCI, 168C:002D) for QEMU, over vfio-user.
 *
 * There is no QEMU model of any ath9k part, so this is one, small enough to
 * be wrong only in obvious ways.  It serves stock QEMU's vfio-user-pci
 * device through libvfio-user and stands in for the card and for an open
 * access point on channel 6 behind it:
 *
 *   - BAR0 is the 64 KiB register file.  The registers that answer back are
 *     the ones the host test (../ath9k/ar9287test.c) simulates: AR_SREV, the
 *     RTC status, the serial EEPROM behind AR_EEPROM_STATUS_DATA and the AGC
 *     calibration bits.  Everything else reads back what was written.
 *   - Receive walks the AR5416 descriptor list from AR_RXDP the way the
 *     chip does: fill the descriptor, set AR_RxDone, follow ds_link; at the
 *     end of the list, hold the last descriptor and re-read its link.
 *   - Transmit walks QCU 0 from AR_QTXDP on every AR_Q_TXE write, writes the
 *     completion into the descriptor (AR_TxDone, AR_FrmXmitOK) and holds the
 *     last descriptor in the same way.
 *   - The access point (SSID "ar9227emu", channel 6, open) beacons every
 *     102.4 ms while the synthesiser is on 2437 MHz, answers probe requests,
 *     open authentication and association, and on the data path ARP, DHCP
 *     (10.92.0.50/24, router 10.92.0.1) and ping to 10.92.0.1.
 *
 * Guest RAM must be shared with this process (memory-backend-memfd,
 * share=on): DMA goes through the mapping, as in the dbcemu model this
 * borrows its plumbing from.
 *
 * Build: see build.sh beside this file.  Usage:
 *   ar9287emu [-v] [-r REV] <vfio-user socket> <eeprom.bin>
 * eeprom.bin is 0x400 little-endian words; ../ath9k/ar9287test -eeprom
 * writes one.
 */

#define _GNU_SOURCE
#include <err.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>

#include "libvfio-user.h"

#define BAR0_SIZE           0x10000
#define EEP_WORDS           0x400

/* Registers (ath9k reg.h / ar9002_phy.h) */
#define AR_CR               0x0008
#define AR_CR_RXE           0x00000004
#define AR_CR_RXD           0x00000020
#define AR_RXDP             0x000c
#define AR_Q0_TXDP          0x0800
#define AR_Q_TXE            0x0840
#define AR_Q_TXD            0x0880
#define AR_EEPROM_BASE      0x2000
#define AR_SREV             0x4020
#define AR_EEPROM_STATUS    0x407c
#define AR_RTC_STATUS       0x7044
#define AR_TSF_L32          0x804c
#define AR_TSF_U32          0x8050
#define AR_PHY_AGC_CONTROL  0x9860
#define AR_PHY_SYNTH_CONTROL 0x9874

/* AR5416 descriptor words (mac.h struct ar5416_desc), as byte offsets */
#define DS_LINK             0x00
#define DS_DATA             0x04
#define DS_CTL0             0x08
#define DS_CTL1             0x0c
#define DS_RXSTATUS(n)      (0x10 + 4 * (n))
#define DS_TXSTATUS(n)      (0x10 + 40 + 4 * (n))
#define DS_SIZE             0x60

#define AR_BufLen           0x00000fff
#define AR_FrameLen         0x00000fff
#define AR_NoAck            0x01000000
#define AR_FrmXmitOK        0x00000001
#define AR_TxDone           0x00000001
#define AR_RxDone           0x00000001
#define AR_RxFrameOK        0x00000002

#define AP_CHANNEL          6
#define AP_FREQ             2437
#define AP_SSID             "ar9227emu"

static const uint8_t ApMac[6] = { 0x02, 0xa9, 0x22, 0x70, 0x00, 0x01 };
static const uint8_t Broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
static const uint8_t RouterIp[4] = { 10, 92, 0, 1 };
static const uint8_t StaIp[4] = { 10, 92, 0, 50 };

static vfu_ctx_t *ctx;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t regs[BAR0_SIZE / 4];
static uint16_t eeprom[EEP_WORDS];
static uint32_t eep_status, srev;
static bool verbose;
static uint64_t tsf_base;

/* DMA engines */
static uint32_t rx_next, rx_held;       /* next descriptor; last one filled */
static bool rx_enabled;
static uint32_t tx_next, tx_held;
static unsigned freq_mhz;

/* The access point's view of the station */
static uint8_t sta_mac[6];
static bool sta_known, sta_associated;
static uint16_t ap_seq;
static unsigned long stats_rx, stats_tx, stats_drop, stats_beacons;

#define LOG(...) do { printf("ar9287emu: " __VA_ARGS__); fflush(stdout); } while (0)
#define VLOG(...) do { if (verbose) LOG(__VA_ARGS__); } while (0)

static uint64_t
now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* ---- guest memory ---- */

static int
dma(uint64_t addr, void *buf, size_t len, bool write)
{
    char sgbuf[8][64];
    dma_sg_t *sg = (dma_sg_t *)sgbuf;
    struct iovec iov[8];
    uint8_t *p = buf;
    int n;

    if (dma_sg_size() > sizeof(sgbuf[0]))
        errx(EXIT_FAILURE, "dma_sg_t too big");
    n = vfu_addr_to_sgl(ctx, (vfu_dma_addr_t)(uintptr_t)addr, len, sg, 8,
                        write ? PROT_READ | PROT_WRITE : PROT_READ);
    if (n < 0 || vfu_sgl_get(ctx, sg, iov, n, 0) < 0) {
        LOG("DMA %s %#llx+%#zx: guest memory not mapped\n",
            write ? "write" : "read", (unsigned long long)addr, len);
        return -1;
    }
    for (int i = 0; i < n; p += iov[i].iov_len, i++) {
        if (write)
            memcpy(iov[i].iov_base, p, iov[i].iov_len);
        else
            memcpy(p, iov[i].iov_base, iov[i].iov_len);
    }
    if (write)
        vfu_sgl_mark_dirty(ctx, sg, n);
    vfu_sgl_put(ctx, sg, iov, n);
    return 0;
}

static uint32_t
dma_rd32(uint32_t addr)
{
    uint32_t v = 0;
    dma(addr, &v, 4, false);
    return v;
}

static void
dma_wr32(uint32_t addr, uint32_t v)
{
    dma(addr, &v, 4, true);
}

/* ---- frames toward the station ---- */

struct pending {
    uint64_t due;
    size_t len;
    uint8_t data[1600];
};
#define PENDING_MAX 64
static struct pending pending[PENDING_MAX];
static unsigned pending_count;

static uint32_t
crc32_ieee(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffff;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xedb88320 & -(c & 1));
    }
    return ~c;
}

/* Hand one frame (without FCS) to the receive engine.  Returns false when
 * the guest has no descriptor for it, which on the air is a lost frame. */
static bool
rx_deliver(const uint8_t *frame, size_t len)
{
    uint8_t buf[1600 + 4];
    uint32_t desc, ctl1, data, crc;

    if (!rx_enabled)
        return false;
    if (rx_next == 0 && rx_held != 0)
        rx_next = dma_rd32(rx_held + DS_LINK);
    if (rx_next == 0)
        return false;
    desc = rx_next;
    if (dma_rd32(desc + DS_RXSTATUS(8)) & AR_RxDone) {
        VLOG("RX descriptor %#x still done; overrun\n", desc);
        return false;
    }
    ctl1 = dma_rd32(desc + DS_CTL1);
    data = dma_rd32(desc + DS_DATA);
    memcpy(buf, frame, len);
    crc = crc32_ieee(frame, len);
    memcpy(buf + len, &crc, 4);
    if (len + 4 > (ctl1 & AR_BufLen)) {
        LOG("RX buffer %u bytes too small for %zu\n", ctl1 & AR_BufLen, len + 4);
        return false;
    }
    dma(data, buf, len + 4, true);
    {
        uint32_t st[9] = { 0 };
        st[0] = 0x0b000000 | 40;            /* rate 0x0b (6M OFDM), RSSI ant0 */
        st[1] = (uint32_t)(len + 4);        /* AR_DataLen, counts the FCS */
        st[4] = (uint32_t)40 << 24;         /* AR_RxRSSICombined */
        st[8] = AR_RxDone | AR_RxFrameOK;
        /* status8 last: AR_RxDone publishes the rest */
        dma(desc + DS_RXSTATUS(0), st, 8 * 4, true);
        __sync_synchronize();
        dma_wr32(desc + DS_RXSTATUS(8), st[8]);
    }
    rx_held = desc;
    rx_next = dma_rd32(desc + DS_LINK);
    stats_rx++;
    return true;
}

static void
queue_frame(const uint8_t *frame, size_t len, unsigned delay_us)
{
    if (pending_count == PENDING_MAX || len > sizeof(pending[0].data)) {
        stats_drop++;
        return;
    }
    pending[pending_count].due = now_us() + delay_us;
    pending[pending_count].len = len;
    memcpy(pending[pending_count].data, frame, len);
    pending_count++;
}

static void
flush_pending(void)
{
    uint64_t t = now_us();
    unsigned i = 0;

    while (i < pending_count) {
        if (pending[i].due > t) {
            i++;
            continue;
        }
        if (freq_mhz != AP_FREQ || !rx_deliver(pending[i].data, pending[i].len))
            stats_drop++;
        memmove(&pending[i], &pending[i + 1],
                (pending_count - i - 1) * sizeof(pending[0]));
        pending_count--;
    }
}

/* ---- the access point ---- */

static size_t
mgmt_header(uint8_t *f, uint8_t subtype, const uint8_t *da)
{
    f[0] = (uint8_t)(subtype << 4);
    f[1] = 0;
    f[2] = f[3] = 0;
    memcpy(f + 4, da, 6);
    memcpy(f + 10, ApMac, 6);
    memcpy(f + 16, ApMac, 6);
    f[22] = (uint8_t)(ap_seq << 4);
    f[23] = (uint8_t)(ap_seq >> 4);
    ap_seq = (ap_seq + 1) & 0xfff;
    return 24;
}

static size_t
add_rates(uint8_t *p)
{
    static const uint8_t rates[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24,
                                     50, 4, 0x30, 0x48, 0x60, 0x6c };
    memcpy(p, rates, sizeof(rates));
    return sizeof(rates);
}

static size_t
bss_body(uint8_t *p, bool beacon)
{
    uint64_t tsf = now_us() - tsf_base;
    size_t n = 0;

    memcpy(p, &tsf, 8);
    n += 8;
    p[n++] = 100;                       /* beacon interval, TU */
    p[n++] = 0;
    p[n++] = 0x21;                      /* ESS, short preamble */
    p[n++] = 0x04;                      /* short slot */
    p[n++] = 0;
    p[n++] = sizeof(AP_SSID) - 1;
    memcpy(p + n, AP_SSID, sizeof(AP_SSID) - 1);
    n += sizeof(AP_SSID) - 1;
    n += add_rates(p + n);
    p[n++] = 3;                         /* DS parameter set */
    p[n++] = 1;
    p[n++] = AP_CHANNEL;
    if (beacon) {
        static const uint8_t tim[] = { 5, 4, 0, 1, 0, 0 };
        memcpy(p + n, tim, sizeof(tim));
        n += sizeof(tim);
    }
    return n;
}

static void
send_beacon(void)
{
    uint8_t f[256];
    size_t n = mgmt_header(f, 8, Broadcast);
    n += bss_body(f + n, true);
    if (freq_mhz == AP_FREQ && rx_deliver(f, n))
        stats_beacons++;
}

/* A data frame from the AP to the station, LLC/SNAP-encapsulated. */
static void
send_data(const uint8_t *da, const uint8_t *sa, uint16_t ethertype,
          const uint8_t *payload, size_t len)
{
    uint8_t f[1600];
    size_t n = 0;

    if (len + 32 > sizeof(f))
        return;
    f[0] = 0x08;
    f[1] = 0x02;                        /* FromDS */
    f[2] = f[3] = 0;
    memcpy(f + 4, da, 6);
    memcpy(f + 10, ApMac, 6);
    memcpy(f + 16, sa, 6);
    f[22] = (uint8_t)(ap_seq << 4);
    f[23] = (uint8_t)(ap_seq >> 4);
    ap_seq = (ap_seq + 1) & 0xfff;
    n = 24;
    memcpy(f + n, "\xaa\xaa\x03\x00\x00\x00", 6);
    n += 6;
    f[n++] = (uint8_t)(ethertype >> 8);
    f[n++] = (uint8_t)ethertype;
    memcpy(f + n, payload, len);
    n += len;
    queue_frame(f, n, 2000);
}

static uint16_t
ip_checksum(const uint8_t *p, size_t n)
{
    uint32_t s = 0;
    for (size_t i = 0; i + 1 < n; i += 2)
        s += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (n & 1)
        s += (uint32_t)p[n - 1] << 8;
    while (s >> 16)
        s = (s & 0xffff) + (s >> 16);
    return (uint16_t)~s;
}

static size_t
ip_header(uint8_t *ip, const uint8_t *src, const uint8_t *dst, uint8_t proto, size_t payload)
{
    static uint16_t id;
    size_t total = 20 + payload;
    uint16_t c;

    memset(ip, 0, 20);
    ip[0] = 0x45;
    ip[2] = (uint8_t)(total >> 8);
    ip[3] = (uint8_t)total;
    ip[4] = (uint8_t)(id >> 8);
    ip[5] = (uint8_t)id++;
    ip[8] = 64;
    ip[9] = proto;
    memcpy(ip + 12, src, 4);
    memcpy(ip + 16, dst, 4);
    c = ip_checksum(ip, 20);
    ip[10] = (uint8_t)(c >> 8);
    ip[11] = (uint8_t)c;
    return 20;
}

static void
handle_dhcp(const uint8_t *bootp, size_t len)
{
    uint8_t out[600], *b;
    const uint8_t *opt;
    uint8_t type = 0;
    size_t n;

    if (len < 240 || bootp[0] != 1 || memcmp(bootp + 236, "\x63\x82\x53\x63", 4))
        return;
    for (opt = bootp + 240; opt < bootp + len && *opt != 255;) {
        if (*opt == 0) { opt++; continue; }
        if (opt + 2 > bootp + len) break;
        if (opt[0] == 53 && opt[1] >= 1) type = opt[2];
        opt += 2 + opt[1];
    }
    if (type != 1 && type != 3)
        return;
    LOG("DHCP %s from %02x:%02x:%02x:%02x:%02x:%02x\n",
        type == 1 ? "DISCOVER" : "REQUEST",
        bootp[28], bootp[29], bootp[30], bootp[31], bootp[32], bootp[33]);

    b = out + 28;                       /* after the IP and UDP headers */
    memset(b, 0, 300);
    b[0] = 2;                           /* BOOTREPLY */
    b[1] = 1;
    b[2] = 6;
    memcpy(b + 4, bootp + 4, 4);        /* xid */
    memcpy(b + 10, bootp + 10, 2);      /* flags */
    memcpy(b + 16, StaIp, 4);           /* yiaddr */
    memcpy(b + 20, RouterIp, 4);        /* siaddr */
    memcpy(b + 28, bootp + 28, 16);     /* chaddr */
    memcpy(b + 236, "\x63\x82\x53\x63", 4);
    n = 240;
    b[n++] = 53; b[n++] = 1; b[n++] = type == 1 ? 2 : 5;   /* OFFER / ACK */
    b[n++] = 54; b[n++] = 4; memcpy(b + n, RouterIp, 4); n += 4;
    b[n++] = 51; b[n++] = 4; memcpy(b + n, "\x00\x00\x0e\x10", 4); n += 4;
    b[n++] = 1;  b[n++] = 4; memcpy(b + n, "\xff\xff\xff\x00", 4); n += 4;
    b[n++] = 3;  b[n++] = 4; memcpy(b + n, RouterIp, 4); n += 4;
    b[n++] = 6;  b[n++] = 4; memcpy(b + n, RouterIp, 4); n += 4;
    b[n++] = 255;
    if (n < 300) n = 300;

    /* UDP 67 -> 68, broadcast: the client has no address yet */
    {
        uint8_t *u = out + 20;
        size_t ulen = 8 + n;
        u[0] = 0; u[1] = 67; u[2] = 0; u[3] = 68;
        u[4] = (uint8_t)(ulen >> 8); u[5] = (uint8_t)ulen;
        u[6] = u[7] = 0;                /* no UDP checksum */
        ip_header(out, RouterIp, (const uint8_t *)"\xff\xff\xff\xff", 17, ulen);
        send_data(Broadcast, ApMac, 0x0800, out, 20 + ulen);
    }
    if (type == 3)
        LOG("DHCP ACK: 10.92.0.50/24 router 10.92.0.1\n");
}

static void
handle_ipv4(const uint8_t *ip, size_t len)
{
    size_t ihl;

    if (len < 20 || (ip[0] >> 4) != 4)
        return;
    ihl = (size_t)(ip[0] & 15) * 4;
    if (ihl < 20 || len < ihl)
        return;
    if (ip[9] == 17 && len >= ihl + 8) {
        const uint8_t *u = ip + ihl;
        if (u[2] == 0 && u[3] == 67)
            handle_dhcp(u + 8, len - ihl - 8);
        return;
    }
    if (ip[9] == 1 && len >= ihl + 8 && ip[ihl] == 8 && !memcmp(ip + 16, RouterIp, 4)) {
        /* ICMP echo request to the router */
        uint8_t out[1500];
        size_t icmp = len - ihl;
        uint16_t c;

        if (20 + icmp > sizeof(out))
            return;
        memcpy(out + 20, ip + ihl, icmp);
        out[20] = 0;
        out[22] = out[23] = 0;
        c = ip_checksum(out + 20, icmp);
        out[22] = (uint8_t)(c >> 8);
        out[23] = (uint8_t)c;
        ip_header(out, RouterIp, ip + 12, 1, icmp);
        LOG("ICMP echo request %u from %u.%u.%u.%u, replying\n",
            (unsigned)(ip[ihl + 6] << 8 | ip[ihl + 7]), ip[12], ip[13], ip[14], ip[15]);
        send_data(sta_mac, ApMac, 0x0800, out, 20 + icmp);
    }
}

static void
handle_arp(const uint8_t *a, size_t len)
{
    uint8_t out[28];

    if (len < 28 || a[7] != 1)          /* requests only */
        return;
    if (memcmp(a + 24, RouterIp, 4))
        return;                         /* not the router: nobody answers */
    memcpy(out, a, 6);
    out[6] = 0; out[7] = 2;
    memcpy(out + 8, ApMac, 6);
    memcpy(out + 14, RouterIp, 4);
    memcpy(out + 18, a + 8, 6);
    memcpy(out + 24, a + 14, 4);
    LOG("ARP who-has 10.92.0.1, replying\n");
    send_data(a + 8, ApMac, 0x0806, out, 28);
}

/* A frame the station put on the air. */
static void
ap_receive(const uint8_t *f, size_t len)
{
    uint8_t type, subtype;
    uint8_t out[512];
    size_t n;

    if (len < 24)
        return;
    type = (f[0] >> 2) & 3;
    subtype = f[0] >> 4;

    if (type == 0) {
        bool to_us = !memcmp(f + 4, ApMac, 6);
        VLOG("TX mgmt subtype %u len %zu\n", subtype, len);
        if (subtype == 4) {             /* probe request */
            const uint8_t *ie = f + 24;
            bool match = false;
            if (len >= 26 && ie[0] == 0)
                match = ie[1] == 0 || (ie[1] == sizeof(AP_SSID) - 1 &&
                                       !memcmp(ie + 2, AP_SSID, ie[1]));
            if (!match)
                return;
            n = mgmt_header(out, 5, f + 10);
            n += bss_body(out + n, false);
            queue_frame(out, n, 1000);
            LOG("probe request on %u MHz, %s\n", freq_mhz,
                freq_mhz == AP_FREQ ? "answering" : "off channel");
        } else if (subtype == 11 && to_us && len >= 30) {       /* auth */
            memcpy(sta_mac, f + 10, 6);
            sta_known = true;
            n = mgmt_header(out, 11, sta_mac);
            out[n++] = 0; out[n++] = 0; /* open system */
            out[n++] = 2; out[n++] = 0; /* transaction 2 */
            out[n++] = 0; out[n++] = 0; /* success */
            queue_frame(out, n, 1000);
            LOG("authentication from %02x:%02x:%02x:%02x:%02x:%02x (alg %u), accepting\n",
                sta_mac[0], sta_mac[1], sta_mac[2], sta_mac[3], sta_mac[4], sta_mac[5], f[24]);
        } else if ((subtype == 0 || subtype == 2) && to_us) {   /* (re)assoc */
            n = mgmt_header(out, subtype + 1, f + 10);
            out[n++] = 0x21; out[n++] = 0x04;       /* capability */
            out[n++] = 0; out[n++] = 0;             /* success */
            out[n++] = 0x01; out[n++] = 0xc0;       /* AID 1 */
            n += add_rates(out + n);
            queue_frame(out, n, 1000);
            sta_associated = true;
            LOG("association request, AID 1\n");
        } else if (subtype == 10 || subtype == 12) {
            LOG("%s from the station, reason %u\n",
                subtype == 10 ? "disassociation" : "deauthentication",
                len >= 26 ? (unsigned)(f[24] | f[25] << 8) : 0);
            sta_associated = false;
        }
        return;
    }

    if (type == 2 && (f[1] & 0x01) && len >= 32) {   /* data, ToDS */
        size_t hdr = (subtype & 8) ? 26 : 24;       /* QoS data */
        const uint8_t *llc = f + hdr;
        uint16_t et;

        if (f[1] & 0x40) {
            LOG("protected data frame on an open network\n");
            return;
        }
        if (len < hdr + 8 || memcmp(llc, "\xaa\xaa\x03\x00\x00\x00", 6))
            return;
        et = (uint16_t)(llc[6] << 8 | llc[7]);
        VLOG("TX data ethertype %#06x len %zu\n", et, len);
        if (et == 0x0806)
            handle_arp(llc + 8, len - hdr - 8);
        else if (et == 0x0800)
            handle_ipv4(llc + 8, len - hdr - 8);
    }
}

/* ---- the transmit engine (QCU 0) ---- */

static void
tx_kick(void)
{
    for (int guard = 0; guard < 256; guard++) {
        uint32_t desc, ctl0, ctl1, data;
        uint8_t frame[4096];
        size_t blen;

        if (tx_next == 0 && tx_held != 0)
            tx_next = dma_rd32(tx_held + DS_LINK);
        if (tx_next == 0)
            return;
        desc = tx_next;
        if (dma_rd32(desc + DS_TXSTATUS(9)) & AR_TxDone) {
            /* Already sent: a stale link, which ath9k never makes. */
            LOG("TX descriptor %#x is already done\n", desc);
            tx_held = desc;
            tx_next = dma_rd32(desc + DS_LINK);
            continue;
        }
        ctl0 = dma_rd32(desc + DS_CTL0);
        ctl1 = dma_rd32(desc + DS_CTL1);
        data = dma_rd32(desc + DS_DATA);
        blen = ctl1 & AR_BufLen;
        if (blen > sizeof(frame))
            blen = sizeof(frame);
        dma(data, frame, blen, false);
        VLOG("TX desc %#x buf %zu framelen %u%s\n", desc, blen, ctl0 & AR_FrameLen,
             (ctl1 & AR_NoAck) ? " noack" : "");
        stats_tx++;
        ap_receive(frame, blen);

        {
            uint32_t st[10] = { 0 };
            st[1] = AR_FrmXmitOK;
            st[9] = AR_TxDone;
            dma(desc + DS_TXSTATUS(0), st, 9 * 4, true);
            __sync_synchronize();
            dma_wr32(desc + DS_TXSTATUS(9), st[9]);
        }
        tx_held = desc;
        tx_next = dma_rd32(desc + DS_LINK);
    }
}

/* ---- BAR0 ---- */

static uint32_t
reg_read(uint32_t off)
{
    if (off == AR_SREV)
        return srev;
    if (off == AR_RTC_STATUS)
        return 0x2;                     /* AR_RTC_STATUS_ON */
    if (off >= AR_EEPROM_BASE && off < AR_EEPROM_BASE + EEP_WORDS * 4) {
        eep_status = eeprom[(off - AR_EEPROM_BASE) / 4];
        return 0;
    }
    if (off == AR_EEPROM_STATUS)
        return eep_status;              /* BUSY and PROT_ACCESS clear */
    if (off == AR_TSF_L32)
        return (uint32_t)(now_us() - tsf_base);
    if (off == AR_TSF_U32)
        return (uint32_t)((now_us() - tsf_base) >> 32);
    if (off == AR_CR)
        return rx_enabled ? AR_CR_RXE : 0;
    if (off == AR_Q_TXE)
        return 0;                       /* nothing left pending */
    return regs[off / 4];
}

static void
reg_write(uint32_t off, uint32_t v)
{
    switch (off) {
    case AR_PHY_AGC_CONTROL:
        v &= ~0x3u;                     /* CAL and NF finish at once */
        break;
    case AR_PHY_SYNTH_CONTROL: {
        unsigned f = (unsigned)(((uint64_t)(v & 0x00ffffff) * 15 + 32768) >> 16);
        if (f != freq_mhz)
            VLOG("synthesiser on %u MHz\n", f);
        if (f != freq_mhz && f == AP_FREQ)
            LOG("tuned to %u MHz (the AP's channel)\n", f);
        freq_mhz = f;
        break;
    }
    case AR_CR:
        if (v & AR_CR_RXD) {
            rx_enabled = false;
        } else if (v & AR_CR_RXE) {
            if (!rx_enabled)
                VLOG("RX enabled, RXDP %#x\n", rx_next);
            rx_enabled = true;
        }
        break;
    case AR_RXDP:
        rx_next = v;
        rx_held = 0;
        VLOG("AR_RXDP = %#x\n", v);
        break;
    case AR_Q0_TXDP:
        tx_next = v;
        tx_held = 0;
        break;
    case AR_Q_TXE:
        regs[off / 4] = v;
        if (v & 1)
            tx_kick();
        return;
    case AR_Q_TXD:
        break;
    }
    regs[off / 4] = v;
}

static ssize_t
bar0_access(vfu_ctx_t *c, char *buf, size_t count, loff_t offset, bool is_write)
{
    uint32_t v;
    (void)c;

    if (offset < 0 || (size_t)offset + count > BAR0_SIZE || count != 4 || (offset & 3)) {
        LOG("unsupported BAR0 access %#llx/%zu\n", (unsigned long long)offset, count);
        if (!is_write)
            memset(buf, 0, count);
        return count;
    }
    pthread_mutex_lock(&lock);
    if (is_write) {
        memcpy(&v, buf, 4);
        reg_write((uint32_t)offset, v);
    } else {
        v = reg_read((uint32_t)offset);
        memcpy(buf, &v, 4);
    }
    pthread_mutex_unlock(&lock);
    return count;
}

/* ---- the air: beacons, delayed replies ---- */

static void *
air_thread(void *arg)
{
    uint64_t next_beacon = 0, next_stats = 0;
    (void)arg;

    for (;;) {
        uint64_t t;
        usleep(2000);
        t = now_us();
        pthread_mutex_lock(&lock);
        flush_pending();
        if (t >= next_beacon) {
            send_beacon();
            next_beacon = t + 102400;
        }
        if (t >= next_stats) {
            if (next_stats)
                LOG("stats: %lu frames to the guest (%lu beacons), %lu from it, "
                    "%lu lost, on %u MHz, rx %s, %s\n", stats_rx, stats_beacons,
                    stats_tx, stats_drop, freq_mhz, rx_enabled ? "on" : "off",
                    sta_associated ? "associated" : "not associated");
            next_stats = t + 30000000;
        }
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

/* ---- vfio-user plumbing ---- */

static void
dma_register(vfu_ctx_t *c, vfu_dma_info_t *info)
{
    (void)c;
    VLOG("DMA region %#llx+%#zx %s\n", (unsigned long long)(uintptr_t)info->iova.iov_base,
         info->iova.iov_len, info->vaddr ? "mapped" : "not mappable");
}

static void dma_unregister(vfu_ctx_t *c, vfu_dma_info_t *i) { (void)c; (void)i; }

static void
reset_state(void)
{
    memset(regs, 0, sizeof(regs));
    rx_next = rx_held = tx_next = tx_held = 0;
    rx_enabled = false;
    pending_count = 0;
    sta_associated = false;
}

static int
device_reset(vfu_ctx_t *c, vfu_reset_type_t type)
{
    (void)c;
    LOG("device reset (%d)\n", type);
    pthread_mutex_lock(&lock);
    reset_state();
    pthread_mutex_unlock(&lock);
    return 0;
}

static void
log_cb(vfu_ctx_t *c, int level, const char *msg)
{
    (void)c; (void)level;
    fprintf(stderr, "libvfio-user: %s\n", msg);
}

int
main(int argc, char *argv[])
{
    unsigned rev = 2;                   /* AR9287 1.2 */
    FILE *f;
    int opt;
    pthread_t th;
    vfu_pci_config_space_t *cfg;

    while ((opt = getopt(argc, argv, "vr:")) != -1) {
        if (opt == 'v') verbose = true;
        else if (opt == 'r') rev = (unsigned)strtoul(optarg, NULL, 0);
        else goto usage;
    }
    if (argc - optind != 2) {
usage:
        errx(EXIT_FAILURE, "usage: %s [-v] [-r REV] <vfio-user socket> <eeprom.bin>", argv[0]);
    }
    f = fopen(argv[optind + 1], "rb");
    if (!f || fread(eeprom, sizeof(eeprom), 1, f) != 1)
        err(EXIT_FAILURE, "%s", argv[optind + 1]);
    fclose(f);

    /* AR_SREV for a PCI AR9287 (ar9287test.c MakeSrev) */
    srev = (0x180u << 12) | (rev << 8) | 0x2000 | 0xff;   /* HOST_MODE: PCI */
    tsf_base = now_us();
    reset_state();
    setvbuf(stdout, NULL, _IOLBF, 0);

    ctx = vfu_create_ctx(VFU_TRANS_SOCK, argv[optind], 0, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx) err(EXIT_FAILURE, "vfu_create_ctx");
    vfu_setup_log(ctx, log_cb, verbose ? LOG_DEBUG : LOG_ERR);
    if (vfu_pci_init(ctx, VFU_PCI_TYPE_CONVENTIONAL, PCI_HEADER_TYPE_NORMAL, 0) < 0)
        err(EXIT_FAILURE, "vfu_pci_init");
    /* TP-LINK TL-WN851ND: PCI\VEN_168C&DEV_002D&SUBSYS_0300168C&REV_01 */
    vfu_pci_set_id(ctx, 0x168c, 0x002d, 0x168c, 0x0300);
    vfu_pci_set_class(ctx, 0x02, 0x80, 0x00);
    cfg = vfu_pci_get_config_space(ctx);
    cfg->hdr.rid = 0x01;
    cfg->hdr.intr.ipin = 1;
    if (vfu_setup_region(ctx, VFU_PCI_DEV_BAR0_REGION_IDX, BAR0_SIZE, bar0_access,
                         VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM, NULL, 0, -1, 0) < 0)
        err(EXIT_FAILURE, "BAR0");
    if (vfu_setup_device_nr_irqs(ctx, VFU_DEV_INTX_IRQ, 1) < 0)
        err(EXIT_FAILURE, "irqs");
    if (vfu_setup_device_dma(ctx, LIBVFIO_USER_MAX_DMA_REGIONS, dma_register, dma_unregister) < 0)
        err(EXIT_FAILURE, "dma");
    if (vfu_setup_device_reset_cb(ctx, device_reset) < 0)
        err(EXIT_FAILURE, "reset cb");
    if (vfu_realize_ctx(ctx) < 0) err(EXIT_FAILURE, "realize");

    LOG("AR9227 (AR_SREV %#x), AP \"%s\" on channel %d; waiting for QEMU on %s\n",
        srev, AP_SSID, AP_CHANNEL, argv[optind]);
    if (vfu_attach_ctx(ctx) < 0) err(EXIT_FAILURE, "attach");
    LOG("attached\n");

    if (pthread_create(&th, NULL, air_thread, NULL))
        errx(EXIT_FAILURE, "pthread_create");
    for (;;) {
        if (vfu_run_ctx(ctx) < 0) {
            if (errno == EINTR) continue;
            if (errno == ENOTCONN) { LOG("QEMU disconnected\n"); break; }
            err(EXIT_FAILURE, "vfu_run_ctx");
        }
    }
    vfu_destroy_ctx(ctx);
    return 0;
}
