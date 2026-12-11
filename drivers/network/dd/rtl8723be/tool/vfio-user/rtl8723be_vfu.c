/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Serve the RTL8723BE model to QEMU as a vfio-user PCI device
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * The host test's chip model (../host/rtl8723be_sim.c) behind libvfio-user,
 * so that QEMU (>= 10.1, vfio-user-pci) shows a guest a PCI device
 * 10EC:B723 subsystem 103C:2231 -- the HP laptops' RTL8723BE -- and the
 * whole driver runs against it in ReactOS: rtl8723be.sys's probe and
 * start, its interrupt, the DMA rings in guest memory, and through nwifi
 * and wlansvc a scan, an open-system join to the model's access point
 * ("rtltest" on channel 6) and DHCP from the AP's network (192.168.88.1
 * hands out 192.168.88.100).
 *
 *   rtl8723be_vfu SOCKET [-v]
 *   qemu-system-x86_64 ... \
 *     -object memory-backend-memfd,id=mem,size=1024M,share=on \
 *     -machine q35,memory-backend=mem \
 *     -device '{"driver":"vfio-user-pci","socket":{"type":"unix","path":"SOCKET"}}'
 *
 * Guest RAM must be shared (memfd, share=on): the model's DMA engines read
 * and write the rings through the mapping.
 *
 * Build: LIBVFIO_USER=<built libvfio-user tree> ./build.sh
 *
 * Booted with the fork's live ISO and an open "rtltest" profile handed to
 * wlansvc (WlanSetProfile), the guest's boot log shows the whole bring-up:
 * firmware v36 running, the scan finding 'rtltest', authentication and
 * association, DHCP DISCOVER/OFFER/REQUEST/ACK for 192.168.88.100.
 */

#include <err.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "libvfio-user.h"
#include "rtl8723be_sim.h"

#define BAR2_SIZE   0x4000

