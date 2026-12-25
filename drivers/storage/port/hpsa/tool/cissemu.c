/*
 * PROJECT:     ReactOS HP Smart Array (CISS) Storport Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A Smart Array P420i (PCI 103C:323B, CISS) for QEMU, over vfio-user
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * There is no QEMU model of any Smart Array, and the controller this driver
 * is for sits in a server that cannot be used for testing, so this is one.
 * It serves stock QEMU's vfio-user-pci device through libvfio-user and
 * behaves as the Open CISS interface and the Linux hpsa driver expect a
 * Gen8 controller to behave:
 *
 *   - BAR0 holds the SA5 register block (inbound doorbell 0x20, interrupt
 *     status/mask 0x30/0x34, request port 0x40, reply port 0x44, outbound
 *     doorbell 0x9C/0xA0, scratchpad 0xB0, config table locators 0xB4/0xB8)
 *     and the configuration table with its performant-mode transfer table.
 *   - Simple mode: completed tags come out of the reply port FIFO.
 *     Performant mode: completed tags go to the host's reply rings, with the
 *     toggling cycle bit, and the outbound doorbell raises the interrupt.
 *     Commands are fetched with the block fetch size the host programmed.
 *   - INTx (level, re-raised while pending) and, with -M, MSI.
 *   - The controller LUN answers INQUIRY, CISS REPORT LOGICAL / PHYSICAL
 *     LUNS, the BMIC reads hpsa issues, BMIC cache flush and messages
 *     (no-op, resets, aborts).  Every logical volume is backed by a file and
 *     answers the SCSI block commands a disk class driver sends.
 *   - Doorbell reset (DOORBELL_CTLR_RESET2) drops everything in flight and
 *     brings the board back in simple mode, as the real one does.
 *
 * A control socket (-c) injects faults: "drop N" swallows the completions
 * of the next N commands, "error N" fails the next N volume commands with a
 * hardware error, "hang" stops answering until the next reset, "stats".
 *
 * Guest RAM must be shared with this process (memory-backend-memfd,
 * share=on): DMA goes through the mapping, as in dbcemu and ar9287emu.
 *
 * Usage: cissemu [-v] [-M] [-S] [-c ctl.sock] [-q MAXCMDS] <vfio-user socket>
 *                <volume file> [<volume file> ...]
 */

#define _GNU_SOURCE
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include "libvfio-user.h"

/* ---- interface constants (Open CISS specification, SA5 register map) ---- */

#define BAR0_SIZE           0x10000
#define REG_IBDB            0x20    /* inbound doorbell */
#define REG_INTR_STATUS     0x30
#define REG_INTR_MASK       0x34
#define REG_REQUEST         0x40    /* inbound post queue */
#define REG_REPLY           0x44    /* outbound post queue */
#define REG_OUTDB_STATUS    0x9C
#define REG_OUTDB_CLEAR     0xA0
#define REG_SCRATCHPAD      0xB0
#define REG_CTCFG           0xB4
#define REG_CTMEM           0xB8
#define REG_REQUEST64_LO    0xC0
#define REG_REQUEST64_HI    0xC4

#define DB_CHANGE_REQ       0x01
#define DB_RESET            0x04
#define DB_RESET2           0x20
#define DB_CLEAR_EVENTS     0x40

#define FW_READY            0xFFFF0000u
#define FIFO_EMPTY          0xFFFFFFFFu

#define INTR_SIMPLE_PENDING 0x08
#define INTR_PERF_PENDING   0x04

#define TRANS_SIMPLE        0x02
#define TRANS_PERFORMANT    0x04

/* Configuration table: where it lives and its fields (byte offsets) */
#define CFG_BASE            0x4000
#define CFG_SIZE            0x100
#define TT_OFFSET           0x100   /* TransMethodOffset, from CFG_BASE */
#define TT_BASE             (CFG_BASE + TT_OFFSET)
#define TT_SIZE             0x230

#define CT_SIGNATURE        0x00
#define CT_SPEC_VALENCE     0x04
#define CT_TRANS_SUPPORT    0x08
#define CT_TRANS_ACTIVE     0x0C
#define CT_HW_TRANS_REQ     0x10
#define CT_HW_POOL_HI       0x14
#define CT_HW_COAL_DELAY    0x18
#define CT_HW_COAL_COUNT    0x1C
#define CT_CMDS_OUT_MAX     0x20
#define CT_BUS_TYPES        0x24
#define CT_TRANS_OFFSET     0x28
#define CT_SERVER_NAME      0x2C
#define CT_HEARTBEAT        0x3C
#define CT_DRIVER_SUPPORT   0x40
#define CT_MAX_SG           0x44
#define CT_MAX_LUNS         0x48
#define CT_MAX_PHYS         0x4C
#define CT_MAX_PHYS_PER_LU  0x50
#define CT_MAX_PERF_CMDS    0x54
#define CT_MAX_BLOCK_FETCH  0x58
#define CT_PWR_SUPPORT      0x5C
#define CT_PWR_ENABLE       0x60
#define CT_TMF_FLAGS        0x64
#define CT_MISC_FW          0x78
#define CT_DRIVER_VERSION   0x7C
#define CT_MAX_CACHED_WRITE 0x9C
#define CT_DRIVER_SCRATCH   0xA0
#define CT_MAX_ERRINFO_LEN  0xB0

#define TT_BLOCK_FETCH      0x00    /* 8 dwords */
#define TT_REPQ_SIZE        0x20
#define TT_REPQ_COUNT       0x24
#define TT_REPQ_CTR_LO      0x28
#define TT_REPQ_CTR_HI      0x2C
#define TT_REPQ_ADDR        0x30    /* 64 x (lower, upper) */
#define MAX_REPLY_QUEUES    64

#define MISC_FW_DOORBELL_RESET2 0x10

/* Command list layout */
#define CMD_HEADER_SIZE     20      /* ReplyQueue, SGList, SGTotal, tag, LUN */
#define CMD_REQUEST_SIZE    20      /* CDBLen, type_attr_dir, Timeout, CDB[16] */
#define CMD_ERRDESC_SIZE    12
#define CMD_SG_OFFSET       (CMD_HEADER_SIZE + CMD_REQUEST_SIZE + CMD_ERRDESC_SIZE)
#define CMD_EMBEDDED_SG     32
#define SG_DESC_SIZE        16
#define SG_CHAIN            0x80000000u
#define MAX_SG_TOTAL        1024

#define ERRINFO_SIZE        48      /* ScsiStatus..SenseInfo[32] */
#define SENSE_BYTES         32

#define TYPE_CMD            0
#define TYPE_MSG            1
#define XFER_NONE           0
#define XFER_WRITE          1
#define XFER_READ           2

/* CommandStatus */
#define CMD_SUCCESS         0x00
#define CMD_TARGET_STATUS   0x01
#define CMD_DATA_UNDERRUN   0x02
#define CMD_DATA_OVERRUN    0x03
#define CMD_INVALID         0x04
#define CMD_HARDWARE_ERR    0x06
#define CMD_ABORTED         0x08

