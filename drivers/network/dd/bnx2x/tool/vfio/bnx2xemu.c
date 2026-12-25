/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     A BCM57810 (14E4:168E) for QEMU, over vfio-user
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * There is no QEMU model of any bnx2x chip, and real hardware was not
 * available, so this is one, at the level a driver sees the chip. It serves
 * stock QEMU's vfio-user-pci device through libvfio-user, with Linux bnx2x's
 * headers (../../linux) for every register address and structure, and the
 * same firmware file the driver loads, for the storms' RAM layout (IRO).
 *
 *   - BAR0 (8 MB) is the register file. Most registers read back what was
 *     written; the ones that do something are modelled: the bootcode's
 *     mailbox and pulse in shmem, the hardware locks, the reset registers,
 *     the DMAE engine (GRC <-> host memory, with completions), the IGU
 *     (status block acks, the SISR, attention bits, cleanup) and the
 *     "init done" and usage-counter registers a driver polls.
 *   - The storms are replaced by C: the slow path queue (SPQ) is read when
 *     its producer moves, each ramrod is carried out (function start/stop,
 *     client setup, halt, terminate, CFC delete, classification, filter
 *     and RSS rules) and completed on the event queue or the RCQ, with the
 *     status block index updated and the interrupt raised the way the
 *     firmware does.
 *   - Transmit reads the Tx BD ring from the doorbell in BAR2: start BD,
 *     parsing BD, data BDs, next-page BDs, and reports the packet consumer in
 *     the queue's status block. It does what the BD flags ask: IP and
 *     TCP/UDP checksums (v4 and v6, from the seed in the checksum field, as
 *     the chip does), 802.1Q tag insertion, and large sends (SW_LSO: the
 *     IP length, ID and checksum, the sequence numbers and flags of each
 *     segment), and checks the BDs against the rules Linux keeps (at most
 *     MAX_FETCH_BD, headers alone in the first BD of a large send, the
 *     lengths in the parsing BD and total_pkt_bytes).
 *   - Receive fills the posted Rx BDs (from the USTORM producers) and writes
 *     fast path CQEs, honouring the MAC and Rx mode rules it was given: it
 *     strips the tag if the client asked, and reports the parsing flags, the
 *     tag, and the checksums it checked.
 *   - The Warpcore PHY behind the EMAC MDIO interface is a register file
 *     whose status registers report a 10G XFI link once the driver has set
 *     the PHY up and unmasked the NIG link interrupt; the link comes as a
 *     NIG attention through the attention status block.
 *   - Behind the port is a host at 10.93.0.1, 10.93.100.1 on VLAN 100 and
 *     fd00::1: it answers ARP, DHCP (gives 10.93.0.50/24 and 10.93.100.50/24),
 *     IPv6 neighbour solicitations and ping of any size, and pings the guest
 *     once it has an address. Its UDP port 7 echoes; port 9 (UDP or TCP)
 *     answers every frame with a receipt of what arrived; TCP port 5001 is a
 *     sink that checks the stream; UDP port 9998 injects test frames (good
 *     and bad checksums, tags, edge sizes). It checks the checksums of every
 *     frame the guest sends.
 *
 * Guest RAM must be shared with this process (memory-backend-memfd,
 * share=on). Build: build.sh beside this file. Usage:
 *   bnx2xemu [-v] [-n] [-d] <vfio-user socket> <bnx2x-e2-7.13.21.0.fw>
 * -n leaves out the MSI capability (INTx only). -d never interrupts for the
 * default status block (attentions, the event queue), to test a driver's
 * fallback for lost interrupts.
 */

#define _GNU_SOURCE
#include <err.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <zlib.h>

#include "libvfio-user.h"

/* The Linux headers, as the kernel sees them on a little-endian machine */
#undef __BIG_ENDIAN
#undef __BIG_ENDIAN_BITFIELD
#ifndef __LITTLE_ENDIAN
#define __LITTLE_ENDIAN 1234
#endif
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
#include <linux/types.h>         /* __le16 and friends */
#define BIT(n) (1UL << (n))

struct iro {
    u32 base;
    u16 m1, m2, m3, size;
};
static struct { struct iro *iro_arr; } bp_s, *bp = &bp_s;
#define IRO (bp->iro_arr)

#include "bnx2x_reg.h"
#include "bnx2x_hsi.h"
#include "bnx2x_fw_defs.h"
#include "bnx2x_fw_file_hdr.h"

/* From Linux bnx2x.h */
#define HC_SP_INDEX_EQ_CONS     7
#define ATTN_NIG_FOR_FUNC       (1L << 8)
#define DMAE_SRC_PCI            0
#define DMAE_DST_PCI            1
#define DMAE_DST_GRC            2
#define MISC_REG_RESET_REG_3    (GRCBASE_MISC + 0x5a0)

#define BAR0_SIZE           0x800000
#define BAR2_SIZE           0x100000
#define BCM_PAGE            4096
#define DB_SHIFT            3

#define RX_DESC_CNT         (BCM_PAGE / sizeof(struct eth_rx_bd))
#define RCQ_DESC_CNT        (BCM_PAGE / sizeof(union eth_rx_cqe))
#define TX_DESC_CNT         (BCM_PAGE / sizeof(union eth_tx_bd_types))
#define EQ_DESC_CNT         (BCM_PAGE / sizeof(union event_ring_elem))
#define SP_DESC_CNT         (BCM_PAGE / sizeof(struct eth_spe))
#define MAX_PAGES           64
#define MAX_FETCH_BD        13          /* Linux bnx2x.h: BDs the firmware fetches of a packet */

/* Where the bootcode keeps its shared memory, in the MCP scratchpad */
#define SHMEM_BASE          0xa1000
#define SHMEM2_BASE         0xa8000

/* The SB vectors: IGU SB 0 is the default SB, 1..16 the queues' */
#define IGU_SBS             17

#define RX_PAD              2           /* placement offset of received frames */

static const uint8_t PortMac[6] = { 0x00, 0x10, 0x18, 0x57, 0x81, 0x0e };
static const uint8_t HostMac[6] = { 0x02, 0x10, 0x18, 0x00, 0x00, 0x01 };
static const uint8_t Broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
static const uint8_t HostIp[4] = { 10, 93, 0, 1 };
static const uint8_t GuestIp[4] = { 10, 93, 0, 50 };

static vfu_ctx_t *ctx;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t *regs;
static uint8_t cfgx[4096];
static bool verbose, no_msi, no_dsb_irq;
static uint8_t *fw;
static size_t fw_len;
static struct iro iro_tab[512];

#define R(a)            regs[(a) / 4]
#define LOG(...)        do { printf("bnx2xemu: " __VA_ARGS__); fflush(stdout); } while (0)
#define VLOG(...)       do { if (verbose) LOG(__VA_ARGS__); } while (0)

static uint32_t canon(uint32_t a);
static void reg_write(uint32_t a, uint32_t old, uint32_t v);
static void phy_status(void);

static uint64_t
now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* GUEST MEMORY ***************************************************************/