static rtl8723be_sim Sim;
static pthread_mutex_t Lock = PTHREAD_MUTEX_INITIALIZER;
static vfu_ctx_t *Ctx;
static int Verbose;
static const uint8_t StaMac[6] = { 0x00, 0xe0, 0x4c, 0x23, 0xb7, 0x01 };
static const uint8_t ApBssid[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
static unsigned long Reads, Writes, Irqs;

static uint64_t NowUs(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void Log(const char *Fmt, ...)
{
    va_list Args;

    printf("[%8.3f] ", NowUs() / 1e6);
    va_start(Args, Fmt);
    vprintf(Fmt, Args);
    va_end(Args);
}

static uint32_t Rd32(uint32_t a)
{
    return Sim.reg[a] | (Sim.reg[a + 1] << 8) | (Sim.reg[a + 2] << 16) |
           ((uint32_t)Sim.reg[a + 3] << 24);
}

/* HISR/HISRE against HIMR/HIMRE: is the line asserted? */
static int Pending(void)
{
    return (Rd32(0xb4) & Rd32(0xb0)) || (Rd32(0xbc) & Rd32(0xb8));
}

static ssize_t
Bar2Access(vfu_ctx_t *c, char *buf, size_t count, loff_t offset, bool is_write)
{
    size_t done;

    (void)c;
    if (offset < 0 || (size_t)offset + count > BAR2_SIZE)
    {
        errno = EINVAL;
        return -1;
    }
    pthread_mutex_lock(&Lock);
    Sim.now_us = NowUs();
    for (done = 0; done < count; )
    {
        size_t n = count - done >= 4 ? 4 : count - done >= 2 ? 2 : 1;
        uint32_t v = 0;

        if (is_write)
        {
            memcpy(&v, buf + done, n);
            sim_write(&Sim, (uint32_t)(offset + done), v, (int)n);
            Writes++;
        }
        else
        {
            v = sim_read(&Sim, (uint32_t)(offset + done), (int)n);
            memcpy(buf + done, &v, n);
            Reads++;
        }
        done += n;
    }
    pthread_mutex_unlock(&Lock);
    return count;
}

/* Guest RAM regions become the model's DMA blocks. */
static void
DmaRegister(vfu_ctx_t *c, vfu_dma_info_t *Info)
{
    (void)c;
    pthread_mutex_lock(&Lock);
    if (Info->vaddr && Sim.dma_count < SIM_MAX_DMA)
    {
        sim_dma_block *b = &Sim.dma[Sim.dma_count++];

        b->va = Info->vaddr;
        b->pa = (uint64_t)(uintptr_t)Info->iova.iov_base;
        b->size = Info->iova.iov_len;
    }
    pthread_mutex_unlock(&Lock);
    Log("DMA region %#llx+%#zx %s\n",
        (unsigned long long)(uintptr_t)Info->iova.iov_base, Info->iova.iov_len,
        Info->vaddr ? "mapped" : "NOT MAPPABLE (share=on missing?)");
}

static void
DmaUnregister(vfu_ctx_t *c, vfu_dma_info_t *Info)
{
    unsigned int i;

    (void)c;
    pthread_mutex_lock(&Lock);
    for (i = 0; i < Sim.dma_count; i++)
    {
        if (Sim.dma[i].pa == (uint64_t)(uintptr_t)Info->iova.iov_base)
        {
            Sim.dma[i] = Sim.dma[--Sim.dma_count];
            break;
        }
    }
    pthread_mutex_unlock(&Lock);
}

static void
ResetModel(void)
{
    sim_dma_block Dma[SIM_MAX_DMA];
    unsigned int Count = Sim.dma_count;

    memcpy(Dma, Sim.dma, sizeof(Dma));
    sim_init(&Sim, StaMac);
    memcpy(Sim.dma, Dma, sizeof(Dma));
    Sim.dma_count = Count;
    memcpy(Sim.ap_bssid, ApBssid, 6);
    Sim.ap_channel = 6;
    Sim.ap_ssid = "rtltest";
}

static int
DeviceReset(vfu_ctx_t *c, vfu_reset_type_t Type)
{
    (void)c;
    Log("device reset (%d)\n", Type);
    pthread_mutex_lock(&Lock);
    ResetModel();
    pthread_mutex_unlock(&Lock);
    return 0;
}

static void
LogCb(vfu_ctx_t *c, int Level, const char *Msg)
{
    (void)c;
    (void)Level;
    fprintf(stderr, "libvfio-user: %s\n", Msg);
}

/* The air and the interrupt line: beacons every 102.4 ms, the line raised
 * while the chip has an unmasked status bit, statistics every 10 s. */
static void *
Ticker(void *Arg)
{
    uint64_t NextBeacon = 0, NextStats = 0;
    unsigned int LastTx = 0;

    (void)Arg;
    for (;;)
    {
        uint64_t Now;
        int Raise;

        usleep(5000);
        pthread_mutex_lock(&Lock);
        Now = Sim.now_us = NowUs();
        if (Now >= NextBeacon)
        {
            sim_beacon(&Sim);
            NextBeacon = Now + 102400;
        }
        Raise = Pending();
        if (Verbose && Sim.tx_count != LastTx)
        {
            const sim_tx_frame *t = &Sim.tx[(Sim.tx_count - 1) % SIM_MAX_TX_LOG];

            Log("tx #%u: q %u qsel %#x fc %02x%02x len %u rate %u%s sec %u\n",
                Sim.tx_count, t->queue, t->qsel, t->data[0], t->data[1], t->len,
                t->rate, t->use_rate ? "" : " (fw RA)", t->sec);
            LastTx = Sim.tx_count;
        }
        if (Now >= NextStats)
        {
            Log("stats: reads %lu writes %lu irqs %lu | fw %s (%u bytes) | RF ch %u | "
                "tx %u rx dropped %u bad DMA %u | auth %d assoc %d data %u | "
                "dhcp offer %u ack %u arp %u echo %u | h2c %u rsvd %u\n",
                Reads, Writes, Irqs, Sim.fw_running ? "running" : "not running",
                Sim.fw_bytes_written, sim_rf_channel(&Sim), Sim.tx_count,
                Sim.rx_dropped, Sim.bad_dma, Sim.ap_auth_seen, Sim.ap_assoc_seen,
                Sim.ap_data_frames, Sim.dhcp_offers, Sim.dhcp_acks,
                Sim.arp_replies, Sim.echo_replies, Sim.h2c_count, Sim.rsvd_pages);
            NextStats = Now + 10000000;
        }
        pthread_mutex_unlock(&Lock);
        if (Raise)
        {
            vfu_irq_trigger(Ctx, 0);
            Irqs++;
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    pthread_t Th;

    if (argc < 2)
    {
        fprintf(stderr, "usage: %s SOCKET [-v]\n", argv[0]);
        return 2;
    }
    Verbose = argc > 2 && !strcmp(argv[2], "-v");
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    ResetModel();

    Ctx = vfu_create_ctx(VFU_TRANS_SOCK, argv[1], 0, NULL, VFU_DEV_TYPE_PCI);
    if (!Ctx)
        err(EXIT_FAILURE, "vfu_create_ctx");
    vfu_setup_log(Ctx, LogCb, LOG_ERR);
    if (vfu_pci_init(Ctx, VFU_PCI_TYPE_EXPRESS, PCI_HEADER_TYPE_NORMAL, 0) < 0)
        err(EXIT_FAILURE, "vfu_pci_init");
    vfu_pci_set_id(Ctx, 0x10ec, 0xb723, 0x103c, 0x2231);
    vfu_pci_set_class(Ctx, 0x02, 0x80, 0x00);          /* network, other */
    if (vfu_setup_region(Ctx, VFU_PCI_DEV_BAR2_REGION_IDX, BAR2_SIZE, Bar2Access,
                         VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM, NULL, 0, -1, 0) < 0)
        err(EXIT_FAILURE, "BAR2");
    if (vfu_setup_device_nr_irqs(Ctx, VFU_DEV_INTX_IRQ, 1) < 0)
        err(EXIT_FAILURE, "irqs");
    if (vfu_setup_device_dma(Ctx, LIBVFIO_USER_MAX_DMA_REGIONS, DmaRegister,
                             DmaUnregister) < 0)
        err(EXIT_FAILURE, "dma");
    if (vfu_setup_device_reset_cb(Ctx, DeviceReset) < 0)
        err(EXIT_FAILURE, "reset");
    if (vfu_realize_ctx(Ctx) < 0)
        err(EXIT_FAILURE, "realize");

    Log("RTL8723BE model on %s: AP %02x:%02x:%02x:%02x:%02x:%02x \"%s\" channel %u, "
        "station MAC %02x:%02x:%02x:%02x:%02x:%02x\n", argv[1],
        ApBssid[0], ApBssid[1], ApBssid[2], ApBssid[3], ApBssid[4], ApBssid[5],
        Sim.ap_ssid, Sim.ap_channel,
        StaMac[0], StaMac[1], StaMac[2], StaMac[3], StaMac[4], StaMac[5]);
    if (vfu_attach_ctx(Ctx) < 0)
        err(EXIT_FAILURE, "attach");
    Log("attached\n");
    if (pthread_create(&Th, NULL, Ticker, NULL))
        errx(EXIT_FAILURE, "pthread_create");
    for (;;)
    {
        if (vfu_run_ctx(Ctx) < 0)
        {
            if (errno == EINTR)
                continue;
            if (errno == ENOTCONN)
            {
                Log("QEMU disconnected\n");
                break;
            }
            err(EXIT_FAILURE, "vfu_run_ctx");
        }
    }
    vfu_destroy_ctx(Ctx);
    return 0;
}
