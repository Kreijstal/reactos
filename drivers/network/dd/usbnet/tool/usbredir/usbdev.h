/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     A USB Ethernet adapter model served to QEMU over usbredir
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * The common part of the device models: the usbredir connection, the
 * standard USB requests, endpoint bookkeeping, and the Ethernet side, which
 * is a UDP socket that QEMU's "-netdev dgram" exchanges frames with.  A
 * model supplies the descriptors, its vendor requests and its bulk framing.
 */

#ifndef USBDEV_H
#define USBDEV_H

#include <stdint.h>

#define ETH_ALEN    6
#define ETH_HLEN    14
#define ETH_ZLEN    60
#define ETH_FRAME_MAX 1518

typedef struct _MODEL
{
    const char *Name;
    const uint8_t *DeviceDescriptor;                /* 18 bytes */
    int (*ConfigDescriptor)(int Index, const uint8_t **Data);
    const char *(*String)(int Index);
    int (*Option)(int argc, char **argv, int i);    /* returns args eaten */
    void (*Init)(void);
    void (*SetConfiguration)(int Value);
    /* Vendor or class request.  Returns the bytes for an IN request, 0 for
     * an accepted OUT request, -1 to stall. */
    int (*Control)(uint8_t RequestType, uint8_t Request, uint16_t Value,
                   uint16_t Index, uint16_t Length, const uint8_t *Data,
                   int DataLen, uint8_t *Out);
    void (*BulkOut)(uint8_t Endpoint, const uint8_t *Data, int Length);
    /* Fills one bulk-in transfer of at most Max bytes from the received
     * frames; returns 0 when there is nothing to send yet. */
    int (*BulkIn)(uint8_t Endpoint, uint8_t *Buf, int Max);
    void (*Tick)(uint64_t NowUs);
    void (*Stats)(void);
    void (*SetInterface)(int Interface, int Alt);   /* optional */
} MODEL;

extern int Verbose;

void Log(const char *Fmt, ...) __attribute__((format(printf, 1, 2)));
uint64_t NowUs(void);
uint32_t EtherCrcLe(const uint8_t *Data, int Length);    /* the FCS */
uint32_t EtherCrcBe(const uint8_t *Data, int Length);    /* ether_crc() */

/* The wire: frames the adapter receives and frames it puts on the wire. */
int RxPending(void);
int RxPeek(const uint8_t **Frame);                  /* next frame, its length */
void RxPop(void);
void RxDrop(const char *Why);
void WireTransmit(const uint8_t *Frame, int Length);

/* Sends an interrupt-in report (queued until the host polls). */
void IntrReport(uint8_t Endpoint, const uint8_t *Data, int Length);

int UsbDevMain(const MODEL *Model, int argc, char **argv);

static inline uint16_t Get16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static inline uint32_t Get32(const uint8_t *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void Put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void Put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

#endif
