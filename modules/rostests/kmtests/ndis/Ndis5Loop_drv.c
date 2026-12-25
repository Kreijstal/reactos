/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Serialized NDIS 5 miniport and NDIS 5 protocol test driver
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <ntddk.h>
#include <ndis.h>

#include "Ndis5Loop.h"

#define TAG_LOOP            'pL5N'
#define FRAME_MAGIC         0x504F354E
#define FRAME_TYPE          0xB588      /* 0x88B5, for local experiments */
#define FRAME_HEADER        14
#define FRAME_MAX           1514
#define FRAME_LOOKAHEAD     64          /* What the miniport shows of a frame */
#define QUEUE_FRAMES        64
#define BINDING_MAGIC       0x444E4942

/* What a received frame makes the protocol do */
#define FLAG_STALL          0x01        /* Miniport: stay busy in MiniportSend */
#define FLAG_TIMER          0x02        /* Miniport: set and cancel timers in MiniportSend */
#define FLAG_FOREVER        0x04        /* Bounce until StopTraffic */

#include <pshpack1.h>
typedef struct _TEST_FRAME
{
    UCHAR Destination[6];
    UCHAR Source[6];
    USHORT Type;
    ULONG Magic;
    ULONG Sequence;
    USHORT Length;
    USHORT Hops;
    ULONG Flags;
    UCHAR Data[ANYSIZE_ARRAY];
} TEST_FRAME, *PTEST_FRAME;
#include <poppack.h>

typedef struct _LOOP_ENTRY
{
    LIST_ENTRY ListEntry;
    ULONG Length;
    PNDIS_PACKET Packet;        /* Describes Frame */
    UCHAR Frame[FRAME_MAX];
} LOOP_ENTRY, *PLOOP_ENTRY;

typedef struct _TEST_BINDING
{
    ULONG Magic;
    BOOLEAN Primary;            /* Checks the frames and bounces them */
    BOOLEAN CloseOnReceive;
    LONG Closed;
    NDIS_HANDLE Handle;
    KEVENT CloseEvent;
} TEST_BINDING, *PTEST_BINDING;

