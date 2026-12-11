/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     NDIS 6.20 native-802.11 miniport for the Realtek RTL8723BE
 *              PCIe adapter, on the Linux rtlwifi hardware layer
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Three layers:
 *
 *   rtlwifi/    Linux rtlwifi (the core's efuse, CAM, stats, PS and tx/rx
 *               helpers, rtl8723be, rtl8723com, btcoexist) behind
 *               rtlwifi/rtl_compat.h, plus glue.c, which stands where
 *               mac80211, rtlwifi's core.c (the mac80211 ops) and pci.c
 *               (probe, DMA rings, interrupt handler) stand upstream.  The
 *               miniport sees only rtlwifi/rtl8723be_hw.h.
 *
 *   pci.c       The PCI bus: BAR 2, configuration space, the interrupt
 *               (line or message), common-buffer memory below 4 GiB.
 *
 *   the rest    The station: OIDs, scan, join/auth/assoc, SAE external
 *               authentication, 802.11w, keys, the data path to nwifi and
 *               the connection monitor.  Forked from the rtw88 miniport
 *               (itself the ar9485 one), whose header-only helpers
 *               (dot11frame.h, linkmon.h, tkiprx.h, chipcmd.h) are shared
 *               from ../ar9485 as they are and so keep their AR9485 names.
 *
 * Threading.  The chip worker (mlme.c) is the one thread that drives the
 * radio -- scans, joins, the receive ring, the rtlwifi watchdog -- and OID
 * handlers that must touch the chip (keys) call the hardware layer at
 * PASSIVE_LEVEL, serialised with the worker by ChipLock.  The interrupt
 * only acknowledges the chip and wakes the worker.  Data transmit copies
 * the frame into the next descriptor of the ring, which is legal at
 * DISPATCH_LEVEL.
 */

#ifndef _RTL8723BE_MINIPORT_H_
#define _RTL8723BE_MINIPORT_H_

#include <ndis.h>
#include <windot11.h>
#include <wdmguid.h>

#include "../e1000e/ndis6_compat.h"

/* The ar9485 helpers this driver shares. */
#include "../ar9485/dot11frame.h"
#include "../ar9485/linkmon.h"
#include "../ar9485/tkiprx.h"
#include "../ar9485/chipcmd.h"
#include <reactos/nwifi_sae.h>

#include "rtlwifi/rtl8723be_hw.h"

#define RTL8723BE_TAG                   'B32R'

#define RTL8723BE_FLAG_HALTING          0x00000001
#define RTL8723BE_FLAG_SURPRISE_REMOVED 0x00000002

#define RTL8723BE_MAC_ADDRESS_LENGTH    6
#define RTL8723BE_MAX_BSS               64
#define RTL8723BE_MAX_BSS_IE_SIZE       512
#define RTL8723BE_MAX_RX_FRAME          2400

/* The longest frame the station transmits (the ring slot size). */
#define RTL8723BE_TX_BUFFER_SIZE        RTL8723BE_MAX_TX_FRAME

/* A transmit the driver built itself, not an NBL: what the TX-done
 * callback gets as its cookie for the connection monitor's probe. */
#define RTL8723BE_COOKIE_PROBE          ((PVOID)(ULONG_PTR)1)

/* Security CAM bookkeeping: the pairwise key gets whichever CAM slot the
 * hardware layer picks; group keys sit at their key ID. */
#define RTL8723BE_KEY_PAIRWISE          4
#define RTL8723BE_KEY_NONE              ((ULONG)-1)

typedef struct _RTL8723BE_ADAPTER RTL8723BE_ADAPTER, *PRTL8723BE_ADAPTER;

typedef struct _RTL8723BE_BSS
{
    DOT11_MAC_ADDRESS Bssid;
    ULONG ChannelMHz;
    LONG Rssi;
    USHORT BeaconPeriod;
    USHORT CapabilityInformation;
    ULONG64 HostTimestamp;
    ULONG IeLength;
    UCHAR Ies[RTL8723BE_MAX_BSS_IE_SIZE];
} RTL8723BE_BSS, *PRTL8723BE_BSS;

typedef enum _RTL8723BE_MLME_STATE
{
    RTL8723BEMlmeIdle = 0,
    RTL8723BEMlmeJoining,
    RTL8723BEMlmeAuthenticating,
    RTL8723BEMlmeAssociating,
    RTL8723BEMlmeAssociated
} RTL8723BE_MLME_STATE;

struct _RTL8723BE_ADAPTER
{
    NDIS_HANDLE             MiniportAdapterHandle;
    PDEVICE_OBJECT          PhysicalDeviceObject;
    PDEVICE_OBJECT          FunctionalDeviceObject;
    PDEVICE_OBJECT          NextDeviceObject;