static int
dma(uint64_t addr, void *buf, size_t len, bool write)
{
    char sgbuf[16][64];
    dma_sg_t *sg = (dma_sg_t *)sgbuf;
    struct iovec iov[16];
    uint8_t *p = buf;
    int n;

    if (len == 0)
        return 0;
    if (dma_sg_size() > sizeof(sgbuf[0]))
        errx(EXIT_FAILURE, "dma_sg_t too big");
    n = vfu_addr_to_sgl(ctx, (vfu_dma_addr_t)(uintptr_t)addr, len, sg, 16,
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

static uint64_t
regpair(const struct regpair *r)
{
    return (uint64_t)r->hi << 32 | r->lo;
}

static uint64_t
regpair_reg(uint32_t a)
{
    /* regpair_native in storm memory: lo, then hi */
    return (uint64_t)R(a + 4) << 32 | R(a);
}

/* THE STATE ******************************************************************/

/* The bootcode */
static bool common_loaded;
static unsigned load_count;

/* IGU */
static bool sb_armed[IGU_SBS], sb_update[IGU_SBS];
static uint32_t sisr;
static uint32_t attn_bits, attn_ack;
static uint16_t attn_index;
static unsigned long irqs_sent;

/* The slow path */
static uint16_t spq_cons, eq_prod;
static uint16_t dsb_running;
static bool func_started;

/* The queue (one: cid 0) */
static struct queue {
    bool active, halted;
    uint32_t cid;
    uint8_t cl_id, qzone, fw_sb, rx_sb_index, tx_sb_index, igu_sb;
    uint16_t max_bytes_on_bd;
    uint64_t rx_pages[MAX_PAGES], rcq_pages[MAX_PAGES], tx_pages[MAX_PAGES];
    unsigned rx_npages, rcq_npages, tx_npages;
    uint16_t rx_bd_cons, rcq_prod, tx_bd_cons, tx_pkt_cons;
    uint16_t running[2];
} q;

/* Rx filtering, from the classification and filter rules */
static uint8_t ucast[8][6];
static unsigned ucast_count;
static uint16_t rx_state = ETH_FILTER_RULES_CMD_UCAST_DROP_ALL |
                           ETH_FILTER_RULES_CMD_MCAST_DROP_ALL;

/* The PHY: CL45 registers of the Warpcore */
#define PHY_SPACE 0x20
static uint16_t phy_regs[PHY_SPACE][0x10000];
static uint32_t mdio_addr[PHY_SPACE];
static bool link_up, link_signalled, cable = true;
static uint64_t link_due;

/* The network behind the port */
static uint16_t client_mtu = 1500;     /* Of the client setup ramrod */
static bool client_vlan_removal;
#define PENDING_MAX 256
#define PENDING_FRAME 9800
static struct pending {
    uint8_t data[PENDING_FRAME];
    size_t len;
    uint64_t due;
} pending[PENDING_MAX];
static unsigned pending_count;
static bool guest_has_ip;
static uint16_t ping_seq;
static uint64_t next_ping;
static unsigned long st_tx, st_rx, st_rx_drop, st_ping_in, st_ping_out_reply;

/* INTERRUPTS *****************************************************************/

static int
igu_vector(unsigned igu_sb)
{
    uint32_t v = R(IGU_REG_MAPPING_MEMORY + igu_sb * 4);
    if (!(v & IGU_REG_MAPPING_MEMORY_VALID))
        return -1;
    return (v & IGU_REG_MAPPING_MEMORY_VECTOR_MASK) >> IGU_REG_MAPPING_MEMORY_VECTOR_SHIFT;
}

static void
irq_raise(void)
{
    uint32_t conf = R(IGU_REG_PF_CONFIGURATION);

    if (!(conf & IGU_PF_CONF_FUNC_EN) ||
        !(conf & (IGU_PF_CONF_INT_LINE_EN | IGU_PF_CONF_MSI_MSIX_EN)))
        return;
    irqs_sent++;
    vfu_irq_trigger(ctx, 0);
}

static void
sb_fire(unsigned igu_sb)
{
    int vec = igu_vector(igu_sb);

    if (igu_sb >= IGU_SBS || vec < 0)
        return;
    if (sb_armed[igu_sb]) {
        sb_armed[igu_sb] = false;
        if (no_dsb_irq && vec == 0)     /* -d: the interrupt is lost */
            return;
        sisr |= 1u << vec;
        irq_raise();
    } else {
        sb_update[igu_sb] = true;
    }
}

static void
igu_ack(unsigned igu_sb, uint32_t data)
{
    unsigned op = (data & IGU_REGULAR_ENABLE_INT) >> IGU_REGULAR_ENABLE_INT_SHIFT;

    if (igu_sb >= IGU_SBS)
        return;
    if (op == IGU_INT_ENABLE) {
        if (sb_update[igu_sb]) {
            sb_update[igu_sb] = false;
            sb_armed[igu_sb] = true;
            sb_fire(igu_sb);
        } else {
            sb_armed[igu_sb] = true;
        }
    } else if (op == IGU_INT_DISABLE) {
        sb_armed[igu_sb] = false;
    }
}

/* STATUS BLOCKS **************************************************************/

static void
attn_write(bool fire)
{
    uint64_t a = (uint64_t)R(IGU_REG_ATTN_MSG_ADDR_H) << 32 | R(IGU_REG_ATTN_MSG_ADDR_L);
    struct atten_sp_status_block b;

    if (!a)
        return;
    memset(&b, 0, sizeof(b));
    b.attn_bits = attn_bits;
    b.attn_bits_ack = attn_ack;
    if (fire)
        attn_index++;
    b.attn_bits_index = attn_index;
    dma(a, &b, sizeof(b), true);
    if (fire)
        sb_fire(0);
}

static void
attn_set(uint32_t bits, bool on)
{
    uint32_t old = attn_bits;

    if (!(R(IGU_REG_PF_CONFIGURATION) & IGU_PF_CONF_ATTN_BIT_EN))
        return;
    attn_bits = on ? attn_bits | bits : attn_bits & ~bits;
    if (attn_bits != old) {
        VLOG("attention bits %#x -> %#x\n", old, attn_bits);
        attn_write(true);
    }
}

/* The default SB: index HC_SP_INDEX_EQ_CONS */
static void
dsb_update(void)
{
    uint32_t data = BAR_CSTRORM_INTMEM + CSTORM_SP_STATUS_BLOCK_DATA_OFFSET(0);
    uint64_t a = regpair_reg(data + offsetof(struct hc_sp_status_block_data, host_sb_addr));
    uint8_t igu_sb = ((uint8_t *)regs)[data + offsetof(struct hc_sp_status_block_data, igu_sb_id)];
    struct hc_sp_status_block sb;

    if (!a) {
        LOG("default status block has no address\n");
        return;
    }
    dma(a, &sb, sizeof(sb), false);
    sb.index_values[HC_SP_INDEX_EQ_CONS] = eq_prod;
    sb.running_index = ++dsb_running;
    dma(a, &sb, sizeof(sb), true);
    sb_fire(igu_sb);
}

/* The queue's SB */
static void
fsb_update(unsigned index, uint16_t value)
{
    uint32_t data = BAR_CSTRORM_INTMEM + CSTORM_STATUS_BLOCK_DATA_OFFSET(q.fw_sb);
    uint64_t a = regpair_reg(data + offsetof(struct hc_status_block_data_e2, common.host_sb_addr));
    struct hc_status_block_e2 sb;

    if (!a) {
        LOG("status block %u has no address\n", q.fw_sb);
        return;
    }
    dma(a, &sb, sizeof(sb), false);
    sb.index_values[index] = value;
    sb.running_index[0] = ++q.running[0];
    sb.running_index[1] = ++q.running[1];
    dma(a, &sb, sizeof(sb), true);
    sb_fire(q.igu_sb);
}

/* THE SLOW PATH **************************************************************/

static void
eq_post(uint8_t opcode, const void *data, size_t len)
{
    uint32_t ring = BAR_CSTRORM_INTMEM + CSTORM_EVENT_RING_DATA_OFFSET(0);
    uint64_t base = regpair_reg(ring + offsetof(struct event_ring_data, base_addr));
    union event_ring_elem e;
    unsigned idx;

    if (!base) {
        LOG("event queue has no address, opcode %u lost\n", opcode);
        return;
    }
    idx = eq_prod % EQ_DESC_CNT;
    if (idx == EQ_DESC_CNT - 1) {
        eq_prod++;
        idx = eq_prod % EQ_DESC_CNT;
    }
    memset(&e, 0, sizeof(e));
    e.message.opcode = opcode;
    if (len)
        memcpy(&e.message.data, data, len < sizeof(e.message.data) ? len : sizeof(e.message.data));
    dma(base + idx * sizeof(e), &e, sizeof(e), true);
    eq_prod++;
    if (eq_prod % EQ_DESC_CNT == EQ_DESC_CNT - 1)
        eq_prod++;
    VLOG("EQ opcode %u, producer %u\n", opcode, eq_prod);
    dsb_update();
}

static void
eq_echo(uint8_t opcode, uint32_t echo)
{
    struct eth_event_data ev = { 0 };
    ev.echo = echo;
    eq_post(opcode, &ev, sizeof(ev));
}

static uint64_t
ring_addr(const uint64_t *pages, unsigned npages, unsigned per_page, size_t elem, uint16_t idx)
{
    return pages[(idx / per_page) % npages] + (idx % per_page) * elem;
}

/* Writes a CQE at the RCQ producer and moves it past the next-page CQE */
static bool
rcq_post(const union eth_rx_cqe *cqe)
{
    uint16_t limit;
    struct ustorm_eth_rx_producers prods;

    memcpy(&prods, (uint8_t *)regs + BAR_USTRORM_INTMEM + USTORM_RX_PRODS_E2_OFFSET(q.qzone),
           sizeof(prods));
    limit = prods.cqe_prod;
    if (q.rcq_prod == limit) {
        VLOG("RCQ full (producer %u)\n", limit);
        return false;
    }
    dma(ring_addr(q.rcq_pages, q.rcq_npages, RCQ_DESC_CNT, sizeof(*cqe), q.rcq_prod),
        (void *)cqe, sizeof(*cqe), true);
    q.rcq_prod++;
    if (q.rcq_prod % RCQ_DESC_CNT == RCQ_DESC_CNT - 1)
        q.rcq_prod++;
    return true;
}

static void
ramrod_cqe(uint32_t conn_and_cmd)
{
    union eth_rx_cqe cqe;

    memset(&cqe, 0, sizeof(cqe));
    cqe.ramrod_cqe.ramrod_type = RX_ETH_CQE_TYPE_ETH_RAMROD;
    cqe.ramrod_cqe.conn_type = ETH_CONNECTION_TYPE;
    cqe.ramrod_cqe.conn_and_cmd_data = conn_and_cmd;
    cqe.fast_path_cqe.marker = 0;
    if (!rcq_post(&cqe))
        LOG("no room in the RCQ for a ramrod completion\n");
    fsb_update(q.rx_sb_index, q.rcq_prod);
}

static unsigned
chain(uint64_t base, unsigned per_page, size_t elem, unsigned next_index, uint64_t *pages)
{
    unsigned n = 0;
    uint64_t p = base;

    do {
        struct regpair next;
        pages[n++] = p;
        dma(p + next_index * elem, &next, sizeof(next), false);
        p = (uint64_t)next.hi << 32 | next.lo;
    } while (p != base && p && n < MAX_PAGES);
    (void)per_page;
    return n;
}

static void
client_setup(uint32_t cid, uint64_t data)
{
    struct client_init_ramrod_data d;

    dma(data, &d, sizeof(d), false);
    memset(&q, 0, sizeof(q));
    q.cid = cid;
    q.cl_id = d.general.client_id;
    q.qzone = d.rx.client_qzone_id;
    q.fw_sb = d.rx.status_block_id;
    q.rx_sb_index = d.rx.rx_sb_index_number;
    q.tx_sb_index = d.tx.tx_sb_index_number;
    q.max_bytes_on_bd = d.rx.max_bytes_on_bd;
    client_mtu = d.general.mtu;
    client_vlan_removal = d.rx.inner_vlan_removal_enable_flg;
    q.igu_sb = ((uint8_t *)regs)[BAR_CSTRORM_INTMEM + CSTORM_STATUS_BLOCK_DATA_OFFSET(q.fw_sb) +
                                 offsetof(struct hc_status_block_data_e2,
                                          common.state_machine[0].igu_sb_id)];
    q.rx_npages = chain(regpair(&d.rx.bd_page_base), RX_DESC_CNT, sizeof(struct eth_rx_bd),
                        RX_DESC_CNT - 2, q.rx_pages);
    q.rcq_npages = chain(regpair(&d.rx.cqe_page_base), RCQ_DESC_CNT, sizeof(union eth_rx_cqe),
                         RCQ_DESC_CNT - 1, q.rcq_pages);
    q.tx_npages = chain(regpair(&d.tx.tx_bd_page_base), TX_DESC_CNT, sizeof(union eth_tx_bd_types),
                        TX_DESC_CNT - 1, q.tx_pages);
    q.active = true;
    LOG("client setup: cid %u, client %u, qzone %u, fw SB %u (IGU SB %u), Rx index %u, Tx index %u, "
        "%u Rx BD page(s), %u RCQ page(s), %u Tx BD page(s), %u bytes per BD, MTU %u, "
        "Tx SB %u, TPA %u, VLAN removal %u\n",
        cid, q.cl_id, q.qzone, q.fw_sb, q.igu_sb, q.rx_sb_index, q.tx_sb_index,
        q.rx_npages, q.rcq_npages, q.tx_npages, q.max_bytes_on_bd, d.general.mtu,
        d.tx.tx_status_block_id, d.rx.tpa_en, d.rx.inner_vlan_removal_enable_flg);
}

static void
classify(uint64_t data)
{
    struct eth_classify_rules_ramrod_data d;
    unsigned i, j;

    dma(data, &d, sizeof(d), false);
    for (i = 0; i < d.header.rule_cnt && i < CLASSIFY_RULES_COUNT; i++) {
        struct eth_classify_mac_cmd *m = &d.rules[i].mac;
        uint8_t mac[6];
        bool add = m->header.cmd_general_data & ETH_CLASSIFY_CMD_HEADER_IS_ADD;
        unsigned opcode = (m->header.cmd_general_data & ETH_CLASSIFY_CMD_HEADER_OPCODE) >>
                          ETH_CLASSIFY_CMD_HEADER_OPCODE_SHIFT;

        if (opcode != CLASSIFY_RULE_OPCODE_MAC) {
            LOG("classification rule opcode %u ignored\n", opcode);
            continue;
        }
        mac[0] = m->mac_msb >> 8; mac[1] = (uint8_t)m->mac_msb;
        mac[2] = m->mac_mid >> 8; mac[3] = (uint8_t)m->mac_mid;
        mac[4] = m->mac_lsb >> 8; mac[5] = (uint8_t)m->mac_lsb;
        LOG("MAC %s %02x:%02x:%02x:%02x:%02x:%02x (%s%s)\n", add ? "add" : "del",
            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
            m->header.cmd_general_data & ETH_CLASSIFY_CMD_HEADER_RX_CMD ? "Rx " : "",
            m->header.cmd_general_data & ETH_CLASSIFY_CMD_HEADER_TX_CMD ? "Tx" : "");
        if (!(m->header.cmd_general_data & ETH_CLASSIFY_CMD_HEADER_RX_CMD))
            continue;
        for (j = 0; j < ucast_count && memcmp(ucast[j], mac, 6); j++)
            ;
        if (add && j == ucast_count && ucast_count < 8)
            memcpy(ucast[ucast_count++], mac, 6);
        else if (!add && j < ucast_count)
            memmove(ucast[j], ucast[j + 1], (--ucast_count - j) * 6);
    }
    eq_echo(EVENT_RING_OPCODE_CLASSIFICATION_RULES, d.header.echo);
}

static void
filters(uint64_t data)
{
    struct eth_filter_rules_ramrod_data d;
    unsigned i;

    dma(data, &d, sizeof(d), false);
    for (i = 0; i < d.header.rule_cnt && i < FILTER_RULES_COUNT; i++) {
        struct eth_filter_rules_cmd *r = &d.rules[i];
        if (r->cmd_general_data & ETH_FILTER_RULES_CMD_RX_CMD) {
            rx_state = r->state;
            LOG("Rx mode: client %u, state %#x (%s%s%s%s%s)\n", r->client_id, r->state,
                r->state & ETH_FILTER_RULES_CMD_UCAST_DROP_ALL ? "ucast-drop " : "",
                r->state & ETH_FILTER_RULES_CMD_UCAST_ACCEPT_ALL ? "ucast-all " : "",
                r->state & ETH_FILTER_RULES_CMD_MCAST_DROP_ALL ? "mcast-drop " : "",
                r->state & ETH_FILTER_RULES_CMD_MCAST_ACCEPT_ALL ? "mcast-all " : "",
                r->state & ETH_FILTER_RULES_CMD_BCAST_ACCEPT_ALL ? "bcast" : "");
        }
    }
    eq_echo(EVENT_RING_OPCODE_FILTERS_RULES, d.header.echo);
}

static void
spq_process(void)
{
    uint32_t page = BAR_XSTRORM_INTMEM + XSTORM_SPQ_PAGE_BASE_OFFSET(0);
    uint64_t base = regpair_reg(page);
    uint16_t prod = *(uint16_t *)((uint8_t *)regs + BAR_XSTRORM_INTMEM + XSTORM_SPQ_PROD_OFFSET(0));

    if (!base) {
        LOG("SPQ producer %u without a SPQ address\n", prod);
        return;
    }
    while (spq_cons != prod) {
        struct eth_spe spe;
        uint32_t conn_cmd, cid;
        unsigned cmd, type;
        uint64_t data;

        dma(base + spq_cons * sizeof(spe), &spe, sizeof(spe), false);
        spq_cons = (spq_cons + 1 == SP_DESC_CNT - 1) ? 0 : spq_cons + 1;
        conn_cmd = spe.hdr.conn_and_cmd_data;
        cmd = conn_cmd >> SPE_HDR_CMD_ID_SHIFT;
        cid = conn_cmd & SPE_HDR_CID;
        type = (spe.hdr.type & SPE_HDR_CONN_TYPE) >> SPE_HDR_CONN_TYPE_SHIFT;
        data = regpair(&spe.data.update_data_addr);

        if (type == NONE_CONNECTION_TYPE) {
            switch (cmd) {
            case RAMROD_CMD_ID_COMMON_FUNCTION_START: {
                struct function_start_data fs;
                dma(data, &fs, sizeof(fs), false);
                func_started = true;
                LOG("ramrod FUNCTION_START: mode %u, sd vlan %u, path %u, network cos mode %u; "
                    "XSEM PRAM starts %#x (FW %u.%u.%u.%u)\n",
                    fs.function_mode, fs.sd_vlan_tag, fs.path_id, fs.network_cos_mode,
                    R(XSEM_REG_PRAM), R(XSEM_REG_PRAM) & 0xff, (R(XSEM_REG_PRAM) >> 8) & 0xff,
                    (R(XSEM_REG_PRAM) >> 16) & 0xff, R(XSEM_REG_PRAM) >> 24);
                eq_post(EVENT_RING_OPCODE_FUNCTION_START, NULL, 0);
                break;
            }
            case RAMROD_CMD_ID_COMMON_FUNCTION_STOP:
                LOG("ramrod FUNCTION_STOP\n");
                func_started = false;
                eq_post(EVENT_RING_OPCODE_FUNCTION_STOP, NULL, 0);
                break;
            case RAMROD_CMD_ID_COMMON_CFC_DEL: {
                struct cfc_del_event_data ev = { 0 };
                LOG("ramrod CFC_DEL cid %u\n", cid);
                ev.cid = cid;
                if (cid == q.cid)
                    q.active = false;
                eq_post(EVENT_RING_OPCODE_CFC_DEL, &ev, sizeof(ev));
                break;
            }
            case RAMROD_CMD_ID_COMMON_STAT_QUERY: {
                /* The storms stamp the query's counter into each of their
                 * counters when they have written their statistics; the
                 * statistics themselves stay zero */
                struct stats_query_header h;
                struct stats_counter sc = { 0 };
                dma(data, &h, sizeof(h), false);
                sc.xstats_counter = sc.tstats_counter = sc.ustats_counter =
                    sc.cstats_counter = h.drv_stats_counter;
                dma(regpair(&h.stats_counters_addrs), &sc, sizeof(sc), true);
                VLOG("ramrod STAT_QUERY %u\n", h.drv_stats_counter);
                eq_post(EVENT_RING_OPCODE_STAT_QUERY, NULL, 0);
                break;
            }
            case RAMROD_CMD_ID_COMMON_FUNCTION_UPDATE: {
                struct function_update_event_data ev = { 0 };
                LOG("ramrod FUNCTION_UPDATE\n");
                eq_post(EVENT_RING_OPCODE_FUNCTION_UPDATE, &ev, sizeof(ev));
                break;
            }
            case RAMROD_CMD_ID_COMMON_SET_TIMESYNC:
                LOG("ramrod SET_TIMESYNC\n");
                eq_post(EVENT_RING_OPCODE_SET_TIMESYNC, NULL, 0);
                break;
            case RAMROD_CMD_ID_COMMON_STOP_TRAFFIC:
                LOG("ramrod STOP_TRAFFIC\n");
                eq_post(EVENT_RING_OPCODE_STOP_TRAFFIC, NULL, 0);
                break;
            case RAMROD_CMD_ID_COMMON_START_TRAFFIC:
                LOG("ramrod START_TRAFFIC\n");
                eq_post(EVENT_RING_OPCODE_START_TRAFFIC, NULL, 0);
                break;
            default:
                LOG("common ramrod %u (cid %u) not modelled, completed on the EQ\n", cmd, cid);
                eq_post((uint8_t)cmd, NULL, 0);
                break;
            }
            continue;
        }

        switch (cmd) {
        case RAMROD_CMD_ID_ETH_CLIENT_SETUP:
            client_setup(cid, data);
            ramrod_cqe(conn_cmd);
            break;
        case RAMROD_CMD_ID_ETH_HALT:
            LOG("ramrod HALT cid %u\n", cid);
            ramrod_cqe(conn_cmd);
            q.halted = true;
            break;
        case RAMROD_CMD_ID_ETH_TERMINATE:
            LOG("ramrod TERMINATE cid %u\n", cid);
            ramrod_cqe(conn_cmd);
            break;
        case RAMROD_CMD_ID_ETH_EMPTY:
        case RAMROD_CMD_ID_ETH_CLIENT_UPDATE:
        case RAMROD_CMD_ID_ETH_TX_QUEUE_SETUP:
            LOG("ramrod %u cid %u, completed on the RCQ\n", cmd, cid);
            ramrod_cqe(conn_cmd);
            break;
        case RAMROD_CMD_ID_ETH_CLASSIFICATION_RULES:
            classify(data);
            break;
        case RAMROD_CMD_ID_ETH_FILTER_RULES:
            filters(data);
            break;
        case RAMROD_CMD_ID_ETH_RSS_UPDATE: {
            struct eth_rss_update_ramrod_data d;
            dma(data, &d, sizeof(d), false);
            LOG("ramrod RSS_UPDATE: engine %u, mode %u, table[0] %u\n",
                d.rss_engine_id, d.rss_mode, d.indirection_table[0]);
            eq_echo(EVENT_RING_OPCODE_RSS_UPDATE_RULES, d.echo);
            break;
        }
        case RAMROD_CMD_ID_ETH_MULTICAST_RULES: {
            struct eth_multicast_rules_ramrod_data d;
            dma(data, &d, sizeof(d), false);
            LOG("ramrod MULTICAST_RULES: %u rule(s)\n", d.header.rule_cnt);
            eq_echo(EVENT_RING_OPCODE_MULTICAST_RULES, d.header.echo);
            break;
        }
        default:
            LOG("ETH ramrod %u (cid %u) not modelled, completed on the EQ\n", cmd, cid);
            eq_post((uint8_t)cmd, NULL, 0);
            break;
        }
    }
}

/* THE BOOTCODE ***************************************************************/

#define SHMEM(field)    (SHMEM_BASE + offsetof(struct shmem_region, field))
#define SHMEM2(field)   (SHMEM2_BASE + offsetof(struct shmem2_region, field))

static void
mcp_command(uint32_t v)
{
    uint32_t cmd = v & DRV_MSG_CODE_MASK, seq = v & DRV_MSG_SEQ_NUMBER_MASK;
    uint32_t resp;
    const char *name = "";

    switch (cmd) {
    case DRV_MSG_CODE_LOAD_REQ:
    case DRV_MSG_CODE_LOAD_REQ_WITH_LFA:
        resp = common_loaded ? FW_MSG_CODE_DRV_LOAD_FUNCTION : FW_MSG_CODE_DRV_LOAD_COMMON_CHIP;
        name = common_loaded ? "LOAD_REQ -> LOAD_FUNCTION" : "LOAD_REQ -> LOAD_COMMON_CHIP";
        common_loaded = true;
        load_count++;
        break;
    case DRV_MSG_CODE_LOAD_DONE:
        resp = FW_MSG_CODE_DRV_LOAD_DONE;
        name = "LOAD_DONE";
        break;
    case DRV_MSG_CODE_UNLOAD_REQ_WOL_EN:
    case DRV_MSG_CODE_UNLOAD_REQ_WOL_DIS:
    case DRV_MSG_CODE_UNLOAD_REQ_WOL_MCP:
        resp = FW_MSG_CODE_DRV_UNLOAD_COMMON;
        name = "UNLOAD_REQ -> UNLOAD_COMMON";
        common_loaded = false;
        break;
    case DRV_MSG_CODE_UNLOAD_DONE:
        resp = FW_MSG_CODE_DRV_UNLOAD_DONE;
        name = "UNLOAD_DONE";
        /* The port is reset: the link partner sees it go away and training
         * starts over at the next load */
        if (link_up)
            LOG("PHY: link down (port unloaded)\n");
        link_up = link_signalled = false;
        link_due = 0;
        phy_status();
        break;
    default:
        resp = (cmd & 0xff000000) | 0x00100000;
        name = "(other)";
        break;
    }
    LOG("bootcode: command %#010x %s, param %#x, seq %u -> %#010x\n",
        cmd, name, R(SHMEM(func_mb[0].drv_mb_param)), seq, resp);
    R(SHMEM(func_mb[0].fw_mb_param)) = 0;
    R(SHMEM(func_mb[0].fw_mb_header)) = resp | seq;
}

/* THE PHY ********************************************************************/

static void
phy_status(void)
{
    uint16_t up = link_up ? 1 : 0;      /* lane 0 */

    phy_regs[MDIO_WC_DEVAD][MDIO_WC_REG_GP2_STATUS_GP_2_1] = up;
    phy_regs[MDIO_WC_DEVAD][MDIO_WC_REG_GP2_STATUS_GP_2_2] =
        link_up ? (MDIO_GP_STATUS_TOP_AN_STATUS1_ACTUAL_SPEED_10G_XFI >> 8) : 0;
    phy_regs[MDIO_PMA_DEVAD][MDIO_PMA_REG_STATUS] = link_up ? 0x4 : 0;
}

static void
mdio(uint32_t base, uint32_t v)
{
    unsigned phy = (v >> 21) & 0x1f, reg = (v >> 16) & 0x1f;
    unsigned cmd = (v >> 26) & 3;
    bool c45 = R(base + EMAC_REG_EMAC_MDIO_MODE) & EMAC_MDIO_MODE_CLAUSE_45;
    uint16_t data = (uint16_t)v;
    unsigned devad, addr;

    (void)phy;
    if (c45) {
        devad = reg;
        if (cmd == 0) {                         /* address */
            mdio_addr[devad] = data;
            v &= ~EMAC_MDIO_COMM_START_BUSY;
            R(base + EMAC_REG_EMAC_MDIO_COMM) = v;
            return;
        }
        addr = mdio_addr[devad];
        if (cmd == 1)
            phy_regs[devad][addr] = data;
        else
            data = phy_regs[devad][addr];
        if (cmd == 2)                           /* read, post increment */
            mdio_addr[devad]++;
    } else {
        devad = 0x1f;
        addr = reg;
        if (cmd == 1)
            phy_regs[devad][addr] = data;
        else
            data = phy_regs[devad][addr];
    }
    VLOG("MDIO %s %u.%#06x %s %#06x\n", c45 ? "cl45" : "cl22", devad, addr,
         cmd == 1 ? "<-" : "->", data);
    R(base + EMAC_REG_EMAC_MDIO_COMM) = (v & ~(EMAC_MDIO_COMM_START_BUSY | EMAC_MDIO_COMM_DATA)) | data;
}

/* The NIG link interrupt of port 0 */
static void
nig_mask_written(uint32_t old, uint32_t v)
{
    if (v == 0 && old != 0) {
        /* The driver handles the attention: the line goes down */
        attn_set(ATTN_NIG_FOR_FUNC, false);
        return;
    }
    if (v && !old && link_up != link_signalled && !link_due)
        link_due = now_us() + 1000;
    if (v && !old && !link_up && cable && !link_due)
        link_due = now_us() + 300000;   /* "autoneg" */
}

/* DMAE ***********************************************************************/

static const uint32_t dmae_go[16] = {
    DMAE_REG_GO_C0, DMAE_REG_GO_C1, DMAE_REG_GO_C2, DMAE_REG_GO_C3,
    DMAE_REG_GO_C4, DMAE_REG_GO_C5, DMAE_REG_GO_C6, DMAE_REG_GO_C7,
    DMAE_REG_GO_C8, DMAE_REG_GO_C9, DMAE_REG_GO_C10, DMAE_REG_GO_C11,
    DMAE_REG_GO_C12, DMAE_REG_GO_C13, DMAE_REG_GO_C14, DMAE_REG_GO_C15,
};
static unsigned long dmae_count, dmae_dwords;
static unsigned access_size = 4;     /* of the BAR0 write being handled */

static void
dmae(unsigned idx)
{
    static unsigned depth;
    struct dmae_command c;
    unsigned src, dst, len;
    uint64_t sa, da;
    uint32_t *buf;

    memcpy(&c, (uint8_t *)regs + DMAE_REG_CMD_MEM + idx * sizeof(c), sizeof(c));
    src = (c.opcode & DMAE_COMMAND_SRC) >> DMAE_COMMAND_SRC_SHIFT;
    dst = (c.opcode & DMAE_COMMAND_DST) >> DMAE_COMMAND_DST_SHIFT;
    len = c.len;
    sa = (uint64_t)c.src_addr_hi << 32 | c.src_addr_lo;
    da = (uint64_t)c.dst_addr_hi << 32 | c.dst_addr_lo;
    buf = calloc(len ? len : 1, 4);
    dmae_count++;
    dmae_dwords += len;

    if (src == DMAE_SRC_PCI)
        dma(sa, buf, len * 4, false);
    else if (sa * 4 + len * 4 <= BAR0_SIZE)
        for (unsigned k = 0; k < len; k++)
            buf[k] = R(canon((uint32_t)(sa + k) * 4));

    if (dst == DMAE_DST_PCI)
        dma(da, buf, len * 4, true);
    else if (dst == DMAE_DST_GRC && da * 4 + len * 4 <= BAR0_SIZE)
        for (unsigned k = 0; k < len; k++)
            R(canon((uint32_t)(da + k) * 4)) = buf[k];
    free(buf);

    /* The command is left with its host source address advanced: run again,
     * a "loader" command copies the next command (Linux statistics) */
    if (src == DMAE_SRC_PCI) {
        sa += len * 4;
        c.src_addr_lo = (uint32_t)sa; c.src_addr_hi = (uint32_t)(sa >> 32);
        memcpy((uint8_t *)regs + DMAE_REG_CMD_MEM + idx * sizeof(c) + 4, &c.src_addr_lo, 8);
    }

    VLOG("DMAE %u: %s %#llx -> %s %#llx, %u dwords\n", idx, src == DMAE_SRC_PCI ? "pci" : "grc",
         (unsigned long long)sa, dst == DMAE_DST_PCI ? "pci" : "grc", (unsigned long long)da, len);

    if (c.opcode & DMAE_COMMAND_C_TYPE_ENABLE) {
        uint64_t ca = (uint64_t)c.comp_addr_hi << 32 | c.comp_addr_lo;
        if (depth > 256) {
            LOG("DMAE: command chain too long, stopped at channel %u\n", idx);
            return;
        }
        if (c.opcode & DMAE_COMMAND_C_DST) {    /* GRC: may be the GO of the next command */
            uint32_t a = canon((uint32_t)ca * 4), old = R(a);
            R(a) = c.comp_val;
            depth++;
            reg_write(a, old, c.comp_val);
            depth--;
        }
        else
            dma(ca, &c.comp_val, 4, true);
    }
}

/* THE NETWORK ****************************************************************/

/*
 * Behind the port: a host on two networks, untagged 10.93.0.0/24 and VLAN 100
 * 10.93.100.0/24, at .1 on both and fd00::1 (IPv6, untagged). It gives the
 * guest .50 by DHCP and answers ARP, neighbour solicitations and pings of any
 * size. Its services:
 *   UDP 7       echo
 *   UDP/TCP 9   "receipts": every frame is checked and answered with a UDP
 *               receipt (struct receipt) to the sender's port
 *   TCP 5001    a sink: takes a stream, checks it against the pattern
 *   UDP 9998    injects test frames to the guest (good and bad checksums,
 *               tags, sizes; struct inject)
 * Every frame from the guest has its IP, TCP, UDP and ICMP checksums checked.
 */

#define NET_VLAN            100
#define PATTERN(k)          ((uint8_t)((k) * 7 + ((k) >> 8) + 0x41))
#define RECEIPT_MAGIC       0x54504352  /* "RCPT" */
#define INJECT_MAGIC        0x4a4e4921  /* "!INJ" */

static const uint8_t HostIp100[4] = { 10, 93, NET_VLAN, 1 };
static const uint8_t GuestIp100[4] = { 10, 93, NET_VLAN, 50 };
static const uint8_t HostIp6[16] = { 0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };

/* The receipt for a frame to port 9 */
struct receipt {
    uint32_t magic;
    uint32_t id;            /* UDP: the first 4 bytes of the payload; TCP: the sequence number */
    uint16_t wire_len;      /* Of the frame, with its tag */
    uint16_t tci;           /* Its 802.1Q tag, or 0 */
    uint8_t ip_version;
    uint8_t protocol;
    uint8_t ip_ok;          /* 1 good, 0 bad, 2 none (IPv6) */
    uint8_t l4_ok;
    uint16_t payload_len;
    uint16_t ip_id;
    uint8_t tcp_flags;
    uint8_t pattern_ok;
    uint16_t reserved;
} __attribute__((packed));

/* A request to inject: what to send back to the sender */
struct inject {
    uint32_t magic;
    uint16_t mtu;           /* The guest's, for the frames of edge sizes */
    uint16_t reserved;
} __attribute__((packed));

static unsigned long st_bad_ip, st_bad_l4, st_jumbo, st_tagged, st_oversize, st_lso, st_lso_segments,
                     st_csum_offload, st_receipts, st_sink_bytes, st_lso_violations;
static size_t st_max_frame;
static bool guest_has_ip100;
static uint8_t guest_mac[6];

/* The TCP sink, one connection at a time */
static struct {
    bool open;
    bool ipv6;
    uint8_t peer_ip[16];
    uint16_t peer_port;
    uint16_t tci;
    uint32_t isn, next, my_seq;
    uint64_t bytes, bad_at;
    bool bad;
    unsigned long segments, max_segment;
} sink;

static uint32_t
sum16(const uint8_t *p, size_t n, uint32_t s)
{
    for (size_t i = 0; i + 1 < n; i += 2)
        s += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (n & 1)
        s += (uint32_t)p[n - 1] << 8;
    while (s >> 16)
        s = (s & 0xffff) + (s >> 16);
    return s;
}

static uint16_t
csum(const uint8_t *p, size_t n, uint32_t s)
{
    return (uint16_t)~sum16(p, n, s);
}

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)(v >> 16)); put16(p + 2, (uint16_t)v); }

