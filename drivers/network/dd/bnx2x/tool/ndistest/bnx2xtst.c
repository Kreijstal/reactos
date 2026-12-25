/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Test protocol: the offloads of bnx2x against the bnx2xemu model
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * The stock TCP/IP stack of ReactOS asks for no offload, so this NDIS 6
 * protocol does. Loaded as a kernel service, its DriverEntry binds to the
 * first Ethernet adapter, runs the tests and writes what it found to
 * C:\bnx2x-<service name>.txt, closes the binding, deregisters and fails
 * DriverEntry, so that it is unloaded and starting the service runs it again. While
 * it is bound, ReactOS's NDIS gives received frames to it alone, not to
 * TCP/IP. What it does:
 *
 *   - queries the MTU, the VLAN ID, the MAC options and the offloads
 *     (OID_TCP_OFFLOAD_CURRENT_CONFIG and _HARDWARE_CAPABILITIES), and
 *     expects what follows from those
 *   - sends IPv4 and IPv6 TCP and UDP frames with wrong checksums and asks
 *     for checksum offload, large sends (LSO v1, v2 over IPv4 and IPv6),
 *     tagged frames, and frames in odd layouts of MDLs (headers split up,
 *     many small MDLs, a data offset, runts, several NET_BUFFERs), to the
 *     model's port 9, which answers each frame it gets with a receipt: what
 *     the checksums were, the tag, the TCP sequence number and flags, and
 *     whether the payload is the pattern
 *   - asks the model to inject test frames (good and bad checksums, tags,
 *     sizes) and checks the checksum and 802.1Q information they come with
 *   - turns the offloads off with OID_TCP_OFFLOAD_PARAMETERS, checks that,
 *     and turns them on again
 */

#include <ntddk.h>
#include <ndis.h>
#include <ntstrsafe.h>
#include "../../offload.h"

#ifndef NDIS_OPEN_PARAMETERS_REVISION_1
#define NDIS_OPEN_PARAMETERS_REVISION_1 1
#endif

NDIS_STATUS NTAPI NdisOpenAdapterEx(NDIS_HANDLE, NDIS_HANDLE, PVOID, NDIS_HANDLE, PNDIS_HANDLE);
NDIS_STATUS NTAPI NdisCloseAdapterEx(NDIS_HANDLE);

#define TAG             'tX2B'
#define PATTERN(k)      ((UCHAR)((k) * 7 + ((k) >> 8) + 0x41))
#define RECEIPT_MAGIC   0x54504352
#define INJECT_MAGIC    0x4a4e4921
#define MAX_RECEIPTS    512
#define MAX_SENDS       64
#define MAX_MDLS        80

#include <pshpack1.h>
typedef struct _RECEIPT
{
    ULONG Magic;
    ULONG Id;
    USHORT WireLength;
    USHORT Tci;
    UCHAR IpVersion;
    UCHAR Protocol;
    UCHAR IpOk;
    UCHAR L4Ok;
    USHORT PayloadLength;
    USHORT IpId;
    UCHAR TcpFlags;
    UCHAR PatternOk;
    USHORT Reserved;
} RECEIPT, *PRECEIPT;

typedef struct _INJECT
{
    ULONG Magic;
    USHORT Mtu;
    USHORT Reserved;
} INJECT;
#include <poppack.h>

/* A receipt, and to which port it came */
typedef struct _GOT_RECEIPT
{
    USHORT Port;
    RECEIPT Receipt;
} GOT_RECEIPT;

/* An injected frame as it came */
typedef struct _GOT_INJECTED
{
    BOOLEAN Seen;
    ULONG Length;
    BOOLEAN PayloadOk;
    BOOLEAN InlineTag;
    NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO Checksum;
    NDIS_NET_BUFFER_LIST_8021Q_INFO Ieee8021Q;
} GOT_INJECTED;

/* A frame being sent */
typedef struct _SEND
{
    PNET_BUFFER_LIST Nbl;
    PUCHAR Buffers[4];
    PMDL Mdls[MAX_MDLS * 3];
    ULONG MdlCount;
    PNET_BUFFER ExtraNbs[3];
    ULONG ExtraCount;
    volatile LONG Done;
    NDIS_STATUS Status;
    PVOID LsoInfo;
} SEND, *PSEND;

static NDIS_HANDLE ProtocolHandle, BindingHandle, NblPool, NbPool;
static KEVENT OpenEvent;
static KSPIN_LOCK Lock;
static GOT_RECEIPT Receipts[MAX_RECEIPTS];
static volatile LONG ReceiptCount;
static GOT_INJECTED Injected[17];
static SEND Sends[MAX_SENDS];
static volatile LONG StatusIndications;
static KEVENT OidEvent;
static NDIS_STATUS OidStatus;

/* What the adapter says of itself */
static UCHAR Mac[6];
static ULONG Mtu, VlanId, MacOptions;
static BOOLEAN VlanSupported;
static NDIS_OFFLOAD Current, Hardware;