static const UCHAR AdapterAddress[6] = NDIS5LOOP_ADDRESS;
static const UCHAR BroadcastAddress[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static NDIS_HANDLE WrapperHandle;
static NDIS_HANDLE DeviceHandle;
static NDIS_STRING DeviceName = RTL_CONSTANT_STRING(L"\\Device\\KmtNdis5Loop");
static NDIS_STRING SymbolicName = RTL_CONSTANT_STRING(L"\\DosDevices\\KmtNdis5Loop");
/* NetCfgInstanceId of the device, see Ndis5Loop_user.c */
static NDIS_STRING AdapterName =
    RTL_CONSTANT_STRING(L"\\Device\\{6E4E4358-0000-4000-8000-000000000500}");

/* Miniport */
static NDIS_HANDLE MiniportHandle;
static NDIS_HANDLE RxPacketPool, RxBufferPool;
static PLOOP_ENTRY Entries;
static KSPIN_LOCK QueueLock;
static LIST_ENTRY FreeList, RxList;
static NDIS_MINIPORT_TIMER RxTimer, PeriodicTimer, TestTimer, QueryTimer;
static ULONG FailOid;
static ULONG Halts;
static volatile LONG InMiniport;
static volatile LONG TestTimerRuns;
static ULONG IndicateMode;
static volatile LONG HoldSends;     /* Keep one packet, refuse the others */
static volatile LONG CompleteHeld;
static volatile LONG ResourcesWanted;
static volatile LONG StallRefusal;  /* Stay in MiniportSend until this is 0 */
static volatile LONG InRefusal;
static PNDIS_PACKET HeldPacket;
static ULONG PacketFilter;
static BOOLEAN SlowQueries;
static volatile LONG HoldFragment;  /* Stay in MiniportSend with the next fragment */
static volatile LONG StallFragment; /* until this is 0 */
static volatile LONG LoseFragment;
static ULONG Fragments;

/* Protocol */
static NDIS_HANDLE ProtocolHandle;
static NDIS_HANDLE TxPacketPool, TxBufferPool;
static PTEST_BINDING Primary;
static volatile LONG SendsOutstanding;
static volatile LONG RequestBusy;
static volatile LONG CompleteSendWanted;
static volatile LONG StopTraffic;
static NDIS_REQUEST InlineRequest;
static ULONG InlineRequestData;

static NDIS5LOOP_RESULTS Results;

static
VOID
Sleep(
    _In_ ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -10000LL * Milliseconds;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static
VOID
Stall(
    _In_ ULONG Milliseconds)
{
    ULONG i;

    for (i = 0; i < Milliseconds * 20; i++)
        KeStallExecutionProcessor(50);
}

/* ------------------------------- Miniport ------------------------------- */

/* NDIS never calls two handlers of a serialized miniport at once */
static
VOID
EnterMiniport(VOID)
{
    if (InterlockedIncrement(&InMiniport) != 1)
        InterlockedIncrement(&Results.Overlaps);
}

static
VOID
LeaveMiniport(VOID)
{
    InterlockedDecrement(&InMiniport);
}

static
VOID
FreeEntry(
    _In_ PLOOP_ENTRY Entry)
{
    ExInterlockedInsertTailList(&FreeList, &Entry->ListEntry, &QueueLock);
}

static
VOID
EndHeldSend(
    _In_ NDIS_STATUS Status)
{
    PNDIS_PACKET Packet = HeldPacket;

    HeldPacket = NULL;
    HoldSends = 0;
    if (Packet != NULL)
        NdisMSendComplete(MiniportHandle, Packet, Status);
}

static
ULONG
CopyFromPacket(
    _In_ PNDIS_PACKET Packet,
    _Out_ PUCHAR Data,
    _In_ ULONG Size)
{
    PNDIS_BUFFER Buffer;
    UINT Length, Total;
    ULONG Copied = 0;
    PVOID Va;

    NdisQueryPacket(Packet, NULL, NULL, &Buffer, &Total);
    while (Buffer != NULL && Copied < Size)
    {
        NdisQueryBufferSafe(Buffer, &Va, &Length, NormalPagePriority);
        if (Va == NULL)
            break;
        Length = min(Length, Size - Copied);
        RtlCopyMemory(Data + Copied, Va, Length);
        Copied += Length;
        NdisGetNextBuffer(Buffer, &Buffer);
    }
    return Copied;
}

/* A part of an UDP datagram that tcpip sends */
static
BOOLEAN
IsFragment(
    _In_ PNDIS_PACKET Packet)
{
    UCHAR Header[34];   /* Ethernet and IPv4 */

    return CopyFromPacket(Packet, Header, sizeof(Header)) == sizeof(Header) &&
           Header[12] == 0x08 && Header[13] == 0x00 &&
           Header[23] == 17 &&
           ((Header[20] & 0x3F) != 0 || Header[21] != 0);
}

/* The "hardware" received what was sent */
static
VOID
NTAPI
LoopRxTimer(
    _In_ PVOID SystemSpecific1,
    _In_ PVOID FunctionContext,
    _In_ PVOID SystemSpecific2,
    _In_ PVOID SystemSpecific3)
{
    PLIST_ENTRY ListEntry;
    PLOOP_ENTRY Entry;
    PNDIS_BUFFER Buffer;
    BOOLEAN Fragment;

    EnterMiniport();
    if (InterlockedExchange(&CompleteHeld, 0))
        EndHeldSend(NDIS_STATUS_SUCCESS);
    /* NDIS tries to send what we refused */
    if (InterlockedExchange(&ResourcesWanted, 0))
        NdisMSendResourcesAvailable(MiniportHandle);
    while ((ListEntry = ExInterlockedRemoveHeadList(&RxList, &QueueLock)) != NULL)
    {
        Entry = CONTAINING_RECORD(ListEntry, LOOP_ENTRY, ListEntry);

        if (IndicateMode == NDIS5LOOP_INDICATE_LOOKAHEAD)
        {
            NdisMEthIndicateReceive(MiniportHandle, Entry, (PCHAR)Entry->Frame, FRAME_HEADER,
                                    Entry->Frame + FRAME_HEADER,
                                    min(Entry->Length - FRAME_HEADER, FRAME_LOOKAHEAD),
                                    Entry->Length - FRAME_HEADER);
            NdisMEthIndicateReceiveComplete(MiniportHandle);
            FreeEntry(Entry);
            continue;
        }

        NdisQueryPacket(Entry->Packet, NULL, NULL, &Buffer, NULL);
        NdisAdjustBufferLength(Buffer, Entry->Length);
        NdisRecalculatePacketCounts(Entry->Packet);
        NDIS_SET_PACKET_HEADER_SIZE(Entry->Packet, FRAME_HEADER);
        if (IndicateMode == NDIS5LOOP_INDICATE_RESOURCES)
        {
            NDIS_SET_PACKET_STATUS(Entry->Packet, NDIS_STATUS_RESOURCES);
            NdisMIndicateReceivePacket(MiniportHandle, &Entry->Packet, 1);
            FreeEntry(Entry);
        }
        else
        {
            NDIS_SET_PACKET_STATUS(Entry->Packet, NDIS_STATUS_SUCCESS);
            Fragment = IsFragment(Entry->Packet);
            NdisMIndicateReceivePacket(MiniportHandle, &Entry->Packet, 1);
            if (Fragment)
                InterlockedIncrement(&Results.FragmentsIndicated);
            if (NDIS_GET_PACKET_STATUS(Entry->Packet) != NDIS_STATUS_PENDING)
                FreeEntry(Entry);
        }
    }
    LeaveMiniport();
}

static
VOID
NTAPI
LoopPeriodicTimer(
    _In_ PVOID SystemSpecific1,
    _In_ PVOID FunctionContext,
    _In_ PVOID SystemSpecific2,
    _In_ PVOID SystemSpecific3)
{
    EnterMiniport();
    InterlockedIncrement(&Results.TimerRuns);
    LeaveMiniport();
}

static
VOID
NTAPI
LoopTestTimer(
    _In_ PVOID SystemSpecific1,
    _In_ PVOID FunctionContext,
    _In_ PVOID SystemSpecific2,
    _In_ PVOID SystemSpecific3)
{
    EnterMiniport();
    InterlockedIncrement(&TestTimerRuns);
    LeaveMiniport();
}

static
VOID
NTAPI
LoopQueryTimer(
    _In_ PVOID SystemSpecific1,
    _In_ PVOID FunctionContext,
    _In_ PVOID SystemSpecific2,
    _In_ PVOID SystemSpecific3)
{
    EnterMiniport();
    NdisMQueryInformationComplete(MiniportHandle, NDIS_STATUS_SUCCESS);
    LeaveMiniport();
}

static
VOID
NTAPI
LoopReturnPacket(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_PACKET Packet)
{
    EnterMiniport();
    FreeEntry(*(PLOOP_ENTRY *)Packet->MiniportReserved);
    LeaveMiniport();
}

static
NDIS_STATUS
NTAPI
LoopSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_PACKET Packet,
    _In_ UINT Flags)
{
    PLIST_ENTRY ListEntry;
    PLOOP_ENTRY Entry;
    PTEST_FRAME Frame;
    BOOLEAN Cancelled;
    LONG Runs;

    EnterMiniport();
    if (HoldSends)
    {
        BOOLEAN Held = (HeldPacket == NULL);

        if (Held)
        {
            HeldPacket = Packet;
        }
        else if (StallRefusal)
        {
            ULONG i;

            InterlockedExchange(&InRefusal, 1);
            for (i = 0; StallRefusal && i < 2000 * 20; i++)
                KeStallExecutionProcessor(50);
            if (StallRefusal)
                InterlockedIncrement(&Results.TimedOut);
        }
        LeaveMiniport();
        return Held ? NDIS_STATUS_PENDING : NDIS_STATUS_RESOURCES;
    }
    if (IsFragment(Packet))
    {
        Fragments++;
        if (InterlockedExchange(&HoldFragment, 0))
        {
            ULONG i;

            InterlockedExchange(&Results.FragmentHeld, 1);
            for (i = 0; StallFragment && i < 5000 * 20; i++)
                KeStallExecutionProcessor(50);
            if (StallFragment)
                InterlockedIncrement(&Results.TimedOut);
        }
        if (InterlockedExchange(&LoseFragment, 0))
        {
            InterlockedExchange(&Results.FragmentLost, 1);
            LeaveMiniport();
            return NDIS_STATUS_SUCCESS;
        }
    }
    ListEntry = ExInterlockedRemoveHeadList(&FreeList, &QueueLock);
    if (ListEntry == NULL)
    {
        /* Dropped on the wire */
        LeaveMiniport();
        return NDIS_STATUS_SUCCESS;
    }
    Entry = CONTAINING_RECORD(ListEntry, LOOP_ENTRY, ListEntry);
    Entry->Length = CopyFromPacket(Packet, Entry->Frame, FRAME_MAX);
    Frame = (PTEST_FRAME)Entry->Frame;

    if (Entry->Length >= sizeof(TEST_FRAME) && Frame->Type == FRAME_TYPE && Frame->Magic == FRAME_MAGIC)
    {
        if (Frame->Flags & FLAG_STALL)
        {
            InterlockedIncrement(&Results.Stalls);
            Stall(35);
        }
        if (Frame->Flags & FLAG_TIMER)
        {
            /* Expires while we are busy: it must wait, and can be cancelled */
            Runs = TestTimerRuns;
            NdisMSetTimer(&TestTimer, 1);
            Stall(35);
            InterlockedExchangeAdd(&Results.RunsWhileBusy, TestTimerRuns - Runs);
            NdisMCancelTimer(&TestTimer, &Cancelled);
            if (!Cancelled)
                InterlockedIncrement(&Results.NotCancelled);
        }
    }

    ExInterlockedInsertTailList(&RxList, &Entry->ListEntry, &QueueLock);
    NdisMSetTimer(&RxTimer, 1);
    LeaveMiniport();
    return NDIS_STATUS_SUCCESS;
}

static
NDIS_STATUS
NTAPI
LoopTransferData(
    _Out_ PNDIS_PACKET Packet,
    _Out_ PUINT BytesTransferred,
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_HANDLE MiniportReceiveContext,
    _In_ UINT ByteOffset,
    _In_ UINT BytesToTransfer)
{
    PLOOP_ENTRY Entry = MiniportReceiveContext;
    PNDIS_BUFFER Buffer;
    UINT Length;
    PVOID Va;

    /* Called from our indication, unlike the other handlers */
    *BytesTransferred = 0;
    NdisQueryPacket(Packet, NULL, NULL, &Buffer, NULL);
    NdisQueryBufferSafe(Buffer, &Va, &Length, NormalPagePriority);
    if (Va == NULL || Length < BytesToTransfer ||
        ByteOffset + BytesToTransfer > Entry->Length - FRAME_HEADER)
    {
        return NDIS_STATUS_FAILURE;
    }
    RtlCopyMemory(Va, Entry->Frame + FRAME_HEADER + ByteOffset, BytesToTransfer);
    *BytesTransferred = BytesToTransfer;
    return NDIS_STATUS_SUCCESS;
}

static
NDIS_STATUS
NTAPI
LoopQueryInformation(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_OID Oid,
    _Out_ PVOID InformationBuffer,
    _In_ ULONG InformationBufferLength,
    _Out_ PULONG BytesWritten,
    _Out_ PULONG BytesNeeded)
{
    static const NDIS_OID SupportedOids[] =
    {
        OID_GEN_SUPPORTED_LIST, OID_GEN_HARDWARE_STATUS, OID_GEN_MEDIA_SUPPORTED,
        OID_GEN_MEDIA_IN_USE, OID_GEN_MAXIMUM_LOOKAHEAD, OID_GEN_MAXIMUM_FRAME_SIZE,
        OID_GEN_LINK_SPEED, OID_GEN_CURRENT_PACKET_FILTER, OID_GEN_CURRENT_LOOKAHEAD,
        OID_GEN_MAXIMUM_TOTAL_SIZE, OID_GEN_MAC_OPTIONS, OID_GEN_MEDIA_CONNECT_STATUS,
        OID_GEN_MAXIMUM_SEND_PACKETS, OID_802_3_PERMANENT_ADDRESS,
        OID_802_3_CURRENT_ADDRESS, OID_802_3_MAXIMUM_LIST_SIZE,
        OID_GEN_XMIT_ERROR, OID_GEN_RCV_ERROR
    };
    const VOID *Data;
    ULONG Length = sizeof(ULONG);
    ULONG Value = 0;
    BOOLEAN Pend = FALSE;
    NDIS_STATUS Status = NDIS_STATUS_SUCCESS;

    EnterMiniport();
    Data = &Value;
    if (Oid == FailOid)
    {
        *BytesWritten = 0;
        *BytesNeeded = 0;
        LeaveMiniport();
        return NDIS_STATUS_FAILURE;
    }
    switch (Oid)
    {
        case OID_GEN_SUPPORTED_LIST:
            Data = SupportedOids;
            Length = sizeof(SupportedOids);
            break;
        case OID_GEN_HARDWARE_STATUS:
            Value = NdisHardwareStatusReady;
            break;
        case OID_GEN_MEDIA_SUPPORTED:
        case OID_GEN_MEDIA_IN_USE:
            Value = NdisMedium802_3;
            break;
        case OID_GEN_MAXIMUM_LOOKAHEAD:
        case OID_GEN_CURRENT_LOOKAHEAD:
            Value = FRAME_LOOKAHEAD;
            break;
        case OID_GEN_MAXIMUM_FRAME_SIZE:
            Value = FRAME_MAX - FRAME_HEADER;
            break;
        case OID_GEN_MAXIMUM_TOTAL_SIZE:
            Value = FRAME_MAX;
            break;
        case OID_GEN_LINK_SPEED:
            Value = 1000000;
            break;
        case OID_GEN_CURRENT_PACKET_FILTER:
            Value = PacketFilter;
            break;
        case OID_GEN_MAC_OPTIONS:
            /* Frames to ourselves are up to NDIS */
            Value = NDIS_MAC_OPTION_NO_LOOPBACK | NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA;
            break;
        case OID_GEN_MEDIA_CONNECT_STATUS:
            Value = NdisMediaStateConnected;
            break;
        case OID_GEN_MAXIMUM_SEND_PACKETS:
        case OID_802_3_MAXIMUM_LIST_SIZE:
            Value = 1;
            break;
        case OID_GEN_XMIT_ERROR:
        case OID_GEN_RCV_ERROR:
            Pend = SlowQueries;
            break;
        case OID_802_3_PERMANENT_ADDRESS:
        case OID_802_3_CURRENT_ADDRESS:
            Data = AdapterAddress;
            Length = sizeof(AdapterAddress);
            break;
        default:
            Status = NDIS_STATUS_NOT_SUPPORTED;
            break;
    }

    *BytesWritten = 0;
    *BytesNeeded = 0;
    if (Status == NDIS_STATUS_SUCCESS)
    {
        if (InformationBufferLength < Length)
        {
            *BytesNeeded = Length;
            Status = NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        else
        {
            RtlCopyMemory(InformationBuffer, Data, Length);
            *BytesWritten = Length;
            if (Pend)
            {
                Status = NDIS_STATUS_PENDING;
                NdisMSetTimer(&QueryTimer, NDIS5LOOP_QUERY_TIME);
            }
        }
    }
    LeaveMiniport();
    return Status;
}

static
NDIS_STATUS
NTAPI
LoopSetInformation(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_OID Oid,
    _In_ PVOID InformationBuffer,
    _In_ ULONG InformationBufferLength,
    _Out_ PULONG BytesRead,
    _Out_ PULONG BytesNeeded)
{
    NDIS_STATUS Status = NDIS_STATUS_SUCCESS;

    EnterMiniport();
    *BytesRead = InformationBufferLength;
    *BytesNeeded = 0;
    switch (Oid)
    {
        case OID_GEN_CURRENT_PACKET_FILTER:
            RtlCopyMemory(&PacketFilter, InformationBuffer, min(InformationBufferLength, sizeof(ULONG)));
            break;
        case OID_GEN_CURRENT_LOOKAHEAD:
        case OID_802_3_MULTICAST_LIST:
            break;
        default:
            *BytesRead = 0;
            Status = NDIS_STATUS_NOT_SUPPORTED;
            break;
    }
    LeaveMiniport();
    return Status;
}

static
NDIS_STATUS
NTAPI
LoopReset(
    _Out_ PBOOLEAN AddressingReset,
    _In_ NDIS_HANDLE MiniportAdapterContext)
{
    EnterMiniport();
    InterlockedIncrement(&Results.Resets);
    EndHeldSend(NDIS_STATUS_REQUEST_ABORTED);
    LeaveMiniport();
    *AddressingReset = FALSE;
    return NDIS_STATUS_SUCCESS;
}

static
VOID
LoopFreeResources(VOID)
{
    PNDIS_BUFFER Buffer;
    ULONG i;

    for (i = 0; Entries != NULL && i < QUEUE_FRAMES; i++)
    {
        if (Entries[i].Packet == NULL)
            continue;
        NdisUnchainBufferAtFront(Entries[i].Packet, &Buffer);
        if (Buffer != NULL)
            NdisFreeBuffer(Buffer);
        NdisFreePacket(Entries[i].Packet);
    }
    if (RxBufferPool != NULL)
        NdisFreeBufferPool(RxBufferPool);
    if (RxPacketPool != NULL)
        NdisFreePacketPool(RxPacketPool);
    if (Entries != NULL)
        ExFreePoolWithTag(Entries, TAG_LOOP);
    RxBufferPool = RxPacketPool = NULL;
    Entries = NULL;
}

static
VOID
NTAPI
LoopHalt(
    _In_ NDIS_HANDLE MiniportAdapterContext)
{
    BOOLEAN Cancelled;
    ULONG Missing = QUEUE_FRAMES;

    NdisMDeregisterDevice(DeviceHandle);
    NdisMCancelTimer(&PeriodicTimer, &Cancelled);
    NdisMCancelTimer(&TestTimer, &Cancelled);
    NdisMCancelTimer(&RxTimer, &Cancelled);
    NdisMCancelTimer(&QueryTimer, &Cancelled);
    /* A timer function that runs already */
    Sleep(50);
    while (ExInterlockedRemoveHeadList(&FreeList, &QueueLock) != NULL ||
           ExInterlockedRemoveHeadList(&RxList, &QueueLock) != NULL)
    {
        Missing--;
    }
    LoopFreeResources();
    Halts++;
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"KmtNdis5Loop", NDIS5LOOP_HALTS,
                          REG_DWORD, &Halts, sizeof(Halts));
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"KmtNdis5Loop", NDIS5LOOP_FRAGMENTS,
                          REG_DWORD, &Fragments, sizeof(Fragments));
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"KmtNdis5Loop", NDIS5LOOP_MISSING,
                          REG_DWORD, &Missing, sizeof(Missing));
}

