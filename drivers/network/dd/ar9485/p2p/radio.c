/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * AR9485 single-channel P2P. The Windows build of wpa_supplicant owns
 * discovery, WPS and RSNA. Only the chip worker may retune the PHY, touch
 * the key cache or consume RX/TX completions. No lab interface is needed.
 */
#include <ntifs.h>
#include "ar9485.h"
#include "ath9k/reg.h"
#include "ath9k/ath_reg.h"
#include "ath9k/mac_desc.h"
#include "transport.h"
#include "frames.h"
#include "lease.h"

C_ASSERT(ARP2P_HEADER == 40);
C_ASSERT(ARP2P_MAX + 8 <= AR9485_TX_FRAME_SIZE);

struct ar_radio
{
    KSPIN_LOCK Events;
    ULONG Head, Count;
    struct ar_message Queue[ARP2P_QUEUE];
    UCHAR Beacon[ARP2P_MAX];
    ULONG BeaconLength, Interval;
    ULONG64 Next;
    ULONG StationAuth, StationUnicast, StationMulticast;
    UCHAR Peer[6];
    ULONG GroupKey;
    ULONG64 TxPn[4], RxPn[4][17];
    UCHAR Keys[4][16];
    BOOLEAN Installed[4];
};

struct ar_request
{
    KEVENT Done;
    struct ar_message *Msg; /* NULL releases the file */
    NTSTATUS Status;
};

/* The first AR9485 exposes one exclusive, admin-only port. The mutex
 * protects dispatch against halt. The worker never waits for this lock. */
static KMUTEX ControlLock;
static NDIS_HANDLE Control;
static PAR9485_ADAPTER Radio;
static PFILE_OBJECT Owner;

static VOID
ArEvent(PAR9485_ADAPTER A, ULONG Op, ULONG Id, LONG Value, PUCHAR Frame, ULONG Length)
{
    struct ar_radio *P = A->P2p;
    struct ar_message *M;
    KIRQL Irql;
    if (!P || Length > ARP2P_MAX)
        return;

    KeAcquireSpinLock(&P->Events, &Irql);
    /* Reserve space for TX completions even in a dense scan. */
    if (P->Count < ARP2P_QUEUE - (Op == AR_RX ? AR9485_TX_SLOT_COUNT : 0))
    {
        M = &P->Queue[(P->Head + P->Count++) % ARP2P_QUEUE];
        RtlZeroMemory(M, ARP2P_HEADER);
        M->version = ARP2P_VERSION;
        M->op = Op;
        M->id = Id;
        M->freq = A->CurrentChannelMHz;
        M->value = Value;
        M->size = Length;
        if (Length)
            RtlCopyMemory(M->bytes, Frame, Length);
    }
    KeReleaseSpinLock(&P->Events, Irql);
}

VOID
AR9485P2pTxResult(PAR9485_ADAPTER A, ULONG Cookie, BOOLEAN Ack)
{
    ArEvent(A, AR_TX_RESULT, Cookie, Ack, NULL, 0);
}