static const UCHAR HostMac[6] = { 0x02, 0x10, 0x18, 0x00, 0x00, 0x01 };
static const UCHAR HostIp6[16] = { 0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
static const UCHAR MyIp6[16] = { 0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x60 };

/* The log, written to the file at the end */
static CHAR Log[65536];
static SIZE_T LogLength;
static ULONG Checks, Failures;

static VOID
Say(_In_z_ _Printf_format_string_ PCSTR Format, ...)
{
    va_list Args;
    CHAR Line[300];

    va_start(Args, Format);
    RtlStringCbVPrintfA(Line, sizeof(Line), Format, Args);
    va_end(Args);
    DbgPrint("bnx2xtst: %s", Line);
    if (LogLength + strlen(Line) + 2 < sizeof(Log))
    {
        RtlCopyMemory(Log + LogLength, Line, strlen(Line));
        LogLength += strlen(Line);
    }
}

#define CHECK(Cond, ...) \
    do { Checks++; if (!(Cond)) { Failures++; Say("FAIL: " __VA_ARGS__); } } while (0)

static VOID
Put16(PUCHAR p, USHORT v) { p[0] = (UCHAR)(v >> 8); p[1] = (UCHAR)v; }
static VOID
Put32(PUCHAR p, ULONG v) { Put16(p, (USHORT)(v >> 16)); Put16(p + 2, (USHORT)v); }
static USHORT
Get16(const UCHAR *p) { return (USHORT)(p[0] << 8 | p[1]); }

static VOID
Sleep(ULONG Ms)
{
    LARGE_INTEGER Interval;
    Interval.QuadPart = -10000LL * Ms;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

/* OIDS ***********************************************************************/

static NDIS_STATUS
Oid(_In_ NDIS_REQUEST_TYPE Type, _In_ NDIS_OID Code, _Inout_ PVOID Buffer, _In_ ULONG Length)
{
    NDIS_OID_REQUEST Request;
    NDIS_STATUS Status;

    RtlZeroMemory(&Request, sizeof(Request));
    Request.Header.Type = NDIS_OBJECT_TYPE_OID_REQUEST;
    Request.Header.Revision = NDIS_OID_REQUEST_REVISION_1;
    Request.Header.Size = NDIS_SIZEOF_OID_REQUEST_REVISION_1;
    Request.RequestType = Type;
    if (Type == NdisRequestSetInformation)
    {
        Request.DATA.SET_INFORMATION.Oid = Code;
        Request.DATA.SET_INFORMATION.InformationBuffer = Buffer;
        Request.DATA.SET_INFORMATION.InformationBufferLength = Length;
    }
    else
    {
        Request.DATA.QUERY_INFORMATION.Oid = Code;
        Request.DATA.QUERY_INFORMATION.InformationBuffer = Buffer;
        Request.DATA.QUERY_INFORMATION.InformationBufferLength = Length;
    }
    KeClearEvent(&OidEvent);
    Status = NdisOidRequest(BindingHandle, &Request);
    if (Status == NDIS_STATUS_PENDING)
    {
        KeWaitForSingleObject(&OidEvent, Executive, KernelMode, FALSE, NULL);
        Status = OidStatus;
    }
    return Status;
}

static VOID
QueryAdapter(VOID)
{
    ULONG Filter = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST;
    NDIS_STATUS Status;

    Status = Oid(NdisRequestQueryInformation, OID_802_3_CURRENT_ADDRESS, Mac, sizeof(Mac));
    CHECK(Status == NDIS_STATUS_SUCCESS, "OID_802_3_CURRENT_ADDRESS: 0x%lx\n", Status);
    Status = Oid(NdisRequestQueryInformation, OID_GEN_MAXIMUM_FRAME_SIZE, &Mtu, sizeof(Mtu));
    CHECK(Status == NDIS_STATUS_SUCCESS, "OID_GEN_MAXIMUM_FRAME_SIZE: 0x%lx\n", Status);
    Status = Oid(NdisRequestQueryInformation, OID_GEN_MAC_OPTIONS, &MacOptions, sizeof(MacOptions));
    CHECK(Status == NDIS_STATUS_SUCCESS, "OID_GEN_MAC_OPTIONS: 0x%lx\n", Status);
    Status = Oid(NdisRequestQueryInformation, OID_GEN_VLAN_ID, &VlanId, sizeof(VlanId));
    VlanSupported = Status == NDIS_STATUS_SUCCESS;
    if (!VlanSupported)
        VlanId = 0;
    CHECK(VlanSupported == !!(MacOptions & NDIS_MAC_OPTION_8021Q_VLAN),
          "OID_GEN_VLAN_ID 0x%lx, but MAC options 0x%lx\n", Status, MacOptions);
    Status = Oid(NdisRequestQueryInformation, OID_TCP_OFFLOAD_HARDWARE_CAPABILITIES, &Hardware, sizeof(Hardware));
    CHECK(Status == NDIS_STATUS_SUCCESS, "OID_TCP_OFFLOAD_HARDWARE_CAPABILITIES: 0x%lx\n", Status);
    Status = Oid(NdisRequestQueryInformation, OID_TCP_OFFLOAD_CURRENT_CONFIG, &Current, sizeof(Current));
    CHECK(Status == NDIS_STATUS_SUCCESS, "OID_TCP_OFFLOAD_CURRENT_CONFIG: 0x%lx\n", Status);
    Status = Oid(NdisRequestSetInformation, OID_GEN_CURRENT_PACKET_FILTER, &Filter, sizeof(Filter));
    CHECK(Status == NDIS_STATUS_SUCCESS, "OID_GEN_CURRENT_PACKET_FILTER: 0x%lx\n", Status);

    Say("adapter %02x-%02x-%02x-%02x-%02x-%02x, MTU %lu, MAC options 0x%lx, VLAN %s, ID %lu\n",
        Mac[0], Mac[1], Mac[2], Mac[3], Mac[4], Mac[5], Mtu, MacOptions,
        VlanSupported ? "on" : "off", VlanId);
    Say("offloads: Tx v4 ip %u tcp %u udp %u, Rx v4 ip %u tcp %u udp %u, Tx v6 tcp %u udp %u, "
        "Rx v6 tcp %u udp %u, LSOv1 %lu, LSOv2 v4 %lu v6 %lu (hardware LSOv2 v6 %lu, Flags %lu)\n",
        Current.Checksum.IPv4Transmit.IpChecksum, Current.Checksum.IPv4Transmit.TcpChecksum,
        Current.Checksum.IPv4Transmit.UdpChecksum, Current.Checksum.IPv4Receive.IpChecksum,
        Current.Checksum.IPv4Receive.TcpChecksum, Current.Checksum.IPv4Receive.UdpChecksum,
        Current.Checksum.IPv6Transmit.TcpChecksum, Current.Checksum.IPv6Transmit.UdpChecksum,
        Current.Checksum.IPv6Receive.TcpChecksum, Current.Checksum.IPv6Receive.UdpChecksum,
        Current.LsoV1.IPv4.MaxOffLoadSize, Current.LsoV2.IPv4.MaxOffLoadSize,
        Current.LsoV2.IPv6.MaxOffLoadSize, Hardware.LsoV2.IPv6.MaxOffLoadSize, Current.Flags);
    CHECK(Hardware.Header.Type == NDIS_OBJECT_TYPE_OFFLOAD && Hardware.Checksum.IPv4Transmit.TcpChecksum &&
          Hardware.LsoV2.IPv4.MaxOffLoadSize >= 60000 && Hardware.LsoV2.IPv4.MinSegmentCount == 2,
          "hardware capabilities\n");
}

/* FRAMES *********************************************************************/

/* Where the host is: on VLAN 100 when the adapter is in it */
static const UCHAR *
HostIpFor(ULONG Vid)
{
    static const UCHAR Untagged[4] = { 10, 93, 0, 1 }, Vlan100[4] = { 10, 93, 100, 1 };
    return Vid == 100 ? Vlan100 : Untagged;
}

/*
 * Builds an Ethernet frame to the host: IPv4 (from 10.93.x.60) or IPv6
 * (fd00::60), TCP or UDP from Port to 9, with Payload bytes of the pattern.
 * TCP payload byte i is PATTERN(Seq + i); UDP's starts with Id, then
 * PATTERN(4..). The checksums are left wrong on purpose. Returns its length.
 */
static ULONG
BuildFrame(_Out_ PUCHAR f, _In_ BOOLEAN Ipv6, _In_ UCHAR Protocol, _In_ USHORT Port, _In_ ULONG Payload,
           _In_ ULONG Seq, _In_ ULONG Vid, _In_ BOOLEAN LargeV2)
{
    ULONG L3 = 14, L4, Hl = Protocol == 6 ? 20 : 8, i, L4Length = Hl + Payload;
    const UCHAR *Hip = HostIpFor(Vid);

    RtlCopyMemory(f, HostMac, 6);
    RtlCopyMemory(f + 6, Mac, 6);
    if (Ipv6)
    {
        Put16(f + 12, 0x86dd);
        RtlZeroMemory(f + L3, 40);
        f[L3] = 0x60;
        Put16(f + L3 + 4, LargeV2 ? 0 : (USHORT)L4Length);
        f[L3 + 6] = Protocol;
        f[L3 + 7] = 64;
        RtlCopyMemory(f + L3 + 8, MyIp6, 16);
        RtlCopyMemory(f + L3 + 24, HostIp6, 16);
        L4 = L3 + 40;
    }
    else
    {
        Put16(f + 12, 0x0800);
        RtlZeroMemory(f + L3, 20);
        f[L3] = 0x45;
        Put16(f + L3 + 2, LargeV2 ? 0 : (USHORT)(20 + L4Length));
        Put16(f + L3 + 4, 0x1200);
        f[L3 + 6] = 0x40;                           /* DF */
        f[L3 + 8] = 64;
        f[L3 + 9] = Protocol;
        Put16(f + L3 + 10, 0xbad0);                 /* wrong on purpose */
        f[L3 + 12] = Hip[0]; f[L3 + 13] = Hip[1]; f[L3 + 14] = Hip[2]; f[L3 + 15] = 60;
        RtlCopyMemory(f + L3 + 16, Hip, 4);
        L4 = L3 + 20;
    }
    Put16(f + L4, Port);
    Put16(f + L4 + 2, 9);
    if (Protocol == 6)
    {
        Put32(f + L4 + 4, Seq);
        Put32(f + L4 + 8, 1);
        f[L4 + 12] = 0x50;
        f[L4 + 13] = 0x18;                          /* PSH, ACK */
        Put16(f + L4 + 14, 8192);
        Put16(f + L4 + 16, 0xbad1);
        Put16(f + L4 + 18, 0);
        for (i = 0; i < Payload; i++)
            f[L4 + 20 + i] = PATTERN(Seq + i);
    }
    else
    {
        Put16(f + L4 + 4, (USHORT)L4Length);
        Put16(f + L4 + 6, 0xbad2);
        for (i = 0; i < Payload; i++)
            f[L4 + 8 + i] = PATTERN(i);
        if (Payload >= 4)
            RtlCopyMemory(f + L4 + 8, &Seq, 4);
    }
    return L4 + L4Length;
}

static PSEND
NewSend(VOID)
{
    ULONG i;

    for (i = 0; i < MAX_SENDS; i++)
    {
        if (Sends[i].Nbl == NULL && Sends[i].Buffers[0] == NULL)
        {
            RtlZeroMemory(&Sends[i], sizeof(Sends[i]));
            return &Sends[i];
        }
    }
    return NULL;
}

static VOID
FreeSend(_Inout_ PSEND Send)
{
    ULONG i;

    /* Still the driver's: leave it, and the slot */
    if (Send->Nbl != NULL && !Send->Done)
        return;
    for (i = 0; i < Send->ExtraCount; i++)
        NdisFreeNetBuffer(Send->ExtraNbs[i]);
    if (Send->Nbl != NULL)
    {
        NET_BUFFER_NEXT_NB(NET_BUFFER_LIST_FIRST_NB(Send->Nbl)) = NULL;
        NdisFreeNetBufferList(Send->Nbl);
    }
    for (i = 0; i < Send->MdlCount; i++)
        IoFreeMdl(Send->Mdls[i]);
    for (i = 0; i < 4; i++)
        if (Send->Buffers[i] != NULL)
            ExFreePoolWithTag(Send->Buffers[i], TAG);
    RtlZeroMemory(Send, sizeof(*Send));
}

/*
 * The MDLs of Length bytes at Data, cut as Layout says: Layout[i] bytes for
 * the i-th MDL (0 ends it), the rest in one more. Returns the first one.
 */
static PMDL
BuildMdls(_Inout_ PSEND Send, _In_ PUCHAR Data, _In_ ULONG Length, _In_opt_ const ULONG *Layout)
{
    PMDL First = NULL, Last = NULL, Mdl;
    ULONG Offset = 0, Part, i = 0;

    while (Offset < Length)
    {
        Part = (Layout != NULL && Layout[i] != 0) ? min(Layout[i], Length - Offset) : Length - Offset;
        if (Layout != NULL && Layout[i] != 0)
            i++;
        else
            Layout = NULL;
        Mdl = IoAllocateMdl(Data + Offset, Part, FALSE, FALSE, NULL);
        if (Mdl == NULL || Send->MdlCount == RTL_NUMBER_OF(Send->Mdls))
            return NULL;
        MmBuildMdlForNonPagedPool(Mdl);
        Send->Mdls[Send->MdlCount++] = Mdl;
        if (Last != NULL)
            Last->Next = Mdl;
        else
            First = Mdl;
        Last = Mdl;
        Offset += Part;
    }
    return First;
}

/* A NET_BUFFER_LIST of one frame; DataOffset bytes of junk before it */
static PSEND
BuildSend(_In_ const UCHAR *Frame, _In_ ULONG Length, _In_opt_ const ULONG *Layout, _In_ ULONG DataOffset)
{
    PSEND Send = NewSend();
    PMDL Mdl;

    if (Send == NULL)
        return NULL;
    Send->Buffers[0] = ExAllocatePoolWithTag(NonPagedPool, Length + DataOffset, TAG);
    if (Send->Buffers[0] == NULL)
        return NULL;
    RtlFillMemory(Send->Buffers[0], DataOffset, 0xEE);
    RtlCopyMemory(Send->Buffers[0] + DataOffset, Frame, Length);
    Mdl = BuildMdls(Send, Send->Buffers[0], Length + DataOffset, Layout);
    if (Mdl == NULL)
    {
        FreeSend(Send);
        return NULL;
    }
    /*
     * The data starts DataOffset bytes in. ReactOS's
     * NdisAllocateNetBufferAndNetBufferList keeps a DataOffset but leaves
     * CurrentMdlOffset at 0; NdisAdvanceNetBufferDataStart moves both.
     */
    Send->Nbl = NdisAllocateNetBufferAndNetBufferList(NblPool, 0, 0, Mdl, 0, Length + DataOffset);
    if (Send->Nbl == NULL)
    {
        FreeSend(Send);
        return NULL;
    }
    if (DataOffset != 0)
        NdisAdvanceNetBufferDataStart(NET_BUFFER_LIST_FIRST_NB(Send->Nbl), DataOffset, FALSE, NULL);
    Send->Nbl->SourceHandle = BindingHandle;
    return Send;
}

/* One more NET_BUFFER in the list */
static BOOLEAN
AddNetBuffer(_Inout_ PSEND Send, _In_ const UCHAR *Frame, _In_ ULONG Length)
{
    ULONG n = Send->ExtraCount;
    PNET_BUFFER Nb, Last;
    PMDL Mdl;

    if (n >= RTL_NUMBER_OF(Send->ExtraNbs))
        return FALSE;
    Send->Buffers[n + 1] = ExAllocatePoolWithTag(NonPagedPool, Length, TAG);
    if (Send->Buffers[n + 1] == NULL)
        return FALSE;
    RtlCopyMemory(Send->Buffers[n + 1], Frame, Length);
    Mdl = BuildMdls(Send, Send->Buffers[n + 1], Length, NULL);
    Nb = Mdl != NULL ? NdisAllocateNetBuffer(NbPool, Mdl, 0, Length) : NULL;
    if (Nb == NULL)
        return FALSE;
    for (Last = NET_BUFFER_LIST_FIRST_NB(Send->Nbl); NET_BUFFER_NEXT_NB(Last) != NULL; Last = NET_BUFFER_NEXT_NB(Last))
        ;
    NET_BUFFER_NEXT_NB(Last) = Nb;
    Send->ExtraNbs[Send->ExtraCount++] = Nb;
    return TRUE;
}

static VOID
SetChecksumInfo(_In_ PSEND Send, _In_ BOOLEAN Ipv6, _In_ UCHAR Protocol, _In_ BOOLEAN IpHeader)
{
    NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO Info;

    Info.Value = NULL;
    Info.Transmit.IsIPv4 = !Ipv6;
    Info.Transmit.IsIPv6 = Ipv6;
    Info.Transmit.TcpChecksum = Protocol == 6;
    Info.Transmit.UdpChecksum = Protocol == 17;
    Info.Transmit.IpHeaderChecksum = IpHeader;
    Info.Transmit.TcpHeaderOffset = Protocol == 6 ? (Ipv6 ? 54 : 34) : 0;
    NET_BUFFER_LIST_INFO(Send->Nbl, TcpIpChecksumNetBufferListInfo) = Info.Value;
}

static VOID
SetVlanInfo(_In_ PSEND Send, _In_ ULONG Vid, _In_ ULONG Priority)
{
    NDIS_NET_BUFFER_LIST_8021Q_INFO Info;

    Info.Value = NULL;
    Info.TagHeader.VlanId = Vid;
    Info.TagHeader.UserPriority = Priority;
    NET_BUFFER_LIST_INFO(Send->Nbl, Ieee8021QNetBufferListInfo) = Info.Value;
}

/* Sends, waits for its completion and for Receipts receipts to Port; returns its status */
static NDIS_STATUS
SendAndWait(_Inout_ PSEND Send, _In_ ULONG Receipts_, _In_ USHORT Port)
{
    ULONG i, Got;
    NDIS_STATUS Status;

    NdisSendNetBufferLists(BindingHandle, Send->Nbl, NDIS_DEFAULT_PORT_NUMBER, 0);
    for (i = 0; i < 300; i++)
    {
        LONG j;
        Got = 0;
        for (j = 0; j < ReceiptCount; j++)
            Got += Receipts[j].Port == Port;
        if (Send->Done && Got >= Receipts_)
            break;
        Sleep(10);
    }
    /* Late or extra receipts */
    Sleep(Receipts_ ? 50 : 300);
    Status = Send->Done ? Send->Status : NDIS_STATUS_PENDING;
    CHECK(Send->Done, "port %u: the send was not completed\n", Port);
    return Status;
}

static ULONG
ReceiptsFor(_In_ USHORT Port, _Out_writes_(Max) PRECEIPT Out, _In_ ULONG Max)
{
    LONG i;
    ULONG n = 0;

    for (i = 0; i < ReceiptCount && n < Max; i++)
        if (Receipts[i].Port == Port)
            Out[n++] = Receipts[i].Receipt;
    return n;
}

/* PROTOCOL *******************************************************************/

static VOID NTAPI
ProtoReceive(NDIS_HANDLE Context, PNET_BUFFER_LIST Nbls, NDIS_PORT_NUMBER Port, ULONG Count, ULONG Flags)
{
    static UCHAR Copy[9100];
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER Nb;
    PUCHAR f;
    ULONG Length, L4, Hl, i;
    UCHAR Protocol;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Port);
    UNREFERENCED_PARAMETER(Count);

    KeAcquireSpinLock(&Lock, &OldIrql);
    for (Nbl = Nbls; Nbl != NULL; Nbl = NET_BUFFER_LIST_NEXT_NBL(Nbl))
    {
        for (Nb = NET_BUFFER_LIST_FIRST_NB(Nbl); Nb != NULL; Nb = NET_BUFFER_NEXT_NB(Nb))
        {
            BOOLEAN Inline = FALSE;

            Length = NET_BUFFER_DATA_LENGTH(Nb);
            if (Length < 42 || Length > sizeof(Copy))
                continue;
            f = NdisGetDataBuffer(Nb, Length, Copy, 1, 0);
            if (f == NULL)
                continue;
            if (Get16(f + 12) == 0x8100)
            {
                /* A tag the adapter left: look behind it */
                RtlMoveMemory(Copy, f, 12);
                RtlMoveMemory(Copy + 12, f + 16, Length - 16);
                f = Copy;
                Inline = TRUE;
            }
            /* UDP; and TCP, for the injected TCP frames */
            Protocol = Get16(f + 12) == 0x0800 ? f[23] : Get16(f + 12) == 0x86dd ? f[20] : 0;
            if (Get16(f + 12) == 0x0800)
                L4 = 14 + (f[14] & 15) * 4;
            else if (Get16(f + 12) == 0x86dd)
                L4 = 54;
            else
                L4 = 0;
            if (L4 == 0 || L4 + 20 > Length || (Protocol != 17 && Protocol != 6))
                continue;
            /* Where the payload starts */
            Hl = Protocol == 6 ? 20 : 8;

            if (Protocol == 17 && Get16(f + L4) == 9 && L4 + 8 + sizeof(RECEIPT) <= Length &&
                *(PULONG)(f + L4 + 8) == RECEIPT_MAGIC && ReceiptCount < MAX_RECEIPTS)
            {
                Receipts[ReceiptCount].Port = Get16(f + L4 + 2);
                RtlCopyMemory(&Receipts[ReceiptCount].Receipt, f + L4 + 8, sizeof(RECEIPT));
                ReceiptCount++;
            }
            else if (Get16(f + L4) == 9998 && L4 + Hl + 8 <= Length && Get16(f + L4 + Hl) == 0x4a4e &&
                     Get16(f + L4 + Hl + 2) == 0x4921)
            {
                ULONG Id = (ULONG)Get16(f + L4 + Hl + 4) << 16 | Get16(f + L4 + Hl + 6);
                GOT_INJECTED *g;
                ULONG Payload = Protocol == 17 ? Get16(f + L4 + 4) - 8u : 0;

                if (Id == 0 || Id > 16)
                    continue;
                g = &Injected[Id];
                g->Seen = TRUE;
                g->Length = Length;
                g->InlineTag = Inline;
                g->Checksum.Value = NET_BUFFER_LIST_INFO(Nbl, TcpIpChecksumNetBufferListInfo);
                g->Ieee8021Q.Value = NET_BUFFER_LIST_INFO(Nbl, Ieee8021QNetBufferListInfo);
                g->PayloadOk = TRUE;
                /* TCP ones moved the payload; check UDP ones */
                if (Id != 4 && Id != 5 && Id != 9)
                {
                    for (i = 8; i < Payload && L4 + 8 + i < Length; i++)
                        if (f[L4 + 8 + i] != PATTERN(i))
                            g->PayloadOk = FALSE;
                }
            }
        }
    }
    KeReleaseSpinLock(&Lock, OldIrql);

    if (NDIS_TEST_RECEIVE_CAN_PEND(Flags))
        NdisReturnNetBufferLists(BindingHandle, Nbls, 0);
}

static VOID NTAPI
ProtoSendComplete(NDIS_HANDLE Context, PNET_BUFFER_LIST Nbls, ULONG Flags)
{
    PNET_BUFFER_LIST Nbl, Next;
    ULONG i;

    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Flags);
    for (Nbl = Nbls; Nbl != NULL; Nbl = Next)
    {
        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        for (i = 0; i < MAX_SENDS; i++)
        {
            if (Sends[i].Nbl == Nbl)
            {
                Sends[i].Status = NET_BUFFER_LIST_STATUS(Nbl);
                Sends[i].LsoInfo = NET_BUFFER_LIST_INFO(Nbl, TcpLargeSendNetBufferListInfo);
                InterlockedExchange(&Sends[i].Done, 1);
            }
        }
    }
}

