/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     NDIS 6.20 miniport for USB Ethernet adapters: the common core
 *              and the interface its per-chip parts implement
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * The shape is Linux's usbnet: a core that owns the USB pipes, the bulk-in
 * reader, the bulk-out writer, the interrupt (status) endpoint, the link
 * state, the packet filter and the multicast list, and small per-chip parts
 * ("minidrivers") that only know their chip's framing and registers:
 *
 *   cdc.c      CDC-ECM and CDC-NCM class devices (Linux cdc_ether, cdc_ncm)
 *   ax88179.c  ASIX AX88179 / AX88178A (Linux ax88179_178a)
 *   r8152.c    Realtek RTL8153 family (Linux r8152) on the hardware layer
 *              under r8152/
 *
 * A minidriver is a USBNET_DRIVER_INFO, the counterpart of Linux's struct
 * driver_info.  Its callbacks run at these IRQLs:
 *
 *   Bind, Unbind, Open, Stop, LinkReset, SetRxMode   PASSIVE_LEVEL, on the
 *                                                    adapter's worker thread
 *                                                    or during initialisation
 *   Status, RxFixup, TxFixup                         <= DISPATCH_LEVEL, from
 *                                                    URB completion or send
 *
 * so everything that needs a control transfer (which blocks) happens on the
 * worker, exactly where Linux usbnet's kevent work item runs it.
 */

#ifndef _USBNET_H_
#define _USBNET_H_

#include <ntddk.h>
#include <ndis.h>
#include <usb.h>
#include <usbdlib.h>
#include <usbioctl.h>

#include "../e1000e/ndis6_compat.h"

#define USBNET_TAG                  'tNsU'

#define USBNET_ETH_ALEN             6
#define USBNET_ETH_HLEN             14
#define USBNET_ETH_ZLEN             60
#define USBNET_MTU                  1500
/* The largest frame handed up or down, VLAN tag included, FCS excluded. */
#define USBNET_MAX_FRAME            1518

/* Bulk-in: transfers in flight.  The buffer size is the minidriver's
 * (RxUrbSize): one frame for ECM, an aggregate for the chips and NCM. */
#define USBNET_RX_URB_COUNT         8
#define USBNET_RX_URB_MAX_SIZE      (32 * 1024)

/* Receive indications: frames are copied out of the bulk-in buffer into
 * these, which NDIS returns through MiniportReturnNetBufferLists. */
#define USBNET_RX_PACKET_COUNT      256
#define USBNET_RX_PACKET_SIZE       1536

/* Bulk-out: one frame per transfer, with the minidriver's header in
 * front of it. */
#define USBNET_TX_CONTEXT_COUNT     32
#define USBNET_TX_BUFFER_SIZE       2048

#define USBNET_INTR_BUFFER_SIZE     64
#define USBNET_MAX_MULTICAST        32

/* USBNET_DRIVER_INFO.Flags */
/* A transfer that fills its last packet exactly is ended with a
 * zero-length packet; without this flag the core appends one pad byte
 * instead, as usbnet does when FLAG_SEND_ZLP is clear. */
#define USBNET_FLAG_SEND_ZLP        0x00000001
/* The framing carries every length (RTL8153 TX descriptors): neither a
 * zero-length packet nor a pad byte is sent. */
#define USBNET_FLAG_NO_TX_PAD       0x00000002
/* The interface's link comes from the status endpoint only; there is no
 * other way to learn it (CDC).  The core reports "connected" if the
 * device never sends a notification within a few seconds. */
#define USBNET_FLAG_LINK_INTR       0x00000004

/* Adapter->Flags */
#define USBNET_STATE_HALTING        0x00000001
#define USBNET_STATE_REMOVED        0x00000002
#define USBNET_STATE_PAUSED         0x00000004
#define USBNET_STATE_RUNNING_IO     0x00000008

/* Worker events, the counterpart of usbnet's EVENT_* bits. */
#define USBNET_EVENT_LINK_RESET     0x00000001
#define USBNET_EVENT_SET_RX_MODE    0x00000002
#define USBNET_EVENT_LINK_INDICATE  0x00000004
#define USBNET_EVENT_RX_RESUBMIT    0x00000008
#define USBNET_EVENT_INTR_RESUBMIT  0x00000010
#define USBNET_EVENT_STOP           0x80000000

typedef struct _USBNET_ADAPTER USBNET_ADAPTER, *PUSBNET_ADAPTER;