    /* PCI identity and resources (pci.c) */
    USHORT                  VendorId;
    USHORT                  DeviceId;
    USHORT                  SubsystemVendorId;
    USHORT                  SubsystemId;
    UCHAR                   RevisionId;
    PHYSICAL_ADDRESS        MmioPhysical;
    PVOID                   MmioBase;
    ULONG                   MmioLength;
    NDIS_HANDLE             InterruptHandle;
    BOOLEAN                 MessageInterrupt;
    ULONG                   InterruptVector;
    ULONG                   InterruptLevel;
    BOOLEAN                 InterruptShared;
    volatile LONG           IsrCalls;           /* claimed or not */
    volatile LONG           DpcCount;

    /* Transmit bookkeeping: frames on the ring not yet given back */
    volatile LONG           TxPending;
    KEVENT                  TxIdleEvent;
    USHORT                  ProbeSn;            /* report sequence of the linkmon probe */
    BOOLEAN                 ProbeOutstanding;
    ULONG                   TxReportsSeen;
    ULONG                   TxRingFull;

    /* Serialises the hardware layer between the chip worker and the OID
     * handlers that program keys. */
    KMUTEX                  ChipLock;

    /* Firmware image (firmware.c) and the hardware layer */
    PVOID                   Firmware;           /* rtl8723befw_36.bin */
    ULONG                   FirmwareLength;
    PVOID                   AltFirmware;        /* rtl8723befw.bin */
    ULONG                   AltFirmwareLength;
    RTL8723BE_HW               *Hw;
    RTL8723BE_HW_INFO           HwInfo;
    BOOLEAN                 HwStarted;

    UCHAR                   PermanentMacAddress[6];
    UCHAR                   CurrentMacAddress[6];

    USHORT                  CurrentChannelMHz;
    ULONG                   CurrentOperationMode;

    RTL8723BE_BSS               Bss[RTL8723BE_MAX_BSS];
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
    ULONG64                 RxTotalFrames;
    ULONG64                 LastHeartbeatTime;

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