static NDIS_STATUS NTAPI
ProtoBind(NDIS_HANDLE Context, NDIS_HANDLE BindContext, PNDIS_BIND_PARAMETERS Parameters)
{
    NDIS_OPEN_PARAMETERS Open;
    NDIS_MEDIUM Medium = NdisMedium802_3;
    UINT Selected = 0;
    NDIS_STATUS Status;

    UNREFERENCED_PARAMETER(Context);
    if (BindingHandle != NULL || Parameters->MediaType != NdisMedium802_3)
        return NDIS_STATUS_NOT_ACCEPTED;
    Say("binding to %wZ, MTU %lu\n", Parameters->AdapterName, Parameters->MtuSize);

    RtlZeroMemory(&Open, sizeof(Open));
    Open.Header.Type = NDIS_OBJECT_TYPE_OPEN_PARAMETERS;
    Open.Header.Revision = NDIS_OPEN_PARAMETERS_REVISION_1;
    Open.Header.Size = sizeof(Open);
    Open.AdapterName = Parameters->AdapterName;
    Open.MediumArray = &Medium;
    Open.MediumArraySize = 1;
    Open.SelectedMediumIndex = &Selected;
    Status = NdisOpenAdapterEx(ProtocolHandle, NULL, &Open, BindContext, &BindingHandle);
    if (Status == NDIS_STATUS_SUCCESS)
        KeSetEvent(&OpenEvent, IO_NO_INCREMENT, FALSE);
    return Status;
}