typedef struct _USBNET_DRIVER_INFO
{
    PCSTR Name;
    ULONG Flags;

    /* Select interfaces and alternate settings beyond the configuration
     * the core selected, read the MAC address, initialise the chip. */
    NDIS_STATUS (*Bind)(_In_ PUSBNET_ADAPTER Adapter);
    VOID (*Unbind)(_In_ PUSBNET_ADAPTER Adapter);
    /* Bring the data path up (Linux ndo_open's chip part), before the
     * core starts the bulk-in and status readers. */
    NDIS_STATUS (*Open)(_In_ PUSBNET_ADAPTER Adapter);
    /* Quiesce the chip before the readers are cancelled. */
    VOID (*Stop)(_In_ PUSBNET_ADAPTER Adapter);
    /* One completed status-endpoint transfer. */
    VOID (*Status)(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Data,
                   _In_ ULONG Length);
    /* The link changed (UsbNetDeferEvent(USBNET_EVENT_LINK_RESET)). */
    VOID (*LinkReset)(_In_ PUSBNET_ADAPTER Adapter);
    /* Program Adapter->PacketFilter and Adapter->MulticastList. */
    VOID (*SetRxMode)(_In_ PUSBNET_ADAPTER Adapter);
    /* Split one bulk-in transfer into frames (UsbNetRxFrame each).  NULL
     * means the transfer is one frame. */
    VOID (*RxFixup)(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Data,
                    _In_ ULONG Length);
    /* Frame the transfer.  The frame sits at Buffer + Adapter->TxHeadroom;
     * return the transfer length, or 0 to drop the frame. */
    ULONG (*TxFixup)(_In_ PUSBNET_ADAPTER Adapter, _Inout_ PUCHAR Buffer,
                     _In_ ULONG FrameLength);
} USBNET_DRIVER_INFO, *PUSBNET_DRIVER_INFO;
typedef const USBNET_DRIVER_INFO *PCUSBNET_DRIVER_INFO;

/* A vendor-mode chip bound by VID/PID (Linux's USB_DEVICE id tables). */
typedef struct _USBNET_DEVICE_ID
{
    USHORT VendorId;
    USHORT ProductId;
    PCUSBNET_DRIVER_INFO Info;
} USBNET_DEVICE_ID;

typedef struct _USBNET_RX_URB
{
    PUSBNET_ADAPTER Adapter;
    PIRP Irp;
    PURB Urb;
    PUCHAR Buffer;
    volatile LONG Submitted;
} USBNET_RX_URB, *PUSBNET_RX_URB;

typedef struct _USBNET_TX_CONTEXT
{
    SLIST_ENTRY Link;
    PUSBNET_ADAPTER Adapter;
    PIRP Irp;
    PURB Urb;
    PUCHAR Buffer;
    ULONG Length;
    PNET_BUFFER_LIST Nbl;
    BOOLEAN NeedZlp;
    BOOLEAN ZlpPhase;
} USBNET_TX_CONTEXT, *PUSBNET_TX_CONTEXT;

typedef struct _USBNET_RX_PACKET
{
    SLIST_ENTRY Link;
    PNET_BUFFER_LIST Nbl;
    PMDL Mdl;
    PUCHAR Buffer;
} USBNET_RX_PACKET, *PUSBNET_RX_PACKET;

struct _USBNET_ADAPTER
{
    NDIS_HANDLE             MiniportAdapterHandle;
    PDEVICE_OBJECT          PhysicalDeviceObject;
    PDEVICE_OBJECT          FunctionalDeviceObject;
    PDEVICE_OBJECT          NextDeviceObject;

    PCUSBNET_DRIVER_INFO    Info;
    PVOID                   DriverPrivate;      /* the minidriver's state */
    volatile LONG           Flags;              /* USBNET_STATE_* */

    /* USB identity */
    USB_DEVICE_DESCRIPTOR   DeviceDescriptor;
    PUSB_CONFIGURATION_DESCRIPTOR ConfigDescriptor;
    USBD_CONFIGURATION_HANDLE ConfigHandle;
    BOOLEAN                 HighSpeedOrBetter;
    BOOLEAN                 SuperSpeed;

    /* The interfaces the minidriver works with.  ControlInterface is the
     * vendor interface or the CDC communication interface. */
    UCHAR                   ControlInterface;
    UCHAR                   DataInterface;      /* CDC data interface */
    PUSB_INTERFACE_DESCRIPTOR CdcCommDescriptor;

