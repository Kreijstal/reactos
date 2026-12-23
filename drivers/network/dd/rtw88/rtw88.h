/*
 * PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     NDIS 6.20 native-802.11 miniport for the Realtek RTL8811CU /
 *              RTL8821CU and RTL8814AU USB adapters, on the Linux rtw88
 *              hardware layer
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Three layers:
 *
 *   rtw88/      Linux rtw88 (rtw8821c, rtw8814a, mac, phy, fw, efuse, sec, coex,
 *               regd, tx/rx descriptors) behind rtw_compat.h, plus glue.c,
 *               which stands where mac80211 and rtw88's usb.c stand
 *               upstream.  The miniport sees only rtw88/rtw88_hw.h.
 *
 *   usb.c       The USB transport: configuration, the vendor register
 *               request, bulk-out transfers for frames and firmware
 *               packets, and the bulk-in reader, all as URBs sent down the
 *               device stack ndis.sys gave us.
 *
 *   the rest    The station: OIDs, scan, join/auth/assoc, SAE external
 *               authentication, 802.11w, keys, the data path to nwifi and
 *               the connection monitor.  Forked from the ar9485 miniport,
 *               whose header-only helpers (dot11frame.h, linkmon.h,
 *               tkiprx.h, chipcmd.h) are shared from ../ar9485 as they are
 *               and so keep their AR9485 names.
 *
 * Threading.  Every register access is a USB control transfer, which can
 * only be waited for at PASSIVE_LEVEL.  The chip worker (mlme.c) is the
 * one thread that drives the radio -- scans, joins, the receive drain, the
 * rtw88 watchdog -- and OID handlers that must touch the chip (keys) call
 * the hardware layer directly at PASSIVE_LEVEL, serialised with the worker
 * by the hardware layer's own mutex.  Data transmit only builds a
 * descriptor and submits a bulk-out URB, which is legal at DISPATCH_LEVEL.
 */

#ifndef _RTW88_MINIPORT_H_
#define _RTW88_MINIPORT_H_

#include <ndis.h>
#include <windot11.h>
#include <wdmguid.h>
#include <usb.h>
#include <usbdlib.h>
#include <usbioctl.h>

#include "../e1000e/ndis6_compat.h"

/* The ar9485 helpers this driver shares. */
#include "../ar9485/dot11frame.h"
#include "../ar9485/linkmon.h"
#include "../ar9485/tkiprx.h"
#include "../ar9485/chipcmd.h"
#include <reactos/nwifi_sae.h>

#include "rtw88/rtw88_hw.h"

#define RTW88_TAG                   'w88R'

#define RTW88_FLAG_HALTING          0x00000001
#define RTW88_FLAG_SURPRISE_REMOVED 0x00000002

#define RTW88_MAC_ADDRESS_LENGTH    6
#define RTW88_MAX_BSS               64
#define RTW88_MAX_BSS_IE_SIZE       512
#define RTW88_MAX_RX_FRAME          2400

/* Bulk-in: four 32 KiB transfers in flight, as rtw88's RTW_USB_RXCB_NUM
 * and RTW_USB_MAX_RECVBUF_SZ. */
#define RTW88_RX_URB_COUNT          4
#define RTW88_RX_BUFFER_SIZE        32768

/* Bulk-out: transmit contexts for frames, each one descriptor + MPDU. */
#define RTW88_TX_CONTEXT_COUNT      32
#define RTW88_TX_BUFFER_SIZE        (RTW88_TX_DESC_SIZE + 2400)
#define RTW88_MAX_BULK_OUT          4

/* Security CAM bookkeeping: the pairwise key gets whichever CAM slot the
 * hardware layer picks; group keys sit at their key ID. */
#define RTW88_KEY_PAIRWISE          4
#define RTW88_KEY_NONE              ((ULONG)-1)

typedef struct _RTW88_ADAPTER RTW88_ADAPTER, *PRTW88_ADAPTER;

/* One chip this driver serves (init.c): the USB IDs bound to it are those
 * of Linux rtw88's rtw8821cu.c and rtw8814au.c. */
typedef struct _RTW88_CHIP
{
    ULONG Chip;                 /* RTW88_CHIP_* */
    PCSTR Name;                 /* for the log: "RTL8821C" */
    PCWSTR FirmwarePath;        /* linux-firmware rtw88/ image */
} RTW88_CHIP, *PRTW88_CHIP;

