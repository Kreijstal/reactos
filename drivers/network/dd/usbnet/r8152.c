/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Realtek RTL8153 family: the miniport side
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *              Framing and link handling after Linux drivers/net/usb/r8152.c,
 *              Copyright (c) 2014 Realtek Semiconductor Corp.
 *
 * The chip programming is Linux's own, in r8152/r8152_hw.c; this file
 * gives it its register access (vendor request 0x05) and maps r8152's
 * driver flow onto the usbnet core:
 *
 *   rtl8152_probe_once()      Bind      R8152HwProbe
 *   rtl8152_open()            Open      rtl_ops.up
 *   intr_callback()           Status    INTR_LINK changed -> LinkReset
 *   rtl_work_func_t()         LinkReset set_carrier(): enable + rtl_start_rx,
 *                                       or disable (which stops the bulk-in
 *                                       queue and the transmits)
 *   rtl8152_close()           Stop      rtl_ops.down
 *   rx_bottom()               RxFixup   24-byte rx_desc per frame, 8-byte
 *                                       aligned, the length includes the FCS
 *   r8152_tx_agg_fill()       TxFixup   8-byte tx_desc, TX_FS | TX_LS, one
 *                                       frame per transfer, no checksum
 *                                       offload, no zero-length packet
 */

#include "usbnet.h"
#include "r8152/r8152_hw.h"

#define NDEBUG
#include <debug.h>

#define RTL8152_REQ_REGS        0x05
#define INTR_LINK               0x0004
#define RX_LEN_MASK             0x7fff
#define RX_DESC_SIZE            24
#define RX_ALIGN                8
#define TX_DESC_SIZE            8
#define TX_FS                   0x80000000
#define TX_LS                   0x40000000
#define ETH_FCS_LEN             4

typedef struct _R8153_PRIVATE
{
    struct r8152 *Hw;
    R8152_INFO HwInfo;
} R8153_PRIVATE, *PR8153_PRIVATE;

#define RTL_PRIV(Adapter) ((PR8153_PRIVATE)(Adapter)->DriverPrivate)

/* ------------------------------------------------------------------ */
/*  The bus the hardware code runs on                                  */
/* ------------------------------------------------------------------ */

/* -ENODEV makes the hardware code mark the chip inaccessible
 * (rtl_set_unplug()), as upstream does when the device is gone. */
static int
RtlBusError(_In_ NTSTATUS Status)
{
    return Status == STATUS_DEVICE_REMOVED ? -19 /* -ENODEV */ : -5 /* -EIO */;
}

static int
RtlBusRead(void *Context, unsigned short Value, unsigned short Index,
           unsigned short Size, void *Data)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)Context;
    ULONG Done;
    NTSTATUS Status;

    Status = UsbNetControl(Adapter, USBNET_REQ_VENDOR_IN, RTL8152_REQ_REGS, Value, Index,
                           Data, Size, &Done);
    if (!NT_SUCCESS(Status))
        return RtlBusError(Status);
    return (int)Done;
}

static int
RtlBusWrite(void *Context, unsigned short Value, unsigned short Index,
            unsigned short Size, const void *Data)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)Context;
    NTSTATUS Status;

    Status = UsbNetControl(Adapter, USBNET_REQ_VENDOR_OUT, RTL8152_REQ_REGS, Value, Index,
                           (PVOID)Data, Size, NULL);
    if (!NT_SUCCESS(Status))
        return RtlBusError(Status);
    return Size;
}

static void
RtlBusStartRx(void *Context)
{
    UsbNetStartBulkIn((PUSBNET_ADAPTER)Context);
}

static void
RtlBusStopRx(void *Context)
{
    UsbNetStopBulkIn((PUSBNET_ADAPTER)Context);
}

static void
RtlBusStopTx(void *Context)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)Context;

    UsbNetDrainTxQueue(Adapter, NDIS_STATUS_MEDIA_DISCONNECTED);
    UsbNetWaitTxIdle(Adapter);
}

