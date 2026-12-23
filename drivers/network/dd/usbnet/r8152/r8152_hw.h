/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Interface between the miniport and the vendored RTL8153 code
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Plain C on purpose: r8152.c (the miniport side) includes this and not
 * r8152_compat.h.  Every call runs at PASSIVE_LEVEL, on the adapter's
 * worker thread or during initialisation, one at a time.
 */

#ifndef _R8152_HW_H_
#define _R8152_HW_H_

struct r8152;

/* What the hardware code needs from the USB side. */
typedef struct _R8152_BUS
{
    void *Context;
    /* Vendor request 0x05 (RTL8152_REQ_GET_REGS / SET_REGS): returns the
     * bytes moved, or a negative errno. */
    int (*Read)(void *Context, unsigned short Value, unsigned short Index,
                unsigned short Size, void *Data);
    int (*Write)(void *Context, unsigned short Value, unsigned short Index,
                 unsigned short Size, const void *Data);
    /* rtl_start_rx/rtl_stop_rx: the bulk-in queue. */
    void (*StartRx)(void *Context);
    void (*StopRx)(void *Context);
    /* rtl_drop_queued_tx and the TX URB kills in rtl_disable. */
    void (*StopTx)(void *Context);
} R8152_BUS;

/* enum usb_device_speed values */
#define R8152_USB_SPEED_FULL    2
#define R8152_USB_SPEED_HIGH    3
#define R8152_USB_SPEED_SUPER   5

typedef struct _R8152_INFO
{
    unsigned char Version;          /* enum rtl_version */
    unsigned short HwVersion;       /* PLA_TCR0 bits 16-31 & VERSION_MASK */
    const char *Name;
    unsigned int RxBufSize;         /* tp->rx_buf_sz: the bulk-in transfer size */
    unsigned char MacAddress[6];
    int MacValid;
} R8152_INFO;

/* rtl8152_probe_once(): identify the chip, set it up, read its MAC. */
struct r8152 *R8152HwProbe(const R8152_BUS *Bus, int UsbSpeed, R8152_INFO *Info);
void R8152HwDestroy(struct r8152 *tp);

/* rtl8152_open()/rtl8152_close() chip parts: rtl_ops.up/down */
void R8152HwUp(struct r8152 *tp);
void R8152HwDown(struct r8152 *tp);

/* rtl_work_func_t's set_carrier(): bring the data path up or down to
 * match PLA_PHYSTATUS.  Returns the link; *SpeedMbps and *FullDuplex
 * describe it. */
int R8152HwSetCarrier(struct r8152 *tp, unsigned int *SpeedMbps, int *FullDuplex);

/* _rtl8152_set_rx_mode() */
#define R8152_RX_PROMISC        0x1
#define R8152_RX_ALLMULTI       0x2
#define R8152_RX_MULTICAST      0x4
void R8152HwSetRxMode(struct r8152 *tp, unsigned int Flags,
                      const unsigned char (*List)[6], unsigned int Count);

/* The device went away: every further register access is skipped. */
void R8152HwSetUnplugged(struct r8152 *tp);

/* rtl_ops.unload, at unbind */
void R8152HwUnload(struct r8152 *tp);

#endif /* _R8152_HW_H_ */