/* Messages (TYPE_MSG, CDB[0]) */
#define MSG_TMF             0x00
#define MSG_RESET           0x01
#define MSG_SCAN            0x02
#define MSG_NOOP            0x03

/* Controller commands */
#define CISS_READ           0xC0
#define CISS_REPORT_LOG     0xC2
#define CISS_REPORT_PHYS    0xC3
#define BMIC_READ           0x26
#define BMIC_WRITE          0x27
#define BMIC_IDENTIFY_CTLR  0x11
#define BMIC_IDENTIFY_PDEV  0x15
#define BMIC_SENSE_CTLR_PAR 0x64
#define BMIC_SENSE_BOX      0x65
#define BMIC_SENSE_SUBSYS   0x66
#define BMIC_CACHE_FLUSH    0xC2
#define BMIC_SET_DIAG       0xF4
#define BMIC_SENSE_DIAG     0xF5

#define MAX_VOLUMES         16
#define BLOCK_SIZE          512

/* ---- state ---- */

#define LOG(...)  do { logmsg(__VA_ARGS__); } while (0)
#define VLOG(...) do { if (verbose) logmsg(__VA_ARGS__); } while (0)

typedef struct {
    int fd;
    uint64_t blocks;
    char path[256];
    uint8_t naa[16];
} volume_t;

typedef struct {
    uint64_t base;
    uint32_t next;      /* producer index */
    uint32_t cycle;     /* bit 0 of each entry for this pass */
} reply_ring_t;

static vfu_ctx_t *ctx;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work_cv = PTHREAD_COND_INITIALIZER;
static bool verbose, offer_msi, simple_only;
static unsigned max_cmds = 1024;
static volume_t vols[MAX_VOLUMES];
static unsigned nvols;

static uint8_t bar[BAR0_SIZE];  /* config table + transfer table live in here */
static uint32_t doorbell, intr_mask = 0xFF, outdb, req64_lo;
static uint32_t trans_active;
static bool ready;
static uint64_t ready_at_us;    /* scratchpad becomes ready again after a reset */

static reply_ring_t rings[MAX_REPLY_QUEUES];
static uint32_t ring_count, ring_size;
static uint32_t block_fetch[8];

static uint32_t *reply_fifo;    /* simple mode */
static unsigned fifo_head, fifo_tail, fifo_count;

static uint64_t *work;          /* posted request port values */
static unsigned work_head, work_tail, work_count;
static unsigned in_flight;      /* posted and not completed */
static uint32_t generation;     /* bumped by a reset */

/* fault injection and statistics */
static unsigned drop_next, error_next;
static bool hung;
static unsigned long st_cmds, st_reads, st_writes, st_flushes, st_resets, st_irqs,
                     st_dirty, st_lun_resets, st_dropped, st_errors;
static uint64_t st_rbytes, st_wbytes;
static unsigned long opcode_count[256];
static int msi_cap_pos;

static void
logmsg(const char *fmt, ...)
{
    struct timespec ts;
    va_list ap;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    printf("[%5ld.%03ld] ", (long)ts.tv_sec % 100000, ts.tv_nsec / 1000000);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

static uint64_t
now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static inline uint32_t cfg32(unsigned off) { uint32_t v; memcpy(&v, &bar[CFG_BASE + off], 4); return v; }
static inline void set_cfg32(unsigned off, uint32_t v) { memcpy(&bar[CFG_BASE + off], &v, 4); }
static inline uint32_t tt32(unsigned off) { uint32_t v; memcpy(&v, &bar[TT_BASE + off], 4); return v; }
static inline uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static inline void put_be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static inline void put_be64(uint8_t *p, uint64_t v) { put_be32(p, v >> 32); put_be32(p + 4, (uint32_t)v); }
static inline void put_le32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static inline uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static inline uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

/* ---- guest memory ---- */

static int
dma(uint64_t addr, void *buf, size_t len, bool to_guest)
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
                        to_guest ? PROT_READ | PROT_WRITE : PROT_READ);
    if (n < 0 || vfu_sgl_get(ctx, sg, iov, n, 0) < 0) {
        LOG("DMA %s %#llx+%#zx: guest memory not mapped\n",
            to_guest ? "write" : "read", (unsigned long long)addr, len);
        return -1;
    }
    for (int i = 0; i < n; p += iov[i].iov_len, i++) {
        if (to_guest)
            memcpy(iov[i].iov_base, p, iov[i].iov_len);
        else
            memcpy(p, iov[i].iov_base, iov[i].iov_len);
    }
    if (to_guest)
        vfu_sgl_mark_dirty(ctx, sg, n);
    vfu_sgl_put(ctx, sg, iov, n);
    return 0;
}

/* ---- interrupts ---- */

static bool
msi_enabled(void)
{
    vfu_pci_config_space_t *cfg;
    uint16_t mc;
    if (!msi_cap_pos)
        return false;
    cfg = vfu_pci_get_config_space(ctx);
    memcpy(&mc, (uint8_t *)cfg + msi_cap_pos + 2, 2);
    return mc & 1;
}

static bool
intr_pending(void)
{
    if (trans_active & TRANS_PERFORMANT)
        return (outdb & 1) && !(intr_mask & INTR_PERF_PENDING);
    return fifo_count && !(intr_mask & INTR_SIMPLE_PENDING);
}

/* Called with the lock held.  edge: something new happened. */
static void
raise_irq(bool edge)
{
    if (!intr_pending())
        return;
    if (msi_enabled() && !edge)
        return;
    st_irqs++;
    vfu_irq_trigger(ctx, 0);
}

static void
intx_state(vfu_ctx_t *c, uint32_t start, uint32_t count, bool mask)
{
    (void)c; (void)start; (void)count;
    if (!mask) {
        pthread_mutex_lock(&lock);
        raise_irq(false);
        pthread_mutex_unlock(&lock);
    }
}

/* ---- completions ---- */

static void
post_completion(uint64_t tag, uint8_t reply_queue, bool error)
{
    if (trans_active & TRANS_PERFORMANT) {
        reply_ring_t *r = &rings[ring_count > 1 ? reply_queue % ring_count : 0];
        uint64_t entry = (tag & ~3ull) | (error ? 2 : 0) | r->cycle;
        uint8_t raw[8];
        memcpy(raw, &entry, 8);
        if (dma(r->base + (uint64_t)r->next * 8, raw, 8, true) < 0)
            LOG("reply ring write failed\n");
        if (++r->next == ring_size) {
            r->next = 0;
            r->cycle ^= 1;
        }
        outdb |= 1;
    } else {
        if (fifo_count == max_cmds) {
            LOG("reply FIFO overflow, tag %#llx lost\n", (unsigned long long)tag);
            return;
        }
        reply_fifo[fifo_tail] = (uint32_t)(tag & ~3ull) | (error ? 2 : 0);
        fifo_tail = (fifo_tail + 1) % max_cmds;
        fifo_count++;
    }
    raise_irq(true);
}