/* Where the headers of a frame (without a tag) are */
struct hdrs {
    unsigned l3, l4;
    unsigned version;           /* 4, 6, or 0 if not IP */
    uint8_t proto;
    size_t l4_len;              /* From the IP header */
    bool fragment;
};

static bool
parse(const uint8_t *f, size_t len, struct hdrs *h)
{
    uint16_t type;

    memset(h, 0, sizeof(*h));
    if (len < 14)
        return false;
    type = get16(f + 12);
    h->l3 = 14;
    if (type == 0x0800 && len >= 34 && (f[14] >> 4) == 4) {
        unsigned ihl = (f[14] & 15) * 4;
        size_t tot = get16(f + 16);
        if (ihl < 20 || tot < ihl || 14 + tot > len)
            return false;
        h->version = 4;
        h->proto = f[23];
        h->l4 = 14 + ihl;
        h->l4_len = tot - ihl;
        h->fragment = (f[20] & 0x3f) || f[21];
        return true;
    }
    if (type == 0x86dd && len >= 54 && (f[14] >> 4) == 6) {
        size_t pl = get16(f + 18);
        if (54 + pl > len)
            return false;
        h->version = 6;
        h->proto = f[20];
        h->l4 = 54;
        h->l4_len = pl;
        return true;
    }
    return false;
}