typedef struct _RTW88_RX_URB
{
    PRTW88_ADAPTER Adapter;
    PIRP Irp;
    PURB Urb;
    PUCHAR Buffer;
    /* 0 = idle, 1 = submitted, 2 = completed and waiting for the worker */
    volatile LONG State;
    NTSTATUS Status;
    ULONG Length;
} RTW88_RX_URB, *PRTW88_RX_URB;

typedef struct _RTW88_TX_CONTEXT
{
    SINGLE_LIST_ENTRY Link;
    PRTW88_ADAPTER Adapter;
    PIRP Irp;
    PURB Urb;
    PUCHAR Buffer;
    ULONG Length;
    ULONG Pipe;
    /* The NBL to complete, or NULL for a frame the driver built. */
    PNET_BUFFER_LIST Nbl;
    /* A connection-monitor null-data probe: its report feeds linkmon. */
    BOOLEAN Probe;
    /* Also send a zero-length packet: the transfer filled its last
     * max-size packet exactly. */
    BOOLEAN NeedZlp;
    BOOLEAN ZlpPhase;
} RTW88_TX_CONTEXT, *PRTW88_TX_CONTEXT;

typedef struct _RTW88_BSS
{
    DOT11_MAC_ADDRESS Bssid;
    ULONG ChannelMHz;
    LONG Rssi;
    USHORT BeaconPeriod;
    USHORT CapabilityInformation;
    ULONG64 HostTimestamp;
    ULONG IeLength;
    UCHAR Ies[RTW88_MAX_BSS_IE_SIZE];
} RTW88_BSS, *PRTW88_BSS;

typedef enum _RTW88_MLME_STATE
{
    RTW88MlmeIdle = 0,
    RTW88MlmeJoining,
    RTW88MlmeAuthenticating,
    RTW88MlmeAssociating,
    RTW88MlmeAssociated
} RTW88_MLME_STATE;

struct _RTW88_ADAPTER
{
    NDIS_HANDLE             MiniportAdapterHandle;
    PDEVICE_OBJECT          PhysicalDeviceObject;
    PDEVICE_OBJECT          FunctionalDeviceObject;
    PDEVICE_OBJECT          NextDeviceObject;

    /* USB identity and plumbing (usb.c) */
    USHORT                  VendorId;
    USHORT                  ProductId;
    USHORT                  BcdDevice;
    PUSB_CONFIGURATION_DESCRIPTOR ConfigDescriptor;
    USBD_CONFIGURATION_HANDLE ConfigHandle;
    USBD_PIPE_HANDLE        BulkInPipe;
    USHORT                  BulkInMaxPacket;
    USBD_PIPE_HANDLE        BulkOutPipe[RTW88_MAX_BULK_OUT];
    USHORT                  BulkOutMaxPacket[RTW88_MAX_BULK_OUT];
    UCHAR                   BulkOutAddress[RTW88_MAX_BULK_OUT];
    ULONG                   BulkOutCount;
    ULONG                   UsbSpeed;           /* RTW88_USB_SPEED_* */
    PUCHAR                  RegBuffer;          /* nonpaged, for vendor requests */
    KEVENT                  RegLockEvent;       /* serialises RegBuffer */
    ULONG                   UsbErrors;

    RTW88_RX_URB            RxUrbs[RTW88_RX_URB_COUNT];
    BOOLEAN                 RxRunning;
    ULONG                   RxNext;             /* next URB to drain, in order */
    volatile LONG           RxOutstanding;
    KEVENT                  RxIdleEvent;

    RTW88_TX_CONTEXT        TxContexts[RTW88_TX_CONTEXT_COUNT];
    SLIST_HEADER            TxFreeList;
    KSPIN_LOCK              TxFreeLock;
    volatile LONG           TxPending;
    KEVENT                  TxIdleEvent;
    UCHAR                   ProbeSn;            /* report sequence of the linkmon probe */
    BOOLEAN                 ProbeOutstanding;
    ULONG                   TxReportsSeen;

    /* The chip behind VendorId:ProductId (init.c) */
    const RTW88_CHIP       *Chip;
    ULONG                   TxDescSize;         /* Rtw88HwTxDescSize() */