/* ---- command execution ---- */

typedef struct {
    uint8_t raw[CMD_SG_OFFSET + CMD_EMBEDDED_SG * SG_DESC_SIZE];
    uint64_t addr, tag;
    uint8_t reply_queue, sg_list, cdb_len, type, dir;
    uint16_t sg_total;
    uint8_t lun[8];
    uint8_t *cdb;
    uint64_t err_addr;
    uint32_t err_len;
    /* result */
    uint8_t scsi_status, sense[SENSE_BYTES], sense_len;
    uint16_t status;
    uint32_t residual;
    uint8_t offense_num;
    /* gathered data segments (not cleared per command) */
    unsigned nseg;
    uint64_t data_len;
    uint64_t seg_addr[MAX_SG_TOTAL];
    uint32_t seg_len[MAX_SG_TOTAL];
} cmd_t;

static void
set_sense(cmd_t *c, uint8_t key, uint8_t asc, uint8_t ascq)
{
    c->status = CMD_TARGET_STATUS;
    c->scsi_status = 0x02;  /* CHECK CONDITION */
    memset(c->sense, 0, sizeof(c->sense));
    c->sense[0] = 0x70;
    c->sense[2] = key;
    c->sense[7] = 10;
    c->sense[12] = asc;
    c->sense[13] = ascq;
    c->sense_len = 18;
}

static void
invalid(cmd_t *c, uint8_t byte)
{
    c->status = CMD_INVALID;
    c->offense_num = byte;
}

/* Collect the data segments, following chain blocks. */
static bool
gather_sg(cmd_t *c)
{
    unsigned embedded = c->sg_list, total = c->sg_total, i;
    uint8_t *d = c->raw + CMD_SG_OFFSET;
    uint8_t chain[MAX_SG_TOTAL * SG_DESC_SIZE];

    c->nseg = 0;
    c->data_len = 0;
    if (embedded > CMD_EMBEDDED_SG || total > MAX_SG_TOTAL || embedded > total) {
        LOG("tag %#llx: bad SG counts %u/%u\n", (unsigned long long)c->tag, embedded, total);
        return false;
    }
    for (i = 0; i < embedded; i++, d += SG_DESC_SIZE) {
        uint64_t a = le64(d);
        uint32_t l = le32(d + 8), ext = le32(d + 12);
        if (ext & SG_CHAIN) {
            unsigned more = l / SG_DESC_SIZE;
            if (i != embedded - 1 || c->nseg + more > total || more > MAX_SG_TOTAL) {
                LOG("tag %#llx: bad chain entry (index %u, %u more)\n",
                    (unsigned long long)c->tag, i, more);
                return false;
            }
            if (dma(a, chain, l, false) < 0)
                return false;
            for (unsigned j = 0; j < more; j++) {
                c->seg_addr[c->nseg] = le64(chain + j * SG_DESC_SIZE);
                c->seg_len[c->nseg] = le32(chain + j * SG_DESC_SIZE + 8);
                c->data_len += c->seg_len[c->nseg++];
            }
            return true;
        }
        c->seg_addr[c->nseg] = a;
        c->seg_len[c->nseg] = l;
        c->data_len += l;
        c->nseg++;
    }
    return true;
}

/* Move len bytes between buf and the SG list, starting at byte off of it. */
static int
sg_copy(cmd_t *c, uint64_t off, void *buf, uint64_t len, bool to_guest)
{
    uint8_t *p = buf;
    for (unsigned i = 0; i < c->nseg && len; i++) {
        uint64_t l = c->seg_len[i];
        if (off >= l) { off -= l; continue; }
        uint64_t n = l - off < len ? l - off : len;
        if (dma(c->seg_addr[i] + off, p, n, to_guest) < 0)
            return -1;
        p += n; len -= n; off = 0;
    }
    return 0;
}

/* Data-in for small commands: copy and set the residual. */
static void
data_in(cmd_t *c, const void *buf, uint64_t len, uint64_t alloc)
{
    if (len > alloc) len = alloc;
    if (len > c->data_len) len = c->data_len;
    sg_copy(c, 0, (void *)buf, len, true);
    if (len < c->data_len) {
        c->status = CMD_DATA_UNDERRUN;
        c->residual = (uint32_t)(c->data_len - len);
    }
}

static void
flush_volumes(const char *why)
{
    for (unsigned i = 0; i < nvols; i++)
        fdatasync(vols[i].fd);
    st_flushes++;
    LOG("cache flush (%s): %lu writes made durable\n", why, st_dirty);
    st_dirty = 0;
}

static void
inquiry(cmd_t *c, int vol)
{
    uint8_t b[256];
    uint8_t evpd = c->cdb[1] & 1, page = c->cdb[2];
    unsigned alloc = (c->cdb[3] << 8) | c->cdb[4];
    unsigned n;

    memset(b, 0, sizeof(b));
    if (!evpd) {
        if (page) { set_sense(c, 0x05, 0x24, 0x00); return; }
        b[0] = vol < 0 ? 0x0C : 0x00;   /* RAID controller / disk */
        b[2] = 0x05;                    /* SPC-3 */
        b[3] = 0x02;
        b[4] = 36 + 20 - 5;
        b[7] = 0x02;                    /* CmdQue */
        memcpy(b + 8, "HP      ", 8);
        memcpy(b + 16, vol < 0 ? "P420i           " : "LOGICAL VOLUME  ", 16);
        memcpy(b + 32, "8.32", 4);
        n = 56;
    } else {
        b[0] = vol < 0 ? 0x0C : 0x00;
        b[1] = page;
        switch (page) {
        case 0x00:
            n = 4;
            b[n++] = 0x00; b[n++] = 0x80; b[n++] = 0x83;
            if (vol >= 0) { b[n++] = 0xC1; b[n++] = 0xC3; }
            b[3] = n - 4;
            break;
        case 0x80:
            b[3] = 16;
            snprintf((char *)b + 4, 17, vol < 0 ? "PDSXH0ARH0ZEMU%02u" : "600508B1001C%04X", vol < 0 ? 0 : vol);
            n = 20;
            break;
        case 0x83:
            /* one NAA IEEE Registered Extended designator, 16 bytes */
            b[3] = 20;
            b[4] = 0x01; b[5] = 0x03; b[7] = 16;
            if (vol >= 0)
                memcpy(b + 8, vols[vol].naa, 16);
            else
                memcpy(b + 8, "\x60\x05\x08\xb1\x00\x1c\x00\x00\x50\x01\x43\x80\x12\x34\x56\x78", 16);
            n = 24;
            break;
        case 0xC1:  /* logical volume geometry: byte 8 is the RAID level */
            if (vol < 0) goto bad_page;
            b[3] = 60;
            b[8] = 0;   /* RAID 0 */
            n = 64;
            break;
        case 0xC3:  /* logical volume status: byte 4 */
            if (vol < 0) goto bad_page;
            b[3] = 4;
            b[4] = 0;   /* OK */
            n = 8;
            break;
        default:
bad_page:
            set_sense(c, 0x05, 0x24, 0x00);
            return;
        }
    }
    data_in(c, b, n, alloc);
}