static uint32_t
pseudo(const uint8_t *f, const struct hdrs *h, size_t l4_len, bool with_len)
{
    uint32_t s = h->version == 6 ? sum16(f + 22, 32, 0) : sum16(f + 26, 8, 0);
    s += h->proto;
    if (with_len)
        s += (uint32_t)(l4_len >> 16) + (uint32_t)(l4_len & 0xffff);
    while (s >> 16)
        s = (s & 0xffff) + (s >> 16);
    return s;
}

static unsigned
csum_offset(uint8_t proto)
{
    return proto == 6 ? 16 : proto == 17 ? 6 : 2;     /* TCP, UDP, ICMP/ICMPv6 */
}

/* Is the IPv4 header checksum right? */
static bool
ip_ok(const uint8_t *f, const struct hdrs *h)
{
    return h->version != 4 || sum16(f + 14, h->l4 - 14, 0) == 0xffff;
}

/* Is the TCP, UDP or ICMP checksum right? -1 if there is none to check. */
static int
l4_ok(const uint8_t *f, const struct hdrs *h)
{
    uint32_t s;

    if (!h->version || h->fragment)
        return -1;
    if (h->proto == 1 && h->version == 4)
        return sum16(f + h->l4, h->l4_len, 0) == 0xffff;
    if (h->proto != 6 && h->proto != 17 && !(h->proto == 58 && h->version == 6))
        return -1;
    if (h->proto == 17 && h->l4_len >= 8 && get16(f + h->l4 + 6) == 0)
        return h->version == 4 ? -1 : 0;        /* IPv6 must have one */
    s = sum16(f + h->l4, h->l4_len, pseudo(f, h, h->l4_len, true));
    return s == 0xffff;
}

/* Fills in the checksums of a frame the host makes */
static void
finish(uint8_t *f, size_t len)
{
    struct hdrs h;
    uint16_t c;

    if (!parse(f, len, &h))
        return;
    if (h.version == 4) {
        put16(f + 24, 0);
        put16(f + 24, csum(f + 14, h.l4 - 14, 0));
    }
    if (h.fragment || (h.proto != 1 && h.proto != 6 && h.proto != 17 && h.proto != 58))
        return;
    put16(f + h.l4 + csum_offset(h.proto), 0);
    if (h.proto == 1)
        c = csum(f + h.l4, h.l4_len, 0);
    else
        c = csum(f + h.l4, h.l4_len, pseudo(f, &h, h.l4_len, true));
    if (c == 0 && h.proto == 17)
        c = 0xffff;
    put16(f + h.l4 + csum_offset(h.proto), c);
}

/* An IPv4 frame from the host: Ethernet and IP header; returns its length */
static size_t
eth_ip(uint8_t *f, const uint8_t *dmac, const uint8_t *sip, const uint8_t *dip, uint8_t proto, size_t payload)
{
    static uint16_t id;
    uint8_t *ip = f + 14;
    size_t total = 20 + payload;

    memcpy(f, dmac, 6);
    memcpy(f + 6, HostMac, 6);
    f[12] = 0x08; f[13] = 0x00;
    memset(ip, 0, 20);
    ip[0] = 0x45;
    put16(ip + 2, (uint16_t)total);
    put16(ip + 4, id++);
    ip[8] = 64;
    ip[9] = proto;
    memcpy(ip + 12, sip, 4);
    memcpy(ip + 16, dip, 4);
    return 14 + total;
}

/* An IPv6 frame from the host */
static size_t
eth_ip6(uint8_t *f, const uint8_t *dmac, const uint8_t *sip, const uint8_t *dip, uint8_t proto, size_t payload)
{
    memcpy(f, dmac, 6);
    memcpy(f + 6, HostMac, 6);
    f[12] = 0x86; f[13] = 0xdd;
    memset(f + 14, 0, 40);
    f[14] = 0x60;
    put16(f + 18, (uint16_t)payload);
    f[20] = proto;
    f[21] = 64;
    memcpy(f + 22, sip, 16);
    memcpy(f + 38, dip, 16);
    return 54 + payload;
}

static void
queue_frame(const uint8_t *f, size_t len, unsigned delay_us)
{
    if (pending_count == PENDING_MAX || len > sizeof(pending[0].data)) {
        st_rx_drop++;
        return;
    }
    memcpy(pending[pending_count].data, f, len);
    if (len < 60) {
        memset(pending[pending_count].data + len, 0, 60 - len);
        len = 60;
    }
    pending[pending_count].len = len;
    pending[pending_count].due = now_us() + delay_us;
    pending_count++;
}

/* Sends a frame of the host, with a tag if tci is not 0 */
static void
send_tagged(const uint8_t *f, size_t len, uint16_t tci, unsigned delay_us)
{
    static uint8_t t[PENDING_FRAME];

    if (!tci) {
        queue_frame(f, len, delay_us);
        return;
    }
    if (len + 4 > sizeof(t))
        return;
    memcpy(t, f, 12);
    put16(t + 12, 0x8100);
    put16(t + 14, tci);
    memcpy(t + 16, f + 12, len - 12);
    queue_frame(t, len + 4, delay_us);
}

/* The CQE of a frame to the guest: tag stripped as configured, checksums checked */
static size_t
rx_parse(uint8_t *f, size_t len, struct eth_fast_path_rx_cqe *c)
{
    struct hdrs h;
    uint16_t flags = 0;
    int l4;

    c->status_flags = ETH_FAST_PATH_RX_CQE_IP_XSUM_NO_VALIDATION_FLG |
                      ETH_FAST_PATH_RX_CQE_L4_XSUM_NO_VALIDATION_FLG;
    if (len >= 18 && get16(f + 12) == 0x8100 && client_vlan_removal) {
        c->vlan_tag = get16(f + 14);
        memmove(f + 12, f + 16, len - 16);
        len -= 4;
        flags |= PARSING_FLAGS_VLAN;
    }
    if (parse(f, len, &h)) {
        flags |= (h.version == 4 ? PRS_FLAG_OVERETH_IPV4 : PRS_FLAG_OVERETH_IPV6)
                 << PARSING_FLAGS_OVER_ETHERNET_PROTOCOL_SHIFT;
        if (h.version == 4) {
            c->status_flags &= ~ETH_FAST_PATH_RX_CQE_IP_XSUM_NO_VALIDATION_FLG;
            if (!ip_ok(f, &h))
                c->type_error_flags |= ETH_FAST_PATH_RX_CQE_IP_BAD_XSUM_FLG;
        }
        if (h.proto == 6 || h.proto == 17) {
            flags |= (h.proto == 6 ? PRS_FLAG_OVERIP_TCP : PRS_FLAG_OVERIP_UDP)
                     << PARSING_FLAGS_OVER_IP_PROTOCOL_SHIFT;
            l4 = l4_ok(f, &h);
            if (l4 >= 0) {
                c->status_flags &= ~ETH_FAST_PATH_RX_CQE_L4_XSUM_NO_VALIDATION_FLG;
                if (!l4)
                    c->type_error_flags |= ETH_FAST_PATH_RX_CQE_L4_BAD_XSUM_FLG;
            }
        }
        if (h.fragment)
            flags |= PARSING_FLAGS_FRAGMENTATION_STATUS;
    }
    c->pars_flags.flags = flags;
    return len;
}

/* Puts a frame into the next posted buffer. Returns false if there is none. */
static bool
rx_frame(const uint8_t *frame, size_t len)
{
    static uint8_t f[PENDING_FRAME];
    struct ustorm_eth_rx_producers prods;
    struct eth_rx_bd bd;
    union eth_rx_cqe cqe;
    uint64_t buf;

    if (!q.active || q.halted || !func_started)
        return false;
    memcpy(&prods, (uint8_t *)regs + BAR_USTRORM_INTMEM + USTORM_RX_PRODS_E2_OFFSET(q.qzone),
           sizeof(prods));
    if (q.rx_bd_cons == prods.bd_prod || q.rcq_prod == prods.cqe_prod)
        return false;

    memset(&cqe, 0, sizeof(cqe));
    memcpy(f, frame, len);
    len = rx_parse(f, len, &cqe.fast_path_cqe);
    if (len + RX_PAD > q.max_bytes_on_bd) {
        LOG("frame of %zu bytes does not fit a BD of %u\n", len, q.max_bytes_on_bd);
        st_rx_drop++;
        return true;
    }

    dma(ring_addr(q.rx_pages, q.rx_npages, RX_DESC_CNT, sizeof(bd), q.rx_bd_cons), &bd, sizeof(bd), false);
    buf = (uint64_t)bd.addr_hi << 32 | bd.addr_lo;
    dma(buf + RX_PAD, f, len, true);
    q.rx_bd_cons++;
    if (q.rx_bd_cons % RX_DESC_CNT >= RX_DESC_CNT - 2)
        q.rx_bd_cons += 2;

    cqe.fast_path_cqe.type_error_flags |= RX_ETH_CQE_TYPE_ETH_FASTPATH;
    cqe.fast_path_cqe.placement_offset = RX_PAD;
    cqe.fast_path_cqe.pkt_len_or_gro_seg_len = (uint16_t)len;
    cqe.fast_path_cqe.len_on_bd = (uint16_t)len;
    cqe.fast_path_cqe.marker = 0;
    rcq_post(&cqe);
    fsb_update(q.rx_sb_index, q.rcq_prod);
    st_rx++;
    return true;
}

static bool
rx_accept(const uint8_t *f)
{
    unsigned i;

    if (!memcmp(f, Broadcast, 6))
        return rx_state & ETH_FILTER_RULES_CMD_BCAST_ACCEPT_ALL;
    if (f[0] & 1)
        return rx_state & ETH_FILTER_RULES_CMD_MCAST_ACCEPT_ALL;
    if (rx_state & ETH_FILTER_RULES_CMD_UCAST_ACCEPT_ALL)
        return true;
    if (rx_state & ETH_FILTER_RULES_CMD_UCAST_DROP_ALL)
        return false;
    for (i = 0; i < ucast_count; i++)
        if (!memcmp(f, ucast[i], 6))
            return true;
    return rx_state & ETH_FILTER_RULES_CMD_UCAST_ACCEPT_UNMATCHED;
}

static void
flush_pending(void)
{
    uint64_t t = now_us();

    while (pending_count && pending[0].due <= t) {
        if (!rx_accept(pending[0].data)) {
            VLOG("frame to %02x:%02x:%02x:%02x:%02x:%02x filtered\n", pending[0].data[0],
                 pending[0].data[1], pending[0].data[2], pending[0].data[3], pending[0].data[4],
                 pending[0].data[5]);
            st_rx_drop++;
        } else if (!rx_frame(pending[0].data, pending[0].len)) {
            if (t - pending[0].due < 5000000)
                return;                 /* wait for buffers */
            st_rx_drop++;
        }
        memmove(&pending[0], &pending[1], --pending_count * sizeof(pending[0]));
    }
}