static NDIS_STATUS NTAPI
ProtoUnbind(NDIS_HANDLE UnbindContext, NDIS_HANDLE Context)
{
    NDIS_HANDLE Handle = BindingHandle;

    UNREFERENCED_PARAMETER(UnbindContext);
    UNREFERENCED_PARAMETER(Context);
    BindingHandle = NULL;
    return Handle != NULL ? NdisCloseAdapterEx(Handle) : NDIS_STATUS_SUCCESS;
}

static VOID NTAPI
ProtoOpenComplete(NDIS_HANDLE Context, NDIS_STATUS Status)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Status);
}

static VOID NTAPI
ProtoCloseComplete(NDIS_HANDLE Context)
{
    UNREFERENCED_PARAMETER(Context);
}

static NDIS_STATUS NTAPI
ProtoPnP(NDIS_HANDLE Context, PVOID Event)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Event);
    return NDIS_STATUS_SUCCESS;
}

static VOID NTAPI
ProtoOidComplete(NDIS_HANDLE Context, PNDIS_OID_REQUEST Request, NDIS_STATUS Status)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Request);
    OidStatus = Status;
    KeSetEvent(&OidEvent, IO_NO_INCREMENT, FALSE);
}

static VOID NTAPI
ProtoStatus(NDIS_HANDLE Context, PNDIS_STATUS_INDICATION Indication)
{
    UNREFERENCED_PARAMETER(Context);
    if (Indication->StatusCode == NDIS_STATUS_TASK_OFFLOAD_CURRENT_CONFIG)
        InterlockedIncrement(&StatusIndications);
}