    /* Firmware image (firmware.c) and the hardware layer */
    PVOID                   Firmware;
    ULONG                   FirmwareLength;
    RTW88_HW               *Hw;
    RTW88_HW_INFO           HwInfo;
    BOOLEAN                 HwStarted;

    UCHAR                   PermanentMacAddress[6];
    UCHAR                   CurrentMacAddress[6];

    USHORT                  CurrentChannelMHz;
    ULONG                   CurrentOperationMode;

    RTW88_BSS               Bss[RTW88_MAX_BSS];
    ULONG                   BssCount;
    BOOLEAN                 ScanInProgress;

    /* The chip worker (mlme.c) */
    PVOID                   ChipThread;
    KEVENT                  ChipWake;
    KEVENT                  ChipIdleEvent;
    volatile LONG           ChipCommand;
    PNDIS_OID_REQUEST volatile PendingDisconnect;
    volatile LONG           ChipBusy;
    volatile LONG           ChipThreadStop;

    NDIS_HANDLE             RxNblPool;

    ULONG64                 TxFrameCount;
    ULONG64                 TxFailureCount;
    ULONG64                 RxFrameCount;
    ULONG64                 RxErrorCount;
    ULONG64                 RxCryptoErrorCount;
    ULONG64                 RxUnicastCount;
    ULONG64                 RxMulticastCount;
    ULONG64                 RxBroadcastCount;
    ULONG                   RxDropDecrypt;
    ULONG                   RxDropKeyMiss;
    ULONG                   RxDropMichael;
    ULONG                   RxDropQos;
    ULONG                   RxDropSubtype;
    ULONG                   RxDropShort;
    ULONG                   RxGroupTkipCount;
    ULONG                   RxGroupMicOkCount;
    ULONG                   RxGroupNoKeyCount;
    ULONG                   RxHwErrGroupCount;
    ULONG64                 LastStatsLogTime;
    ULONG                   RxFirstFramesLogged;

    /* Association configuration, programmed by nwifi */
    DOT11_SSID              DesiredSsid;
    BOOLEAN                 HaveDesiredBssid;
    UCHAR                   DesiredBssid[DOT11_ADDR_LEN];
    ULONG                   AuthAlgorithm;
    ULONG                   UnicastCipher;
    ULONG                   MulticastCipher;
    ULONG                   PacketFilter;

    /* One 802.11 sequence counter for everything this station sends. */
    LONG                    SequenceNumber;

    RTW88_MLME_STATE        MlmeState;
    UCHAR                   Bssid[DOT11_ADDR_LEN];
    USHORT                  AssociationId;
    USHORT                  BssChannelMHz;
    USHORT                  BssCapability;
    UCHAR                   BssRates[16];
    ULONG                   BssRateCount;

    volatile LONG           AuthResponseSeen;
    USHORT                  AuthStatus;
    volatile LONG           AssocResponseSeen;
    USHORT                  AssocStatus;
    UCHAR                   AssocRequestBody[128];
    ULONG                   AssocRequestLength;
    UCHAR                   AssocResponseBody[256];
    ULONG                   AssocResponseLength;
    volatile LONG           DeauthSeen;
    USHORT                  DeauthReason;

    /* WPA3-Personal: SAE runs in nwifi (nwifi_sae.h) */
    volatile LONG           SaeResultSeen;
    NWIFI_SAE_RESULT        SaeResult;

    /* 802.11w */
    BOOLEAN                 Pmf;
    BOOLEAN                 MgmtTkValid;
    UCHAR                   MgmtTk[16];
    ULONG64                 MgmtRxPn;
    BOOLEAN                 IgtkValid;
    USHORT                  IgtkKeyId;
    UCHAR                   Igtk[16];
    ULONG64                 IgtkRxIpn;
    ULONG                   MgmtUnprotectedDropped;

    AR9485_LINKMON          LinkMon;

    /* Keys */
    BOOLEAN                 PairwiseKeyValid;
    LONG                    PairwiseCam;        /* CAM index, -1 = none */
    ULONG64                 PairwisePn;
    BOOLEAN                 GroupKeyValid;
    UCHAR                   GroupKeyId;
    AR9485_TKIP_GROUP_MIC   GroupRxMic;
    ULONG                   GroupKeyInstalls;
    ULONG                   GroupKeyMask;
    ULONG                   LastGroupKeyId;
    ULONG                   RxGroupUnknownKeyId;
    ULONG                   PeerDisconnects;