    USBD_PIPE_HANDLE        BulkInPipe;
    USBD_PIPE_HANDLE        BulkOutPipe;
    USBD_PIPE_HANDLE        InterruptPipe;
    USHORT                  BulkInMaxPacket;
    USHORT                  BulkOutMaxPacket;
    USHORT                  InterruptMaxPacket;
    UCHAR                   BulkInAddress;
    UCHAR                   BulkOutAddress;
    UCHAR                   InterruptAddress;

    /* Control transfers: one bounce buffer, one request at a time. */
    PUCHAR                  CtrlBuffer;
    KEVENT                  CtrlLock;
    ULONG                   CtrlErrors;

    /* Bulk-in */
    ULONG                   RxUrbSize;
    USBNET_RX_URB           RxUrbs[USBNET_RX_URB_COUNT];
    volatile LONG           RxOutstanding;
    KEVENT                  RxIdleEvent;
    BOOLEAN                 RxRunning;

    /* Receive indications */
    NDIS_HANDLE             RxNblPool;
    USBNET_RX_PACKET        RxPackets[USBNET_RX_PACKET_COUNT];
    SLIST_HEADER            RxFreeList;
    KSPIN_LOCK              RxFreeLock;
    volatile LONG           RxIndicated;        /* owned by NDIS right now */
    KEVENT                  RxReturnedEvent;

    /* Status endpoint */
    PIRP                    IntrIrp;
    PURB                    IntrUrb;
    PUCHAR                  IntrBuffer;
    volatile LONG           IntrSubmitted;
    KEVENT                  IntrIdleEvent;
    BOOLEAN                 IntrRunning;
    ULONG                   IntrErrors;

    /* Bulk-out */
    ULONG                   TxHeadroom;         /* set by Bind */
    USBNET_TX_CONTEXT       TxContexts[USBNET_TX_CONTEXT_COUNT];
    SLIST_HEADER            TxFreeList;
    KSPIN_LOCK              TxFreeLock;
    volatile LONG           TxPending;
    KEVENT                  TxIdleEvent;
    /* NBLs waiting for a free transmit context. */
    KSPIN_LOCK              TxQueueLock;
    PNET_BUFFER_LIST        TxQueueHead;
    PNET_BUFFER_LIST        TxQueueTail;
    PNET_BUFFER             TxQueueNextNb;      /* next NB of TxQueueHead */
    volatile LONG           TxPumping;

    /* Worker thread (Linux usbnet's kevent work) */
    PVOID                   WorkerThread;
    KEVENT                  WorkerWake;
    volatile LONG           WorkerEvents;

    /* Link */
    BOOLEAN                 LinkUp;             /* what the chip said last */
    ULONG64                 LinkSpeed;          /* bits per second */
    BOOLEAN                 FullDuplex;
    BOOLEAN                 LinkReported;       /* what NDIS was told */
    BOOLEAN                 LinkKnown;
    ULONG64                 LinkReportedSpeed;
    LARGE_INTEGER           OpenTime;

    /* Addresses and filters */
    UCHAR                   PermanentMacAddress[USBNET_ETH_ALEN];
    UCHAR                   CurrentMacAddress[USBNET_ETH_ALEN];
    ULONG                   PacketFilter;
    ULONG                   MulticastCount;
    UCHAR                   MulticastList[USBNET_MAX_MULTICAST][USBNET_ETH_ALEN];
    KSPIN_LOCK              FilterLock;

    /* Statistics */
    ULONG64                 TxFrames;
    ULONG64                 TxBytes;
    ULONG64                 TxErrors;
    ULONG64                 TxDropped;
    ULONG64                 RxFrames;
    ULONG64                 RxBytes;
    ULONG64                 RxErrors;
    ULONG64                 RxNoBuffer;
    ULONG64                 RxDirected;
    ULONG64                 RxMulticast;
    ULONG64                 RxBroadcast;
    ULONG                   FirstFramesLogged;
};

/* driver.c */
extern NDIS_HANDLE g_UsbNetDriverHandle;
PCUSBNET_DRIVER_INFO UsbNetMatchVendor(_In_ USHORT VendorId, _In_ USHORT ProductId);