static void
report_luns(cmd_t *c, bool logical)
{
    uint8_t b[8 + MAX_VOLUMES * 24];
    uint32_t alloc = be32(c->cdb + 6);
    uint8_t ext = c->cdb[1];
    unsigned entry = (!logical && ext == 2) ? 24 : 8, n = 8;

    memset(b, 0, sizeof(b));
    b[4] = (!logical && ext == 2) ? 2 : (logical ? 0 : 0);
    if (logical && ext) {
        /* extended logical format: not offered, answer in the plain one */
        b[4] = 0;
    }
    if (logical) {
        for (unsigned i = 0; i < nvols; i++, n += entry) {
            b[n] = i & 0xff;
            b[n + 1] = (i >> 8) & 0x3f;
            b[n + 3] = 0x40;    /* logical device addressing */
        }
    }
    put_be32(b, n - 8);
    data_in(c, b, n, alloc);
}

static void
controller_command(cmd_t *c)
{
    uint8_t b[1024];
    unsigned len;

    memset(b, 0, sizeof(b));
    switch (c->cdb[0]) {
    case 0x00:  /* TEST UNIT READY */
        return;
    case 0x12:
        inquiry(c, -1);
        return;
    case CISS_REPORT_LOG:
        report_luns(c, true);
        return;
    case CISS_REPORT_PHYS:
        report_luns(c, false);
        return;
    case BMIC_READ:
        len = (c->cdb[7] << 8) | c->cdb[8];
        if (c->cdb[6] == BMIC_IDENTIFY_CTLR) {
            b[0] = nvols;                       /* configured logical drives */
            b[154] = nvols; b[155] = 0;         /* extended logical unit count */
            memcpy(b + 5, "8.32", 4);           /* running firmware revision */
            b[292] = 0;                         /* controller mode: RAID */
            if (!len) len = 324;
        } else if (c->cdb[6] == BMIC_SENSE_SUBSYS) {
            memcpy(b + 36, "\x50\x01\x43\x80\x12\x34\x56\x78", 8);
            if (!len) len = 512;
        } else if (c->cdb[6] == BMIC_SENSE_DIAG) {
            len = c->data_len;
        } else if (c->cdb[6] == BMIC_SENSE_CTLR_PAR || c->cdb[6] == BMIC_IDENTIFY_PDEV ||
                   c->cdb[6] == BMIC_SENSE_BOX) {
            if (!len) len = c->data_len;
        } else {
            invalid(c, 6);
            return;
        }
        if (len > sizeof(b)) len = sizeof(b);
        data_in(c, b, len, len);
        return;
    case BMIC_WRITE:
        if (c->cdb[6] == BMIC_CACHE_FLUSH) {
            flush_volumes("BMIC");
            return;
        }
        if (c->cdb[6] == BMIC_SET_DIAG)
            return;
        invalid(c, 6);
        return;
    case CISS_READ:
        invalid(c, 1);  /* no RAID maps: no I/O accelerator */
        return;
    default:
        set_sense(c, 0x05, 0x20, 0x00);
        return;
    }
}

static void
block_io(cmd_t *c, volume_t *v, uint64_t lba, uint32_t count, bool write)
{
    static uint8_t buf[4 << 20];
    uint64_t bytes = (uint64_t)count * BLOCK_SIZE, done = 0;

    if (lba + count > v->blocks || lba + count < lba) {
        set_sense(c, 0x05, 0x21, 0x00);     /* LBA out of range */
        return;
    }
    if (bytes > c->data_len) {
        LOG("tag %#llx: %s of %u blocks with only %llu bytes of SG\n",
            (unsigned long long)c->tag, write ? "write" : "read", count,
            (unsigned long long)c->data_len);
        c->status = CMD_DATA_OVERRUN;
        return;
    }
    while (done < bytes) {
        uint64_t n = bytes - done > sizeof(buf) ? sizeof(buf) : bytes - done;
        off_t off = (off_t)(lba * BLOCK_SIZE + done);
        if (write) {
            if (sg_copy(c, done, buf, n, false) < 0 || pwrite(v->fd, buf, n, off) != (ssize_t)n) {
                set_sense(c, 0x03, 0x0C, 0x00);
                return;
            }
        } else {
            memset(buf, 0, n);
            if (pread(v->fd, buf, n, off) < 0 || sg_copy(c, done, buf, n, true) < 0) {
                set_sense(c, 0x03, 0x11, 0x00);
                return;
            }
        }
        done += n;
    }
    if (write) { st_writes++; st_wbytes += bytes; st_dirty++; }
    else { st_reads++; st_rbytes += bytes; }
    if (bytes < c->data_len) {
        c->status = CMD_DATA_UNDERRUN;
        c->residual = (uint32_t)(c->data_len - bytes);
    }
}