static void
handle_dhcp(const uint8_t *bootp, size_t len, uint16_t tci)
{
    uint8_t out[600], *b;
    const uint8_t *opt;
    const uint8_t *hip = tci ? HostIp100 : HostIp, *gip = tci ? GuestIp100 : GuestIp;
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
    LOG("network: DHCP %s from %02x:%02x:%02x:%02x:%02x:%02x%s\n",
        type == 1 ? "DISCOVER" : "REQUEST",
        bootp[28], bootp[29], bootp[30], bootp[31], bootp[32], bootp[33], tci ? " on VLAN 100" : "");

    b = out + 14 + 28;
    memset(b, 0, 300);
    b[0] = 2;
    b[1] = 1;
    b[2] = 6;
    memcpy(b + 4, bootp + 4, 4);
    memcpy(b + 10, bootp + 10, 2);
    memcpy(b + 16, gip, 4);
    memcpy(b + 20, hip, 4);
    memcpy(b + 28, bootp + 28, 16);
    memcpy(b + 236, "\x63\x82\x53\x63", 4);
    n = 240;
    b[n++] = 53; b[n++] = 1; b[n++] = type == 1 ? 2 : 5;
    b[n++] = 54; b[n++] = 4; memcpy(b + n, hip, 4); n += 4;
    b[n++] = 51; b[n++] = 4; memcpy(b + n, "\x00\x00\x0e\x10", 4); n += 4;
    b[n++] = 1;  b[n++] = 4; memcpy(b + n, "\xff\xff\xff\x00", 4); n += 4;
    b[n++] = 3;  b[n++] = 4; memcpy(b + n, hip, 4); n += 4;
    b[n++] = 6;  b[n++] = 4; memcpy(b + n, hip, 4); n += 4;
    b[n++] = 255;
    if (n < 300) n = 300;
    {
        uint8_t *u = out + 14 + 20;
        size_t ulen = 8 + n, flen;
        u[0] = 0; u[1] = 67; u[2] = 0; u[3] = 68;
        put16(u + 4, (uint16_t)ulen);
        u[6] = u[7] = 0;
        flen = eth_ip(out, Broadcast, hip, (const uint8_t *)"\xff\xff\xff\xff", 17, ulen);
        finish(out, flen);
        send_tagged(out, flen, tci, 2000);
    }
    if (type == 3) {
        LOG("network: DHCP ACK, %u.%u.%u.50/24, router %u.%u.%u.1%s\n", gip[0], gip[1], gip[2],
            hip[0], hip[1], hip[2], tci ? ", VLAN 100" : "");
        if (tci) {
            guest_has_ip100 = true;
        } else {
            guest_has_ip = true;
            next_ping = now_us() + 3000000;
        }
    }
}

static void
ping_guest(void)
{
    uint8_t f[128], *icmp = f + 34;
    size_t len;

    memcpy(guest_mac, ucast_count ? ucast[0] : PortMac, 6);
    memset(icmp, 0, 40);
    icmp[0] = 8;
    icmp[4] = 0xbe; icmp[5] = 0xef;
    put16(icmp + 6, ping_seq);
    memcpy(icmp + 8, "bnx2xemu ping to the guest......", 32);
    LOG("network: ping 10.93.0.50 seq %u\n", ping_seq);
    ping_seq++;
    len = eth_ip(f, guest_mac, HostIp, GuestIp, 1, 40);
    finish(f, len);
    queue_frame(f, len, 0);
}

/* A reply from the host to the sender of f: addresses swapped; payload of n bytes at l4 */
static size_t
reply_to(uint8_t *out, const uint8_t *f, const struct hdrs *h, uint8_t proto, size_t n)
{
    if (h->version == 6)
        return eth_ip6(out, f + 6, f + 38, f + 22, proto, n);
    return eth_ip(out, f + 6, f + 30, f + 26, proto, n);
}

static void
send_receipt(const uint8_t *f, const struct hdrs *h, struct receipt *r, uint16_t tci)
{
    uint8_t out[200];
    unsigned l4 = h->version == 6 ? 54 : 34;
    size_t len;

    memset(out, 0, sizeof(out));
    len = reply_to(out, f, h, 17, 8 + sizeof(*r));
    put16(out + l4, 9);
    memcpy(out + l4 + 2, f + h->l4, 2);         /* to the sender's port */
    put16(out + l4 + 4, (uint16_t)(8 + sizeof(*r)));
    memcpy(out + l4 + 8, r, sizeof(*r));
    finish(out, len);
    send_tagged(out, len, tci, 0);
    st_receipts++;
}

static void
tcp_send(const uint8_t *f, const struct hdrs *h, uint16_t tci, uint32_t seq, uint32_t ack, uint8_t flags,
         uint16_t mss)
{
    uint8_t out[200];
    unsigned l4 = h->version == 6 ? 54 : 34, thl = mss ? 24 : 20;
    size_t len;

    memset(out, 0, sizeof(out));
    len = reply_to(out, f, h, 6, thl);
    memcpy(out + l4, f + h->l4 + 2, 2);
    memcpy(out + l4 + 2, f + h->l4, 2);
    put32(out + l4 + 4, seq);
    put32(out + l4 + 8, ack);
    out[l4 + 12] = (uint8_t)((thl / 4) << 4);
    out[l4 + 13] = flags;
    put16(out + l4 + 14, 65535);
    if (mss) {
        out[l4 + 20] = 2; out[l4 + 21] = 4;
        put16(out + l4 + 22, mss);
    }
    finish(out, len);
    send_tagged(out, len, tci, 0);
}

/* TCP to port 5001: one stream at a time, checked against PATTERN */
static void
tcp_sink(const uint8_t *f, const struct hdrs *h, uint16_t tci)
{
    const uint8_t *t = f + h->l4;
    unsigned thl = (t[12] >> 4) * 4;
    uint8_t flags = t[13];
    uint32_t seq = get32(t + 4);
    size_t n = h->l4_len - thl, i;
    const uint8_t *ip = h->version == 6 ? f + 22 : f + 26;

    if (flags & 0x02) {                                 /* SYN */
        memset(&sink, 0, sizeof(sink));
        sink.open = true;
        sink.ipv6 = h->version == 6;
        memcpy(sink.peer_ip, ip, h->version == 6 ? 16 : 4);
        sink.peer_port = get16(t);
        sink.tci = tci;
        sink.isn = seq;
        sink.next = seq + 1;
        sink.my_seq = 0x1000;
        LOG("TCP sink: connection from port %u%s%s\n", sink.peer_port, sink.ipv6 ? ", IPv6" : "",
            tci ? ", tagged" : "");
        tcp_send(f, h, tci, sink.my_seq++, sink.next, 0x12, (uint16_t)(client_mtu - (sink.ipv6 ? 60 : 40)));
        return;
    }
    if (!sink.open || get16(t) != sink.peer_port)
        return;
    if (n && seq == sink.next) {
        uint64_t off = seq - sink.isn - 1;
        for (i = 0; i < n; i++) {
            if (!sink.bad && t[thl + i] != PATTERN(off + i)) {
                sink.bad = true;
                sink.bad_at = off + i;
            }
        }
        sink.next += (uint32_t)n;
        sink.bytes += n;
        sink.segments++;
        if (n > sink.max_segment)
            sink.max_segment = n;
        st_sink_bytes += n;
    }
    if (flags & 0x01 && seq + n == sink.next) {         /* FIN */
        sink.next++;
        LOG("TCP sink: %llu bytes in %lu segments (largest %lu), pattern %s",
            (unsigned long long)sink.bytes, sink.segments, sink.max_segment, sink.bad ? "BAD" : "OK");
        if (sink.bad)
            printf(" at byte %llu", (unsigned long long)sink.bad_at);
        printf("\n");
        tcp_send(f, h, tci, sink.my_seq++, sink.next, 0x11, 0);
        sink.open = false;
        return;
    }
    if (n || (flags & 0x01))
        tcp_send(f, h, tci, sink.my_seq, sink.next, 0x10, 0);
}

/* UDP or TCP to port 9: a receipt for the frame */
static void
receipt(const uint8_t *f, size_t len, const struct hdrs *h, uint16_t tci, size_t wire_len, int ipv, int l4v)
{
    struct receipt r;
    const uint8_t *t = f + h->l4;
    size_t i, hl = h->proto == 6 ? (size_t)(t[12] >> 4) * 4 : 8, n = h->l4_len - hl;

    (void)len;
    memset(&r, 0, sizeof(r));
    r.magic = RECEIPT_MAGIC;
    r.wire_len = (uint16_t)wire_len;
    r.tci = tci;
    r.ip_version = (uint8_t)h->version;
    r.protocol = h->proto;
    r.ip_ok = h->version == 6 ? 2 : (uint8_t)ipv;
    r.l4_ok = (uint8_t)l4v;
    r.payload_len = (uint16_t)n;
    r.ip_id = h->version == 4 ? get16(f + 18) : 0;
    r.pattern_ok = 1;
    if (h->proto == 6) {
        uint32_t seq = get32(t + 4);
        r.id = seq;
        r.tcp_flags = t[13];
        for (i = 0; i < n; i++)
            if (t[hl + i] != PATTERN(seq + i))
                r.pattern_ok = 0;
    } else {
        if (n >= 4)
            memcpy(&r.id, t + 8, 4);
        for (i = 4; i < n; i++)
            if (t[hl + i] != PATTERN(i))
                r.pattern_ok = 0;
    }
    send_receipt(f, h, &r, tci);
}

/* A test frame of the host to the guest: UDP to the port the request came from */
static size_t
inject_udp(uint8_t *out, const uint8_t *f, const struct hdrs *h, bool v6, uint32_t id, size_t payload)
{
    unsigned l4 = v6 ? 54 : 34;
    size_t len, i;
    static const uint8_t guest6[16] = { 0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x50 };

    if (v6)
        len = eth_ip6(out, f + 6, HostIp6, guest6, 17, 8 + payload);
    else
        len = eth_ip(out, f + 6, HostIp, f + 26, 17, 8 + payload);
    put16(out + l4, 9998);
    memcpy(out + l4 + 2, f + h->l4, 2);
    put16(out + l4 + 4, (uint16_t)(8 + payload));
    put32(out + l4 + 8, INJECT_MAGIC);
    put32(out + l4 + 12, id);
    for (i = 8; i < payload; i++)
        out[l4 + 8 + i] = PATTERN(i);
    finish(out, len);
    return len;
}

/*
 * The test frames, by id:
 *   1 UDP good          2 UDP bad L4        3 IP header bad      4 TCP good
 *   5 TCP bad           6 UDP no checksum   7 UDPv6 good         8 UDPv6 bad
 *   9 TCPv6 good        10 VLAN 100 prio 5  11 VLAN 200          12 priority 6, VLAN 0
 *   13 IPv4 fragment    14 MTU + 1 (too big) 15 MTU exactly      16 VLAN 100, MTU exactly
 */
static void
inject(const uint8_t *f, const struct hdrs *h, uint16_t mtu)
{
    static uint8_t out[PENDING_FRAME];
    uint32_t id;
    size_t len;
    unsigned l4;

    LOG("network: injecting test frames, MTU %u\n", mtu);
    for (id = 1; id <= 16; id++) {
        bool v6 = id >= 7 && id <= 9;
        uint16_t tci = 0;
        size_t payload = 64;

        if (id == 14 || id == 15 || id == 16)
            payload = (size_t)mtu - 20 - 8 + (id == 14);
        len = inject_udp(out, f, h, v6, id, payload);
        l4 = v6 ? 54 : 34;
        switch (id) {
        case 2: case 8:
            out[l4 + 6] ^= 0x5a;
            break;
        case 3:
            out[24] ^= 0x5a;
            break;
        case 4: case 5: case 9: {
            /* TCP: a header of 20 bytes where UDP's 8 were, the rest as payload */
            uint8_t *t = out + l4;
            uint8_t save[12];
            memcpy(save, t + 8, 8);
            put32(t + 4, 0x2000);
            put32(t + 8, 0);
            t[12] = 0x50;
            t[13] = 0x18;
            put16(t + 14, 8192);
            put16(t + 16, 0);
            put16(t + 18, 0);
            memcpy(t + 20, save, 8);
            if (v6)
                out[20] = 6;
            else
                out[23] = 6;
            finish(out, len);
            if (id == 5)
                t[16] ^= 0x5a;
            break;
        }
        case 6:
            put16(out + l4 + 6, 0);
            break;
        case 10: case 16:
            tci = 5 << 13 | NET_VLAN;
            break;
        case 11:
            tci = 200;
            break;
        case 12:
            tci = 6 << 13;
            break;
        case 13:
            out[20] = 0x20;                     /* more fragments */
            finish(out, len);
            break;
        }
        send_tagged(out, len, tci, 0);
    }
}

/* LOG a bad checksum of a frame from the guest, the first few times */
static void
bad_frame(const char *what, const uint8_t *f, const struct hdrs *h, size_t len)
{
    static unsigned logged;

    if (logged++ < 20)
        LOG("network: bad %s checksum: IPv%u protocol %u, %zu bytes, from port %u\n", what, h->version,
            h->proto, len, h->l4 && h->proto != 1 ? get16(f + h->l4) : 0);
}