/* The minidrivers */
extern const USBNET_DRIVER_INFO UsbNetCdcEcmInfo;
extern const USBNET_DRIVER_INFO UsbNetCdcNcmInfo;
extern const USBNET_DRIVER_INFO UsbNetAx88179Info;
extern const USBNET_DRIVER_INFO UsbNetAx88178aInfo;
extern const USBNET_DRIVER_INFO UsbNetRtl8153Info;

/* usb.c: transport */
NDIS_STATUS UsbNetUsbProbe(_In_ PUSBNET_ADAPTER Adapter);
NDIS_STATUS UsbNetUsbAllocate(_In_ PUSBNET_ADAPTER Adapter);
VOID UsbNetUsbFree(_In_ PUSBNET_ADAPTER Adapter);
NTSTATUS UsbNetControl(_In_ PUSBNET_ADAPTER Adapter,
                       _In_ UCHAR RequestType,     /* bmRequestType */
                       _In_ UCHAR Request,
                       _In_ USHORT Value,
                       _In_ USHORT Index,
                       _Inout_updates_bytes_opt_(Length) PVOID Data,
                       _In_ USHORT Length,
                       _Out_opt_ PULONG Transferred);
NTSTATUS UsbNetGetDescriptor(_In_ PUSBNET_ADAPTER Adapter, _In_ UCHAR Type,
                             _In_ UCHAR Index, _In_ USHORT LanguageId,
                             _Out_writes_bytes_(Length) PVOID Buffer,
                             _In_ ULONG Length, _Out_ PULONG Returned);
NTSTATUS UsbNetSelectAlternate(_In_ PUSBNET_ADAPTER Adapter, _In_ UCHAR Interface,
                               _In_ UCHAR AlternateSetting);
NTSTATUS UsbNetResetPipe(_In_ PUSBNET_ADAPTER Adapter, _In_ USBD_PIPE_HANDLE Pipe);
VOID UsbNetStartReaders(_In_ PUSBNET_ADAPTER Adapter);
/* The bulk-in queue alone (r8152's rtl_start_rx/rtl_stop_rx), PASSIVE_LEVEL. */
VOID UsbNetStartBulkIn(_In_ PUSBNET_ADAPTER Adapter);
VOID UsbNetStopBulkIn(_In_ PUSBNET_ADAPTER Adapter);
VOID UsbNetStopReaders(_In_ PUSBNET_ADAPTER Adapter);
VOID UsbNetRecoverReaders(_In_ PUSBNET_ADAPTER Adapter, _In_ BOOLEAN Rx, _In_ BOOLEAN Intr);
NDIS_STATUS UsbNetUsbEarlyInit(_In_ PUSBNET_ADAPTER Adapter);
NDIS_STATUS UsbNetSubmitTx(_In_ PUSBNET_ADAPTER Adapter, _In_ PUSBNET_TX_CONTEXT Tx);
PUSBNET_TX_CONTEXT UsbNetAllocateTx(_In_ PUSBNET_ADAPTER Adapter);
VOID UsbNetFreeTx(_In_ PUSBNET_ADAPTER Adapter, _In_ PUSBNET_TX_CONTEXT Tx);
VOID UsbNetWaitTxIdle(_In_ PUSBNET_ADAPTER Adapter);

/* Vendor and class requests, the usbnet_read_cmd/usbnet_write_cmd pair. */
#define USBNET_REQ_VENDOR_IN     0xC0  /* USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE */
#define USBNET_REQ_VENDOR_OUT    0x40
#define USBNET_REQ_CLASS_IF_IN   0xA1  /* USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_INTERFACE */
#define USBNET_REQ_CLASS_IF_OUT  0x21

/* worker.c: deferred events and link state */
NDIS_STATUS UsbNetStartWorker(_In_ PUSBNET_ADAPTER Adapter);
VOID UsbNetStopWorker(_In_ PUSBNET_ADAPTER Adapter);
VOID UsbNetDeferEvent(_In_ PUSBNET_ADAPTER Adapter, _In_ LONG Event);
/* The chip's link state, from any IRQL <= DISPATCH_LEVEL.  NDIS hears of
 * a change from the worker. */
VOID UsbNetLinkChange(_In_ PUSBNET_ADAPTER Adapter, _In_ BOOLEAN Up,
                      _In_ ULONG64 SpeedBps, _In_ BOOLEAN FullDuplex);
VOID UsbNetSleep(_In_ ULONG Milliseconds);