static void
volume_command(cmd_t *c, volume_t *v)
{
    uint8_t *cdb = c->cdb, b[64];
    uint64_t lba;
    uint32_t count;

    if (error_next && (cdb[0] == 0x28 || cdb[0] == 0x2A || cdb[0] == 0x88 || cdb[0] == 0x8A)) {
        error_next--;
        st_errors++;
        LOG("fault: failing tag %#llx (opcode %#x) with a hardware error\n",
            (unsigned long long)c->tag, cdb[0]);
        c->status = CMD_HARDWARE_ERR;
        return;
    }
    memset(b, 0, sizeof(b));
    switch (cdb[0]) {
    case 0x00:  /* TEST UNIT READY */
    case 0x1B:  /* START STOP UNIT */
    case 0x1E:  /* PREVENT ALLOW MEDIUM REMOVAL */
    case 0x2F:  /* VERIFY (10) */
    case 0xAF:  /* VERIFY (12) */
    case 0x8F:  /* VERIFY (16) */
        return;
    case 0x35:  /* SYNCHRONIZE CACHE (10) */
    case 0x91:  /* SYNCHRONIZE CACHE (16) */
        flush_volumes("SYNCHRONIZE CACHE");
        return;
    case 0x03:  /* REQUEST SENSE */
        b[0] = 0x70; b[7] = 10;
        data_in(c, b, 18, cdb[4]);
        return;
    case 0x12:
        inquiry(c, (int)(v - vols));
        return;
    case 0x25:  /* READ CAPACITY (10) */
        put_be32(b, v->blocks - 1 > 0xFFFFFFFFull ? 0xFFFFFFFF : (uint32_t)(v->blocks - 1));
        put_be32(b + 4, BLOCK_SIZE);
        data_in(c, b, 8, 8);
        return;
    case 0x9E:  /* SERVICE ACTION IN (16) */
        if ((cdb[1] & 0x1f) != 0x10) { set_sense(c, 0x05, 0x24, 0x00); return; }
        put_be64(b, v->blocks - 1);
        put_be32(b + 8, BLOCK_SIZE);
        data_in(c, b, 32, be32(cdb + 10));
        return;
    case 0x1A:  /* MODE SENSE (6) */
    case 0x5A:  /* MODE SENSE (10) */
    {
        bool ten = cdb[0] == 0x5A;
        uint8_t page = cdb[2] & 0x3f;
        unsigned h = ten ? 8 : 4, n = h;
        if (page == 0x08 || page == 0x3f) {
            /* caching page: write cache reported off, as HP logical volumes do */
            b[n] = 0x08; b[n + 1] = 0x12; b[n + 2] = 0x00;
            n += 20;
        }
        if (page == 0x0A || page == 0x3f) {
            b[n] = 0x0A; b[n + 1] = 0x0A;
            n += 12;
        }
        if (n == h && page != 0x3f) { set_sense(c, 0x05, 0x24, 0x00); return; }
        if (ten) { b[0] = (n - 2) >> 8; b[1] = n - 2; }
        else b[0] = n - 1;
        data_in(c, b, n, ten ? (cdb[7] << 8 | cdb[8]) : cdb[4]);
        return;
    }
    case 0xA0:  /* REPORT LUNS: just this one */
        put_be32(b, 8);
        b[8] = (uint8_t)(v - vols);
        b[11] = 0x40;
        data_in(c, b, 16, be32(cdb + 6));
        return;
    case 0x08: case 0x0A:   /* READ/WRITE (6) */
        lba = ((cdb[1] & 0x1f) << 16) | (cdb[2] << 8) | cdb[3];
        count = cdb[4] ? cdb[4] : 256;
        block_io(c, v, lba, count, cdb[0] == 0x0A);
        return;
    case 0x28: case 0x2A:   /* READ/WRITE (10) */
        lba = be32(cdb + 2);
        count = (cdb[7] << 8) | cdb[8];
        block_io(c, v, lba, count, cdb[0] == 0x2A);
        return;
    case 0xA8: case 0xAA:   /* READ/WRITE (12) */
        lba = be32(cdb + 2);
        count = be32(cdb + 6);
        block_io(c, v, lba, count, cdb[0] == 0xAA);
        return;
    case 0x88: case 0x8A:   /* READ/WRITE (16) */
        lba = be64(cdb + 2);
        count = be32(cdb + 10);
        block_io(c, v, lba, count, cdb[0] == 0x8A);
        return;
    default:
        set_sense(c, 0x05, 0x20, 0x00);     /* INVALID COMMAND OPERATION CODE */
        return;
    }
}

static void
message(cmd_t *c)
{
    switch (c->cdb[0]) {
    case MSG_NOOP:
        return;
    case MSG_RESET:
        /* Commands run to completion one at a time, so a reset has nothing
         * in flight to abort by the time it is processed. */
        st_lun_resets++;
        LOG("reset message type %u for LUN %02x%02x%02x%02x\n", c->cdb[1],
            c->lun[3], c->lun[2], c->lun[1], c->lun[0]);
        return;
    case MSG_TMF:
        LOG("task management function %u\n", c->cdb[1]);
        return;
    case MSG_SCAN:
        return;
    default:
        invalid(c, 0);
    }
}

static int
lun_volume(const uint8_t *lun)
{
    static const uint8_t zero[8];
    unsigned id;
    if (!memcmp(lun, zero, 8))
        return -1;
    if ((lun[3] & 0xC0) != 0x40 || lun[2] || lun[4] || lun[5] || lun[6] || lun[7])
        return -2;
    id = lun[0] | ((lun[1] & 0x3f) << 8);
    return id < nvols ? (int)id : -2;
}

static void
execute(uint64_t posted, uint32_t gen)
{
    static cmd_t cc;
    cmd_t *c = &cc;
    bool perf = trans_active & TRANS_PERFORMANT;
    uint64_t addr = posted & ~0xFull;
    size_t fetch = sizeof(c->raw), need;
    uint8_t ei[ERRINFO_SIZE];
    bool error;
    int vol;

    memset(c, 0, offsetof(cmd_t, seg_addr));
    c->addr = addr;
    if (perf) {
        if (!(posted & 1))
            LOG("performant mode: request %#llx without the performant bit\n",
                (unsigned long long)posted);
        fetch = (size_t)block_fetch[(posted >> 1) & 7] * 16;
        if (fetch > sizeof(c->raw)) fetch = sizeof(c->raw);
        if (fetch < CMD_SG_OFFSET) {
            LOG("request %#llx: block fetch entry %llu is %zu bytes, shorter than a command\n",
                (unsigned long long)posted, (unsigned long long)((posted >> 1) & 7), fetch);
            fetch = CMD_SG_OFFSET;
        }
    }
    if (dma(addr, c->raw, fetch, false) < 0)
        return;     /* nothing we can complete */
    c->reply_queue = c->raw[0];
    c->sg_list = c->raw[1];
    c->sg_total = c->raw[2] | c->raw[3] << 8;
    c->tag = le64(c->raw + 4);
    memcpy(c->lun, c->raw + 12, 8);
    c->cdb_len = c->raw[20];
    c->type = c->raw[21] & 7;
    c->dir = (c->raw[21] >> 6) & 3;
    c->cdb = c->raw + 24;
    c->err_addr = le64(c->raw + 40);
    c->err_len = le32(c->raw + 48);
    st_cmds++;
    opcode_count[c->cdb[0]]++;

    need = CMD_SG_OFFSET + (size_t)c->sg_list * SG_DESC_SIZE;
    if (perf && need > fetch) {
        LOG("tag %#llx: %u embedded SG entries need %zu bytes, block fetch gave %zu\n",
            (unsigned long long)c->tag, c->sg_list, need, fetch);
        invalid(c, 1);
    } else if (!gather_sg(c)) {
        invalid(c, 1);
    } else if (c->type == TYPE_MSG) {
        message(c);
    } else if (c->type != TYPE_CMD) {
        invalid(c, 21);
    } else if ((vol = lun_volume(c->lun)) == -1) {
        controller_command(c);
    } else if (vol < 0) {
        /* no such device: selection fails */
        c->status = CMD_INVALID;
        c->offense_num = 12;
    } else {
        volume_command(c, &vols[vol]);
    }

    VLOG("tag %#llx lun %02x%02x%02x%02x cdb %02x %02x.. len %llu -> status %u scsi %#x\n",
         (unsigned long long)c->tag, c->lun[3], c->lun[2], c->lun[1], c->lun[0],
         c->cdb[0], c->cdb[1], (unsigned long long)c->data_len, c->status, c->scsi_status);

    error = c->status != CMD_SUCCESS;
    if (error) {
        memset(ei, 0, sizeof(ei));
        ei[0] = c->scsi_status;
        ei[1] = c->sense_len;
        ei[2] = c->status & 0xff;
        ei[3] = c->status >> 8;
        put_le32(ei + 4, c->residual);
        if (c->status == CMD_INVALID)
            ei[11] = c->offense_num;
        memcpy(ei + 16, c->sense, SENSE_BYTES);
        if (c->err_len)
            dma(c->err_addr, ei, c->err_len < sizeof(ei) ? c->err_len : sizeof(ei), true);
        if (c->status != CMD_DATA_UNDERRUN && c->status != CMD_TARGET_STATUS)
            LOG("tag %#llx (cdb %02x) failed with command status %u\n",
                (unsigned long long)c->tag, c->cdb[0], c->status);
    }

    pthread_mutex_lock(&lock);
    if (gen != generation) {
        VLOG("tag %#llx finished across a reset: no completion\n", (unsigned long long)c->tag);
    } else if (drop_next) {
        drop_next--;
        st_dropped++;
        LOG("fault: dropping the completion of tag %#llx (cdb %02x)\n",
            (unsigned long long)c->tag, c->cdb[0]);
    } else {
        post_completion(c->tag, c->reply_queue, error);
    }
    if (gen == generation)
        in_flight--;
    pthread_mutex_unlock(&lock);
}