/* THE TESTS ******************************************************************/

static BOOLEAN
TxOn(ULONG Bit)
{
    return Bit == NDIS_OFFLOAD_SUPPORTED;
}

static UCHAR Frame[70000];

/* Checksum offload: one frame, wrong checksums, asks for them; port tells it apart */
static VOID
TestChecksum(_In_ PCSTR What, _In_ BOOLEAN Ipv6, _In_ UCHAR Protocol, _In_ BOOLEAN IpHeader,
             _In_ ULONG Payload, _In_opt_ const ULONG *Layout, _In_ ULONG DataOffset, _In_ USHORT Port)
{
    ULONG Length = BuildFrame(Frame, Ipv6, Protocol, Port, Payload, 0x10000 + Port, VlanId, FALSE);
    BOOLEAN L4On, IpOn;
    RECEIPT r[4];
    PSEND Send;
    ULONG n;

    if (Ipv6)
        L4On = TxOn(Protocol == 6 ? Current.Checksum.IPv6Transmit.TcpChecksum : Current.Checksum.IPv6Transmit.UdpChecksum);
    else
        L4On = TxOn(Protocol == 6 ? Current.Checksum.IPv4Transmit.TcpChecksum : Current.Checksum.IPv4Transmit.UdpChecksum);
    IpOn = !Ipv6 && TxOn(Current.Checksum.IPv4Transmit.IpChecksum);

    Send = BuildSend(Frame, Length, Layout, DataOffset);
    if (Send == NULL)
    {
        CHECK(FALSE, "%s: not built\n", What);
        return;
    }
    SetChecksumInfo(Send, Ipv6, Protocol, IpHeader);
    CHECK(SendAndWait(Send, 1, Port) == NDIS_STATUS_SUCCESS, "%s: send failed 0x%lx\n", What, Send->Status);
    n = ReceiptsFor(Port, r, 4);
    CHECK(n == 1, "%s: %lu receipts\n", What, n);
    if (n >= 1)
    {
        CHECK(r[0].L4Ok == (L4On ? 1 : 0), "%s: L4 checksum %s (offload %s)\n", What,
              r[0].L4Ok ? "good" : "bad", L4On ? "on" : "off");
        if (!Ipv6)
            CHECK(r[0].IpOk == ((IpOn && IpHeader) ? 1 : 0), "%s: IP checksum %s (offload %s)\n", What,
                  r[0].IpOk ? "good" : "bad", IpOn ? "on" : "off");
        CHECK(r[0].PatternOk && r[0].PayloadLength == Payload, "%s: payload %u bytes, pattern %u\n", What,
              r[0].PayloadLength, r[0].PatternOk);
        CHECK(r[0].WireLength == max(Length, 60) + (VlanId ? 4 : 0) || r[0].WireLength == Length + (VlanId ? 4 : 0),
              "%s: %u bytes on the wire, %lu sent\n", What, r[0].WireLength, Length);
        CHECK(r[0].Tci == VlanId, "%s: tag %#x\n", What, r[0].Tci);
    }
    FreeSend(Send);
}

/* A large send of Payload bytes, MSS Mss */
static VOID
TestLargeSend(_In_ PCSTR What, _In_ ULONG Version, _In_ BOOLEAN Ipv6, _In_ ULONG Payload, _In_ ULONG Mss,
              _In_opt_ const ULONG *Layout, _In_ USHORT Port, _In_ BOOLEAN ExpectFailure)
{
    static RECEIPT r[200];
    NDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO Info;
    ULONG Seq = 0x40000000 + Port * 0x10000, Length, n, i, Expected, Covered;
    BOOLEAN On;
    PSEND Send;
    NDIS_STATUS Status;

    if (Version == 1)
        On = Current.LsoV1.IPv4.MaxOffLoadSize != 0;
    else
        On = (Ipv6 ? Current.LsoV2.IPv6.MaxOffLoadSize : Current.LsoV2.IPv4.MaxOffLoadSize) != 0;
    Length = BuildFrame(Frame, Ipv6, 6, Port, Payload, Seq, VlanId, Version == 2);
    Send = BuildSend(Frame, Length, Layout, 0);
    if (Send == NULL)
    {
        CHECK(FALSE, "%s: not built\n", What);
        return;
    }
    Info.Value = NULL;
    Info.LsoV2Transmit.MSS = Mss;
    Info.LsoV2Transmit.TcpHeaderOffset = Ipv6 ? 54 : 34;
    Info.LsoV2Transmit.Type = Version == 2 ? NDIS_TCP_LARGE_SEND_OFFLOAD_V2_TYPE : NDIS_TCP_LARGE_SEND_OFFLOAD_V1_TYPE;
    if (Version == 2)
        Info.LsoV2Transmit.IPVersion = Ipv6 ? NDIS_TCP_LARGE_SEND_OFFLOAD_IPv6 : NDIS_TCP_LARGE_SEND_OFFLOAD_IPv4;
    NET_BUFFER_LIST_INFO(Send->Nbl, TcpLargeSendNetBufferListInfo) = Info.Value;

    Expected = (On && !ExpectFailure) ? (Payload + Mss - 1) / Mss : 0;
    Status = SendAndWait(Send, Expected, Port);
    n = ReceiptsFor(Port, r, RTL_NUMBER_OF(r));
    if (!On || ExpectFailure)
    {
        CHECK(Status == NDIS_STATUS_INVALID_PACKET && n == 0, "%s: should fail: status 0x%lx, %lu receipts\n",
              What, Status, n);
        FreeSend(Send);
        return;
    }
    CHECK(Status == NDIS_STATUS_SUCCESS, "%s: status 0x%lx\n", What, Status);
    CHECK(n == Expected, "%s: %lu segments, %lu expected\n", What, n, Expected);
    for (i = 0, Covered = 0; i < n; i++)
    {
        BOOLEAN Last = i + 1 == Expected;
        CHECK(r[i].Id == Seq + i * Mss, "%s: segment %lu has sequence %lx, %lx expected\n", What, i, r[i].Id,
              Seq + i * Mss);
        CHECK(r[i].PayloadLength == (Last ? Payload - i * Mss : Mss), "%s: segment %lu of %u bytes\n", What, i,
              r[i].PayloadLength);
        CHECK(r[i].L4Ok == 1 && (Ipv6 || r[i].IpOk == 1) && r[i].PatternOk, "%s: segment %lu: IP %u TCP %u "
              "pattern %u\n", What, i, r[i].IpOk, r[i].L4Ok, r[i].PatternOk);
        CHECK((r[i].TcpFlags & 0x08) == (Last ? 0x08 : 0), "%s: segment %lu flags %#x\n", What, i, r[i].TcpFlags);
        if (!Ipv6)
            CHECK(r[i].IpId == (USHORT)(0x1200 + i), "%s: segment %lu IP ID %#x\n", What, i, r[i].IpId);
        CHECK(r[i].WireLength <= Mtu + 14 + (VlanId ? 4 : 0) && r[i].Tci == VlanId, "%s: segment %lu: %u bytes, tag %#x\n",
              What, i, r[i].WireLength, r[i].Tci);
        Covered += r[i].PayloadLength;
    }
    CHECK(Covered == Payload, "%s: %lu of %lu bytes arrived\n", What, Covered, Payload);
    Info.Value = Send->LsoInfo;
    if (Version == 1)
        CHECK(Info.LsoV1TransmitComplete.TcpPayload == Payload, "%s: TcpPayload %lu\n", What,
              Info.LsoV1TransmitComplete.TcpPayload);
    else
        CHECK(Info.LsoV2TransmitComplete.Type == NDIS_TCP_LARGE_SEND_OFFLOAD_V2_TYPE &&
              Info.LsoV2TransmitComplete.Reserved == 0, "%s: completion info %p\n", What, Info.Value);
    Say("%s: %lu bytes in %lu segments\n", What, Payload, n);
    FreeSend(Send);
}