static NTSTATUS NTAPI ControlOpenClose(PDEVICE_OBJECT DeviceObject, PIRP Irp);
static NTSTATUS NTAPI ControlDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp);

static
NDIS_STATUS
NTAPI
LoopInitialize(
    _Out_ PNDIS_STATUS OpenErrorStatus,
    _Out_ PUINT SelectedMediumIndex,
    _In_ PNDIS_MEDIUM MediumArray,
    _In_ UINT MediumArraySize,
    _In_ NDIS_HANDLE MiniportAdapterHandle,
    _In_ NDIS_HANDLE WrapperConfigurationContext)
{
    PDRIVER_DISPATCH Dispatch[IRP_MJ_MAXIMUM_FUNCTION + 1] = { NULL };
    PDEVICE_OBJECT ControlDevice;
    PNDIS_BUFFER Buffer;
    NDIS_STATUS Status;
    ULONG i;

    for (i = 0; i < MediumArraySize && MediumArray[i] != NdisMedium802_3; i++)
        ;
    if (i == MediumArraySize)
        return NDIS_STATUS_UNSUPPORTED_MEDIA;
    *SelectedMediumIndex = i;

    MiniportHandle = MiniportAdapterHandle;
    NdisMSetAttributesEx(MiniportAdapterHandle, &Results, 0, 0, NdisInterfaceInternal);

    KeInitializeSpinLock(&QueueLock);
    InitializeListHead(&FreeList);
    InitializeListHead(&RxList);

    Entries = ExAllocatePoolWithTag(NonPagedPool, QUEUE_FRAMES * sizeof(*Entries), TAG_LOOP);
    if (Entries == NULL)
        return NDIS_STATUS_RESOURCES;
    RtlZeroMemory(Entries, QUEUE_FRAMES * sizeof(*Entries));

    NdisAllocatePacketPool(&Status, &RxPacketPool, QUEUE_FRAMES, PROTOCOL_RESERVED_SIZE_IN_PACKET);
    if (Status == NDIS_STATUS_SUCCESS)
        NdisAllocateBufferPool(&Status, &RxBufferPool, QUEUE_FRAMES);
    for (i = 0; Status == NDIS_STATUS_SUCCESS && i < QUEUE_FRAMES; i++)
    {
        NdisAllocatePacket(&Status, &Entries[i].Packet, RxPacketPool);
        if (Status != NDIS_STATUS_SUCCESS)
        {
            Entries[i].Packet = NULL;
            break;
        }
        NdisAllocateBuffer(&Status, &Buffer, RxBufferPool, Entries[i].Frame, FRAME_MAX);
        if (Status != NDIS_STATUS_SUCCESS)
            break;
        NdisChainBufferAtFront(Entries[i].Packet, Buffer);
        *(PLOOP_ENTRY *)Entries[i].Packet->MiniportReserved = &Entries[i];
        InsertTailList(&FreeList, &Entries[i].ListEntry);
    }

    if (Status == NDIS_STATUS_SUCCESS)
    {
        Dispatch[IRP_MJ_CREATE] = ControlOpenClose;
        Dispatch[IRP_MJ_CLEANUP] = ControlOpenClose;
        Dispatch[IRP_MJ_CLOSE] = ControlOpenClose;
        Dispatch[IRP_MJ_DEVICE_CONTROL] = ControlDeviceControl;
        Status = NdisMRegisterDevice(WrapperHandle, &DeviceName, &SymbolicName, Dispatch,
                                     &ControlDevice, &DeviceHandle);
        if (Status == NDIS_STATUS_SUCCESS)
            ControlDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    if (Status != NDIS_STATUS_SUCCESS)
    {
        LoopFreeResources();
        return Status;
    }

    NdisMInitializeTimer(&RxTimer, MiniportAdapterHandle, LoopRxTimer, NULL);
    NdisMInitializeTimer(&PeriodicTimer, MiniportAdapterHandle, LoopPeriodicTimer, NULL);
    NdisMInitializeTimer(&TestTimer, MiniportAdapterHandle, LoopTestTimer, NULL);
    NdisMInitializeTimer(&QueryTimer, MiniportAdapterHandle, LoopQueryTimer, NULL);
    return NDIS_STATUS_SUCCESS;
}

/* ------------------------------- Protocol ------------------------------- */

static
VOID
FreeSendPacket(
    _In_ PNDIS_PACKET Packet)
{
    PNDIS_BUFFER Buffer;
    UINT Length;
    PVOID Va;

    NdisUnchainBufferAtFront(Packet, &Buffer);
    NdisQueryBufferSafe(Buffer, &Va, &Length, NormalPagePriority);
    NdisFreeBuffer(Buffer);
    /* There can be more, see SplitPacket */
    for (;;)
    {
        NdisUnchainBufferAtFront(Packet, &Buffer);
        if (Buffer == NULL)
            break;
        NdisFreeBuffer(Buffer);
    }
    NdisFreePacket(Packet);
    ExFreePoolWithTag(Va, TAG_LOOP);
}

/* A packet for Length bytes at Data, which it owns if this succeeds */
static
PNDIS_PACKET
MakePacket(
    _In_ PVOID Data,
    _In_ ULONG Length)
{
    PNDIS_PACKET Packet;
    PNDIS_BUFFER Buffer;
    NDIS_STATUS Status;

    NdisAllocatePacket(&Status, &Packet, TxPacketPool);
    if (Status != NDIS_STATUS_SUCCESS)
        return NULL;
    NdisAllocateBuffer(&Status, &Buffer, TxBufferPool, Data, Length);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        NdisFreePacket(Packet);
        return NULL;
    }
    NdisChainBufferAtFront(Packet, Buffer);
    return Packet;
}