    RTL8723BE_MLME_STATE        MlmeState;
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

#define RTL8723BE_DEFAULT_CHANNEL_MHZ   2412

/* firmware.c */
NDIS_STATUS RTL8723BELoadFirmware(_In_ PRTL8723BE_ADAPTER Adapter);
VOID RTL8723BEFreeFirmware(_In_ PRTL8723BE_ADAPTER Adapter);

/* pci.c */
NDIS_STATUS RTL8723BEPciInitialize(_In_ PRTL8723BE_ADAPTER Adapter,
                                   _In_ PNDIS_MINIPORT_INIT_PARAMETERS InitParameters);
VOID RTL8723BEPciShutdown(_In_ PRTL8723BE_ADAPTER Adapter);
NDIS_STATUS RTL8723BERegisterInterrupt(_In_ PRTL8723BE_ADAPTER Adapter);
VOID RTL8723BEUnregisterInterrupt(_In_ PRTL8723BE_ADAPTER Adapter);
VOID RTL8723BEGetBus(_In_ PRTL8723BE_ADAPTER Adapter, _Out_ RTL8723BE_BUS *Bus);
VOID RTL8723BEReadParameters(_In_ PRTL8723BE_ADAPTER Adapter,
                             _Out_ RTL8723BE_PARAMS *Params);

/* send.c */
NDIS_STATUS RTL8723BETransmitFrame(_In_ PRTL8723BE_ADAPTER Adapter,
                               _In_reads_bytes_(Length) PUCHAR Frame,
                               _In_ ULONG Length,
                               _In_ ULONG Kind,
                               _In_ ULONG Security,
                               _In_opt_ PVOID Cookie);
NDIS_STATUS RTL8723BETransmitNullData(_In_ PRTL8723BE_ADAPTER Adapter);
void RTL8723BEOnTxDone(void *Context, void *Cookie);
void RTL8723BEOnTxReport(void *Context, unsigned short Sn, int Acked);
VOID RTL8723BEWaitTxIdle(_In_ PRTL8723BE_ADAPTER Adapter);

/* receive.c */
void RTL8723BEReceiveFrame(void *Context, unsigned char *Frame, unsigned int Length,
                       const RTL8723BE_RX_INFO *Info);
NDIS_STATUS RTL8723BEInitializeReceiver(_In_ PRTL8723BE_ADAPTER Adapter);
VOID RTL8723BEShutdownReceiver(_In_ PRTL8723BE_ADAPTER Adapter);
VOID RTL8723BELogDhcp(_In_ PRTL8723BE_ADAPTER Adapter,
                      _In_reads_bytes_(Length) const UCHAR *Payload,
                      _In_ ULONG Length, _In_ BOOLEAN Transmit);
NDIS_STATUS RTL8723BEStartScan(_In_ PRTL8723BE_ADAPTER Adapter);
VOID RTL8723BERunScan(_In_ PRTL8723BE_ADAPTER Adapter);
VOID RTL8723BEIndicateScanConfirm(_In_ PRTL8723BE_ADAPTER Adapter, _In_ NDIS_STATUS ScanStatus);
NDIS_STATUS RTL8723BEBuildBssList(_In_ PRTL8723BE_ADAPTER Adapter,
                              _In_ PNDIS_OID_REQUEST Request);
ULONG RTL8723BEPollReceive(_In_ PRTL8723BE_ADAPTER Adapter);

/* mlme.c */
NDIS_STATUS RTL8723BESaeSendFrame(_In_ PRTL8723BE_ADAPTER Adapter, _In_ PNWIFI_SAE_FRAME Frame);
NDIS_STATUS RTL8723BESaeSetResult(_In_ PRTL8723BE_ADAPTER Adapter, _In_ PNWIFI_SAE_RESULT Result);
NDIS_STATUS RTL8723BESetIgtk(_In_ PRTL8723BE_ADAPTER Adapter, _In_ ULONG KeyIndex,
                         _In_reads_bytes_opt_(KeyLength) PUCHAR Key, _In_ ULONG KeyLength);
NDIS_STATUS RTL8723BEStartChipWorker(_In_ PRTL8723BE_ADAPTER Adapter);
VOID RTL8723BEStopChipWorker(_In_ PRTL8723BE_ADAPTER Adapter);
VOID RTL8723BEQueueCommand(_In_ PRTL8723BE_ADAPTER Adapter, _In_ LONG Command);
VOID RTL8723BEMlmeReceiveManagement(_In_ PRTL8723BE_ADAPTER Adapter,
                                _In_reads_bytes_(Length) PUCHAR Frame,
                                _In_ ULONG Length,
                                _In_ BOOLEAN HwDecrypted);
NDIS_STATUS RTL8723BESetCipherKey(_In_ PRTL8723BE_ADAPTER Adapter,
                              _In_ ULONG Index,
                              _In_ ULONG CipherAlgorithm,
                              _In_reads_bytes_opt_(KeyLength) PUCHAR Key,
                              _In_ ULONG KeyLength,
                              _In_reads_bytes_opt_(DOT11_ADDR_LEN) PUCHAR MacAddress);
VOID RTL8723BEIndicateLinkState(_In_ PRTL8723BE_ADAPTER Adapter, _In_ BOOLEAN Connected);
VOID RTL8723BETune(_In_ PRTL8723BE_ADAPTER Adapter, _In_ ULONG FrequencyMHz);

/* driver.c */
extern NDIS_HANDLE g_NdisMiniportDriverHandle;

/* init.c */
NDIS_STATUS NTAPI RTL8723BEMiniportInitializeEx(_In_ NDIS_HANDLE NdisMiniportHandle,
                                            _In_ NDIS_HANDLE MiniportDriverContext,
                                            _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters);
VOID NTAPI RTL8723BEMiniportHaltEx(_In_ NDIS_HANDLE MiniportAdapterContext,
                               _In_ NDIS_HALT_ACTION HaltAction);
VOID NTAPI RTL8723BEMiniportDriverUnload(_In_ PDRIVER_OBJECT DriverObject);
NDIS_STATUS NTAPI RTL8723BEMiniportPause(_In_ NDIS_HANDLE MiniportAdapterContext,
                                     _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters);
NDIS_STATUS NTAPI RTL8723BEMiniportRestart(_In_ NDIS_HANDLE MiniportAdapterContext,
                                       _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters);
VOID NTAPI RTL8723BEMiniportDevicePnPEventNotify(_In_ NDIS_HANDLE MiniportAdapterContext,
                                             _In_ PNET_DEVICE_PNP_EVENT NetDevicePnPEvent);
VOID NTAPI RTL8723BEMiniportShutdownEx(_In_ NDIS_HANDLE MiniportAdapterContext,
                                   _In_ NDIS_SHUTDOWN_ACTION ShutdownAction);

/* oid.c */
NDIS_STATUS NTAPI RTL8723BEOidRequest(_In_ NDIS_HANDLE MiniportAdapterContext,
                                  _In_ PNDIS_OID_REQUEST OidRequest);
VOID NTAPI RTL8723BECancelOidRequest(_In_ NDIS_HANDLE MiniportAdapterContext,
                                 _In_ PVOID RequestId);

/* send.c / receive.c */
VOID NTAPI RTL8723BESendNetBufferLists(_In_ NDIS_HANDLE MiniportAdapterContext,
                                   _In_ PNET_BUFFER_LIST NetBufferLists,
                                   _In_ NDIS_PORT_NUMBER PortNumber,
                                   _In_ ULONG SendFlags);
VOID NTAPI RTL8723BECancelSend(_In_ NDIS_HANDLE MiniportAdapterContext,
                           _In_ PVOID CancelId);
VOID NTAPI RTL8723BEReturnNetBufferLists(_In_ NDIS_HANDLE MiniportAdapterContext,
                                     _In_ PNET_BUFFER_LIST NetBufferLists,
                                     _In_ ULONG ReturnFlags);

/* log.c: every DPRINT1 also lands in a ring the bring-up log can be read
 * from; the hardware layer's RtwDbgPrint goes the same way. */
ULONG __cdecl RTL8723BEDbgPrint(_In_ PCSTR Format, ...);
ULONG RTL8723BELogCopy(_Out_writes_bytes_(Length) PUCHAR Buffer, _In_ ULONG Length);
#define DbgPrint RTL8723BEDbgPrint

#endif /* _RTL8723BE_MINIPORT_H_ */