static void *
worker(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&lock);
    for (;;) {
        uint64_t v;
        uint32_t gen;
        while (!work_count || hung || !ready)
            pthread_cond_wait(&work_cv, &lock);
        v = work[work_head];
        work_head = (work_head + 1) % max_cmds;
        work_count--;
        gen = generation;
        pthread_mutex_unlock(&lock);
        execute(v, gen);
        pthread_mutex_lock(&lock);
    }
    return NULL;
}

/* ---- transport setup, reset ---- */

static void
init_cfgtable(void)
{
    memset(bar + CFG_BASE, 0, CFG_SIZE + TT_SIZE);
    memcpy(bar + CFG_BASE + CT_SIGNATURE, "CISS", 4);
    set_cfg32(CT_SPEC_VALENCE, 1);
    set_cfg32(CT_TRANS_SUPPORT, simple_only ? TRANS_SIMPLE : (TRANS_SIMPLE | TRANS_PERFORMANT));
    set_cfg32(CT_CMDS_OUT_MAX, max_cmds);
    set_cfg32(CT_BUS_TYPES, 0x00000004);
    set_cfg32(CT_TRANS_OFFSET, TT_OFFSET);
    memcpy(bar + CFG_BASE + CT_SERVER_NAME, "cissemu", 7);
    set_cfg32(CT_MAX_SG, 1024);
    set_cfg32(CT_MAX_LUNS, 64);
    set_cfg32(CT_MAX_PHYS, 0);
    set_cfg32(CT_MAX_PHYS_PER_LU, 1);
    set_cfg32(CT_MAX_PERF_CMDS, max_cmds);
    set_cfg32(CT_MAX_BLOCK_FETCH, (CMD_SG_OFFSET + CMD_EMBEDDED_SG * SG_DESC_SIZE) / 16);
    /* TMF: bits supported, logical LUN reset, logical abort */
    set_cfg32(CT_TMF_FLAGS, (1u << 0) | (1u << 16) | (1u << 17) | (1u << 19));
    set_cfg32(CT_MISC_FW, MISC_FW_DOORBELL_RESET2);
    set_cfg32(CT_MAX_CACHED_WRITE, 0);
    set_cfg32(CT_MAX_ERRINFO_LEN, ERRINFO_SIZE);
    trans_active = TRANS_SIMPLE;
    set_cfg32(CT_TRANS_ACTIVE, trans_active);
}

/* With the lock held. */
static void
controller_reset(const char *why)
{
    st_resets++;
    generation++;
    LOG("controller reset (%s): %u posted commands dropped, %u replies discarded\n",
        why, work_count, fifo_count);
    work_head = work_tail = work_count = 0;
    fifo_head = fifo_tail = fifo_count = 0;
    in_flight = 0;
    outdb = 0;
    doorbell = 0;
    intr_mask = 0xFF;
    hung = false;
    drop_next = 0;
    memset(rings, 0, sizeof(rings));
    ring_count = ring_size = 0;
    init_cfgtable();
    ready = false;
    ready_at_us = now_us() + 1000000;   /* firmware takes a moment to come back */
}

static void
change_transport(void)
{
    uint32_t req = cfg32(CT_HW_TRANS_REQ);

    if (req & TRANS_PERFORMANT) {
        if (simple_only) {
            LOG("performant mode requested but not offered\n");
            return;
        }
        ring_size = tt32(TT_REPQ_SIZE);
        ring_count = tt32(TT_REPQ_COUNT);
        if (ring_count == 0 || ring_count > MAX_REPLY_QUEUES || ring_size == 0 || ring_size > 65536) {
            LOG("performant mode: bad reply queues (%u x %u)\n", ring_count, ring_size);
            return;
        }
        for (unsigned i = 0; i < 8; i++)
            block_fetch[i] = tt32(TT_BLOCK_FETCH + i * 4);
        for (unsigned i = 0; i < ring_count; i++) {
            rings[i].base = tt32(TT_REPQ_ADDR + i * 8) | (uint64_t)tt32(TT_REPQ_ADDR + i * 8 + 4) << 32;
            rings[i].next = 0;
            rings[i].cycle = 1;
        }
        trans_active = req & ~TRANS_SIMPLE;
        outdb = 0;
        LOG("performant mode: %u reply queue(s) of %u at %#llx, block fetch %u %u %u %u %u %u %u %u\n",
            ring_count, ring_size, (unsigned long long)rings[0].base,
            block_fetch[0], block_fetch[1], block_fetch[2], block_fetch[3],
            block_fetch[4], block_fetch[5], block_fetch[6], block_fetch[7]);
    } else if (req & TRANS_SIMPLE) {
        trans_active = TRANS_SIMPLE;
        LOG("simple mode\n");
    } else {
        LOG("transport request %#x not understood\n", req);
    }
    set_cfg32(CT_TRANS_ACTIVE, trans_active);
}

/* ---- BAR0 ---- */

static uint32_t
reg_read(uint32_t off)
{
    uint32_t v;
    switch (off) {
    case REG_IBDB:
        return doorbell;
    case REG_INTR_STATUS:
        v = 0;
        if ((trans_active & TRANS_PERFORMANT) && (outdb & 1))
            v |= INTR_PERF_PENDING;
        if (!(trans_active & TRANS_PERFORMANT) && fifo_count)
            v |= INTR_SIMPLE_PENDING;
        return v;
    case REG_INTR_MASK:
        return intr_mask;
    case REG_REPLY:
        if (!fifo_count)
            return FIFO_EMPTY;
        v = reply_fifo[fifo_head];
        fifo_head = (fifo_head + 1) % max_cmds;
        fifo_count--;
        return v;
    case REG_OUTDB_STATUS:
        return outdb;
    case REG_SCRATCHPAD:
        if (!ready && now_us() >= ready_at_us)
            ready = true, pthread_cond_signal(&work_cv);
        return ready ? FW_READY : 0;
    case REG_CTCFG:
        return 0x10;        /* the table is in the BAR at config offset 0x10 */
    case REG_CTMEM:
        return CFG_BASE;
    }
    return 0;
}