/* Describes the Length bytes at Data with buffers of First, 1 and the other bytes */
static
VOID
SplitPacket(
    _In_ PNDIS_PACKET Packet,
    _In_ PUCHAR Data,
    _In_ ULONG Length,
    _In_ ULONG First)
{
    PNDIS_BUFFER Old, Parts[3];
    NDIS_STATUS Status;

    NdisAllocateBuffer(&Status, &Parts[0], TxBufferPool, Data, First);
    if (Status != NDIS_STATUS_SUCCESS)
        return;
    NdisAllocateBuffer(&Status, &Parts[1], TxBufferPool, Data + First, 1);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        NdisFreeBuffer(Parts[0]);
        return;
    }
    NdisAllocateBuffer(&Status, &Parts[2], TxBufferPool, Data + First + 1, Length - First - 1);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        NdisFreeBuffer(Parts[1]);
        NdisFreeBuffer(Parts[0]);
        return;
    }
    NdisUnchainBufferAtFront(Packet, &Old);
    NdisFreeBuffer(Old);
    NdisChainBufferAtBack(Packet, Parts[0]);
    NdisChainBufferAtBack(Packet, Parts[1]);
    NdisChainBufferAtBack(Packet, Parts[2]);
}

static
BOOLEAN
SendFrame(
    _In_ ULONG Sequence,
    _In_ USHORT Hops,
    _In_ ULONG Flags)
{
    USHORT Length = (USHORT)(sizeof(TEST_FRAME) + 100 + Sequence * 37 % 1200);
    PNDIS_PACKET Packet;
    NDIS_STATUS Status;
    PTEST_FRAME Frame;
    ULONG i;

    Frame = ExAllocatePoolWithTag(NonPagedPool, Length, TAG_LOOP);
    if (Frame == NULL)
        return FALSE;

    /* Every other bounce goes to ourselves: NDIS loops it back, from
     * inside NdisSend */
    RtlCopyMemory(Frame->Destination, (Hops & 1) ? AdapterAddress : BroadcastAddress, 6);
    RtlCopyMemory(Frame->Source, AdapterAddress, 6);
    Frame->Type = FRAME_TYPE;
    Frame->Magic = FRAME_MAGIC;
    Frame->Sequence = Sequence;
    Frame->Length = Length;
    Frame->Hops = Hops;
    Frame->Flags = Flags;
    for (i = FIELD_OFFSET(TEST_FRAME, Data); i < Length; i++)
        ((PUCHAR)Frame)[i] = (UCHAR)(Sequence + i);

    Packet = MakePacket(Frame, Length);
    if (Packet == NULL)
    {
        ExFreePoolWithTag(Frame, TAG_LOOP);
        return FALSE;
    }

    SplitPacket(Packet, (PUCHAR)Frame, Length, 40);

    InterlockedIncrement(&SendsOutstanding);
    NdisSend(&Status, Primary->Handle, Packet);
    if (Status != NDIS_STATUS_PENDING)
    {
        FreeSendPacket(Packet);
        InterlockedDecrement(&SendsOutstanding);
    }
    return Status == NDIS_STATUS_SUCCESS || Status == NDIS_STATUS_PENDING;
}