    LONG                    Flags;
};

#define RTW88_DEFAULT_CHANNEL_MHZ   2412

/* firmware.c */
NDIS_STATUS RTW88LoadFirmware(_In_ PRTW88_ADAPTER Adapter);
VOID RTW88FreeFirmware(_In_ PRTW88_ADAPTER Adapter);

/* usb.c */
NDIS_STATUS RTW88UsbInitialize(_In_ PRTW88_ADAPTER Adapter);
VOID RTW88UsbShutdown(_In_ PRTW88_ADAPTER Adapter);
extern const RTW88_BUS RTW88UsbBus;
NTSTATUS RTW88UsbResetTxPipe(_In_ PRTW88_ADAPTER Adapter, _In_ ULONG Pipe);
NDIS_STATUS RTW88UsbStartReceive(_In_ PRTW88_ADAPTER Adapter);
VOID RTW88UsbStopReceive(_In_ PRTW88_ADAPTER Adapter);
/* Hand completed bulk-in buffers, in order, to the hardware layer's
 * receive walker; resubmit them.  Chip worker only. */
ULONG RTW88UsbDrainReceive(_In_ PRTW88_ADAPTER Adapter,
                           _In_ RTW88_RX_FRAME_CALLBACK Callback);
PRTW88_TX_CONTEXT RTW88UsbAllocateTx(_In_ PRTW88_ADAPTER Adapter);
VOID RTW88UsbFreeTx(_In_ PRTW88_ADAPTER Adapter, _In_ PRTW88_TX_CONTEXT Tx);
NDIS_STATUS RTW88UsbSubmitTx(_In_ PRTW88_ADAPTER Adapter, _In_ PRTW88_TX_CONTEXT Tx);
VOID RTW88UsbWaitTxIdle(_In_ PRTW88_ADAPTER Adapter);

/* send.c */
NDIS_STATUS RTW88TransmitFrame(_In_ PRTW88_ADAPTER Adapter,
                               _In_reads_bytes_(Length) PUCHAR Frame,
                               _In_ ULONG Length,
                               _In_ ULONG Kind,
                               _In_ ULONG Security,
                               _In_opt_ PNET_BUFFER_LIST Nbl,
                               _In_ BOOLEAN Probe);
NDIS_STATUS RTW88TransmitNullData(_In_ PRTW88_ADAPTER Adapter);
VOID RTW88TxComplete(_In_ PRTW88_ADAPTER Adapter, _In_ PRTW88_TX_CONTEXT Tx,
                     _In_ BOOLEAN Success);
VOID RTW88OnTxReport(_In_ PVOID Context, _In_ UCHAR Sn, _In_ int Acked);

/* receive.c */
void RTW88ReceiveFrame(void *Context, unsigned char *Frame, unsigned int Length,
                       const RTW88_RX_INFO *Info);
NDIS_STATUS RTW88InitializeReceiver(_In_ PRTW88_ADAPTER Adapter);
VOID RTW88ShutdownReceiver(_In_ PRTW88_ADAPTER Adapter);
NDIS_STATUS RTW88StartScan(_In_ PRTW88_ADAPTER Adapter);
VOID RTW88RunScan(_In_ PRTW88_ADAPTER Adapter);
VOID RTW88IndicateScanConfirm(_In_ PRTW88_ADAPTER Adapter, _In_ NDIS_STATUS ScanStatus);
NDIS_STATUS RTW88BuildBssList(_In_ PRTW88_ADAPTER Adapter,
                              _In_ PNDIS_OID_REQUEST Request);
ULONG RTW88PollReceive(_In_ PRTW88_ADAPTER Adapter);

/* mlme.c */
NDIS_STATUS RTW88SaeSendFrame(_In_ PRTW88_ADAPTER Adapter, _In_ PNWIFI_SAE_FRAME Frame);
NDIS_STATUS RTW88SaeSetResult(_In_ PRTW88_ADAPTER Adapter, _In_ PNWIFI_SAE_RESULT Result);
NDIS_STATUS RTW88SetIgtk(_In_ PRTW88_ADAPTER Adapter, _In_ ULONG KeyIndex,
                         _In_reads_bytes_opt_(KeyLength) PUCHAR Key, _In_ ULONG KeyLength);