static void
post_request(uint64_t v)
{
    if (!ready) {
        LOG("request %#llx while the firmware is not ready: ignored\n", (unsigned long long)v);
        return;
    }
    if (work_count + in_flight >= max_cmds) {
        LOG("request %#llx: more than %u commands outstanding, dropped\n",
            (unsigned long long)v, max_cmds);
        return;
    }
    work[work_tail] = v;
    work_tail = (work_tail + 1) % max_cmds;
    work_count++;
    in_flight++;
    pthread_cond_signal(&work_cv);
}

static void
reg_write(uint32_t off, uint32_t v)
{
    switch (off) {
    case REG_IBDB:
        if (v & (DB_RESET2 | DB_RESET)) {
            controller_reset("doorbell");
            return;
        }
        if (v & DB_CHANGE_REQ)
            change_transport();     /* done at once: the bit reads back clear */
        if (v & DB_CLEAR_EVENTS)
            set_cfg32(0xBC, 0);
        return;
    case REG_INTR_MASK:
        intr_mask = v;
        raise_irq(true);
        return;
    case REG_REQUEST:
        post_request(v);
        return;
    case REG_REQUEST64_LO:
        req64_lo = v;
        return;
    case REG_REQUEST64_HI:
        post_request(req64_lo | (uint64_t)v << 32);
        return;
    case REG_OUTDB_CLEAR:
        outdb &= ~v;
        return;
    }
    VLOG("write %#x to register %#x ignored\n", v, off);
}

static bool
table_writable(uint32_t off, size_t count)
{
    if (off >= TT_BASE && off + count <= TT_BASE + TT_SIZE)
        return true;
    if (off < CFG_BASE || off + count > CFG_BASE + CFG_SIZE)
        return false;
    off -= CFG_BASE;
    return (off >= CT_HW_TRANS_REQ && off + count <= CT_CMDS_OUT_MAX) ||
           (off >= CT_DRIVER_SUPPORT && off + count <= CT_DRIVER_SUPPORT + 4) ||
           (off >= CT_PWR_ENABLE && off + count <= CT_PWR_ENABLE + 4) ||
           (off >= CT_DRIVER_VERSION && off + count <= CT_DRIVER_VERSION + 32) ||
           (off >= CT_DRIVER_SCRATCH && off + count <= CT_DRIVER_SCRATCH + 16) ||
           (off >= 0xC0 && off + count <= 0xC4);
}

static ssize_t
bar0_access(vfu_ctx_t *c, char *buf, size_t count, loff_t offset, bool is_write)
{
    uint32_t v, off = (uint32_t)offset;
    (void)c;

    if (offset < 0 || (size_t)offset + count > BAR0_SIZE) {
        if (!is_write) memset(buf, 0xff, count);
        return count;
    }
    pthread_mutex_lock(&lock);
    if (off >= CFG_BASE) {
        if (is_write) {
            if (table_writable(off, count))
                memcpy(bar + off, buf, count);
            else
                VLOG("write to read-only config table offset %#x\n", off - CFG_BASE);
        } else {
            memcpy(buf, bar + off, count);
        }
    } else if (count == 4 && !(off & 3)) {
        if (is_write) {
            memcpy(&v, buf, 4);
            reg_write(off, v);
        } else {
            v = reg_read(off);
            memcpy(buf, &v, 4);
        }
    } else if (count == 8 && off == REG_REQUEST64_LO && is_write) {
        uint64_t q;
        memcpy(&q, buf, 8);
        post_request(q);
    } else {
        VLOG("unsupported register access %#x/%zu\n", off, count);
        if (!is_write) memset(buf, 0, count);
    }
    /* level-triggered INTx: QEMU drops the line on BAR accesses, raise it again */
    if (!msi_enabled())
        raise_irq(false);
    pthread_mutex_unlock(&lock);
    return count;
}

/* ---- housekeeping: heartbeat, readiness, control socket ---- */

static void
stats(FILE *f)
{
    fprintf(f, "commands %lu (reads %lu, %llu bytes; writes %lu, %llu bytes), flushes %lu, "
            "writes since the last flush %lu, controller resets %lu, reset messages %lu, "
            "interrupts %lu, dropped %lu, failed %lu, mode %s\n",
            st_cmds, st_reads, (unsigned long long)st_rbytes, st_writes,
            (unsigned long long)st_wbytes, st_flushes, st_dirty, st_resets, st_lun_resets,
            st_irqs, st_dropped, st_errors,
            (trans_active & TRANS_PERFORMANT) ? "performant" : "simple");
    fprintf(f, "opcodes:");
    for (int i = 0; i < 256; i++)
        if (opcode_count[i])
            fprintf(f, " %02x:%lu", i, opcode_count[i]);
    fprintf(f, "\n");
    fflush(f);
}