/* A frame the guest sent, as on the wire */
static void
network(const uint8_t *wire, size_t wire_len)
{
    static uint8_t f[70000], out[PENDING_FRAME];
    uint16_t tci = 0, type;
    size_t len = wire_len;
    struct hdrs h;
    int ipv = 1, l4v = -1;
    const uint8_t *hip;

    if (wire_len < 14 || wire_len > sizeof(f))
        return;
    if (get16(wire + 12) == 0x8100 && wire_len >= 18) {
        tci = get16(wire + 14);
        memcpy(f, wire, 12);
        memcpy(f + 12, wire + 16, wire_len - 16);
        len -= 4;
        st_tagged++;
    } else {
        memcpy(f, wire, wire_len);
    }
    if (len > 1514)
        st_jumbo++;
    if (len > st_max_frame)
        st_max_frame = len;
    if (len > (size_t)client_mtu + 14) {
        st_oversize++;
        LOG("network: frame of %zu bytes is over the MTU of %u\n", len, client_mtu);
    }
    if ((tci & 0xfff) != 0 && (tci & 0xfff) != NET_VLAN) {
        LOG("network: frame on VLAN %u\n", tci & 0xfff);
        return;
    }
    hip = (tci & 0xfff) ? HostIp100 : HostIp;

    type = get16(f + 12);
    if (type == 0x0806 && len >= 42) {
        const uint8_t *a = f + 14;
        if (a[7] == 1 && !memcmp(a + 24, hip, 4)) {
            uint8_t *r = out + 14;
            LOG("network: ARP who-has %u.%u.%u.1 from %u.%u.%u.%u%s\n", hip[0], hip[1], hip[2],
                a[14], a[15], a[16], a[17], tci ? " (tagged)" : "");
            memcpy(out, f + 6, 6);
            memcpy(out + 6, HostMac, 6);
            out[12] = 0x08; out[13] = 0x06;
            memcpy(r, a, 8);
            r[7] = 2;
            memcpy(r + 8, HostMac, 6);
            memcpy(r + 14, hip, 4);
            memcpy(r + 18, a + 8, 10);
            send_tagged(out, 42, tci, 1000);
        }
        return;
    }

    if (!parse(f, len, &h))
        return;
    if (!ip_ok(f, &h)) {
        st_bad_ip++;
        ipv = 0;
        bad_frame("IP header", f, &h, len);
    }
    l4v = l4_ok(f, &h);
    if (l4v == 0) {
        st_bad_l4++;
        bad_frame(h.proto == 6 ? "TCP" : h.proto == 17 ? "UDP" : "ICMP", f, &h, len);
    }
    if (h.version == 4)
        memcpy(guest_mac, f + 6, 6);

    if (h.version == 4 && h.proto == 17 && h.l4_len >= 8) {
        const uint8_t *u = f + h.l4;
        uint16_t dport = get16(u + 2);
        if (dport == 67) {
            handle_dhcp(u + 8, h.l4_len - 8, tci);
            return;
        }
    }

    if (h.version == 6) {
        const uint8_t *t = f + h.l4;
        /* Neighbour solicitation for the host: advertise */
        if (h.proto == 58 && h.l4_len >= 24 && t[0] == 135 && !memcmp(t + 8, HostIp6, 16)) {
            size_t n = 32, flen;
            uint8_t *a = out + 54;
            flen = eth_ip6(out, f + 6, HostIp6, f + 22, 58, n);
            out[21] = 255;
            memset(a, 0, n);
            a[0] = 136;
            a[4] = 0x60;                        /* solicited, override */
            memcpy(a + 8, HostIp6, 16);
            a[24] = 2; a[25] = 1;
            memcpy(a + 26, HostMac, 6);
            finish(out, flen);
            send_tagged(out, flen, tci, 500);
            return;
        }
        if (memcmp(f + 38, HostIp6, 16))
            return;
        if (h.proto == 58 && h.l4_len >= 8 && t[0] == 128) {
            size_t flen = reply_to(out, f, &h, 58, h.l4_len);
            memcpy(out + 54, t, h.l4_len);
            out[54] = 129;
            finish(out, flen);
            st_ping_in++;
            LOG("network: IPv6 echo request, %zu bytes\n", h.l4_len - 8);
            send_tagged(out, flen, tci, 500);
            return;
        }
    } else if (memcmp(f + 30, hip, 4)) {
        if (h.proto == 1 && f[h.l4] == 0 && !memcmp(f + 26, GuestIp, 4)) {
            st_ping_out_reply++;
            LOG("network: echo reply from 10.93.0.50, seq %u\n", get16(f + h.l4 + 6));
        }
        return;
    }

    if (h.version == 4 && h.proto == 1 && f[h.l4] == 8) {
        size_t flen = reply_to(out, f, &h, 1, h.l4_len);
        memcpy(out + 34, f + h.l4, h.l4_len);
        out[34] = 0;
        finish(out, flen);
        st_ping_in++;
        LOG("network: echo request from %u.%u.%u.%u to %u.%u.%u.1, id %u seq %u, %zu bytes%s\n",
            f[26], f[27], f[28], f[29], hip[0], hip[1], hip[2], get16(f + h.l4 + 4), get16(f + h.l4 + 6),
            h.l4_len - 8, tci ? ", tagged" : "");
        send_tagged(out, flen, tci, 500);
        return;
    }
    if (h.proto == 17 && h.l4_len >= 8) {
        const uint8_t *u = f + h.l4;
        uint16_t dport = get16(u + 2);
        unsigned l4 = h.version == 6 ? 54 : 34;
        if (dport == 7) {
            size_t flen = reply_to(out, f, &h, 17, h.l4_len);
            memcpy(out + l4, u + 2, 2);
            memcpy(out + l4 + 2, u, 2);
            memcpy(out + l4 + 4, u + 4, h.l4_len - 4);
            finish(out, flen);
            VLOG("network: UDP echo of %zu bytes\n", h.l4_len - 8);
            send_tagged(out, flen, tci, 0);
        } else if (dport == 9) {
            receipt(f, len, &h, tci, wire_len, ipv, l4v);
        } else if (dport == 9998 && h.l4_len >= 8 + sizeof(struct inject)) {
            struct inject in;
            memcpy(&in, u + 8, sizeof(in));
            if (in.magic == INJECT_MAGIC)
                inject(f, &h, in.mtu);
        }
        return;
    }
    if (h.proto == 6 && h.l4_len >= 20) {
        uint16_t dport = get16(f + h.l4 + 2);
        if (dport == 5001)
            tcp_sink(f, &h, tci);
        else if (dport == 9)
            receipt(f, len, &h, tci, wire_len, ipv, l4v);
        return;
    }
}

/* TRANSMIT *******************************************************************/

/* What a sender left in the checksum field, the first time of each kind */
static void
note_seed(const char *kind, const uint8_t *f, const struct hdrs *h, size_t l4_len)
{
    static char seen[16][48];
    static unsigned nseen;
    char key[48];
    uint16_t v = get16(f + h->l4 + csum_offset(h->proto));
    const char *what;
    unsigned i;

    if (v == (uint16_t)pseudo(f, h, l4_len, true))
        what = "the pseudo header sum with the length";
    else if (v == (uint16_t)pseudo(f, h, l4_len, false))
        what = "the pseudo header sum without the length";
    else if (v == 0)
        what = "0";
    else
        what = "something else";
    snprintf(key, sizeof(key), "%s/%s", kind, what);
    for (i = 0; i < nseen; i++)
        if (!strcmp(seen[i], key))
            return;
    if (nseen < 16)
        strcpy(seen[nseen++], key);
    LOG("Tx: %s: the checksum field holds %s (%#06x)\n", kind, what, v);
}

/* The checksum of TCP or UDP from scratch, as the firmware computes it */
static void
fill_l4(uint8_t *f, const struct hdrs *h)
{
    uint16_t c;

    put16(f + h->l4 + csum_offset(h->proto), 0);
    c = csum(f + h->l4, h->l4_len, pseudo(f, h, h->l4_len, true));
    if (c == 0 && h->proto == 17)
        c = 0xffff;
    put16(f + h->l4 + csum_offset(h->proto), c);
}

static void
fill_ip(uint8_t *f, const struct hdrs *h)
{
    put16(f + 24, 0);
    put16(f + 24, csum(f + 14, h->l4 - 14, 0));
}

/* Hands a frame to the network, with the start BD's tag */
static void
transmit(uint8_t *f, size_t len, uint16_t tci, bool tagged)
{
    static uint8_t w[70004];

    if (!tagged) {
        network(f, len);
        return;
    }
    memcpy(w, f, 12);
    put16(w + 12, 0x8100);
    put16(w + 14, tci);
    memcpy(w + 16, f + 12, len - 12);
    network(w, len + 4);
}

/* One packet of the Tx ring: the offloads of its start and parsing BDs */
static void
tx_packet(uint8_t *f, size_t len, uint8_t flags, uint16_t vlan, uint32_t pd, unsigned first_len,
          unsigned nbd, const unsigned *bd_len, unsigned ndata)
{
    bool tagged = ((flags & ETH_TX_BD_FLAGS_VLAN_MODE) >> ETH_TX_BD_FLAGS_VLAN_MODE_SHIFT) == X_ETH_OUTBAND_VLAN;
    unsigned l4off = ((pd & ETH_TX_PARSE_BD_E2_L4_HDR_START_OFFSET_W) >>
                      ETH_TX_PARSE_BD_E2_L4_HDR_START_OFFSET_W_SHIFT) * 2;
    unsigned thl = ((pd & ETH_TX_PARSE_BD_E2_TCP_HDR_LENGTH_DW) >> ETH_TX_PARSE_BD_E2_TCP_HDR_LENGTH_DW_SHIFT) * 4;
    unsigned mss = (pd & ETH_TX_PARSE_BD_E2_LSO_MSS) >> ETH_TX_PARSE_BD_E2_LSO_MSS_SHIFT;
    bool v6 = flags & ETH_TX_BD_FLAGS_IPV6, udp = flags & ETH_TX_BD_FLAGS_IS_UDP;
    struct hdrs h;

    if (nbd > MAX_FETCH_BD) {
        st_lso_violations++;
        LOG("Tx: a packet of %u BDs, more than the %u the firmware fetches\n", nbd, MAX_FETCH_BD);
    }

    if (!(flags & ETH_TX_BD_FLAGS_SW_LSO)) {
        if (flags & (ETH_TX_BD_FLAGS_L4_CSUM | ETH_TX_BD_FLAGS_IP_CSUM)) {
            bool ok = parse(f, len, &h);
            st_csum_offload++;
            if (!ok) {
                LOG("Tx: checksum offload of a frame that is not IP\n");
            } else {
                if ((flags & ETH_TX_BD_FLAGS_IP_CSUM) && h.version == 4)
                    fill_ip(f, &h);
                if (flags & ETH_TX_BD_FLAGS_L4_CSUM) {
                    if (h.l4 != l4off || (h.version == 6) != v6 || h.proto != (udp ? 17 : 6) ||
                        (!udp && thl != (unsigned)(f[h.l4 + 12] >> 4) * 4))
                        LOG("Tx: the parsing BD does not match the frame: L4 at %u (BD %u), IPv%u (BD %s), "
                            "protocol %u (BD %s), TCP header %u (BD %u)\n", h.l4, l4off, h.version,
                            v6 ? "6" : "4", h.proto, udp ? "UDP" : "TCP",
                            h.proto == 6 ? (f[h.l4 + 12] >> 4) * 4 : 0, thl);
                    note_seed(udp ? (v6 ? "UDPv6 checksum" : "UDPv4 checksum") :
                                    (v6 ? "TCPv6 checksum" : "TCPv4 checksum"), f, &h, h.l4_len);
                    fill_l4(f, &h);
                }
            }
        }
        transmit(f, len, vlan, tagged);
        return;
    }

    /* A large send: cut into pieces of the MSS */
    {
        static uint8_t seg[PENDING_FRAME + 64];
        unsigned hlen, i, n;
        size_t payload, off;
        uint32_t seq;
        uint16_t id;
        uint8_t tflags;
        size_t l4_total;

        st_lso++;
        if (!parse(f, len, &h)) {
            /* The IP lengths of a large send may be the whole or 0 */
            memset(&h, 0, sizeof(h));
            h.l3 = 14;
            h.version = v6 ? 6 : 4;
            h.l4 = l4off;
            h.proto = 6;
        }
        hlen = l4off + thl;
        if (h.l4 != l4off || h.proto != 6 || (h.version == 6) != v6 || thl < 20 ||
            thl != (unsigned)(f[l4off + 12] >> 4) * 4 || hlen > len || mss == 0) {
            st_lso_violations++;
            LOG("Tx: bad large send: L4 at %u (BD %u), protocol %u, IPv%u (BD %s), TCP header %u (BD %u), "
                "MSS %u, %zu bytes\n", h.l4, l4off, h.proto, h.version, v6 ? "6" : "4",
                (f[l4off + 12] >> 4) * 4, thl, mss, len);
            return;
        }
        if (first_len != hlen) {
            st_lso_violations++;
            LOG("Tx: large send with %u bytes in its first BD, its headers are %u\n", first_len, hlen);
        }
        /* Linux bnx2x_pkt_req_lin: each window of BDs carries an MSS at least */
        if (ndata >= MAX_FETCH_BD - 3) {
            unsigned wnd = MAX_FETCH_BD - 3, j, sum;
            for (i = 0; i + wnd <= ndata; i++) {
                for (sum = 0, j = i; j < i + wnd; j++)
                    sum += bd_len[j];
                if (sum < mss) {
                    st_lso_violations++;
                    LOG("Tx: large send: BDs %u..%u carry %u bytes, less than the MSS %u\n", i, i + wnd - 1,
                        sum, mss);
                    break;
                }
            }
        }
        l4_total = len - l4off;
        note_seed(v6 ? "TCPv6 large send" : "TCPv4 large send", f, &h, l4_total);

        payload = len - hlen;
        seq = get32(f + l4off + 4);
        tflags = f[l4off + 13];
        id = h.version == 4 ? get16(f + 18) : 0;
        for (off = 0, n = 0; off < payload || (payload == 0 && n == 0); off += mss, n++) {
            size_t chunk = payload - off < mss ? payload - off : mss;
            bool last = off + chunk >= payload;
            struct hdrs sh;

            memcpy(seg, f, hlen);
            memcpy(seg + hlen, f + hlen + off, chunk);
            if (h.version == 4) {
                put16(seg + 16, (uint16_t)(hlen - 14 + chunk));
                put16(seg + 18, (uint16_t)(id + n));
            } else {
                put16(seg + 18, (uint16_t)(hlen - 54 + chunk));
            }
            put32(seg + l4off + 4, seq + (uint32_t)off);
            seg[l4off + 13] = tflags;
            if (!last)
                seg[l4off + 13] &= (uint8_t)~0x09;              /* FIN, PSH */
            if (n)
                seg[l4off + 13] &= (uint8_t)~0x80;              /* CWR */
            parse(seg, hlen + chunk, &sh);
            if (h.version == 4)
                fill_ip(seg, &sh);
            fill_l4(seg, &sh);
            st_lso_segments++;
            transmit(seg, hlen + chunk, vlan, tagged);
            if (payload == 0)
                break;
        }
        VLOG("Tx: large send of %zu bytes, MSS %u: %u segments\n", payload, mss, n);
    }
}

