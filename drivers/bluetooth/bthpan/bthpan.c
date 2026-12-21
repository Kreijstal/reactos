/* SPDX-License-Identifier: GPL-3.0-or-later
 * Bluetooth PAN user miniport. One NDIS instance per paired NAP service.
 * A passive-level worker owns the L2CAP channel and all its BRBs.
 */
#include <ntifs.h>
#include <ndis.h>
#include <bthdef.h>
#include <bthioctl.h>
#include <bthddi.h>
#include <bthvolume.h>
#include <libernt/drivers/bthlocal.h>
#include "bnep.h"

#define PAN_TAG 'naPB'
#define PAN_TX_COUNT 16
#define PAN_FILTERS (NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST | \
                     NDIS_PACKET_TYPE_MULTICAST | NDIS_PACKET_TYPE_ALL_MULTICAST)

typedef struct
{
    ULONG Length;
    UCHAR Data[BNEP_FRAME];
} PAN_PACKET;

typedef struct
{
    NDIS_HANDLE Miniport;
    PDEVICE_OBJECT Pdo;
    BTH_ADDR Address;
    UCHAR Local[6], Remote[6];
    PCALLBACK_OBJECT Control;
    PVOID Registration;
    HANDLE Thread;
    KEVENT Wake, Received;
    KSPIN_LOCK Lock;
    volatile LONG Stop, Requested, Linked;
    ULONG Filter, Lookahead;
    UCHAR Multicast[32][6];
    ULONG MulticastLength;
    volatile LONG TxOk, RxOk, TxErrors, RxErrors;
    ULONG Head, Count;
    PAN_PACKET Queue[PAN_TX_COUNT];
    L2CAP_CHANNEL_HANDLE Channel;
    BRB Read;
    UCHAR Rx[BNEP_MTU], Frame[BNEP_FRAME], Tx[BNEP_FRAME + 1];
} PAN;

static NTSTATUS
PanCall(PAN *Pan, ULONG Code, PVOID Argument)
{
    IO_STATUS_BLOCK Io;
    KEVENT Event;
    PIRP Irp;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(Code, Pan->Pdo, NULL, 0, NULL, 0, TRUE, &Event, &Io);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;
    IoGetNextIrpStackLocation(Irp)->Parameters.Others.Argument1 = Argument;
    Status = IoCallDriver(Pan->Pdo, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Io.Status;
    }
    return Status;
}

static NTSTATUS
PanSubmit(PAN *Pan, PBRB Request, USHORT Type)
{
    Request->BrbHeader.Type = Type;
    Request->BrbHeader.Length = sizeof(*Request);
    return PanCall(Pan, IOCTL_INTERNAL_BTH_SUBMIT_BRB, Request);
}

static BOOLEAN
PanWrite(PAN *Pan, const UCHAR *Data, ULONG Length)
{
    BRB Request = {0};
    struct _BRB_L2CA_ACL_TRANSFER *Transfer = &Request.BrbL2caAclTransfer;
    Transfer->BtAddress = Pan->Address;
    Transfer->ChannelHandle = Pan->Channel;
    Transfer->TransferFlags = ACL_TRANSFER_DIRECTION_OUT;
    Transfer->Buffer = (PUCHAR)Data;
    Transfer->BufferSize = Length;
    return NT_SUCCESS(PanSubmit(Pan, &Request, BRB_L2CA_ACL_TRANSFER));
}