/* ------------------------------------------------------------------ */
/*  Minidriver callbacks                                               */
/* ------------------------------------------------------------------ */

static NDIS_STATUS
RtlBind(_In_ PUSBNET_ADAPTER Adapter)
{
    PR8153_PRIVATE Priv;
    R8152_BUS Bus;
    int Speed;

    Priv = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Priv), USBNET_TAG);
    if (Priv == NULL)
        return NDIS_STATUS_RESOURCES;
    RtlZeroMemory(Priv, sizeof(*Priv));
    Adapter->DriverPrivate = Priv;

    Bus.Context = Adapter;
    Bus.Read = RtlBusRead;
    Bus.Write = RtlBusWrite;
    Bus.StartRx = RtlBusStartRx;
    Bus.StopRx = RtlBusStopRx;
    Bus.StopTx = RtlBusStopTx;

    Speed = Adapter->SuperSpeed ? R8152_USB_SPEED_SUPER :
            Adapter->HighSpeedOrBetter ? R8152_USB_SPEED_HIGH : R8152_USB_SPEED_FULL;

    Priv->Hw = R8152HwProbe(&Bus, Speed, &Priv->HwInfo);
    DPRINT1("usbnet: r8152: %s, version %u (TCR0 0x%04x), rx buffer %u\n",
            Priv->HwInfo.Name ? Priv->HwInfo.Name : "?", Priv->HwInfo.Version,
            Priv->HwInfo.HwVersion, Priv->HwInfo.RxBufSize);
    if (Priv->Hw == NULL)
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    if (!Priv->HwInfo.MacValid)
        return NDIS_STATUS_ADAPTER_NOT_FOUND;

    RtlCopyMemory(Adapter->PermanentMacAddress, Priv->HwInfo.MacAddress, USBNET_ETH_ALEN);
    Adapter->RxUrbSize = min(Priv->HwInfo.RxBufSize, (ULONG)USBNET_RX_URB_MAX_SIZE);
    Adapter->TxHeadroom = TX_DESC_SIZE;
    return NDIS_STATUS_SUCCESS;
}

static VOID
RtlUnbind(_In_ PUSBNET_ADAPTER Adapter)
{
    PR8153_PRIVATE Priv = RTL_PRIV(Adapter);

    if (Priv == NULL)
        return;
    if (Priv->Hw != NULL)
    {
        if (Adapter->Flags & USBNET_STATE_REMOVED)
            R8152HwSetUnplugged(Priv->Hw);
        else
            R8152HwUnload(Priv->Hw);
        R8152HwDestroy(Priv->Hw);
    }
    ExFreePoolWithTag(Priv, USBNET_TAG);
    Adapter->DriverPrivate = NULL;
}

static NDIS_STATUS
RtlOpen(_In_ PUSBNET_ADAPTER Adapter)
{
    R8152HwUp(RTL_PRIV(Adapter)->Hw);
    UsbNetLinkChange(Adapter, FALSE, 0, FALSE);
    /* The status endpoint reports changes; read the PHY once now too, in
     * case the link came up before the endpoint was polled. */
    UsbNetDeferEvent(Adapter, USBNET_EVENT_LINK_RESET);
    return NDIS_STATUS_SUCCESS;
}

static VOID
RtlStop(_In_ PUSBNET_ADAPTER Adapter)
{
    PR8153_PRIVATE Priv = RTL_PRIV(Adapter);

    if (Priv && Priv->Hw)
        R8152HwDown(Priv->Hw);
}

/* intr_callback() */
static VOID
RtlStatus(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Data,
          _In_ ULONG Length)
{
    BOOLEAN Link;

    if (Length < 2)
        return;

    Link = (UsbNetGetLe16(Data) & INTR_LINK) != 0;
    if (Link != (Adapter->LinkKnown && Adapter->LinkUp))
        UsbNetDeferEvent(Adapter, USBNET_EVENT_LINK_RESET);
}