/* receive.c */
NDIS_STATUS UsbNetInitializeReceive(_In_ PUSBNET_ADAPTER Adapter);
VOID UsbNetFreeReceive(_In_ PUSBNET_ADAPTER Adapter);
/* One received Ethernet frame (no FCS), from RxFixup or the core. */
VOID UsbNetRxFrame(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Frame,
                   _In_ ULONG Length);
VOID UsbNetRxError(_In_ PUSBNET_ADAPTER Adapter);
VOID UsbNetProcessRx(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Data,
                     _In_ ULONG Length);

/* send.c */
VOID UsbNetTxComplete(_In_ PUSBNET_ADAPTER Adapter, _In_ PUSBNET_TX_CONTEXT Tx,
                      _In_ BOOLEAN Success);
VOID UsbNetDrainTxQueue(_In_ PUSBNET_ADAPTER Adapter, _In_ NDIS_STATUS Status);

/* Ethernet CRC-32 as Linux ether_crc() computes it, for hash filters. */
ULONG UsbNetEtherCrc(_In_reads_bytes_(Length) const UCHAR *Data, _In_ ULONG Length);

/* NDIS entry points */
NDIS_STATUS NTAPI UsbNetInitializeEx(_In_ NDIS_HANDLE NdisMiniportHandle,
                                     _In_ NDIS_HANDLE MiniportDriverContext,
                                     _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters);
VOID NTAPI UsbNetHaltEx(_In_ NDIS_HANDLE MiniportAdapterContext, _In_ NDIS_HALT_ACTION HaltAction);
VOID NTAPI UsbNetUnload(_In_ PDRIVER_OBJECT DriverObject);
NDIS_STATUS NTAPI UsbNetPause(_In_ NDIS_HANDLE MiniportAdapterContext,
                              _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters);
NDIS_STATUS NTAPI UsbNetRestart(_In_ NDIS_HANDLE MiniportAdapterContext,
                                _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters);
VOID NTAPI UsbNetDevicePnPEventNotify(_In_ NDIS_HANDLE MiniportAdapterContext,
                                      _In_ PNET_DEVICE_PNP_EVENT NetDevicePnPEvent);
VOID NTAPI UsbNetShutdownEx(_In_ NDIS_HANDLE MiniportAdapterContext,
                            _In_ NDIS_SHUTDOWN_ACTION ShutdownAction);
NDIS_STATUS NTAPI UsbNetOidRequest(_In_ NDIS_HANDLE MiniportAdapterContext,
                                   _In_ PNDIS_OID_REQUEST OidRequest);
VOID NTAPI UsbNetCancelOidRequest(_In_ NDIS_HANDLE MiniportAdapterContext,
                                  _In_ PVOID RequestId);
VOID NTAPI UsbNetSendNetBufferLists(_In_ NDIS_HANDLE MiniportAdapterContext,
                                    _In_ PNET_BUFFER_LIST NetBufferLists,
                                    _In_ NDIS_PORT_NUMBER PortNumber,
                                    _In_ ULONG SendFlags);
VOID NTAPI UsbNetCancelSend(_In_ NDIS_HANDLE MiniportAdapterContext, _In_ PVOID CancelId);
VOID NTAPI UsbNetReturnNetBufferLists(_In_ NDIS_HANDLE MiniportAdapterContext,
                                      _In_ PNET_BUFFER_LIST NetBufferLists,
                                      _In_ ULONG ReturnFlags);

/* oid.c */
extern const NDIS_OID UsbNetSupportedOids[];
extern const ULONG UsbNetSupportedOidsSize;

static __inline USHORT UsbNetGetLe16(const UCHAR *p) { return (USHORT)(p[0] | (p[1] << 8)); }
static __inline ULONG UsbNetGetLe32(const UCHAR *p)
{
    return (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24);
}
static __inline VOID UsbNetPutLe16(UCHAR *p, USHORT v) { p[0] = (UCHAR)v; p[1] = (UCHAR)(v >> 8); }
static __inline VOID UsbNetPutLe32(UCHAR *p, ULONG v)
{
    p[0] = (UCHAR)v; p[1] = (UCHAR)(v >> 8); p[2] = (UCHAR)(v >> 16); p[3] = (UCHAR)(v >> 24);
}

#define USBNET_MAC_FMT  "%02x:%02x:%02x:%02x:%02x:%02x"
#define USBNET_MAC_ARG(m) (m)[0], (m)[1], (m)[2], (m)[3], (m)[4], (m)[5]

#endif /* _USBNET_H_ */