NDIS_STATUS RTW88StartChipWorker(_In_ PRTW88_ADAPTER Adapter);
VOID RTW88StopChipWorker(_In_ PRTW88_ADAPTER Adapter);
VOID RTW88QueueCommand(_In_ PRTW88_ADAPTER Adapter, _In_ LONG Command);
VOID RTW88MlmeReceiveManagement(_In_ PRTW88_ADAPTER Adapter,
                                _In_reads_bytes_(Length) PUCHAR Frame,
                                _In_ ULONG Length,
                                _In_ BOOLEAN HwDecrypted);
NDIS_STATUS RTW88SetCipherKey(_In_ PRTW88_ADAPTER Adapter,
                              _In_ ULONG Index,
                              _In_ ULONG CipherAlgorithm,
                              _In_reads_bytes_opt_(KeyLength) PUCHAR Key,
                              _In_ ULONG KeyLength,
                              _In_reads_bytes_opt_(DOT11_ADDR_LEN) PUCHAR MacAddress);
VOID RTW88IndicateLinkState(_In_ PRTW88_ADAPTER Adapter, _In_ BOOLEAN Connected);
VOID RTW88Tune(_In_ PRTW88_ADAPTER Adapter, _In_ ULONG FrequencyMHz);

/* driver.c */
extern NDIS_HANDLE g_NdisMiniportDriverHandle;

/* init.c */
NDIS_STATUS NTAPI RTW88MiniportInitializeEx(_In_ NDIS_HANDLE NdisMiniportHandle,
                                            _In_ NDIS_HANDLE MiniportDriverContext,
                                            _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters);
VOID NTAPI RTW88MiniportHaltEx(_In_ NDIS_HANDLE MiniportAdapterContext,
                               _In_ NDIS_HALT_ACTION HaltAction);
VOID NTAPI RTW88MiniportDriverUnload(_In_ PDRIVER_OBJECT DriverObject);
NDIS_STATUS NTAPI RTW88MiniportPause(_In_ NDIS_HANDLE MiniportAdapterContext,
                                     _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters);
NDIS_STATUS NTAPI RTW88MiniportRestart(_In_ NDIS_HANDLE MiniportAdapterContext,
                                       _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters);
VOID NTAPI RTW88MiniportDevicePnPEventNotify(_In_ NDIS_HANDLE MiniportAdapterContext,
                                             _In_ PNET_DEVICE_PNP_EVENT NetDevicePnPEvent);
VOID NTAPI RTW88MiniportShutdownEx(_In_ NDIS_HANDLE MiniportAdapterContext,
                                   _In_ NDIS_SHUTDOWN_ACTION ShutdownAction);

/* oid.c */
NDIS_STATUS NTAPI RTW88OidRequest(_In_ NDIS_HANDLE MiniportAdapterContext,
                                  _In_ PNDIS_OID_REQUEST OidRequest);
VOID NTAPI RTW88CancelOidRequest(_In_ NDIS_HANDLE MiniportAdapterContext,
                                 _In_ PVOID RequestId);

/* send.c / receive.c */
VOID NTAPI RTW88SendNetBufferLists(_In_ NDIS_HANDLE MiniportAdapterContext,
                                   _In_ PNET_BUFFER_LIST NetBufferLists,
                                   _In_ NDIS_PORT_NUMBER PortNumber,
                                   _In_ ULONG SendFlags);
VOID NTAPI RTW88CancelSend(_In_ NDIS_HANDLE MiniportAdapterContext,
                           _In_ PVOID CancelId);
VOID NTAPI RTW88ReturnNetBufferLists(_In_ NDIS_HANDLE MiniportAdapterContext,
                                     _In_ PNET_BUFFER_LIST NetBufferLists,
                                     _In_ ULONG ReturnFlags);

/* log.c: every DPRINT1 also lands in a ring the bring-up log can be read
 * from; the hardware layer's RtwDbgPrint goes the same way. */
ULONG __cdecl RTW88DbgPrint(_In_ PCSTR Format, ...);
ULONG RTW88LogCopy(_Out_writes_bytes_(Length) PUCHAR Buffer, _In_ ULONG Length);
#define DbgPrint RTW88DbgPrint

#endif /* _RTW88_MINIPORT_H_ */