/* Tagging by NDIS_NET_BUFFER_LIST_8021Q_INFO */
static VOID
TestTag(_In_ PCSTR What, _In_ ULONG Vid, _In_ ULONG Priority, _In_ USHORT Port)
{
    BOOLEAN Allowed = (Vid == 0 || (VlanSupported && (VlanId == 0 || VlanId == Vid)));
    ULONG Effective = Vid ? Vid : VlanId;
    ULONG Tci = ((MacOptions & NDIS_MAC_OPTION_8021P_PRIORITY) ? Priority << 13 : 0) | Effective;
    ULONG Length = BuildFrame(Frame, FALSE, 17, Port, 100, Port, Effective, FALSE);
    RECEIPT r[2];
    PSEND Send = BuildSend(Frame, Length, NULL, 0);
    NDIS_STATUS Status;
    BOOLEAN Answered;
    ULONG n;

    if (Send == NULL)
        return;
    SetChecksumInfo(Send, FALSE, 17, TRUE);
    SetVlanInfo(Send, Vid, Priority);
    /* The model answers on VLAN 100 and untagged only; it logs the others */
    Answered = Allowed && (Effective == 0 || Effective == 100);
    Status = SendAndWait(Send, Answered ? 1 : 0, Port);
    n = ReceiptsFor(Port, r, 2);
    if (Allowed && !Answered)
    {
        CHECK(Status == NDIS_STATUS_SUCCESS && n == 0, "%s: 0x%lx, %lu receipts\n", What, Status, n);
        Say("%s: sent; the model should log a frame on VLAN %lu\n", What, Effective);
    }
    else if (!Allowed)
    {
        CHECK(Status == NDIS_STATUS_INVALID_PACKET && n == 0, "%s: should fail: 0x%lx, %lu receipts\n", What,
              Status, n);
    }
    else
    {
        CHECK(Status == NDIS_STATUS_SUCCESS && n == 1, "%s: 0x%lx, %lu receipts\n", What, Status, n);
        if (n == 1)
            CHECK(r[0].Tci == Tci && r[0].L4Ok == TxOn(Current.Checksum.IPv4Transmit.UdpChecksum) &&
                  r[0].PatternOk, "%s: tag %#x, %#lx expected; UDP %u\n", What, r[0].Tci, Tci, r[0].L4Ok);
    }
    FreeSend(Send);
}

/* Several NET_BUFFERs in one list */
static VOID
TestNetBuffers(_In_ USHORT Port)
{
    ULONG Length, n;
    RECEIPT r[4];
    PSEND Send;

    Length = BuildFrame(Frame, FALSE, 17, Port, 300, 1, VlanId, FALSE);
    Send = BuildSend(Frame, Length, NULL, 0);
    if (Send == NULL)
        return;
    Length = BuildFrame(Frame, FALSE, 17, Port, 700, 2, VlanId, FALSE);
    AddNetBuffer(Send, Frame, Length);
    Length = BuildFrame(Frame, FALSE, 17, Port, Mtu - 28, 3, VlanId, FALSE);
    AddNetBuffer(Send, Frame, Length);
    SetChecksumInfo(Send, FALSE, 17, TRUE);
    CHECK(SendAndWait(Send, 3, Port) == NDIS_STATUS_SUCCESS, "3 NET_BUFFERs: 0x%lx\n", Send->Status);
    n = ReceiptsFor(Port, r, 4);
    CHECK(n == 3 && r[0].Id == 1 && r[1].Id == 2 && r[2].Id == 3 && r[2].PayloadLength == Mtu - 28 &&
          r[0].PatternOk && r[1].PatternOk && r[2].PatternOk,
          "3 NET_BUFFERs: %lu receipts\n", n);
    FreeSend(Send);
}