static
VOID
NTAPI
ProtoSendComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_PACKET Packet,
    _In_ NDIS_STATUS Status)
{
    if (Status == NDIS_STATUS_CLOSING)
        InterlockedIncrement(&Results.ClosingSends);
    FreeSendPacket(Packet);
    InterlockedDecrement(&SendsOutstanding);
}

static
VOID
RequestDone(
    _In_ NDIS_STATUS Status)
{
    if (Status == NDIS_STATUS_SUCCESS && InlineRequestData == 1000000)
        InterlockedIncrement(&Results.InlineRequests);
    else
        InterlockedIncrement(&Results.RequestFailures);
    InterlockedExchange(&RequestBusy, 0);
}

static
VOID
NTAPI
ProtoRequestComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_REQUEST NdisRequest,
    _In_ NDIS_STATUS Status)
{
    RequestDone(Status);
}

static
VOID
SendRequest(VOID)
{
    NDIS_STATUS Status;

    if (InterlockedExchange(&RequestBusy, 1))
        return;
    InlineRequestData = 0;
    RtlZeroMemory(&InlineRequest, sizeof(InlineRequest));
    InlineRequest.RequestType = NdisRequestQueryInformation;
    InlineRequest.DATA.QUERY_INFORMATION.Oid = OID_GEN_LINK_SPEED;
    InlineRequest.DATA.QUERY_INFORMATION.InformationBuffer = &InlineRequestData;
    InlineRequest.DATA.QUERY_INFORMATION.InformationBufferLength = sizeof(InlineRequestData);
    NdisRequest(&Status, Primary->Handle, &InlineRequest);
    if (Status != NDIS_STATUS_PENDING)
        RequestDone(Status);
}

/* Checks a call for a binding; FALSE if NDIS must not have made it */
static
BOOLEAN
CheckBinding(
    _In_ PTEST_BINDING Binding)
{
    if (KeGetCurrentIrql() != DISPATCH_LEVEL)
        InterlockedIncrement(&Results.WrongIrql);
    if (Binding->Magic == BINDING_MAGIC && !Binding->Closed)
        return TRUE;
    InterlockedIncrement(&Results.StaleCalls);
    return FALSE;
}

/* Header: the frame up to its data */
static
VOID
ReceiveFrame(
    _In_ PTEST_BINDING Binding,
    _In_ PTEST_FRAME Header)
{
    NDIS_STATUS Status;

    if (Binding->CloseOnReceive)
    {
        Binding->CloseOnReceive = FALSE;
        NdisCloseAdapter(&Status, Binding->Handle);
        Results.CloseStatus = Status;
        /* The binding is ours until ProtocolCloseAdapterComplete */
        Stall(5);
        if (Binding->Magic != BINDING_MAGIC || Binding->Closed)
            InterlockedIncrement(&Results.StaleCalls);
        return;
    }
    if (!Binding->Primary)
    {
        /* Give NdisCloseAdapter a chance to find us here */
        KeStallExecutionProcessor(500);
        CheckBinding(Binding);
        return;
    }

    InterlockedIncrement(&Results.Received);
    /* The timer test is not about calling NDIS from here */
    if (Header->Flags & (FLAG_STALL | FLAG_TIMER))
        return;
    if ((Header->Flags & FLAG_FOREVER) ? !StopTraffic : Header->Hops != 0)
    {
        if (SendFrame(Header->Sequence + 1, Header->Hops - 1, Header->Flags))
            InterlockedIncrement(&Results.InlineSends);
    }
    SendRequest();
}

static
BOOLEAN
FrameIntact(
    _In_ PUCHAR Data,
    _In_ ULONG Length)
{
    PTEST_FRAME Frame = (PTEST_FRAME)Data;
    ULONG i;

    if (Length != Frame->Length)
        return FALSE;
    for (i = FIELD_OFFSET(TEST_FRAME, Data); i < Length; i++)
    {
        if (Data[i] != (UCHAR)(Frame->Sequence + i))
            return FALSE;
    }
    return TRUE;
}

static
INT
NTAPI
ProtoReceivePacket(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_PACKET Packet)
{
    PTEST_BINDING Binding = ProtocolBindingContext;
    PTEST_FRAME Frame;
    ULONG Length;

    if (!CheckBinding(Binding))
        return 0;

    Frame = ExAllocatePoolWithTag(NonPagedPool, FRAME_MAX, TAG_LOOP);
    if (Frame == NULL)
        return 0;
    Length = CopyFromPacket(Packet, (PUCHAR)Frame, FRAME_MAX);
    if (Length >= sizeof(TEST_FRAME) && Frame->Type == FRAME_TYPE && Frame->Magic == FRAME_MAGIC)
    {
        ReceiveFrame(Binding, Frame);
        /* Still the frame that we were called for */
        CopyFromPacket(Packet, (PUCHAR)Frame, FRAME_MAX);
        if (!FrameIntact((PUCHAR)Frame, Length))
            InterlockedIncrement(&Results.Damaged);
    }
    ExFreePoolWithTag(Frame, TAG_LOOP);
    return 0;
}