static NTSTATUS NTAPI
PanReadComplete(PDEVICE_OBJECT Device, PIRP Irp, PVOID Context)
{
    PAN *Pan = Context;
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent(&Pan->Received, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static PIRP
PanRead(PAN *Pan)
{
    PIO_STACK_LOCATION Stack;
    struct _BRB_L2CA_ACL_TRANSFER *Transfer = &Pan->Read.BrbL2caAclTransfer;
    PIRP Irp = IoAllocateIrp(Pan->Pdo->StackSize, FALSE);
    if (!Irp)
        return NULL;
    RtlZeroMemory(&Pan->Read, sizeof(Pan->Read));
    Transfer->Hdr.Type = BRB_L2CA_ACL_TRANSFER;
    Transfer->Hdr.Length = sizeof(*Transfer);
    Transfer->ChannelHandle = Pan->Channel;
    Transfer->BtAddress = Pan->Address;
    Transfer->TransferFlags = ACL_TRANSFER_DIRECTION_IN | ACL_SHORT_TRANSFER_OK;
    Transfer->BufferSize = sizeof(Pan->Rx);
    Transfer->Buffer = Pan->Rx;
    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    Stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_BTH_SUBMIT_BRB;
    Stack->Parameters.Others.Argument1 = &Pan->Read;
    KeClearEvent(&Pan->Received);
    IoSetCompletionRoutine(Irp, PanReadComplete, Pan, TRUE, TRUE, TRUE);
    IoCallDriver(Pan->Pdo, Irp);
    return Irp;
}

static VOID
PanLink(PAN *Pan, BOOLEAN Connected)
{
    KIRQL Irql;
    KeAcquireSpinLock(&Pan->Lock, &Irql);
    if (Pan->Linked == Connected)
    {
        KeReleaseSpinLock(&Pan->Lock, Irql);
        return;
    }
    Pan->Linked = Connected;
    if (!Connected)
        Pan->Count = Pan->Head = 0;
    KeReleaseSpinLockFromDpcLevel(&Pan->Lock);
    if (!Pan->Stop)
    {
        NdisMIndicateStatus(Pan->Miniport, Connected ? NDIS_STATUS_MEDIA_CONNECT : NDIS_STATUS_MEDIA_DISCONNECT, NULL, 0);
        NdisMIndicateStatusComplete(Pan->Miniport);
    }
    KeLowerIrql(Irql);
}

static BOOLEAN
PanAccept(PAN *Pan, const UCHAR *Dst)
{
    static const UCHAR Broadcast[6] = {255,255,255,255,255,255};
    ULONG Offset;
    if (!(Dst[0] & 1))
        return (Pan->Filter & NDIS_PACKET_TYPE_DIRECTED) && !memcmp(Dst, Pan->Local, 6);
    if (!memcmp(Dst, Broadcast, 6))
        return !!(Pan->Filter & NDIS_PACKET_TYPE_BROADCAST);
    if (Pan->Filter & NDIS_PACKET_TYPE_ALL_MULTICAST)
        return TRUE;
    if (Pan->Filter & NDIS_PACKET_TYPE_MULTICAST)
        for (Offset = 0; Offset < Pan->MulticastLength; Offset += 6)
            if (!memcmp(Dst, (PUCHAR)Pan->Multicast + Offset, 6))
                return TRUE;
    return FALSE;
}

static BOOLEAN
PanReceive(PAN *Pan)
{
    struct _BRB_L2CA_ACL_TRANSFER *Transfer = &Pan->Read.BrbL2caAclTransfer;
    KIRQL Irql;
    ULONG Length;
    BOOLEAN Accept;
    if (Transfer->RemainingBufferSize)
        return FALSE;
    switch (BnepDecode(Pan->Rx, Transfer->BufferSize, Pan->Local, Pan->Remote, Pan->Frame, &Length))
    {
        case PanReady:
            PanLink(Pan, TRUE);
            break;
        case PanRefused:
            return FALSE;
        case PanReply:
            return PanWrite(Pan, Pan->Frame, Length);
        case PanEthernet:
            KeAcquireSpinLock(&Pan->Lock, &Irql);
            Accept = Pan->Linked && PanAccept(Pan, Pan->Frame);
            KeReleaseSpinLockFromDpcLevel(&Pan->Lock);
            if (Accept)
            {
                NdisMEthIndicateReceive(Pan->Miniport, Pan->Frame, (PCHAR)Pan->Frame, 14,
                                        Pan->Frame + 14, Length - 14, Length - 14);
                NdisMEthIndicateReceiveComplete(Pan->Miniport);
                InterlockedIncrement(&Pan->RxOk);
            }
            KeLowerIrql(Irql);
            break;
        default:
            InterlockedIncrement(&Pan->RxErrors);
            break;
    }
    return TRUE;
}

static BOOLEAN
PanDrain(PAN *Pan)
{
    KIRQL Irql;
    ULONG Length, Budget;
    for (Budget = 0; Budget < PAN_TX_COUNT && Pan->Requested && !Pan->Stop; Budget++)
    {
        PAN_PACKET *Packet;
        KeAcquireSpinLock(&Pan->Lock, &Irql);
        if (!Pan->Count)
        {
            KeReleaseSpinLock(&Pan->Lock, Irql);
            break;
        }
        Packet = &Pan->Queue[Pan->Head];
        Length = BnepEncode(Pan->Tx, Packet->Data, Packet->Length);
        Pan->Head = (Pan->Head + 1) % PAN_TX_COUNT;
        --Pan->Count;
        KeReleaseSpinLock(&Pan->Lock, Irql);
        if (!Length || !PanWrite(Pan, Pan->Tx, Length))
        {
            InterlockedIncrement(&Pan->TxErrors);
            return FALSE;
        }
        InterlockedIncrement(&Pan->TxOk);
    }
    return TRUE;
}

static VOID
PanSession(PAN *Pan)
{
    BRB Request = {0};
    struct _BRB_L2CA_OPEN_CHANNEL *Open = &Request.BrbL2caOpenChannel;
    PVOID Objects[2] = {&Pan->Received, &Pan->Wake};
    LARGE_INTEGER Limit;
    ULONGLONG Deadline;
    PIRP Read = NULL;

    Open->Psm = BNEP_PSM;
    Open->BtAddress = Pan->Address;
    Open->ChannelFlags = CF_ROLE_EITHER | CF_LINK_AUTHENTICATED | CF_LINK_ENCRYPTED;
    Open->IncomingQueueDepth = 32;
    if (!NT_SUCCESS(PanSubmit(Pan, &Request, BRB_L2CA_OPEN_CHANNEL)))
        return;
    Pan->Channel = Open->ChannelHandle;
    if (Open->OutResults.Params.Mtu < BNEP_MTU || Pan->Stop || !Pan->Requested ||
        !PanWrite(Pan, BnepSetup, sizeof(BnepSetup)))
        goto close;

    Deadline = KeQueryInterruptTime() + 150000000ULL;
    while (!Pan->Stop && Pan->Requested)
    {
        NTSTATUS Status;
        if (!Read && !(Read = PanRead(Pan)))
            break;
        if (Pan->Linked && !PanDrain(Pan))
            break;
        Limit.QuadPart = (LONGLONG)KeQueryInterruptTime() - (LONGLONG)Deadline;
        if (!Pan->Linked && Limit.QuadPart >= 0)
            break;
        Status = KeWaitForMultipleObjects(2, Objects, WaitAny, Executive, KernelMode, FALSE,
                                          Pan->Linked ? NULL : &Limit, NULL);
        if (Status == STATUS_WAIT_1)
            continue;
        if (Status != STATUS_WAIT_0)
            break;
        Status = Read->IoStatus.Status;
        IoFreeIrp(Read);
        Read = NULL;
        if (!NT_SUCCESS(Status) || Pan->Stop || !Pan->Requested || !PanReceive(Pan))
            break;
    }
close:
    PanLink(Pan, FALSE);
    if (Read)
    {
        IoCancelIrp(Read);
        KeWaitForSingleObject(&Pan->Received, Executive, KernelMode, FALSE, NULL);
        IoFreeIrp(Read);
    }
    RtlZeroMemory(&Request, sizeof(Request));
    Request.BrbL2caCloseChannel.BtAddress = Pan->Address;
    Request.BrbL2caCloseChannel.ChannelHandle = Pan->Channel;
    PanSubmit(Pan, &Request, BRB_L2CA_CLOSE_CHANNEL);
    Pan->Channel = NULL;
}

static VOID NTAPI
PanWorker(PVOID Context)
{
    PAN *Pan = Context;
    /* The active session can consume the auto-reset event signalled
     * by Halt. Recheck Stop before waiting for a new session. */
    while (!Pan->Stop)
    {
        KeWaitForSingleObject(&Pan->Wake, Executive, KernelMode, FALSE, NULL);
        if (Pan->Stop)
            break;
        if (Pan->Requested)
        {
            PanSession(Pan);
            InterlockedExchange(&Pan->Requested, FALSE);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID NTAPI
PanControl(PVOID Context, PVOID Argument1, PVOID Argument2)
{
    PAN *Pan = Context;
    PBTHMINI_PAN Request = Argument1;
    if (Request && Argument2 && Request->Address == Pan->Address && !Pan->Stop)
    {
        InterlockedExchange(&Pan->Requested, !!Request->Connect);
        *(PBOOLEAN)Argument2 = TRUE;
        KeSetEvent(&Pan->Wake, IO_NO_INCREMENT, FALSE);
    }
}

static NDIS_STATUS NTAPI
PanSend(NDIS_HANDLE Context, PNDIS_PACKET Packet, UINT Flags)
{
    PAN *Pan = Context;
    KIRQL Irql;
    PAN_PACKET *Slot;
    PNDIS_BUFFER Buffer;
    UINT Length, Offset = 0;
    NDIS_STATUS Status = NDIS_STATUS_INVALID_PACKET;
    UNREFERENCED_PARAMETER(Flags);

    NdisQueryPacket(Packet, NULL, NULL, &Buffer, &Length);
    if (Length < 14 || Length > BNEP_FRAME)
        return NDIS_STATUS_INVALID_PACKET;
    KeAcquireSpinLock(&Pan->Lock, &Irql);
    if (!Pan->Linked || Pan->Count == PAN_TX_COUNT || Pan->Stop)
    {
        Status = NDIS_STATUS_FAILURE;
        goto out;
    }
    Slot = &Pan->Queue[(Pan->Head + Pan->Count) % PAN_TX_COUNT];
    while (Buffer)
    {
        PVOID Data;
        UINT Count;
        NdisQueryBufferSafe(Buffer, &Data, &Count, NormalPagePriority);
        if (!Data || Count > Length - Offset)
            goto out;
        RtlCopyMemory(Slot->Data + Offset, Data, Count);
        Offset += Count;
        NdisGetNextBuffer(Buffer, &Buffer);
    }
    if (Offset == Length)
    {
        Slot->Length = Length;
        ++Pan->Count;
        Status = NDIS_STATUS_SUCCESS;
        KeSetEvent(&Pan->Wake, IO_NO_INCREMENT, FALSE);
    }
out:
    KeReleaseSpinLock(&Pan->Lock, Irql);
    if (Status != NDIS_STATUS_SUCCESS)
        InterlockedIncrement(&Pan->TxErrors);
    return Status;
}

static NDIS_STATUS NTAPI
PanReset(PBOOLEAN Reset, NDIS_HANDLE Context)
{
    UNREFERENCED_PARAMETER(Context);
    *Reset = FALSE;
    return NDIS_STATUS_SUCCESS;
}

static VOID NTAPI
PanHalt(NDIS_HANDLE Context)
{
    PAN *Pan = Context;
    InterlockedExchange(&Pan->Stop, TRUE);
    if (Pan->Registration)
        ExUnregisterCallback(Pan->Registration);
    if (Pan->Control)
        ObDereferenceObject(Pan->Control);
    if (Pan->Thread)
    {
        KeSetEvent(&Pan->Wake, IO_NO_INCREMENT, FALSE);
        ZwWaitForSingleObject(Pan->Thread, FALSE, NULL);
        ZwClose(Pan->Thread);
    }
    ExFreePoolWithTag(Pan, PAN_TAG);
}

static NDIS_STATUS NTAPI
PanInitialize(PNDIS_STATUS Error, PUINT Selected, PNDIS_MEDIUM Media, UINT Count,
              NDIS_HANDLE Miniport, NDIS_HANDLE Configuration)
{
    ULONG Index;
    PAN *Pan;
    BRB Request = {0};
    BTH_DEVICE_INFO Info = {0};
    OBJECT_ATTRIBUTES Attributes;
    UNREFERENCED_PARAMETER(Configuration);

    *Error = NDIS_STATUS_SUCCESS;
    for (Index = 0; Index < Count && Media[Index] != NdisMedium802_3; ++Index)
        ;
    if (Index == Count)
        return NDIS_STATUS_UNSUPPORTED_MEDIA;
    *Selected = Index;
    Pan = ExAllocatePoolZero(NonPagedPool, sizeof(*Pan), PAN_TAG);
    if (!Pan)
        return NDIS_STATUS_RESOURCES;
    Pan->Miniport = Miniport;
    Pan->Lookahead = 1500;
    KeInitializeSpinLock(&Pan->Lock);
    KeInitializeEvent(&Pan->Wake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Pan->Received, NotificationEvent, FALSE);
    NdisMGetDeviceProperty(Miniport, &Pan->Pdo, NULL, NULL, NULL, NULL);
    if (!Pan->Pdo || !NT_SUCCESS(PanCall(Pan, IOCTL_INTERNAL_BTHENUM_GET_DEVINFO, &Info)) ||
        !NT_SUCCESS(PanSubmit(Pan, &Request, BRB_HCI_GET_LOCAL_BD_ADDR)))
        goto fail;
    Pan->Address = Info.address;
    for (Index = 0; Index < 6; ++Index)
    {
        Pan->Local[Index] = (UCHAR)(Request.BrbGetLocalBdAddress.BtAddress >> (40 - 8 * Index));
        Pan->Remote[Index] = (UCHAR)(Pan->Address >> (40 - 8 * Index));
    }

    NdisMSetAttributesEx(Miniport, Pan, 0, NDIS_ATTRIBUTE_DESERIALIZE, NdisInterfaceInternal);
    if (!NT_SUCCESS(BthOpenProfileCallback(BTH_PAN_CALLBACK, &Pan->Control)))
        goto fail;
    InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(PsCreateSystemThread(&Pan->Thread, SYNCHRONIZE, &Attributes, NULL, NULL, PanWorker, Pan)))
        goto fail;
    Pan->Registration = ExRegisterCallback(Pan->Control, PanControl, Pan);
    if (Pan->Registration)
        return NDIS_STATUS_SUCCESS;
fail:
    PanHalt(Pan);
    return NDIS_STATUS_FAILURE;
}

static const NDIS_OID PanOids[] =
{
    OID_GEN_SUPPORTED_LIST, OID_GEN_HARDWARE_STATUS, OID_GEN_MEDIA_SUPPORTED, OID_GEN_MEDIA_IN_USE,
    OID_GEN_MAXIMUM_LOOKAHEAD, OID_GEN_MAXIMUM_FRAME_SIZE, OID_GEN_LINK_SPEED, OID_GEN_TRANSMIT_BUFFER_SPACE,
    OID_GEN_RECEIVE_BUFFER_SPACE, OID_GEN_TRANSMIT_BLOCK_SIZE, OID_GEN_RECEIVE_BLOCK_SIZE, OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION, OID_GEN_CURRENT_PACKET_FILTER, OID_GEN_CURRENT_LOOKAHEAD, OID_GEN_DRIVER_VERSION,
    OID_GEN_MAXIMUM_TOTAL_SIZE, OID_GEN_MAC_OPTIONS, OID_GEN_MEDIA_CONNECT_STATUS, OID_GEN_MAXIMUM_SEND_PACKETS,
    OID_GEN_VENDOR_DRIVER_VERSION, OID_GEN_XMIT_OK, OID_GEN_RCV_OK, OID_GEN_XMIT_ERROR, OID_GEN_RCV_ERROR,
    OID_GEN_RCV_NO_BUFFER, OID_802_3_PERMANENT_ADDRESS, OID_802_3_CURRENT_ADDRESS, OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE, OID_802_3_RCV_ERROR_ALIGNMENT, OID_802_3_XMIT_ONE_COLLISION,
    OID_802_3_XMIT_MORE_COLLISIONS
};

static NDIS_STATUS NTAPI
PanQuery(NDIS_HANDLE Context, NDIS_OID Oid, PVOID Buffer, ULONG Size, PULONG Written, PULONG Needed)
{
    PAN *Pan = Context;
    static const char Description[] = "Bluetooth PAN";
    ULONG Value = 0, Length = sizeof(Value);
    const VOID *Source = &Value;
    KIRQL Irql;
    NDIS_STATUS Status = NDIS_STATUS_SUCCESS;

    *Written = *Needed = 0;
    KeAcquireSpinLock(&Pan->Lock, &Irql);
    switch (Oid)
    {
        case OID_GEN_SUPPORTED_LIST: Source = PanOids; Length = sizeof(PanOids); break;
        case OID_GEN_HARDWARE_STATUS: Value = NdisHardwareStatusReady; break;
        case OID_GEN_MEDIA_SUPPORTED:
        case OID_GEN_MEDIA_IN_USE: Value = NdisMedium802_3; break;
        case OID_GEN_MAXIMUM_LOOKAHEAD:
        case OID_GEN_MAXIMUM_FRAME_SIZE: Value = 1500; break;
        case OID_GEN_LINK_SPEED: Value = 10000; break; /* nominal 1 Mbit/s */
        case OID_GEN_TRANSMIT_BUFFER_SPACE: Value = BNEP_FRAME * PAN_TX_COUNT; break;
        case OID_GEN_RECEIVE_BUFFER_SPACE: Value = BNEP_FRAME * 32; break;
        case OID_GEN_TRANSMIT_BLOCK_SIZE:
        case OID_GEN_RECEIVE_BLOCK_SIZE:
        case OID_GEN_MAXIMUM_TOTAL_SIZE: Value = BNEP_FRAME; break;
        case OID_GEN_VENDOR_ID: Source = Pan->Local; Length = 3; break;
        case OID_GEN_VENDOR_DESCRIPTION: Source = Description; Length = sizeof(Description); break;
        case OID_GEN_CURRENT_PACKET_FILTER: Value = Pan->Filter; break;
        case OID_GEN_CURRENT_LOOKAHEAD: Value = Pan->Lookahead; break;
        case OID_GEN_DRIVER_VERSION: Value = 0x0500; Length = sizeof(USHORT); break;
        case OID_GEN_VENDOR_DRIVER_VERSION: Value = 0x10000; break;
        case OID_GEN_MAC_OPTIONS:
            Value = NDIS_MAC_OPTION_RECEIVE_SERIALIZED | NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
                    NDIS_MAC_OPTION_TRANSFERS_NOT_PEND | NDIS_MAC_OPTION_NO_LOOPBACK;
            break;
        case OID_GEN_MEDIA_CONNECT_STATUS:
            Value = Pan->Linked ? NdisMediaStateConnected : NdisMediaStateDisconnected;
            break;
        case OID_GEN_MAXIMUM_SEND_PACKETS: Value = 1; break;
        case OID_GEN_XMIT_OK: Value = Pan->TxOk; break;
        case OID_GEN_RCV_OK: Value = Pan->RxOk; break;
        case OID_GEN_XMIT_ERROR: Value = Pan->TxErrors; break;
        case OID_GEN_RCV_ERROR: Value = Pan->RxErrors; break;
        case OID_GEN_RCV_NO_BUFFER:
        case OID_802_3_RCV_ERROR_ALIGNMENT:
        case OID_802_3_XMIT_ONE_COLLISION:
        case OID_802_3_XMIT_MORE_COLLISIONS: break;
        case OID_802_3_CURRENT_ADDRESS:
        case OID_802_3_PERMANENT_ADDRESS: Source = Pan->Local; Length = sizeof(Pan->Local); break;
        case OID_802_3_MULTICAST_LIST: Source = Pan->Multicast; Length = Pan->MulticastLength; break;
        case OID_802_3_MAXIMUM_LIST_SIZE: Value = RTL_NUMBER_OF(Pan->Multicast); break;
        default: Status = NDIS_STATUS_NOT_SUPPORTED; break;
    }
    if (Status == NDIS_STATUS_SUCCESS)
    {
        if (Size < Length)
        {
            *Needed = Length;
            Status = NDIS_STATUS_INVALID_LENGTH;
        }
        else
        {
            if (Length)
                RtlCopyMemory(Buffer, Source, Length);
            *Written = Length;
        }
    }
    KeReleaseSpinLock(&Pan->Lock, Irql);
    return Status;
}

static NDIS_STATUS NTAPI
PanSet(NDIS_HANDLE Context, NDIS_OID Oid, PVOID Buffer, ULONG Size, PULONG Read, PULONG Needed)
{
    PAN *Pan = Context;
    KIRQL Irql;
    ULONG Value;
    *Read = *Needed = 0;
    if (Oid == OID_802_3_MULTICAST_LIST)
    {
        if (Size % 6 || Size > sizeof(Pan->Multicast))
            return NDIS_STATUS_INVALID_LENGTH;
        KeAcquireSpinLock(&Pan->Lock, &Irql);
        if (Size)
            RtlCopyMemory(Pan->Multicast, Buffer, Size);
        Pan->MulticastLength = Size;
        KeReleaseSpinLock(&Pan->Lock, Irql);
    }
    else
    {
        if (Oid != OID_GEN_CURRENT_PACKET_FILTER && Oid != OID_GEN_CURRENT_LOOKAHEAD)
            return NDIS_STATUS_NOT_SUPPORTED;
        if (Size != sizeof(Value))
        {
            *Needed = sizeof(Value);
            return NDIS_STATUS_INVALID_LENGTH;
        }
        RtlCopyMemory(&Value, Buffer, sizeof(Value));
        if ((Oid == OID_GEN_CURRENT_PACKET_FILTER && (Value & ~PAN_FILTERS)) ||
            (Oid == OID_GEN_CURRENT_LOOKAHEAD && Value > 1500))
            return NDIS_STATUS_NOT_SUPPORTED;
        KeAcquireSpinLock(&Pan->Lock, &Irql);
        if (Oid == OID_GEN_CURRENT_PACKET_FILTER)
            Pan->Filter = Value;
        else
            Pan->Lookahead = Value;
        KeReleaseSpinLock(&Pan->Lock, Irql);
    }
    *Read = Size;
    return NDIS_STATUS_SUCCESS;
}

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING Path)
{
    NDIS_HANDLE Wrapper;
    NDIS_MINIPORT_CHARACTERISTICS Chars = {0};
    NDIS_STATUS Status;
    Chars.MajorNdisVersion = 5;
    Chars.MinorNdisVersion = 0;
    Chars.InitializeHandler = PanInitialize;
    Chars.HaltHandler = PanHalt;
    Chars.SendHandler = PanSend;
    Chars.ResetHandler = PanReset;
    Chars.QueryInformationHandler = PanQuery;
    Chars.SetInformationHandler = PanSet;
    NdisMInitializeWrapper(&Wrapper, Driver, Path, NULL);
    if (!Wrapper)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = NdisMRegisterMiniport(Wrapper, &Chars, sizeof(Chars));
    if (Status != NDIS_STATUS_SUCCESS)
        NdisTerminateWrapper(Wrapper, NULL);
    return Status;
}