/* Frames from the model, checked as they come */
static VOID
TestInjected(_In_ PCSTR What)
{
    BOOLEAN RxIp = Current.Checksum.IPv4Receive.IpChecksum == NDIS_OFFLOAD_SUPPORTED;
    BOOLEAN RxUdp4 = Current.Checksum.IPv4Receive.UdpChecksum == NDIS_OFFLOAD_SUPPORTED;
    BOOLEAN RxTcp4 = Current.Checksum.IPv4Receive.TcpChecksum == NDIS_OFFLOAD_SUPPORTED;
    BOOLEAN RxUdp6 = Current.Checksum.IPv6Receive.UdpChecksum == NDIS_OFFLOAD_SUPPORTED;
    BOOLEAN RxTcp6 = Current.Checksum.IPv6Receive.TcpChecksum == NDIS_OFFLOAD_SUPPORTED;
    BOOLEAN Priority = !!(MacOptions & NDIS_MAC_OPTION_8021P_PRIORITY);
    BOOLEAN Stripping = !!(MacOptions & (NDIS_MAC_OPTION_8021P_PRIORITY | NDIS_MAC_OPTION_8021Q_VLAN));
    INJECT Request = { INJECT_MAGIC, (USHORT)Mtu, 0 };
    ULONG Length, Id;
    PSEND Send;

    RtlZeroMemory(Injected, sizeof(Injected));
    Length = BuildFrame(Frame, FALSE, 17, 9000, sizeof(Request), 0, VlanId, FALSE);
    Put16(Frame + 36, 9998);
    RtlCopyMemory(Frame + 42, &Request, sizeof(Request));
    Send = BuildSend(Frame, Length, NULL, 0);
    if (Send == NULL)
        return;
    SetChecksumInfo(Send, FALSE, 17, TRUE);
    SendAndWait(Send, 0, 9000);
    Sleep(700);
    FreeSend(Send);

    for (Id = 1; Id <= 16; Id++)
    {
        GOT_INJECTED *g = &Injected[Id];
        ULONG Vid = Id == 10 || Id == 16 ? 100 : Id == 11 ? 200 : 0;
        BOOLEAN Tagged = Id == 10 || Id == 11 || Id == 12 || Id == 16;
        BOOLEAN Expected;
        ULONG Ip = 0, Tcp = 0, Udp = 0;       /* 1 succeeded, 2 failed */

        /* Which arrive */
        if (Id == 14)
            Expected = FALSE;
        else if (Vid != 0 && Stripping)
            Expected = VlanSupported && (VlanId == 0 || VlanId == Vid);
        else
            Expected = TRUE;
        CHECK(g->Seen == Expected, "%s: injected frame %lu %s\n", What, Id, g->Seen ? "came" : "did not come");
        if (!g->Seen || !Expected)
            continue;
        CHECK(g->PayloadOk, "%s: injected frame %lu has a different payload\n", What, Id);

        /* The tag */
        if (Tagged && !Stripping)
        {
            CHECK(g->InlineTag && g->Ieee8021Q.Value == NULL, "%s: frame %lu: the tag should stay in the frame\n",
                  What, Id);
        }
        else
        {
            ULONG WantPriority = Id == 10 || Id == 16 ? 5 : Id == 12 ? 6 : 0;
            CHECK(!g->InlineTag && g->Ieee8021Q.TagHeader.VlanId == Vid &&
                  g->Ieee8021Q.TagHeader.UserPriority == (Priority ? WantPriority : 0),
                  "%s: frame %lu: VLAN %u priority %u, inline %u\n", What, Id, g->Ieee8021Q.TagHeader.VlanId,
                  g->Ieee8021Q.TagHeader.UserPriority, g->InlineTag);
        }
        if (Id == 15 || Id == 16)
            CHECK(g->Length == Mtu + 14 + (g->InlineTag ? 4 : 0), "%s: frame %lu of %lu bytes\n", What, Id, g->Length);

        /* The checksums */
        switch (Id)
        {
            case 1: case 10: case 11: case 12: case 15: case 16:
                Ip = 1; Udp = 1; break;
            case 2: Ip = 1; Udp = 2; break;
            case 3: Ip = 2; Udp = 1; break;
            case 4: Ip = 1; Tcp = 1; break;
            case 5: Ip = 1; Tcp = 2; break;
            case 6: case 13: Ip = 1; break;
            case 7: Udp = 1; break;
            case 8: Udp = 2; break;
            case 9: Tcp = 1; break;
        }
        if (Tagged && !Stripping)
            Ip = Tcp = Udp = 0;     /* The chip did not parse behind the tag here: no claim */
        if (!RxIp)
            Ip = 0;
        if (!(Id >= 7 && Id <= 9 ? RxUdp6 : RxUdp4))
            Udp = 0;
        if (!(Id >= 7 && Id <= 9 ? RxTcp6 : RxTcp4))
            Tcp = 0;
        if (!(Tagged && !Stripping))
        {
            CHECK(g->Checksum.Receive.IpChecksumSucceeded == (Ip == 1) && g->Checksum.Receive.IpChecksumFailed == (Ip == 2) &&
                  g->Checksum.Receive.UdpChecksumSucceeded == (Udp == 1) && g->Checksum.Receive.UdpChecksumFailed == (Udp == 2) &&
                  g->Checksum.Receive.TcpChecksumSucceeded == (Tcp == 1) && g->Checksum.Receive.TcpChecksumFailed == (Tcp == 2),
                  "%s: frame %lu: checksum info %p, expected IP %lu TCP %lu UDP %lu\n", What, Id, g->Checksum.Value,
                  Ip, Tcp, Udp);
        }
    }
}

static NDIS_STATUS
SetOffloads(_In_ UCHAR Checksums, _In_ UCHAR Lso)
{
    NDIS_OFFLOAD_PARAMETERS p;
    LONG Before = StatusIndications;
    NDIS_STATUS Status;

    RtlZeroMemory(&p, sizeof(p));
    p.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    p.Header.Revision = NDIS_OFFLOAD_PARAMETERS_REVISION_1;
    p.Header.Size = NDIS_SIZEOF_OFFLOAD_PARAMETERS_REVISION_1;
    p.IPv4Checksum = p.TCPIPv4Checksum = p.UDPIPv4Checksum = p.TCPIPv6Checksum = p.UDPIPv6Checksum = Checksums;
    p.LsoV1 = p.LsoV2IPv4 = p.LsoV2IPv6 = Lso;
    Status = Oid(NdisRequestSetInformation, OID_TCP_OFFLOAD_PARAMETERS, &p, NDIS_SIZEOF_OFFLOAD_PARAMETERS_REVISION_1);
    Oid(NdisRequestQueryInformation, OID_TCP_OFFLOAD_CURRENT_CONFIG, &Current, sizeof(Current));
    Say("OID_TCP_OFFLOAD_PARAMETERS %u/%u: 0x%lx; %ld NDIS_STATUS_TASK_OFFLOAD_CURRENT_CONFIG came\n",
        Checksums, Lso, Status, StatusIndications - Before);
    return Status;
}

static VOID
RunTests(VOID)
{
    /* MDL layouts: the headers cut up; many small MDLs; small then large */
    static const ULONG Split[] = { 7, 7, 13, 0 };
    static const ULONG SplitInIp[] = { 14, 3, 17, 5, 0 };
    static const ULONG Tiny[] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0 };
    static ULONG Ragged[64];
    ULONG i, Mss4 = Mtu - 40, Mss6 = Mtu - 60;

    for (i = 0; i < 60; i++)
        Ragged[i] = 1 + (i * 37) % 901;
    Ragged[60] = 0;

    Say("== checksum offload\n");
    TestChecksum("UDPv4", FALSE, 17, TRUE, 200, NULL, 0, 1001);
    TestChecksum("TCPv4", FALSE, 6, TRUE, 200, NULL, 0, 1002);
    TestChecksum("UDPv6", TRUE, 17, FALSE, 200, NULL, 0, 1003);
    TestChecksum("TCPv6", TRUE, 6, FALSE, 200, NULL, 0, 1004);
    TestChecksum("TCPv4 without the IP header", FALSE, 6, FALSE, 200, NULL, 0, 1005);
    TestChecksum("UDPv4 of the MTU", FALSE, 17, TRUE, Mtu - 28, NULL, 0, 1006);
    TestChecksum("TCPv6 of the MTU", TRUE, 6, FALSE, Mtu - 60, NULL, 0, 1007);

    Say("== MDL layouts\n");
    TestChecksum("headers in 7+7+13+rest", FALSE, 6, TRUE, 500, Split, 0, 1101);
    TestChecksum("cut inside the IP header", FALSE, 17, TRUE, 500, SplitInIp, 0, 1102);
    TestChecksum("40 MDLs of 1 byte", FALSE, 17, TRUE, 300, Tiny, 0, 1103);
    TestChecksum("60 ragged MDLs", FALSE, 6, TRUE, Mtu - 40, Ragged, 0, 1104);
    TestChecksum("data offset 37", FALSE, 17, TRUE, 400, NULL, 37, 1105);
    TestChecksum("data offset 37, split", TRUE, 6, FALSE, 400, Split, 37, 1106);
    TestChecksum("runt: UDP without payload", FALSE, 17, TRUE, 0, NULL, 0, 1107);
    TestChecksum("runt: 2 bytes in 3 MDLs", FALSE, 17, TRUE, 2, Split, 0, 1108);
    TestNetBuffers(1109);

    Say("== large sends\n");
    TestLargeSend("LSOv1 IPv4", 1, FALSE, 20000, Mss4, NULL, 2001, FALSE);
    TestLargeSend("LSOv2 IPv4", 2, FALSE, 60000, Mss4, NULL, 2002, FALSE);
    TestLargeSend("LSOv2 IPv6", 2, TRUE, 30000, Mss6, NULL, 2003, FALSE);
    TestLargeSend("LSOv2 IPv4, MSS 536", 2, FALSE, 10000, 536, NULL, 2004, FALSE);
    TestLargeSend("LSOv2 IPv4, one segment", 2, FALSE, 1000, Mss4, NULL, 2005, FALSE);
    TestLargeSend("LSOv2 IPv4, headers split", 2, FALSE, 30000, Mss4, Split, 2006, FALSE);
    TestLargeSend("LSOv2 IPv6, 60 ragged MDLs", 2, TRUE, 25000, 1000, Ragged, 2007, FALSE);
    TestLargeSend("LSOv2 IPv4, MSS over the MTU", 2, FALSE, 20000, Mtu, NULL, 2008, TRUE);

    Say("== 802.1Q\n");
    TestTag("priority 3", 0, 3, 3001);
    TestTag("VLAN 100, priority 5", 100, 5, 3002);
    TestTag("VLAN 200", 200, 0, 3003);

    Say("== receive\n");
    TestInjected("received");

    Say("== offloads off\n");
    CHECK(SetOffloads(NDIS_OFFLOAD_PARAMETERS_TX_RX_DISABLED, NDIS_OFFLOAD_PARAMETERS_LSOV2_DISABLED) ==
          NDIS_STATUS_SUCCESS, "turning offloads off\n");
    CHECK(Current.Checksum.IPv4Transmit.TcpChecksum == NDIS_OFFLOAD_NOT_SUPPORTED &&
          Current.LsoV2.IPv4.MaxOffLoadSize == 0, "the offloads are not off\n");
    TestChecksum("UDPv4, offloads off", FALSE, 17, TRUE, 200, NULL, 0, 4001);
    TestChecksum("TCPv6, offloads off", TRUE, 6, FALSE, 200, NULL, 0, 4002);
    TestLargeSend("LSOv2 IPv4, offloads off", 2, FALSE, 20000, Mss4, NULL, 4003, FALSE);
    TestInjected("received, offloads off");
    CHECK(SetOffloads(NDIS_OFFLOAD_PARAMETERS_TX_RX_ENABLED, NDIS_OFFLOAD_PARAMETERS_LSOV2_ENABLED) ==
          NDIS_STATUS_SUCCESS, "turning offloads on\n");
    TestChecksum("UDPv4, offloads on again", FALSE, 17, TRUE, 200, NULL, 0, 4004);
    TestLargeSend("LSOv2 IPv6, offloads on again", 2, TRUE, 20000, Mss6, NULL, 4005, FALSE);
    TestInjected("received, offloads on again");
}