/* Fetches a part of a frame that we have all PacketSize bytes of, at Expected */
static
VOID
CheckTransfer(
    _In_ PTEST_BINDING Binding,
    _In_ NDIS_HANDLE MacReceiveContext,
    _In_ PUCHAR Expected,
    _In_ UINT PacketSize)
{
    const UINT Offset = 11, Length = PacketSize - Offset;
    UINT BytesTransferred = 0;
    PNDIS_PACKET Packet;
    PNDIS_BUFFER Buffer;
    NDIS_STATUS Status;
    PUCHAR Data;

    Data = ExAllocatePoolWithTag(NonPagedPool, FRAME_MAX, TAG_LOOP);
    if (Data == NULL)
        return;
    RtlFillMemory(Data, FRAME_MAX, 0xCC);
    Packet = MakePacket(Data, Length);
    if (Packet != NULL)
    {
        /* The buffers end elsewhere than those of the sender */
        SplitPacket(Packet, Data, Length, 23);
        NdisTransferData(&Status, Binding->Handle, MacReceiveContext, Offset, Length,
                         Packet, &BytesTransferred);
        InterlockedIncrement(&Results.Transfers);
        if (Status != NDIS_STATUS_SUCCESS || BytesTransferred != Length)
            InterlockedIncrement(&Results.TransferFailures);
        else if (RtlCompareMemory(Data, Expected + Offset, Length) != Length || Data[Length] != 0xCC)
            InterlockedIncrement(&Results.WrongTransfers);

        for (;;)
        {
            NdisUnchainBufferAtFront(Packet, &Buffer);
            if (Buffer == NULL)
                break;
            NdisFreeBuffer(Buffer);
        }
        NdisFreePacket(Packet);
    }
    ExFreePoolWithTag(Data, TAG_LOOP);
}

static
NDIS_STATUS
NTAPI
ProtoReceive(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ NDIS_HANDLE MacReceiveContext,
    _In_ PVOID HeaderBuffer,
    _In_ UINT HeaderBufferSize,
    _In_ PVOID LookAheadBuffer,
    _In_ UINT LookaheadBufferSize,
    _In_ UINT PacketSize)
{
    PTEST_BINDING Binding = ProtocolBindingContext;
    UINT BytesTransferred = 0;
    PNDIS_PACKET Packet;
    PNDIS_BUFFER Buffer;
    NDIS_STATUS Status;
    BOOLEAN Closing;
    PUCHAR Data;

    if (!CheckBinding(Binding))
        return NDIS_STATUS_NOT_ACCEPTED;
    if (HeaderBufferSize != FRAME_HEADER || PacketSize > FRAME_MAX - FRAME_HEADER ||
        HeaderBufferSize + LookaheadBufferSize < sizeof(TEST_FRAME))
        return NDIS_STATUS_NOT_ACCEPTED;

    Data = ExAllocatePoolWithTag(NonPagedPool, FRAME_MAX, TAG_LOOP);
    if (Data == NULL)
        return NDIS_STATUS_NOT_ACCEPTED;
    RtlCopyMemory(Data, HeaderBuffer, HeaderBufferSize);
    RtlCopyMemory(Data + FRAME_HEADER, LookAheadBuffer, LookaheadBufferSize);
    if (((PTEST_FRAME)Data)->Type != FRAME_TYPE || ((PTEST_FRAME)Data)->Magic != FRAME_MAGIC)
    {
        ExFreePoolWithTag(Data, TAG_LOOP);
        return NDIS_STATUS_NOT_ACCEPTED;
    }

    /* Before we fetch the rest: what we send now, NDIS may indicate to us
     * before we return */
    Closing = Binding->CloseOnReceive;
    ReceiveFrame(Binding, (PTEST_FRAME)Data);

    if (LookaheadBufferSize < PacketSize && !Closing)
    {
        Packet = MakePacket(Data + FRAME_HEADER, PacketSize);
        if (Packet != NULL)
        {
            NdisTransferData(&Status, Binding->Handle, MacReceiveContext, 0, PacketSize,
                             Packet, &BytesTransferred);
            if (Status != NDIS_STATUS_SUCCESS || BytesTransferred != PacketSize)
                InterlockedIncrement(&Results.TransferFailures);
            NdisUnchainBufferAtFront(Packet, &Buffer);
            NdisFreeBuffer(Buffer);
            NdisFreePacket(Packet);
        }
    }
    else if (Binding->Primary && !Closing)
    {
        CheckTransfer(Binding, MacReceiveContext, Data + FRAME_HEADER, PacketSize);
    }
    if (!Closing && !FrameIntact(Data, PacketSize + FRAME_HEADER))
        InterlockedIncrement(&Results.Damaged);
    ExFreePoolWithTag(Data, TAG_LOOP);
    return NDIS_STATUS_SUCCESS;
}

static
VOID
NTAPI
ProtoReceiveComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext)
{
    PTEST_BINDING Binding = ProtocolBindingContext;

    if (!CheckBinding(Binding) || !Binding->Primary)
        return;
    if (InterlockedExchange(&CompleteSendWanted, 0))
    {
        if (SendFrame(5000, 0, 0))
            InterlockedIncrement(&Results.CompleteSends);
    }
}

static
VOID
NTAPI
ProtoOpenAdapterComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ NDIS_STATUS Status,
    _In_ NDIS_STATUS OpenErrorStatus)
{
}

static
VOID
NTAPI
ProtoCloseAdapterComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ NDIS_STATUS Status)
{
    PTEST_BINDING Binding = ProtocolBindingContext;

    if (Binding->Primary && SendsOutstanding != 0)
        InterlockedIncrement(&Results.EarlyClose);
    Results.CloseCompleteIrql = KeGetCurrentIrql();
    InterlockedIncrement(&Results.CloseCompletes);
    InterlockedExchange(&Binding->Closed, 1);
    KeSetEvent(&Binding->CloseEvent, IO_NO_INCREMENT, FALSE);
}

static
VOID
NTAPI
ProtoTransferDataComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_PACKET Packet,
    _In_ NDIS_STATUS Status,
    _In_ UINT BytesTransferred)
{
}

static
VOID
NTAPI
ProtoResetComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ NDIS_STATUS Status)
{
}

static
VOID
NTAPI
ProtoStatus(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ NDIS_STATUS GeneralStatus,
    _In_ PVOID StatusBuffer,
    _In_ UINT StatusBufferSize)
{
}

static
VOID
NTAPI
ProtoStatusComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext)
{
}

/* The tests open the adapter themselves */
static
VOID
NTAPI
ProtoBindAdapter(
    _Out_ PNDIS_STATUS Status,
    _In_ NDIS_HANDLE BindContext,
    _In_ PNDIS_STRING BindDeviceName,
    _In_ PVOID SystemSpecific1,
    _In_ PVOID SystemSpecific2)
{
    *Status = NDIS_STATUS_NOT_ACCEPTED;
}

static
VOID
NTAPI
ProtoUnbindAdapter(
    _Out_ PNDIS_STATUS Status,
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ NDIS_HANDLE UnbindContext)
{
    *Status = NDIS_STATUS_SUCCESS;
}