static void
tx_doorbell(uint32_t cid, uint16_t prod)
{
    unsigned packets = 0;
    static uint8_t frame[70000];

    if (!q.active || cid != q.cid) {
        LOG("doorbell for cid %u, producer %u, no such queue\n", cid, prod);
        return;
    }
    while (q.tx_bd_cons != prod) {
        union eth_tx_bd_types bd;
        size_t len = 0;
        unsigned nbd, i, first_len = 0, ndata = 0, bd_len[256];
        uint8_t flags;
        uint16_t vlan;
        uint32_t pd = 0;
        uint16_t total = 0;

        if (q.tx_bd_cons % TX_DESC_CNT == TX_DESC_CNT - 1) {
            q.tx_bd_cons++;
            continue;
        }
        dma(ring_addr(q.tx_pages, q.tx_npages, TX_DESC_CNT, sizeof(bd), q.tx_bd_cons),
            &bd, sizeof(bd), false);
        nbd = bd.start_bd.nbd;
        flags = bd.start_bd.bd_flags.as_bitfield;
        vlan = bd.start_bd.vlan_or_ethertype;
        if (!(flags & ETH_TX_BD_FLAGS_START_BD) || nbd < 2) {
            LOG("Tx BD %u is not a start BD (flags %#x, nbd %u)\n", q.tx_bd_cons, flags, nbd);
            q.tx_bd_cons = prod;
            break;
        }
        for (i = 0; i < nbd; ) {
            if (q.tx_bd_cons % TX_DESC_CNT == TX_DESC_CNT - 1) {
                q.tx_bd_cons++;
                continue;
            }
            if (i > 0)
                dma(ring_addr(q.tx_pages, q.tx_npages, TX_DESC_CNT, sizeof(bd), q.tx_bd_cons),
                    &bd, sizeof(bd), false);
            if (i == 0 || i >= 2) {
                uint64_t a = (uint64_t)bd.reg_bd.addr_hi << 32 | bd.reg_bd.addr_lo;
                unsigned n = i == 0 ? bd.start_bd.nbytes : bd.reg_bd.nbytes;
                if (len + n <= sizeof(frame))
                    dma(a, frame + len, n, false);
                len += n;
                if (i == 0)
                    first_len = n;
                else {
                    if (i == 2)
                        total = bd.reg_bd.total_pkt_bytes;
                    if (ndata < 256)
                        bd_len[ndata++] = n;
                }
            } else if (i == 1) {
                pd = bd.parse_bd_e2.parsing_data;
            }
            q.tx_bd_cons++;
            i++;
        }
        packets++;
        st_tx++;
        q.tx_pkt_cons++;
        if (ndata && total && total != len)
            LOG("Tx: total_pkt_bytes %u, the packet has %zu\n", total, len);
        if (len >= 14 && len <= sizeof(frame)) {
            VLOG("Tx %zu bytes to %02x:%02x:%02x:%02x:%02x:%02x type %02x%02x, flags %#x, parsing %#x\n",
                 len, frame[0], frame[1], frame[2], frame[3], frame[4], frame[5], frame[12], frame[13],
                 flags, pd);
            tx_packet(frame, len, flags, vlan, pd, first_len, nbd, bd_len, ndata);
        }
    }
    if (packets)
        fsb_update(q.tx_sb_index, q.tx_pkt_cons);
}

/* REGISTERS ******************************************************************/

static bool
in(uint32_t a, uint32_t base, uint32_t size)
{
    return a >= base && a < base + size;
}

/* The storms' RAM shows in two places: as SEM fast memory and in its BAR window */
static uint32_t
canon(uint32_t a)
{
    static const uint32_t sem[4][2] = {
        { USEM_REG_FAST_MEMORY, BAR_USTRORM_INTMEM }, { CSEM_REG_FAST_MEMORY, BAR_CSTRORM_INTMEM },
        { XSEM_REG_FAST_MEMORY, BAR_XSTRORM_INTMEM }, { TSEM_REG_FAST_MEMORY, BAR_TSTRORM_INTMEM },
    };
    for (unsigned i = 0; i < 4; i++)
        if (a >= sem[i][0] && a < sem[i][0] + 0x10000)
            return a - sem[i][0] + sem[i][1];
    return a;
}

static uint32_t
reg_read(uint32_t a)
{
    switch (a) {
    case PXP2_REG_RQ_CFG_DONE:
    case PXP2_REG_RD_INIT_DONE:
    case ATC_REG_ATC_INIT_DONE:
    case CFC_REG_LL_INIT_DONE:
    case CFC_REG_AC_INIT_DONE:
    case CFC_REG_CAM_INIT_DONE:
        return 1;
    case CFC_REG_NUM_LCIDS_INSIDE_PF:
    case DORQ_REG_PF_USAGE_CNT:
    case QM_REG_PF_USG_CNT_0:
    case QM_REG_PF_USG_CNT_0 + 4:
    case TM_REG_LIN0_VNIC_UC:
    case TM_REG_LIN0_VNIC_UC + 4:
    case TM_REG_LIN0_NUM_SCANS:
    case TM_REG_LIN0_NUM_SCANS + 4:
    case IGU_REG_RESET_MEMORIES:
        return 0;
    case IGU_REG_ATTENTION_ACK_BITS:
        return attn_ack;
    }
    if (a == BAR_IGU_INTMEM + IGU_REG_SISR_MDPC_WMASK_LSB_UPPER * 8) {
        uint32_t v = sisr;
        sisr = 0;
        VLOG("SISR -> %#x\n", v);
        return v;
    }
    for (unsigned i = 0; i < 16; i++)
        if (a == dmae_go[i])
            return 0;
    return R(a);
}

static void
reg_write(uint32_t a, uint32_t old, uint32_t v)
{
    unsigned i;

    /* Reset registers: a set and a clear address beside each */
    if (a == GRCBASE_MISC + MISC_REGISTERS_RESET_REG_1_SET) { R(MISC_REG_RESET_REG_1) |= v; return; }
    if (a == GRCBASE_MISC + MISC_REGISTERS_RESET_REG_1_CLEAR) { R(MISC_REG_RESET_REG_1) &= ~v; return; }
    if (a == GRCBASE_MISC + MISC_REGISTERS_RESET_REG_2_SET) { R(MISC_REG_RESET_REG_2) |= v; return; }
    if (a == GRCBASE_MISC + MISC_REGISTERS_RESET_REG_2_CLEAR) { R(MISC_REG_RESET_REG_2) &= ~v; return; }
    if (a == GRCBASE_MISC + MISC_REGISTERS_RESET_REG_3_SET) { R(MISC_REG_RESET_REG_3) |= v; return; }
    if (a == GRCBASE_MISC + MISC_REGISTERS_RESET_REG_3_CLEAR) { R(MISC_REG_RESET_REG_3) &= ~v; return; }

    /* Hardware locks: write the bit to +4 to take it, to +0 to give it back */
    for (i = 0; i < 8; i++) {
        uint32_t base = i < 6 ? MISC_REG_DRIVER_CONTROL_1 + i * 8 : MISC_REG_DRIVER_CONTROL_7 + (i - 6) * 8;
        if (a == base + 4) {
            R(base) |= v;
            R(a) = 0;
            return;
        }
        if (a == base) {
            R(base) = old & ~v;
            return;
        }
    }

    for (i = 0; i < 16; i++)
        if (a == dmae_go[i]) {
            R(a) = 0;
            if (v)
                dmae(i);
            return;
        }

    if (a == XSDM_REG_OPERATION_GEN) {
        unsigned func = (v & SDM_OP_GEN_AGG_VECT_IDX) >> SDM_OP_GEN_AGG_VECT_IDX_SHIFT;
        LOG("final cleanup of function %u\n", func);
        R(BAR_CSTRORM_INTMEM + CSTORM_FINAL_CLEANUP_COMPLETE_OFFSET(func)) = 1;
        /* The function's attention state goes with it: what the last driver
         * acknowledged but never saw deasserted is forgotten */
        attn_bits = attn_ack = 0;
        return;
    }

    if (a == IGU_REG_COMMAND_REG_CTRL) {
        unsigned addr = (v & IGU_CTRL_REG_ADDRESS) >> IGU_CTRL_REG_ADDRESS_SHIFT;
        uint32_t data = R(IGU_REG_COMMAND_REG_32LSB_DATA);
        if (addr >= IGU_CMD_E2_PROD_UPD_BASE && (data & IGU_REGULAR_CLEANUP_SET)) {
            unsigned sb = addr - IGU_CMD_E2_PROD_UPD_BASE;
            R(IGU_REG_CSTORM_TYPE_0_SB_CLEANUP + (sb / 32) * 4) |= 1u << (sb % 32);
            /* What the SB had pending from the last driver goes */
            if (sb < IGU_SBS) {
                int vec = igu_vector(sb);
                sb_armed[sb] = sb_update[sb] = false;
                if (vec >= 0)
                    sisr &= ~(1u << vec);
            }
            VLOG("IGU SB %u cleaned up\n", sb);
        }
        return;
    }
    if (a == IGU_REG_RESET_MEMORIES) {
        R(a) = 0;
        return;
    }
    if (a == IGU_REG_PF_CONFIGURATION && old != v)
        LOG("IGU PF configuration %#x (%s%s%s%s%s)\n", v,
            v & IGU_PF_CONF_FUNC_EN ? "func " : "", v & IGU_PF_CONF_MSI_MSIX_EN ? "msi " : "",
            v & IGU_PF_CONF_INT_LINE_EN ? "intx " : "", v & IGU_PF_CONF_ATTN_BIT_EN ? "attn " : "",
            v & IGU_PF_CONF_SINGLE_ISR_EN ? "single-isr" : "");

    if (in(a, BAR_IGU_INTMEM, 0x10000)) {
        unsigned cmd = (a - BAR_IGU_INTMEM) / 8;
        if (cmd >= IGU_CMD_INT_ACK_BASE && cmd < IGU_CMD_INT_ACK_BASE + IGU_SBS) {
            igu_ack(cmd - IGU_CMD_INT_ACK_BASE, v);
        } else if (cmd == IGU_CMD_ATTN_BIT_SET_UPPER) {
            attn_ack |= v;
            attn_write(false);
        } else if (cmd == IGU_CMD_ATTN_BIT_CLR_UPPER) {
            attn_ack &= ~v;
            attn_write(false);
        }
        return;
    }

    if (a == GRCBASE_EMAC0 + EMAC_REG_EMAC_MDIO_COMM || a == GRCBASE_EMAC1 + EMAC_REG_EMAC_MDIO_COMM) {
        if (v & EMAC_MDIO_COMM_START_BUSY)
            mdio(a - EMAC_REG_EMAC_MDIO_COMM, v);
        return;
    }

    if (a == NIG_REG_MASK_INTERRUPT_PORT0) {
        nig_mask_written(old, v);
        return;
    }

    /* The SPQ producer: a 16-bit doorbell. A dword written there is the
     * driver clearing the SPQ data as it sets the function up, after which
     * the storm starts over. */
    if (a == (BAR_XSTRORM_INTMEM + XSTORM_SPQ_PROD_OFFSET(0)) / 4 * 4) {
        if (access_size == 4 && v == 0)
            spq_cons = 0;
        else
            spq_process();
        return;
    }
    if (in(a, BAR_XSTRORM_INTMEM + XSTORM_SPQ_DATA_OFFSET(0), XSTORM_SPQ_DATA_SIZE)) {
        spq_cons = 0;
        return;
    }
    /* The EQ's base address; its producer field is where the driver says how
     * far it consumed */
    if (in(a, BAR_CSTRORM_INTMEM + CSTORM_EVENT_RING_DATA_OFFSET(0), sizeof(struct regpair_native))) {
        eq_prod = 0;
        return;
    }
    if (in(a, BAR_CSTRORM_INTMEM + CSTORM_SP_STATUS_BLOCK_DATA_OFFSET(0),
           sizeof(struct hc_sp_status_block_data))) {
        dsb_running = 0;
        return;
    }
    if (in(a, BAR_USTRORM_INTMEM + USTORM_RX_PRODS_E2_OFFSET(q.qzone), 8)) {
        flush_pending();
        return;
    }

    if (a == SHMEM(func_mb[0].drv_mb_header)) {
        mcp_command(v);
        return;
    }
    if (a == SHMEM(func_mb[0].drv_pulse_mb)) {
        R(SHMEM(func_mb[0].mcp_pulse_mb)) = v & DRV_PULSE_SEQ_MASK;
        return;
    }
}

static ssize_t
bar0_access(vfu_ctx_t *c, char *buf, size_t count, loff_t offset, bool is_write)
{
    uint32_t a, old, v;
    (void)c;

    if (offset < 0 || (size_t)offset + count > BAR0_SIZE || count > 8) {
        LOG("unsupported BAR0 access %#llx/%zu\n", (unsigned long long)offset, count);
        if (!is_write)
            memset(buf, 0xff, count);
        return count;
    }
    pthread_mutex_lock(&lock);
    access_size = count == 8 ? 4 : (unsigned)count;
    if (count == 8) {
        /* Two dwords */
        for (int k = 0; k < 2; k++) {
            a = canon((uint32_t)offset + k * 4);
            if (is_write) {
                old = R(a);
                memcpy(&v, buf + k * 4, 4);
                R(a) = v;
                reg_write(a, old, v);
            } else {
                v = reg_read(a);
                memcpy(buf + k * 4, &v, 4);
            }
        }
    } else {
        a = canon((uint32_t)offset & ~3u);
        if (is_write) {
            old = R(a);
            memcpy((uint8_t *)regs + a + (offset & 3), buf, count);
            reg_write(a, old, R(a));
        } else {
            v = reg_read(a);
            memcpy(buf, (uint8_t *)&v + (offset & 3), count);
        }
    }
    access_size = 4;
    pthread_mutex_unlock(&lock);
    return count;
}

static ssize_t
bar2_access(vfu_ctx_t *c, char *buf, size_t count, loff_t offset, bool is_write)
{
    uint32_t v = 0;
    (void)c;

    if (!is_write) {
        memset(buf, 0, count);
        return count;
    }
    memcpy(&v, buf, count < 4 ? count : 4);
    pthread_mutex_lock(&lock);
    tx_doorbell((uint32_t)(offset >> DB_SHIFT), (uint16_t)(v >> 16));
    pthread_mutex_unlock(&lock);
    return count;
}

/* Config space past the header: the GRC window and the ME register */
static ssize_t
cfg_access(vfu_ctx_t *c, char *buf, size_t count, loff_t offset, bool is_write)
{
    (void)c;
    if (offset < 0 || (size_t)offset + count > sizeof(cfgx))
        return count;
    pthread_mutex_lock(&lock);
    if (is_write) {
        memcpy(cfgx + offset, buf, count);
        if (offset == PCICFG_GRC_DATA && count == 4) {
            uint32_t a, v, old;
            memcpy(&a, cfgx + PCICFG_GRC_ADDRESS, 4);
            memcpy(&v, buf, 4);
            a = canon(a & ~3u);
            if (a < BAR0_SIZE) {
                old = R(a);
                R(a) = v;
                reg_write(a, old, v);
            }
        }
    } else {
        if (offset == PCICFG_GRC_DATA && count == 4) {
            uint32_t a, v = 0;
            memcpy(&a, cfgx + PCICFG_GRC_ADDRESS, 4);
            if ((a & ~3u) < BAR0_SIZE)
                v = reg_read(canon(a & ~3u));
            memcpy(cfgx + PCICFG_GRC_DATA, &v, 4);
        }
        memcpy(buf, cfgx + offset, count);
    }
    pthread_mutex_unlock(&lock);
    return count;
}