static void *
housekeeping(void *arg)
{
    const char *ctl = arg;
    int ls = -1;
    uint64_t next_beat = 0;

    if (ctl) {
        struct sockaddr_un sa = { .sun_family = AF_UNIX };
        snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", ctl);
        unlink(ctl);
        ls = socket(AF_UNIX, SOCK_STREAM, 0);
        if (ls < 0 || bind(ls, (void *)&sa, sizeof(sa)) < 0 || listen(ls, 4) < 0)
            err(EXIT_FAILURE, "control socket %s", ctl);
    }
    for (;;) {
        struct pollfd p = { ls, POLLIN, 0 };
        uint64_t t;
        if (poll(&p, ls >= 0 ? 1 : 0, 100) > 0) {
            int s = accept(ls, NULL, NULL);
            char line[128] = "";
            ssize_t n = s >= 0 ? read(s, line, sizeof(line) - 1) : -1;
            FILE *f = s >= 0 ? fdopen(s, "w") : NULL;
            unsigned arg2 = 1;
            if (n > 0) {
                line[n] = 0;
                sscanf(line, "%*s %u", &arg2);
                pthread_mutex_lock(&lock);
                if (!strncmp(line, "drop", 4)) drop_next = arg2;
                else if (!strncmp(line, "error", 5)) error_next = arg2;
                else if (!strncmp(line, "hang", 4)) hung = true;
                LOG("control: %s", line);
                if (f) stats(f);
                pthread_mutex_unlock(&lock);
            }
            if (f) fclose(f); else if (s >= 0) close(s);
        }
        t = now_us();
        pthread_mutex_lock(&lock);
        if (!ready && t >= ready_at_us) {
            ready = true;
            LOG("firmware ready\n");
            pthread_cond_signal(&work_cv);
        }
        if (t >= next_beat) {
            set_cfg32(CT_HEARTBEAT, cfg32(CT_HEARTBEAT) + 1);
            next_beat = t + 1000000;
        }
        /* level INTx that is still pending gets raised again now and then */
        if (!msi_enabled())
            raise_irq(false);
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

/* ---- vfio-user plumbing ---- */

static void dma_register(vfu_ctx_t *c, vfu_dma_info_t *i) { (void)c; (void)i; }
static void dma_unregister(vfu_ctx_t *c, vfu_dma_info_t *i) { (void)c; (void)i; }

static int
device_reset(vfu_ctx_t *c, vfu_reset_type_t type)
{
    (void)c;
    pthread_mutex_lock(&lock);
    controller_reset(type == VFU_RESET_DEVICE ? "PCI function reset" : "vfio-user reset");
    ready = true;
    ready_at_us = 0;
    pthread_mutex_unlock(&lock);
    return 0;
}

static void
log_cb(vfu_ctx_t *c, int level, const char *msg)
{
    (void)c; (void)level;
    LOG("libvfio-user: %s\n", msg);
}

static void
on_exit_stats(void)
{
    LOG("final: ");
    stats(stdout);
    if (st_dirty)
        LOG("WARNING: %lu writes were never followed by a cache flush\n", st_dirty);
}

int
main(int argc, char *argv[])
{
    const char *ctl = NULL;
    vfu_pci_config_space_t *cfg;
    pthread_t th1, th2;
    int opt;

    while ((opt = getopt(argc, argv, "vMSc:q:")) != -1) {
        if (opt == 'v') verbose = true;
        else if (opt == 'M') offer_msi = true;
        else if (opt == 'S') simple_only = true;
        else if (opt == 'c') ctl = optarg;
        else if (opt == 'q') max_cmds = (unsigned)strtoul(optarg, NULL, 0);
        else goto usage;
    }
    if (argc - optind < 2 || argc - optind - 1 > MAX_VOLUMES || max_cmds < 16 || max_cmds > 4096) {
usage:
        errx(EXIT_FAILURE, "usage: %s [-v] [-M] [-S] [-c ctl.sock] [-q maxcmds] "
             "<vfio-user socket> <volume file>...", argv[0]);
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int i = optind + 1; i < argc; i++) {
        volume_t *v = &vols[nvols];
        struct stat st;
        v->fd = open(argv[i], O_RDWR);
        if (v->fd < 0 || fstat(v->fd, &st) < 0)
            err(EXIT_FAILURE, "%s", argv[i]);
        v->blocks = (uint64_t)st.st_size / BLOCK_SIZE;
        snprintf(v->path, sizeof(v->path), "%s", argv[i]);
        memcpy(v->naa, "\x60\x05\x08\xb1\x00\x1c\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 16);
        v->naa[15] = (uint8_t)nvols + 1;
        LOG("logical drive %u: %s, %llu blocks of %u bytes\n", nvols, v->path,
            (unsigned long long)v->blocks, BLOCK_SIZE);
        nvols++;
    }
    reply_fifo = calloc(max_cmds, sizeof(*reply_fifo));
    work = calloc(max_cmds, sizeof(*work));
    if (!reply_fifo || !work)
        err(EXIT_FAILURE, "calloc");
    init_cfgtable();
    ready = true;
    atexit(on_exit_stats);

    ctx = vfu_create_ctx(VFU_TRANS_SOCK, argv[optind], 0, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx) err(EXIT_FAILURE, "vfu_create_ctx");
    vfu_setup_log(ctx, log_cb, verbose ? LOG_DEBUG : LOG_ERR);
    if (vfu_pci_init(ctx, VFU_PCI_TYPE_CONVENTIONAL, PCI_HEADER_TYPE_NORMAL, 0) < 0)
        err(EXIT_FAILURE, "vfu_pci_init");
    /* Smart Array P420i: PCI\VEN_103C&DEV_323B&SUBSYS_3354103C&REV_01 */
    vfu_pci_set_id(ctx, 0x103c, 0x323b, 0x103c, 0x3354);
    vfu_pci_set_class(ctx, 0x01, 0x04, 0x00);
    cfg = vfu_pci_get_config_space(ctx);
    cfg->hdr.rid = 0x01;
    cfg->hdr.intr.ipin = 1;
    {
        struct pmcap pm = { .hdr.id = PCI_CAP_ID_PM, .pc.vs = 3, .pmcs.nsfrst = 1 };
        if (vfu_pci_add_capability(ctx, 0, 0, &pm) < 0)
            err(EXIT_FAILURE, "PM capability");
    }
    if (offer_msi) {
        struct msicap msi = { .hdr.id = PCI_CAP_ID_MSI, .mc.c64 = 1 };
        msi_cap_pos = vfu_pci_add_capability(ctx, 0, 0, &msi);
        if (msi_cap_pos < 0)
            err(EXIT_FAILURE, "MSI capability");
        if (vfu_setup_device_nr_irqs(ctx, VFU_DEV_MSI_IRQ, 1) < 0)
            err(EXIT_FAILURE, "MSI irqs");
    }
    if (vfu_setup_region(ctx, VFU_PCI_DEV_BAR0_REGION_IDX, BAR0_SIZE, bar0_access,
                         VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM, NULL, 0, -1, 0) < 0)
        err(EXIT_FAILURE, "BAR0");
    if (vfu_setup_device_nr_irqs(ctx, VFU_DEV_INTX_IRQ, 1) < 0)
        err(EXIT_FAILURE, "irqs");
    vfu_setup_irq_state_callback(ctx, VFU_DEV_INTX_IRQ, intx_state);
    if (vfu_setup_device_dma(ctx, LIBVFIO_USER_MAX_DMA_REGIONS, dma_register, dma_unregister) < 0)
        err(EXIT_FAILURE, "dma");
    if (vfu_setup_device_reset_cb(ctx, device_reset) < 0)
        err(EXIT_FAILURE, "reset cb");
    if (vfu_realize_ctx(ctx) < 0) err(EXIT_FAILURE, "realize");

    LOG("Smart Array P420i model, %u logical drive(s), %s, %u commands, %s; waiting for QEMU on %s\n",
        nvols, simple_only ? "simple mode only" : "simple and performant modes", max_cmds,
        offer_msi ? "INTx and MSI" : "INTx", argv[optind]);
    if (vfu_attach_ctx(ctx) < 0) err(EXIT_FAILURE, "attach");
    LOG("attached\n");

    if (pthread_create(&th1, NULL, worker, NULL) || pthread_create(&th2, NULL, housekeeping, (void *)ctl))
        errx(EXIT_FAILURE, "pthread_create");
    for (;;) {
        if (vfu_run_ctx(ctx) < 0) {
            if (errno == EINTR) continue;
            if (errno == ENOTCONN) { LOG("QEMU disconnected\n"); break; }
            err(EXIT_FAILURE, "vfu_run_ctx");
        }
    }
    /* The backing files stand in for battery-backed cache: keep what was written,
     * but report (on exit) how much of it the host never asked to flush. */
    for (unsigned i = 0; i < nvols; i++)
        fdatasync(vols[i].fd);
    vfu_destroy_ctx(ctx);
    exit(0);
}