static
PTEST_BINDING
OpenBinding(
    _In_ BOOLEAN IsPrimary,
    _In_ BOOLEAN CloseOnReceive)
{
    NDIS_MEDIUM Medium = NdisMedium802_3;
    PTEST_BINDING Binding;
    NDIS_STATUS Status, OpenError;
    UINT Selected;

    Binding = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Binding), TAG_LOOP);
    if (Binding == NULL)
        return NULL;
    RtlZeroMemory(Binding, sizeof(*Binding));
    Binding->Magic = BINDING_MAGIC;
    KeInitializeEvent(&Binding->CloseEvent, NotificationEvent, FALSE);

    NdisOpenAdapter(&Status, &OpenError, &Binding->Handle, &Selected, &Medium, 1,
                    ProtocolHandle, Binding, &AdapterName, 0, NULL);
    Results.OpenStatus = Status;
    if (Status != NDIS_STATUS_SUCCESS)
    {
        ExFreePoolWithTag(Binding, TAG_LOOP);
        return NULL;
    }
    Results.Opens++;
    /* They use the handle */
    Binding->Primary = IsPrimary;
    Binding->CloseOnReceive = CloseOnReceive;
    return Binding;
}

static
BOOLEAN
WaitForClose(
    _In_ PTEST_BINDING Binding,
    _In_ ULONG Seconds)
{
    LARGE_INTEGER Timeout;

    Timeout.QuadPart = -10000000LL * Seconds;
    if (KeWaitForSingleObject(&Binding->CloseEvent, Executive, KernelMode, FALSE, &Timeout) == STATUS_SUCCESS)
        return TRUE;
    Results.TimedOut++;
    return FALSE;
}

static
VOID
CloseBinding(
    _In_ PTEST_BINDING Binding)
{
    NDIS_STATUS Status;

    NdisCloseAdapter(&Status, Binding->Handle);
    if (Status == NDIS_STATUS_PENDING)
    {
        Results.PendingCloses++;
        /* NDIS still owns it if this fails */
        if (!WaitForClose(Binding, 5))
            return;
    }
    Binding->Magic = 0;
    ExFreePoolWithTag(Binding, TAG_LOOP);
}

static
BOOLEAN
WaitForLong(
    _In_ volatile LONG *Value,
    _In_ LONG Wanted,
    _In_ ULONG Milliseconds)
{
    ULONG Waited;

    for (Waited = 0; Waited < Milliseconds; Waited += 10)
    {
        if (*Value == Wanted)
            return TRUE;
        Sleep(10);
    }
    Results.TimedOut++;
    return FALSE;
}

/* The same without a timer: the miniport may keep the processor busy that expires
 * them, until this returns */
static
BOOLEAN
SpinForLong(
    _In_ volatile LONG *Value,
    _In_ LONG Wanted,
    _In_ ULONG Milliseconds)
{
    ULONG i;

    for (i = 0; i < Milliseconds * 20; i++)
    {
        if (*Value == Wanted)
            return TRUE;
        KeStallExecutionProcessor(50);
    }
    Results.TimedOut++;
    return FALSE;
}

/* ---------------------------------- Tests --------------------------------- */

static
BOOLEAN
StartTest(
    _In_ ULONG Mode)
{
    NDIS_PROTOCOL_CHARACTERISTICS Characteristics;
    NDIS_STRING Name = RTL_CONSTANT_STRING(L"KmtNdis5Loop");
    NDIS_STATUS Status;

    RtlZeroMemory(&Results, sizeof(Results));
    Results.OpenStatus = NDIS_STATUS_FAILURE;
    Results.CloseStatus = NDIS_STATUS_FAILURE;
    IndicateMode = Mode;
    StopTraffic = 0;
    CompleteSendWanted = 0;

    NdisAllocatePacketPool(&Status, &TxPacketPool, 64, PROTOCOL_RESERVED_SIZE_IN_PACKET);
    if (Status != NDIS_STATUS_SUCCESS)
        return FALSE;
    NdisAllocateBufferPool(&Status, &TxBufferPool, 64);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        NdisFreePacketPool(TxPacketPool);
        return FALSE;
    }

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.MajorNdisVersion = 4;
    Characteristics.Name = Name;
    Characteristics.OpenAdapterCompleteHandler = ProtoOpenAdapterComplete;
    Characteristics.CloseAdapterCompleteHandler = ProtoCloseAdapterComplete;
    Characteristics.SendCompleteHandler = ProtoSendComplete;
    Characteristics.TransferDataCompleteHandler = ProtoTransferDataComplete;
    Characteristics.ResetCompleteHandler = ProtoResetComplete;
    Characteristics.RequestCompleteHandler = ProtoRequestComplete;
    Characteristics.ReceiveHandler = ProtoReceive;
    Characteristics.ReceiveCompleteHandler = ProtoReceiveComplete;
    Characteristics.StatusHandler = ProtoStatus;
    Characteristics.StatusCompleteHandler = ProtoStatusComplete;
    Characteristics.ReceivePacketHandler = ProtoReceivePacket;
    Characteristics.BindAdapterHandler = ProtoBindAdapter;
    Characteristics.UnbindAdapterHandler = ProtoUnbindAdapter;
    NdisRegisterProtocol(&Status, &ProtocolHandle, &Characteristics, sizeof(Characteristics));
    if (Status == NDIS_STATUS_SUCCESS)
    {
        Primary = OpenBinding(TRUE, FALSE);
        if (Primary != NULL)
            return TRUE;
        NdisDeregisterProtocol(&Status, ProtocolHandle);
    }
    NdisFreeBufferPool(TxBufferPool);
    NdisFreePacketPool(TxPacketPool);
    return FALSE;
}

static
VOID
FinishTest(VOID)
{
    NDIS_STATUS Status;

    /* Frames may be on their way still; the last one may send none */
    InterlockedExchange(&StopTraffic, 1);
    Sleep(100);
    if (!WaitForLong(&SendsOutstanding, 0, 3000) || !WaitForLong(&RequestBusy, 0, 3000))
        return;

    CloseBinding(Primary);
    Primary = NULL;
    NdisDeregisterProtocol(&Status, ProtocolHandle);
    NdisFreeBufferPool(TxBufferPool);
    NdisFreePacketPool(TxPacketPool);
}

/* Closes a binding whose sends are not complete */
static
VOID
TestCloseSending(
    _In_ ULONG Mode)
{
    NDIS_STATUS Status;
    ULONG i;

    if (!StartTest(NDIS5LOOP_INDICATE_PACKET))
        return;

    /* The miniport takes the first one and refuses the second one, and the
     * others wait behind that */
    HoldSends = 1;
    for (i = 0; i < NDIS5LOOP_SENDS; i++)
        SendFrame(i, 0, 0);

    if (Mode == NDIS5LOOP_HELD_REFUSE)
    {
        /* NDIS has the second one, and it is not in the queue at the close */
        InRefusal = 0;
        InterlockedExchange(&StallRefusal, 1);
        InterlockedExchange(&ResourcesWanted, 1);
        NdisMSetTimer(&RxTimer, 1);
        SpinForLong(&InRefusal, 1, 1000);
    }

    NdisCloseAdapter(&Status, Primary->Handle);
    Results.CloseStatus = Status;
    Results.SendsAtClose = SendsOutstanding;
    if (Mode == NDIS5LOOP_HELD_REFUSE)
    {
        /* Refused now, it is complete, whatever the miniport does with the
         * first one */
        InterlockedExchange(&StallRefusal, 0);
        WaitForLong(&SendsOutstanding, 1, 1000);
    }
    /* NDIS lost the binding of the sends */
    if (Status != NDIS_STATUS_PENDING)
        return;

    Sleep(100);
    if (Primary->Closed)
        InterlockedIncrement(&Results.EarlyClose);

    if (Mode != NDIS5LOOP_HELD_HANG)
    {
        CompleteHeld = 1;
        NdisMSetTimer(&RxTimer, 1);
    }
    if (!WaitForClose(Primary, 20))
        return;

    ExFreePoolWithTag(Primary, TAG_LOOP);
    Primary = NULL;
    NdisDeregisterProtocol(&Status, ProtocolHandle);
    NdisFreeBufferPool(TxBufferPool);
    NdisFreePacketPool(TxPacketPool);
}