/* SET-UP *********************************************************************/

static void
load_firmware(const char *path)
{
    FILE *f = fopen(path, "rb");
    struct bnx2x_fw_file_hdr *h;
    uint32_t off, len, n;
    const uint8_t *s;

    if (!f)
        err(EXIT_FAILURE, "%s", path);
    fseek(f, 0, SEEK_END);
    fw_len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    fw = malloc(fw_len);
    if (fread(fw, 1, fw_len, f) != fw_len)
        err(EXIT_FAILURE, "%s", path);
    fclose(f);

    h = (struct bnx2x_fw_file_hdr *)fw;
    off = __builtin_bswap32(h->iro_arr.offset);
    len = __builtin_bswap32(h->iro_arr.len);
    if (off + len > fw_len || len / 12 > 512)
        errx(EXIT_FAILURE, "%s: bad IRO section", path);
    s = fw + off;
    for (n = 0; n < len / 12; n++) {
        uint32_t w0, w1, w2;
        memcpy(&w0, s + n * 12, 4);
        memcpy(&w1, s + n * 12 + 4, 4);
        memcpy(&w2, s + n * 12 + 8, 4);
        w0 = __builtin_bswap32(w0); w1 = __builtin_bswap32(w1); w2 = __builtin_bswap32(w2);
        iro_tab[n].base = w0;
        iro_tab[n].m1 = (uint16_t)(w1 >> 16);
        iro_tab[n].m2 = (uint16_t)w1;
        iro_tab[n].m3 = (uint16_t)(w2 >> 16);
        iro_tab[n].size = (uint16_t)w2;
    }
    bp->iro_arr = iro_tab;
    {
        const uint8_t *v = fw + __builtin_bswap32(h->fw_version.offset);
        LOG("firmware %s: %u.%u.%u.%u, %u IRO entries\n", path, v[0], v[1], v[2], v[3], n);
    }
}

static void
reset_state(void)
{
    unsigned i;

    memset(regs, 0, BAR0_SIZE);
    memset(phy_regs, 0, sizeof(phy_regs));
    memset(&q, 0, sizeof(q));
    memset(sb_armed, 0, sizeof(sb_armed));
    memset(sb_update, 0, sizeof(sb_update));
    sisr = attn_bits = attn_ack = 0;
    attn_index = 0;
    spq_cons = eq_prod = dsb_running = 0;
    func_started = false;
    common_loaded = false;
    ucast_count = 0;
    rx_state = ETH_FILTER_RULES_CMD_UCAST_DROP_ALL | ETH_FILTER_RULES_CMD_MCAST_DROP_ALL;
    link_up = link_signalled = false;
    link_due = 0;
    pending_count = 0;
    guest_has_ip100 = false;
    memset(&sink, 0, sizeof(sink));

    /* BCM57810 B0, two-port mode */
    R(MISC_REG_CHIP_NUM) = 0x168e;
    R(MISC_REG_CHIP_REV) = 1;
    R(MISC_REG_BOND_ID) = 0;
    R(MISC_REG_PORT4MODE_EN_OVWR) = 0;
    R(MISC_REG_PORT4MODE_EN) = 0;
    R(MISC_REG_WC0_CTRL_PHY_ADDR) = 1;
    R(MISC_REG_SHARED_MEM_ADDR) = SHMEM_BASE;
    R(MISC_REG_GENERIC_CR_0) = SHMEM2_BASE;
    /* Out of reset, as after the bootcode ran */
    R(MISC_REG_RESET_REG_1) = 0xffffffff;
    R(MISC_REG_RESET_REG_2) = 0xffffffff;

    /* IGU in normal mode; CAM: SB 0 default (vector 0), 1..16 for queues */
    R(IGU_REG_BLOCK_CONFIGURATION) = 0;
    for (i = 0; i < IGU_SBS; i++)
        R(IGU_REG_MAPPING_MEMORY + i * 4) = IGU_REG_MAPPING_MEMORY_VALID |
            (i << IGU_REG_MAPPING_MEMORY_VECTOR_SHIFT) |
            ((IGU_FID_ENCODE_IS_PF | 0) << IGU_REG_MAPPING_MEMORY_FID_SHIFT);

    /* The bootcode's shared memory */
    R(SHMEM(validity_map[0])) = SHR_MEM_VALIDITY_DEV_INFO | SHR_MEM_VALIDITY_MB;
    R(SHMEM(validity_map[1])) = SHR_MEM_VALIDITY_DEV_INFO | SHR_MEM_VALIDITY_MB;
    R(SHMEM(dev_info.bc_rev)) = 0x070e0000;     /* 7.14.0 */
    R(SHMEM(dev_info.shared_feature_config.config)) = SHARED_FEAT_CFG_FORCE_SF_MODE_FORCED_SF;
    for (i = 0; i < 2; i++) {
        R(SHMEM(dev_info.port_hw_config[i].mac_upper)) = PortMac[0] << 8 | PortMac[1];
        R(SHMEM(dev_info.port_hw_config[i].mac_lower)) = (uint32_t)PortMac[2] << 24 |
            PortMac[3] << 16 | PortMac[4] << 8 | (PortMac[5] + i);
        R(SHMEM(dev_info.port_hw_config[i].speed_capability_mask)) =
            PORT_HW_CFG_SPEED_CAPABILITY_D0_10G | PORT_HW_CFG_SPEED_CAPABILITY_D0_1G;
        R(SHMEM(dev_info.port_hw_config[i].speed_capability_mask2)) =
            PORT_HW_CFG_SPEED_CAPABILITY2_D0_10G | PORT_HW_CFG_SPEED_CAPABILITY2_D0_1G;
        R(SHMEM(dev_info.port_hw_config[i].default_cfg)) = PORT_HW_CFG_NET_SERDES_IF_XFI;
        R(SHMEM(dev_info.port_hw_config[i].external_phy_config)) =
            PORT_HW_CFG_XGXS_EXT_PHY_TYPE_DIRECT;
        R(SHMEM(dev_info.port_hw_config[i].external_phy_config2)) =
            PORT_HW_CFG_XGXS_EXT_PHY2_TYPE_NOT_CONN;
        R(SHMEM(dev_info.port_feature_config[i].link_config)) =
            PORT_FEATURE_LINK_SPEED_10G_CX4 | PORT_FEATURE_FLOW_CONTROL_NONE;
    }
    R(SHMEM2(size)) = sizeof(struct shmem2_region);
    phy_status();
}

static void *
timer_thread(void *arg)
{
    uint64_t next_stats = 0;
    (void)arg;

    for (;;) {
        uint64_t t;
        usleep(2000);
        t = now_us();
        pthread_mutex_lock(&lock);
        if (link_due && t >= link_due) {
            link_due = 0;
            if (cable && !link_up) {
                link_up = true;
                phy_status();
                LOG("PHY: link up, 10G XFI\n");
            }
            if (link_up != link_signalled && R(NIG_REG_MASK_INTERRUPT_PORT0)) {
                link_signalled = link_up;
                R(NIG_REG_STATUS_INTERRUPT_PORT0) |= NIG_STATUS_INTERRUPT_PORT0_REG_STATUS_XGXS0_LINK10G;
                LOG("NIG: link attention\n");
                attn_set(ATTN_NIG_FOR_FUNC, true);
            }
        }
        flush_pending();
        if (guest_has_ip && next_ping && t >= next_ping && ping_seq < 4) {
            ping_guest();
            next_ping = t + 1000000;
        }
        if (t >= next_stats) {
            if (next_stats)
                LOG("stats: %lu frames from the guest, %lu to it, %lu dropped, %lu pings to 10.93.0.1, "
                    "%lu replies from the guest, %lu interrupts, %lu DMAE commands (%lu dwords), "
                    "link %s\n", st_tx, st_rx, st_rx_drop, st_ping_in, st_ping_out_reply, irqs_sent,
                    dmae_count, dmae_dwords, link_up ? "up" : "down");
            if (next_stats)
                LOG("stats: %lu tagged, %lu jumbo (largest %zu), %lu over the MTU, %lu bad IP and %lu bad "
                    "TCP/UDP/ICMP checksums, %lu checksum offloads, %lu large sends in %lu segments, "
                    "%lu Tx rule violations, %lu receipts, %lu bytes to the TCP sink\n",
                    st_tagged, st_jumbo, st_max_frame, st_oversize, st_bad_ip, st_bad_l4, st_csum_offload,
                    st_lso, st_lso_segments, st_lso_violations, st_receipts, st_sink_bytes);
            next_stats = t + 20000000;
        }
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

static void
dma_register(vfu_ctx_t *c, vfu_dma_info_t *info)
{
    (void)c;
    VLOG("DMA region %#llx+%#zx %s\n", (unsigned long long)(uintptr_t)info->iova.iov_base,
         info->iova.iov_len, info->vaddr ? "mapped" : "not mappable");
}

static void dma_unregister(vfu_ctx_t *c, vfu_dma_info_t *i) { (void)c; (void)i; }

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
    int opt;
    pthread_t th;
    vfu_pci_config_space_t *cfg;

    while ((opt = getopt(argc, argv, "vnd")) != -1) {
        if (opt == 'v') verbose = true;
        else if (opt == 'n') no_msi = true;
        else if (opt == 'd') no_dsb_irq = true;
        else goto usage;
    }
    if (argc - optind != 2) {
usage:
        errx(EXIT_FAILURE, "usage: %s [-v] [-n] [-d] <vfio-user socket> <bnx2x-e2-7.13.21.0.fw>", argv[0]);
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    regs = calloc(1, BAR0_SIZE);
    if (!regs)
        err(EXIT_FAILURE, "regs");
    load_firmware(argv[optind + 1]);
    reset_state();

    ctx = vfu_create_ctx(VFU_TRANS_SOCK, argv[optind], 0, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx) err(EXIT_FAILURE, "vfu_create_ctx");
    vfu_setup_log(ctx, log_cb, verbose ? LOG_DEBUG : LOG_ERR);
    if (vfu_pci_init(ctx, VFU_PCI_TYPE_EXPRESS, PCI_HEADER_TYPE_NORMAL, 0) < 0)
        err(EXIT_FAILURE, "vfu_pci_init");
    /* A Dell-branded BCM57810: PCI\VEN_14E4&DEV_168E&SUBSYS_1006103C is HP; any will do */
    vfu_pci_set_id(ctx, 0x14e4, 0x168e, 0x14e4, 0x1006);
    vfu_pci_set_class(ctx, 0x02, 0x00, 0x00);
    cfg = vfu_pci_get_config_space(ctx);
    cfg->hdr.rid = 0x10;                /* B0 */
    cfg->hdr.intr.ipin = 1;

    /* Capabilities where the real chip has them, clear of the GRC window */
    {
        struct pmcap pm = { .hdr.id = PCI_CAP_ID_PM, .pc.vs = 3 };
        if (vfu_pci_add_capability(ctx, 0x48, 0, &pm) < 0)
            err(EXIT_FAILURE, "PM capability");
    }
    if (!no_msi) {
        struct msicap msi = { .hdr.id = PCI_CAP_ID_MSI, .mc.c64 = 1, .mc.mmc = 0 };
        if (vfu_pci_add_capability(ctx, 0x58, 0, &msi) < 0)
            err(EXIT_FAILURE, "MSI capability");
    }
    {
        struct pxcap px = { .hdr.id = PCI_CAP_ID_EXP, .pxcaps.ver = 2, .pxdcap.mps = 1 };
        if (vfu_pci_add_capability(ctx, 0xac, 0, &px) < 0)
            err(EXIT_FAILURE, "PCIe capability");
    }

    if (vfu_setup_region(ctx, VFU_PCI_DEV_CFG_REGION_IDX, 4096, cfg_access,
                         VFU_REGION_FLAG_RW, NULL, 0, -1, 0) < 0)
        err(EXIT_FAILURE, "config region");
    if (vfu_setup_region(ctx, VFU_PCI_DEV_BAR0_REGION_IDX, BAR0_SIZE, bar0_access,
                         VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM, NULL, 0, -1, 0) < 0)
        err(EXIT_FAILURE, "BAR0");
    if (vfu_setup_region(ctx, VFU_PCI_DEV_BAR2_REGION_IDX, BAR2_SIZE, bar2_access,
                         VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM, NULL, 0, -1, 0) < 0)
        err(EXIT_FAILURE, "BAR2");
    if (vfu_setup_device_nr_irqs(ctx, VFU_DEV_INTX_IRQ, 1) < 0)
        err(EXIT_FAILURE, "INTx");
    if (!no_msi && vfu_setup_device_nr_irqs(ctx, VFU_DEV_MSI_IRQ, 1) < 0)
        err(EXIT_FAILURE, "MSI");
    if (vfu_setup_device_dma(ctx, LIBVFIO_USER_MAX_DMA_REGIONS, dma_register, dma_unregister) < 0)
        err(EXIT_FAILURE, "dma");
    if (vfu_setup_device_reset_cb(ctx, device_reset) < 0)
        err(EXIT_FAILURE, "reset cb");
    if (vfu_realize_ctx(ctx) < 0) err(EXIT_FAILURE, "realize");

    LOG("BCM57810 %02x:%02x:%02x:%02x:%02x:%02x%s; waiting for QEMU on %s\n",
        PortMac[0], PortMac[1], PortMac[2], PortMac[3], PortMac[4], PortMac[5],
        no_msi ? ", INTx only" : "", argv[optind]);
    if (vfu_attach_ctx(ctx) < 0) err(EXIT_FAILURE, "attach");
    LOG("attached\n");

    if (pthread_create(&th, NULL, timer_thread, NULL))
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