static VOID
RtlProgramRxMode(_In_ PUSBNET_ADAPTER Adapter)
{
    UCHAR List[USBNET_MAX_MULTICAST][USBNET_ETH_ALEN];
    ULONG Filter = Adapter->PacketFilter;
    unsigned int Flags = 0, Count;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->FilterLock, &OldIrql);
    Count = Adapter->MulticastCount;
    RtlCopyMemory(List, Adapter->MulticastList, Count * USBNET_ETH_ALEN);
    KeReleaseSpinLock(&Adapter->FilterLock, OldIrql);

    if (Filter & NDIS_PACKET_TYPE_PROMISCUOUS)
        Flags |= R8152_RX_PROMISC;
    if (Filter & NDIS_PACKET_TYPE_ALL_MULTICAST)
        Flags |= R8152_RX_ALLMULTI;
    if (Filter & NDIS_PACKET_TYPE_MULTICAST)
        Flags |= R8152_RX_MULTICAST;

    R8152HwSetRxMode(RTL_PRIV(Adapter)->Hw, Flags, (const unsigned char (*)[6])List, Count);
}

/* rtl_work_func_t(): a filter change is programmed while the carrier is
 * on; carrier on programs it anyway. */
static VOID
RtlSetRxMode(_In_ PUSBNET_ADAPTER Adapter)
{
    if (Adapter->LinkUp)
        RtlProgramRxMode(Adapter);
}

/* rtl_work_func_t() -> set_carrier() */
static VOID
RtlLinkReset(_In_ PUSBNET_ADAPTER Adapter)
{
    unsigned int SpeedMbps;
    int FullDuplex, Up;

    Up = R8152HwSetCarrier(RTL_PRIV(Adapter)->Hw, &SpeedMbps, &FullDuplex);
    if (Up)
    {
        /* set_carrier() programs the receive filter on carrier on. */
        RtlProgramRxMode(Adapter);
        DPRINT1("usbnet: r8152: carrier on, %u Mbit/s %s duplex\n", SpeedMbps,
                FullDuplex ? "full" : "half");
    }
    else if (Adapter->LinkUp)
    {
        DPRINT1("usbnet: r8152: carrier off\n");
    }
    UsbNetLinkChange(Adapter, Up != 0, (ULONG64)SpeedMbps * 1000000ULL, FullDuplex != 0);
}

/* rx_bottom() */
static VOID
RtlRxFixup(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Data,
           _In_ ULONG Length)
{
    ULONG Offset = 0;

    if (Length < 60)    /* ETH_ZLEN */
        return;

    while (Offset + RX_DESC_SIZE < Length)
    {
        ULONG PktLen = UsbNetGetLe32(Data + Offset) & RX_LEN_MASK;

        if (PktLen < 60)
            break;
        if (Offset + RX_DESC_SIZE + PktLen > Length)
        {
            UsbNetRxError(Adapter);
            break;
        }

        UsbNetRxFrame(Adapter, Data + Offset + RX_DESC_SIZE, PktLen - ETH_FCS_LEN);

        /* rx_agg_align(rx_data + len + ETH_FCS_LEN) */
        Offset = ALIGN_UP_BY(Offset + RX_DESC_SIZE + PktLen, RX_ALIGN);
    }
}

/* r8152_tx_csum() without offloads, and the copy in r8152_tx_agg_fill() */
static ULONG
RtlTxFixup(_In_ PUSBNET_ADAPTER Adapter, _Inout_ PUCHAR Buffer, _In_ ULONG FrameLength)
{
    UNREFERENCED_PARAMETER(Adapter);

    UsbNetPutLe32(Buffer, FrameLength | TX_FS | TX_LS);
    UsbNetPutLe32(Buffer + 4, 0);
    return FrameLength + TX_DESC_SIZE;
}

const USBNET_DRIVER_INFO UsbNetRtl8153Info =
{
    "Realtek RTL8153",
    USBNET_FLAG_NO_TX_PAD,
    RtlBind,
    RtlUnbind,
    RtlOpen,
    RtlStop,
    RtlStatus,
    RtlLinkReset,
    RtlSetRxMode,
    RtlRxFixup,
    RtlTxFixup,
};