static
VOID
TestTimers(VOID)
{
    ULONG Processor, i;
    BOOLEAN Cancelled;
    LONG Runs;

    if (!StartTest(NDIS5LOOP_INDICATE_PACKET))
        return;
    NdisMSetPeriodicTimer(&PeriodicTimer, 10);

    for (Processor = 0; Processor < (ULONG)KeNumberProcessors; Processor++)
    {
        /* The timers expire on whatever processor: be busy on each */
        KeSetSystemAffinityThread((KAFFINITY)1 << Processor);
        for (i = 0; i < 5; i++)
        {
            SendFrame(i, 0, FLAG_STALL);
            WaitForLong(&SendsOutstanding, 0, 1000);
        }

        for (i = 0; i < 5; i++)
        {
            SendFrame(i, 0, FLAG_TIMER);
            WaitForLong(&SendsOutstanding, 0, 1000);
            Runs = TestTimerRuns;
            Sleep(50);
            InterlockedExchangeAdd(&Results.RunsAfterCancel, TestTimerRuns - Runs);
        }

        /* Setting a timer again replaces the first setting */
        Runs = TestTimerRuns;
        NdisMSetTimer(&TestTimer, 60000);
        NdisMSetTimer(&TestTimer, 20);
        Sleep(100);
        NdisMCancelTimer(&TestTimer, &Cancelled);
        InterlockedExchangeAdd(&Results.RunsAfterReplace, TestTimerRuns - Runs);
    }
    KeRevertToUserAffinityThread();

    NdisMCancelTimer(&PeriodicTimer, &Cancelled);
    FinishTest();
}

static
VOID
TestReceive(
    _In_ ULONG Mode)
{
    LONG Wanted = NDIS5LOOP_HOPS + 1;

    if (!StartTest(Mode))
        return;

    if (Mode == NDIS5LOOP_INDICATE_LOOKAHEAD)
    {
        /* The miniport calls NdisMEthIndicateReceiveComplete */
        CompleteSendWanted = 1;
        Wanted++;
    }
    SendFrame(1, NDIS5LOOP_HOPS, 0);
    WaitForLong(&Results.Received, Wanted, 5000);
    FinishTest();
}

static
VOID
TestClose(
    _In_ ULONG Mode)
{
    PTEST_BINDING Binding;
    ULONG i;

    if (!StartTest(Mode))
        return;

    /* Closed from inside its receive handler */
    Binding = OpenBinding(FALSE, TRUE);
    if (Binding != NULL)
    {
        SendFrame(1, 0, 0);
        if (WaitForClose(Binding, 5))
        {
            /* NDIS does not know it any more */
            SendFrame(2, 0, 0);
            Sleep(50);
            ExFreePoolWithTag(Binding, TAG_LOOP);
        }
    }

    /* Closed at any time, with frames coming in on another processor */
    for (i = 0; i < 4; i++)
        SendFrame(i, 0, FLAG_FOREVER);
    for (i = 0; i < NDIS5LOOP_OPENS; i++)
    {
        Binding = OpenBinding(FALSE, FALSE);
        if (Binding == NULL)
            break;
        Sleep(i % 4);
        CloseBinding(Binding);
    }
    FinishTest();
}

static
NTSTATUS
NTAPI
ControlOpenClose(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
ControlDeviceControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    ULONG Code = IoStack->Parameters.DeviceIoControl.IoControlCode;
    ULONG InLength = IoStack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG OutLength = IoStack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Mode = 0;

    Irp->IoStatus.Information = 0;
    if (InLength >= sizeof(Mode))
        Mode = *(PULONG)Buffer;

    if (OutLength < sizeof(Results) ||
        Mode >= (Code == IOCTL_NDIS5LOOP_HOLD_FRAGMENT ? NDIS5LOOP_FRAGMENT_MODES : NDIS5LOOP_INDICATE_MODES))
        Status = STATUS_INVALID_PARAMETER;
    else if (Code == IOCTL_NDIS5LOOP_TIMERS)
        TestTimers();
    else if (Code == IOCTL_NDIS5LOOP_RECEIVE)
        TestReceive(Mode);
    else if (Code == IOCTL_NDIS5LOOP_CLOSE)
        TestClose(Mode);
    else if (Code == IOCTL_NDIS5LOOP_CLOSE_SENDING && Mode < NDIS5LOOP_HELD_MODES)
        TestCloseSending(Mode);
    else if (Code == IOCTL_NDIS5LOOP_SLOW_QUERIES)
    {
        RtlZeroMemory(&Results, sizeof(Results));
        SlowQueries = TRUE;
    }
    else if (Code == IOCTL_NDIS5LOOP_HOLD_FRAGMENT)
    {
        if (Mode == NDIS5LOOP_FRAGMENT_HOLD)
        {
            RtlZeroMemory(&Results, sizeof(Results));
            InterlockedExchange(&StallFragment, 1);
            InterlockedExchange(&HoldFragment, 1);
        }
        else if (Mode == NDIS5LOOP_FRAGMENT_RELEASE)
        {
            InterlockedExchange(&StallFragment, 0);
        }
        else if (Mode == NDIS5LOOP_FRAGMENT_LOSE)
        {
            RtlZeroMemory(&Results, sizeof(Results));
            InterlockedExchange(&LoseFragment, 1);
        }
    }
    else
        Status = STATUS_INVALID_DEVICE_REQUEST;

    if (Status == STATUS_SUCCESS)
    {
        RtlCopyMemory(Buffer, &Results, sizeof(Results));
        Irp->IoStatus.Information = sizeof(Results);
    }
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
VOID
NTAPI
LoopUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_CHARACTERISTICS Characteristics;
    RTL_QUERY_REGISTRY_TABLE QueryTable[2];
    NDIS_STATUS Status;

    RtlZeroMemory(QueryTable, sizeof(QueryTable));
    QueryTable[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    QueryTable[0].Name = NDIS5LOOP_FAIL_OID;
    QueryTable[0].EntryContext = &FailOid;
    RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"KmtNdis5Loop", QueryTable, NULL, NULL);

    NdisMInitializeWrapper(&WrapperHandle, DriverObject, RegistryPath, NULL);
    if (WrapperHandle == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.MajorNdisVersion = 5;
    Characteristics.MinorNdisVersion = 1;
    Characteristics.InitializeHandler = LoopInitialize;
    Characteristics.HaltHandler = LoopHalt;
    Characteristics.SendHandler = LoopSend;
    Characteristics.TransferDataHandler = LoopTransferData;
    Characteristics.QueryInformationHandler = LoopQueryInformation;
    Characteristics.SetInformationHandler = LoopSetInformation;
    Characteristics.ResetHandler = LoopReset;
    Characteristics.ReturnPacketHandler = LoopReturnPacket;
    Status = NdisMRegisterMiniport(WrapperHandle, &Characteristics, sizeof(Characteristics));
    if (Status != NDIS_STATUS_SUCCESS)
    {
        NdisTerminateWrapper(WrapperHandle, NULL);
        return Status;
    }
    NdisMRegisterUnloadHandler(WrapperHandle, LoopUnload);
    return STATUS_SUCCESS;
}