/* Never pass an unauthenticated MSDU to the Ethernet interface. */
ULONG
AR9485P2pReceive(PAR9485_ADAPTER A, PUCHAR F, ULONG N, LONG Rssi, ULONG Status)
{
    struct ar_radio *P = A->P2p;
    BOOLEAN Go = A->CurrentOperationMode == DOT11_OPERATION_MODE_WFD_GROUP_OWNER;
    BOOLEAN Protected, Group;
    ULONG Offset;

    if (!P || !A->CurrentChannelMHz || N < 24 || N > ARP2P_MAX)
        return 0;
    Protected = !!(F[1] & DOT11_FC1_PROTECTED);
    Group = !!(F[4] & 1);
    if (ar_mgmt(F, N))
    {
        if ((Group || !memcmp(F + 4, A->CurrentMacAddress, 6)) &&
            memcmp(F + 10, A->CurrentMacAddress, 6) &&
            (F[0] != 0x80 || !Go))
            ArEvent(A, AR_RX, 0, Rssi, F, N);
        return 0;
    }
    if (!ar_peer(P->Peer) || !ar_inbound(F, N, Go, A->CurrentMacAddress, P->Peer))
        return 0;
    if (Protected)
    {
        BOOLEAN Pairwise = (Status & AR_RxKeyIdxValid) &&
                            MS(Status, AR_KeyIdx) == AR9485_KEY_PAIRWISE &&
                            !(Status & AR_KeyMiss);
        if (Status & AR_DecryptCRCErr)
            return 0;
        N = ar_unwrap(F, N, Group, Pairwise, P->Installed, P->RxPn);
        if (!N)
            return 0;
    }
    else
    {
        Offset = F[0] == 8 ? 24 : 28;
        if (N < Offset + 8 || !ar_eapol(F + Offset, N - Offset))
            return 0;
        N -= Offset - 24;
        RtlMoveMemory(F + 24, F + Offset, N - 24);
    }
    F[0] = 8;
    F[1] = DOT11_FC1_DIR_FROMDS;
    if (ar_eapol(F + 24, N - 24))
    {
        if (!Group)
            ArEvent(A, AR_RX, Protected, Rssi, F, N);
        return 0;
    }
    if (!Protected || !A->P2pAuthorized)
        return 0;
    if (Go && ar_lease_packet(F, N, 0))
    {
        ArEvent(A, AR_LEASE_REQUEST, 0, Rssi, F, N);
        return 0;
    }
    return N;
}

/* P2pLock serializes normal NDIS sends against port closure and rekey. */
NDIS_STATUS
AR9485P2pSend(PAR9485_ADAPTER A, PUCHAR F, ULONG N, PNET_BUFFER_LIST Nbl)
{
    struct ar_radio *P;
    NDIS_STATUS Status = NDIS_STATUS_FAILURE;
    KIRQL Irql;
    ULONG Key;
    KeAcquireSpinLock(&A->P2pLock, &Irql);
    P = A->P2p;
    if (P && A->P2pAuthorized &&
        ar_outbound(F, N, A->CurrentOperationMode == DOT11_OPERATION_MODE_WFD_GROUP_OWNER,
                    A->CurrentMacAddress, P->Peer))
    {
        Key = (F[4] & 1) ? P->GroupKey : 0;
        if ((!(F[4] & 1) || Key) && P->Installed[Key] &&
            ar_ccmp(F, N, Key, ++P->TxPn[Key]))
            Status = AR9485P2pTransmit(A, F, N + 8, Key ? Key : AR9485_KEY_PAIRWISE, 0, Nbl);
    }
    KeReleaseSpinLock(&A->P2pLock, Irql);
    return Status;
}

static VOID
ArPort(PAR9485_ADAPTER A, BOOLEAN Up)
{
    KIRQL Irql;
    if (A->P2pAuthorized == Up)
        return;
    KeAcquireSpinLock(&A->P2pLock, &Irql);
    A->P2pAuthorized = Up;
    KeReleaseSpinLock(&A->P2pLock, Irql);
    AR9485IndicateLinkState(A, Up);
}

static VOID
ArClear(PAR9485_ADAPTER A)
{
    struct ar_radio *P = A->P2p;
    ULONG I;
    ArPort(A, FALSE);
    P->BeaconLength = 0;
    AR9485FlushTransmitQueue(A);
    for (I = 0; I <= AR9485_KEY_PAIRWISE; ++I)
        AR9485SetCipherKey(A, I, DOT11_CIPHER_ALGO_NONE, NULL, 0, NULL);
    RtlSecureZeroMemory(P->Keys, sizeof(P->Keys));
    RtlZeroMemory(P->Installed, sizeof(P->Installed));
    RtlZeroMemory(P->Peer, sizeof(P->Peer));
    P->GroupKey = 0;
    RtlZeroMemory(A->Bssid, sizeof(A->Bssid));
    A->AssociationId = 0;
}