static VOID
WriteLog(_In_ PUNICODE_STRING RegistryPath)
{
    WCHAR NameBuffer[200];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    HANDLE File;
    PCWSTR Service = RegistryPath->Buffer;
    USHORT i;

    for (i = 0; i < RegistryPath->Length / sizeof(WCHAR); i++)
        if (RegistryPath->Buffer[i] == L'\\')
            Service = RegistryPath->Buffer + i + 1;
    RtlStringCbPrintfW(NameBuffer, sizeof(NameBuffer), L"\\??\\C:\\bnx2x-%.*s.txt",
                       (int)(RegistryPath->Length / sizeof(WCHAR) - (Service - RegistryPath->Buffer)), Service);
    RtlInitUnicodeString(&Name, NameBuffer);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&File, GENERIC_WRITE | SYNCHRONIZE, &Attributes, &Io, NULL, FILE_ATTRIBUTE_NORMAL,
                                0, FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0)))
    {
        ZwWriteFile(File, NULL, NULL, NULL, &Io, Log, (ULONG)LogLength, NULL, NULL);
        ZwClose(File);
    }
}

NTSTATUS NTAPI
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    NDIS_PROTOCOL_DRIVER_CHARACTERISTICS Characteristics;
    NET_BUFFER_LIST_POOL_PARAMETERS NblParameters;
    NET_BUFFER_POOL_PARAMETERS NbParameters;
    NDIS_STRING Name = RTL_CONSTANT_STRING(L"BNX2XTST");
    LARGE_INTEGER Timeout;
    NDIS_STATUS Status;

    UNREFERENCED_PARAMETER(DriverObject);
    KeInitializeEvent(&OpenEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&OidEvent, NotificationEvent, FALSE);
    KeInitializeSpinLock(&Lock);

    RtlZeroMemory(&NblParameters, sizeof(NblParameters));
    NblParameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    NblParameters.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    NblParameters.Header.Size = sizeof(NblParameters);
    NblParameters.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    NblParameters.fAllocateNetBuffer = TRUE;
    NblParameters.PoolTag = TAG;
    NblPool = NdisAllocateNetBufferListPool(NULL, &NblParameters);
    RtlZeroMemory(&NbParameters, sizeof(NbParameters));
    NbParameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    NbParameters.Header.Revision = NET_BUFFER_POOL_PARAMETERS_REVISION_1;
    NbParameters.Header.Size = sizeof(NbParameters);
    NbParameters.PoolTag = TAG;
    NbPool = NdisAllocateNetBufferPool(NULL, &NbParameters);
    if (NblPool == NULL || NbPool == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.Header.Type = NDIS_OBJECT_TYPE_PROTOCOL_DRIVER_CHARACTERISTICS;
    Characteristics.Header.Revision = NDIS_PROTOCOL_DRIVER_CHARACTERISTICS_REVISION_1;
    Characteristics.Header.Size = sizeof(Characteristics);
    Characteristics.MajorNdisVersion = 6;
    Characteristics.MinorNdisVersion = 0;
    Characteristics.Name = Name;
    Characteristics.BindAdapterHandlerEx = ProtoBind;
    Characteristics.UnbindAdapterHandlerEx = ProtoUnbind;
    Characteristics.OpenAdapterCompleteHandlerEx = ProtoOpenComplete;
    Characteristics.CloseAdapterCompleteHandlerEx = ProtoCloseComplete;
    Characteristics.NetPnPEventHandler = ProtoPnP;
    Characteristics.OidRequestCompleteHandler = ProtoOidComplete;
    Characteristics.StatusHandlerEx = ProtoStatus;
    Characteristics.ReceiveNetBufferListsHandler = ProtoReceive;
    Characteristics.SendNetBufferListsCompleteHandler = ProtoSendComplete;
    Status = NdisRegisterProtocolDriver(NULL, &Characteristics, &ProtocolHandle);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        Say("NdisRegisterProtocolDriver: 0x%lx\n", Status);
        WriteLog(RegistryPath);
        return STATUS_UNSUCCESSFUL;
    }

    Timeout.QuadPart = -10LL * 1000 * 1000 * 10;
    KeWaitForSingleObject(&OpenEvent, Executive, KernelMode, FALSE, &Timeout);
    if (BindingHandle == NULL)
    {
        Say("no adapter\n");
        WriteLog(RegistryPath);
        NdisDeregisterProtocolDriver(ProtocolHandle);
        NdisFreeNetBufferPool(NbPool);
        NdisFreeNetBufferListPool(NblPool);
        return STATUS_UNSUCCESSFUL;
    }

    QueryAdapter();
    RunTests();
    Say("%lu checks, %lu failed\n", Checks, Failures);
    WriteLog(RegistryPath);

    /* Give the adapter back to TCP/IP, and be unloaded */
    ProtoUnbind(NULL, NULL);
    NdisDeregisterProtocolDriver(ProtocolHandle);
    NdisFreeNetBufferPool(NbPool);
    NdisFreeNetBufferListPool(NblPool);
    return STATUS_UNSUCCESSFUL;
}