static NTSTATUS
ArTune(PAR9485_ADAPTER A, ULONG Role, ULONG Freq, PUCHAR Peer)
{
    struct ar_radio *P = A->P2p;
    ULONG Mode;
    if (!ar_freq(Freq))
        return STATUS_INVALID_PARAMETER;
    switch (Role)
    {
        case AR_DEVICE: Mode = DOT11_OPERATION_MODE_WFD_DEVICE; break;
        case AR_OWNER: Mode = DOT11_OPERATION_MODE_WFD_GROUP_OWNER; break;
        case AR_CLIENT:
            if (!ar_peer(Peer))
                return STATUS_INVALID_PARAMETER;
            Mode = DOT11_OPERATION_MODE_WFD_CLIENT;
            break;
        default: return STATUS_INVALID_PARAMETER;
    }
    if (A->CurrentOperationMode == Mode && A->CurrentChannelMHz == Freq &&
        (Role != AR_CLIENT || !memcmp(Peer, P->Peer, 6)))
        return STATUS_SUCCESS;
    ArClear(A);
    A->CurrentOperationMode = Mode;
    if (Role == AR_OWNER)
        RtlCopyMemory(A->Bssid, A->CurrentMacAddress, 6);
    if (Role == AR_CLIENT)
    {
        RtlCopyMemory(A->Bssid, Peer, 6);
        RtlCopyMemory(P->Peer, Peer, 6);
    }
    A->CurrentChannelMHz = 0;
    if (!ar9485_hw_start(A->HwContext, A->IoBase, A->IoLength, A->DeviceId,
                         A->MacVersion, (USHORT)A->MacRevision, (USHORT)Freq))
        return STATUS_DEVICE_HARDWARE_ERROR;
    A->CurrentChannelMHz = (USHORT)Freq;
    AR9485ProgramMacState(A);
    AR9485ArmReceiver(A);
    return STATUS_SUCCESS;
}

static NTSTATUS
ArKey(PAR9485_ADAPTER A, struct ar_message *M)
{
    struct ar_radio *P = A->P2p;
    ULONG Id = M->id, I;
    ULONG64 Initial = 0;
    BOOLEAN Set = M->size == 16;
    KIRQL Irql;
    NDIS_STATUS Status;
    if (Id > 3 || (!Set && M->size) || (Set && !Id && !ar_peer(M->peer)) ||
        (Set && !Id && ar_peer(P->Peer) && memcmp(P->Peer, M->peer, 6)))
        return STATUS_INVALID_PARAMETER;
    /* Reinstalling the same key must not rewind the packet numbers. */
    if (Set && P->Installed[Id] && !memcmp(M->bytes, P->Keys[Id], 16))
        return STATUS_SUCCESS;
    if (!Id && !Set)
        ArPort(A, FALSE);
    KeAcquireSpinLock(&A->P2pLock, &Irql);
    Status = AR9485SetCipherKey(A, Id ? Id : AR9485_KEY_PAIRWISE,
                               Set ? DOT11_CIPHER_ALGO_CCMP : DOT11_CIPHER_ALGO_NONE,
                               M->bytes, M->size, Id ? NULL : M->peer);
    if (Status == NDIS_STATUS_SUCCESS)
    {
        P->Installed[Id] = Set;
        if (Id)
        {
            if (Set)
                P->GroupKey = Id;
            else if (Id == P->GroupKey)
                P->GroupKey = 0;
        }
        else if (Set)
            RtlCopyMemory(P->Peer, M->peer, 6);
        P->TxPn[Id] = 0;
        if (Set)
            RtlCopyMemory(&Initial, M->sequence, sizeof(M->sequence));
        for (I = 0; I < RTL_NUMBER_OF(P->RxPn[Id]); ++I)
            P->RxPn[Id][I] = Initial;
        RtlSecureZeroMemory(P->Keys[Id], 16);
        if (Set)
            RtlCopyMemory(P->Keys[Id], M->bytes, 16);
    }
    KeReleaseSpinLock(&A->P2pLock, Irql);
    return Status == NDIS_STATUS_SUCCESS ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static VOID
ArTimestamp(PAR9485_ADAPTER A, PUCHAR F)
{
    ULONG Hi, Lo;
    Hi = AR9485_READ_REG(A, AR_TSF_U32);
    Lo = AR9485_READ_REG(A, AR_TSF_L32);
    if (Hi != AR9485_READ_REG(A, AR_TSF_U32))
        Hi++;
    RtlCopyMemory(F + 24, &Lo, 4);
    RtlCopyMemory(F + 28, &Hi, 4);
}

/* EAPOL before PTK installation is sent unprotected. Rekey traffic uses
 * the same monotonically increasing unicast PN as ordinary transmissions.
 * Never grow the caller's METHOD_BUFFERED request in place. */
static NTSTATUS
ArProtectedEapol(PAR9485_ADAPTER A, struct ar_message *M)
{
    UCHAR Frame[ARP2P_MAX + 8];
    KIRQL Irql;
    NTSTATUS Status = STATUS_INVALID_DEVICE_STATE;
    struct ar_radio *P = A->P2p;
    RtlCopyMemory(Frame, M->bytes, M->size);
    KeAcquireSpinLock(&A->P2pLock, &Irql);
    if (P->Installed[0] && ar_ccmp(Frame, M->size, 0, ++P->TxPn[0]))
    {
        Status = AR9485P2pTransmit(A, Frame, M->size + 8, AR9485_KEY_PAIRWISE, M->id, NULL)
                 == NDIS_STATUS_SUCCESS ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
    }
    KeReleaseSpinLock(&A->P2pLock, Irql);
    return Status;
}

static NTSTATUS
ArCommand(PAR9485_ADAPTER A, struct ar_message *M)
{
    struct ar_radio *P = A->P2p;
    BOOLEAN Go = A->CurrentOperationMode == DOT11_OPERATION_MODE_WFD_GROUP_OWNER;
    BOOLEAN Device = A->CurrentOperationMode == DOT11_OPERATION_MODE_WFD_DEVICE;
    KIRQL Irql;
    NTSTATUS Status;
    if (!M)
    {
        ArClear(A);
        A->AuthAlgorithm = P->StationAuth;
        A->UnicastCipher = P->StationUnicast;
        A->MulticastCipher = P->StationMulticast;
        A->CurrentOperationMode = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
        KeAcquireSpinLock(&A->P2pLock, &Irql);
        A->P2p = NULL;
        KeReleaseSpinLock(&A->P2pLock, Irql);
        RtlSecureZeroMemory(P, sizeof(*P));
        ExFreePoolWithTag(P, AR9485_TAG);
        if (!ar9485_hw_start(A->HwContext, A->IoBase, A->IoLength, A->DeviceId,
                             A->MacVersion, (USHORT)A->MacRevision, AR9485_DEFAULT_CHANNEL_MHZ))
            return STATUS_DEVICE_HARDWARE_ERROR;
        A->CurrentChannelMHz = AR9485_DEFAULT_CHANNEL_MHZ;
        AR9485ProgramMacState(A);
        AR9485ArmReceiver(A);
        return STATUS_SUCCESS;
    }
    if (M->op == AR_OPEN)
    {
        if (P || A->MlmeState != AR9485MlmeIdle || A->ChipCommand ||
            A->PendingDisconnect || A->ScanInProgress || AR9485LabOwnsChip())
            return STATUS_DEVICE_BUSY;
        P = ExAllocatePoolWithTag(NonPagedPool, sizeof(*P), AR9485_TAG);
        if (!P)
            return STATUS_INSUFFICIENT_RESOURCES;
        RtlZeroMemory(P, sizeof(*P));
        KeInitializeSpinLock(&P->Events);
        P->StationAuth = A->AuthAlgorithm;
        P->StationUnicast = A->UnicastCipher;
        P->StationMulticast = A->MulticastCipher;
        KeAcquireSpinLock(&A->P2pLock, &Irql);
        A->P2p = P;
        KeReleaseSpinLock(&A->P2pLock, Irql);
        A->AuthAlgorithm = DOT11_AUTH_ALGO_RSNA_PSK;
        A->UnicastCipher = A->MulticastCipher = DOT11_CIPHER_ALGO_CCMP;
        RtlCopyMemory(M->peer, A->CurrentMacAddress, 6);
        Status = ArTune(A, AR_DEVICE, 2437, NULL);
        if (!NT_SUCCESS(Status))
            ArCommand(A, NULL);
        return Status;
    }
    if (!P)
        return STATUS_INVALID_DEVICE_STATE;
    if (M->op == AR_TUNE)
        return ArTune(A, M->role, M->freq, M->peer);
    if (!A->CurrentChannelMHz)
        return STATUS_DEVICE_NOT_READY;

    switch (M->op)
    {
        case AR_LEASE_REPLY:
        {
            UCHAR Frame[AR_LEASE_SIZE + 8];
            if (!Go || !A->P2pAuthorized || M->size != AR_LEASE_SIZE ||
                !ar_lease_packet(M->bytes, M->size, 1) ||
                memcmp(M->bytes + AR_BOOTP_OFFSET + 28, P->Peer, 6))
                break;
            RtlCopyMemory(Frame, M->bytes, M->size);
            return AR9485P2pSend(A, Frame, M->size, NULL) == NDIS_STATUS_SUCCESS
                   ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
        }

        case AR_BEACON:
            if (!Go || (M->size && (!ar_mgmt(M->bytes, M->size) || M->bytes[0] != 0x80 ||
                memcmp(M->bytes + 10, A->CurrentMacAddress, 6) ||
                memcmp(M->bytes + 16, A->CurrentMacAddress, 6) ||
                M->id < 20 || M->id > 1000)))
                break;
            RtlCopyMemory(P->Beacon, M->bytes, M->size);
            P->BeaconLength = M->size;
            P->Interval = M->id * 10240; /* TU to 100 ns */
            P->Next = 0;
            return STATUS_SUCCESS;

        case AR_KEY:
            if (!Device)
                return ArKey(A, M);
            break;

        case AR_PORT:
            if (Device)
                break;
            if (M->value)
            {
                if (!P->Installed[0] || !P->GroupKey || memcmp(P->Peer, M->peer, 6))
                    return STATUS_INVALID_DEVICE_STATE;
                ArPort(A, TRUE);
            }
            else
            {
                ArPort(A, FALSE);
                if (Go && !P->Installed[0])
                    RtlCopyMemory(P->Peer, M->peer, 6);
            }
            return STATUS_SUCCESS;

        case AR_TRANSMIT:
            if (M->freq != A->CurrentChannelMHz || M->size < 24 ||
                memcmp(M->bytes + 10, A->CurrentMacAddress, 6))
                break;
            if (ar_mgmt(M->bytes, M->size))
            {
                if (M->bytes[0] == 0x50)
                    ArTimestamp(A, M->bytes);
            }
            else if (Device || M->bytes[0] != 8 || M->bytes[1] != (Go ? 2 : 1) ||
                     memcmp(M->bytes + 4, P->Peer, 6) ||
                     !ar_peer(P->Peer) || !ar_eapol(M->bytes + 24, M->size - 24))
                break;
            else if (M->value)
                return ArProtectedEapol(A, M);
            return AR9485P2pTransmit(A, M->bytes, M->size, AR9485_KEY_NONE, M->id, NULL)
                   == NDIS_STATUS_SUCCESS ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
    }
    return STATUS_INVALID_PARAMETER;
}

VOID
AR9485P2pService(PAR9485_ADAPTER A)
{
    struct ar_request *Req = InterlockedExchangePointer(&A->P2pRequest, NULL);
    struct ar_radio *P;
    if (Req)
    {
        Req->Status = ArCommand(A, Req->Msg);
        KeSetEvent(&Req->Done, IO_NO_INCREMENT, FALSE);
    }
    P = A->P2p;
    if (P && P->BeaconLength)
    {
        ULONG64 Now = KeQueryInterruptTime();
        if (Now >= P->Next)
        {
            ArTimestamp(A, P->Beacon);
            if (AR9485P2pTransmit(A, P->Beacon, P->BeaconLength, AR9485_KEY_NONE,
                                  0, NULL) == NDIS_STATUS_SUCCESS)
            {
                if (!P->Next || Now - P->Next >= P->Interval)
                    P->Next = Now;
                P->Next += P->Interval;
            }
        }
    }
}

static NTSTATUS
ArPost(struct ar_message *Msg)
{
    struct ar_request Req;
    KeInitializeEvent(&Req.Done, NotificationEvent, FALSE);
    Req.Msg = Msg;
    Req.Status = STATUS_UNSUCCESSFUL;
    InterlockedExchangePointer(&Radio->P2pRequest, &Req);
    KeSetEvent(&Radio->ChipWake, IO_NO_INCREMENT, FALSE);
    /* Detach takes ControlLock before signalling the thread to exit. */
    KeWaitForSingleObject(&Req.Done, Executive, KernelMode, FALSE, NULL);
    return Req.Status;
}

static VOID
ArRelease(VOID)
{
    if (Owner)
    {
        ArPost(NULL);
        InterlockedExchange(&Radio->RadioUsers, 0);
        Owner = NULL;
    }
}

static NTSTATUS
ArControl(PIRP Irp, PIO_STACK_LOCATION Sp)
{
    struct ar_message *M = Irp->AssociatedIrp.SystemBuffer;
    ULONG In = Sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG Out = Sp->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS Status;
    if (Sp->Parameters.DeviceIoControl.IoControlCode != ARP2P_CONTROL ||
        In < ARP2P_HEADER || M->version != ARP2P_VERSION ||
        M->size > ARP2P_MAX || M->size != In - ARP2P_HEADER)
        return STATUS_INVALID_PARAMETER;
    if (M->op == AR_OPEN)
    {
        if (Out < ARP2P_HEADER || M->size)
            return STATUS_INVALID_BUFFER_SIZE;
        if (Owner || InterlockedCompareExchange(&Radio->RadioUsers, -1, 0))
            return STATUS_DEVICE_BUSY;
        Status = ArPost(M);
        if (!NT_SUCCESS(Status))
            InterlockedExchange(&Radio->RadioUsers, 0);
        else
        {
            Owner = Sp->FileObject;
            Irp->IoStatus.Information = ARP2P_HEADER;
        }
        return Status;
    }
    if (Owner != Sp->FileObject)
        return STATUS_ACCESS_DENIED;
    if (M->op == AR_GET_SEQUENCE)
    {
        struct ar_radio *P = Radio->P2p;
        KIRQL Irql;
        if (M->id > 3 || M->size || Out < ARP2P_HEADER)
            return STATUS_INVALID_PARAMETER;
        KeAcquireSpinLock(&Radio->P2pLock, &Irql);
        RtlCopyMemory(M->sequence, &P->TxPn[M->id], sizeof(M->sequence));
        KeReleaseSpinLock(&Radio->P2pLock, Irql);
        Irp->IoStatus.Information = ARP2P_HEADER;
        return STATUS_SUCCESS;
    }
    if (M->op == AR_POLL)
    {
        struct ar_radio *P = Radio->P2p;
        KIRQL Irql;
        if (Out < sizeof(*M))
            return STATUS_BUFFER_TOO_SMALL;
        KeAcquireSpinLock(&P->Events, &Irql);
        if (P->Count)
        {
            struct ar_message *Event = &P->Queue[P->Head];
            Irp->IoStatus.Information = ARP2P_HEADER + Event->size;
            RtlCopyMemory(M, Event, Irp->IoStatus.Information);
            P->Head = (P->Head + 1) % ARP2P_QUEUE;
            --P->Count;
        }
        KeReleaseSpinLock(&P->Events, Irql);
        return STATUS_SUCCESS;
    }
    Status = ArPost(M);
    if (M->op == AR_KEY)
        RtlSecureZeroMemory(M->bytes, M->size);
    return Status;
}

static NTSTATUS NTAPI
ArDispatch(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = STATUS_SUCCESS;
    UNREFERENCED_PARAMETER(Device);
    Irp->IoStatus.Information = 0;
    KeWaitForSingleObject(&ControlLock, Executive, KernelMode, FALSE, NULL);
    switch (Sp->MajorFunction)
    {
        case IRP_MJ_CREATE:
        {
            SECURITY_SUBJECT_CONTEXT Subject;
            SeCaptureSubjectContext(&Subject);
            if (!SeTokenIsAdmin(SeQuerySubjectContextToken(&Subject)))
                Status = STATUS_ACCESS_DENIED;
            SeReleaseSubjectContext(&Subject);
            if (!Radio)
                Status = STATUS_DEVICE_NOT_CONNECTED;
            break;
        }
        case IRP_MJ_DEVICE_CONTROL:
            Status = Radio ? ArControl(Irp, Sp) : STATUS_DEVICE_NOT_CONNECTED;
            break;
        case IRP_MJ_CLEANUP:
        case IRP_MJ_CLOSE:
            if (Owner == Sp->FileObject)
                ArRelease();
            break;
        default: Status = STATUS_INVALID_DEVICE_REQUEST;
    }
    KeReleaseMutex(&ControlLock, FALSE);
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

VOID AR9485P2pInitialize(VOID)
{
    KeInitializeMutex(&ControlLock, 0);
}

VOID AR9485P2pAttach(PAR9485_ADAPTER A)
{
    NDIS_DEVICE_OBJECT_ATTRIBUTES Attr;
    PDRIVER_DISPATCH Dispatch[IRP_MJ_MAXIMUM_FUNCTION + 1] = {0};
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\AR9485Direct");
    UNICODE_STRING Link = RTL_CONSTANT_STRING(L"\\DosDevices\\AR9485Direct");
    UNICODE_STRING Security = RTL_CONSTANT_STRING(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    PDEVICE_OBJECT Device;

    if (A->DeviceId != AR9485_DEVID_AR9485_PCIE || A->Ar9002)
        return;
    KeWaitForSingleObject(&ControlLock, Executive, KernelMode, FALSE, NULL);
    if (!Radio)
    {
        RtlZeroMemory(&Attr, sizeof(Attr));
        Dispatch[IRP_MJ_CREATE] = Dispatch[IRP_MJ_CLEANUP] = ArDispatch;
        Dispatch[IRP_MJ_CLOSE] = Dispatch[IRP_MJ_DEVICE_CONTROL] = ArDispatch;
        Attr.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
        Attr.Header.Revision = NDIS_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
        Attr.Header.Size = sizeof(Attr);
        Attr.DeviceName = &Name;
        Attr.SymbolicName = &Link;
        Attr.DefaultSDDLString = &Security;
        Attr.MajorFunctions = Dispatch;
        if (NdisRegisterDeviceEx(g_NdisMiniportDriverHandle, &Attr, &Device, &Control)
            == NDIS_STATUS_SUCCESS)
        {
            Radio = A;
            A->P2pCapable = TRUE;
        }
    }
    KeReleaseMutex(&ControlLock, FALSE);
}

VOID AR9485P2pDetach(PAR9485_ADAPTER A)
{
    KeWaitForSingleObject(&ControlLock, Executive, KernelMode, FALSE, NULL);
    if (Radio == A)
    {
        ArRelease();
        A->P2pCapable = FALSE;
        Radio = NULL;
        NdisDeregisterDeviceEx(Control);
        Control = NULL;
    }
    KeReleaseMutex(&ControlLock, FALSE);
}
