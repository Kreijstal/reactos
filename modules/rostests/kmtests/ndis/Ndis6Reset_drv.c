/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     NDIS 6 miniport and NDIS 5 protocol for the reset test
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <ntddk.h>
#include <ndis.h>

#include "Ndis6Reset.h"

/* ndis.h has the macro; the function is exported as well */
#undef NdisMResetComplete
NDISAPI
VOID
NTAPI
NdisMResetComplete(
    _In_ NDIS_HANDLE MiniportAdapterHandle,
    _In_ NDIS_STATUS Status,
    _In_ BOOLEAN AddressingReset);

#define RESET_MTU       1500
#define RESET_HEADER    14
#define RESET_SPEED     100000000ULL

static const UCHAR AdapterAddress[6] = { 0x02, 0x4B, 0x4D, 0x54, 0x4E, 0x36 };

static NDIS_HANDLE DriverHandle;
static NDIS_HANDLE DeviceHandle;
static NDIS_HANDLE MiniportHandle;
static NDIS_HANDLE ProtocolHandle;
static NDIS_STRING DeviceName = RTL_CONSTANT_STRING(L"\\Device\\KmtNdis6Reset");
static NDIS_STRING SymbolicName = RTL_CONSTANT_STRING(L"\\DosDevices\\KmtNdis6Reset");
/* NetCfgInstanceId of the device, see Ndis6Reset_user.c */
static NDIS_STRING AdapterName =
    RTL_CONSTANT_STRING(L"\\Device\\{6E4E4358-0000-4000-8000-000000000600}");

static ULONG ResetMode;
static volatile LONG ResetPending;
static KEVENT CloseEvent;
static NDIS6RESET_RESULTS Results;

/* ------------------------------- Miniport ------------------------------- */

static
NDIS_STATUS
NTAPI
ResetReset(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _Out_ PBOOLEAN AddressingReset)
{
    *AddressingReset = FALSE;
    InterlockedIncrement(&Results.Resets);
    Results.StartsAtReset = Results.Starts;
    if (ResetMode == NDIS6RESET_AT_ONCE)
        return NDIS_STATUS_SUCCESS;

    if (ResetMode == NDIS6RESET_INSIDE)
        NdisMResetComplete(MiniportHandle, NDIS_STATUS_SUCCESS, FALSE);
    else
        ResetPending = 1;
    return NDIS_STATUS_PENDING;
}

static
VOID
NTAPI
ResetSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags)
{
    PNET_BUFFER_LIST Nbl;

    /* Dropped on the wire */
    for (Nbl = NetBufferLists; Nbl != NULL; Nbl = NET_BUFFER_LIST_NEXT_NBL(Nbl))
        NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_SUCCESS;
    NdisMSendNetBufferListsComplete(MiniportHandle, NetBufferLists,
                                    NDIS_TEST_SEND_AT_DISPATCH_LEVEL(SendFlags) ?
                                        NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0);
}

static
VOID
NTAPI
ResetReturn(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG ReturnFlags)
{
}

static
VOID
NTAPI
ResetCancelSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID CancelId)
{
}

static
NDIS_STATUS
NTAPI
ResetOidRequest(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _Inout_ PNDIS_OID_REQUEST OidRequest)
{
    if (OidRequest->RequestType != NdisRequestSetInformation)
        return NDIS_STATUS_NOT_SUPPORTED;

    switch (OidRequest->DATA.SET_INFORMATION.Oid)
    {
        case OID_GEN_CURRENT_PACKET_FILTER:
        case OID_GEN_CURRENT_LOOKAHEAD:
        case OID_802_3_MULTICAST_LIST:
            OidRequest->DATA.SET_INFORMATION.BytesRead =
                OidRequest->DATA.SET_INFORMATION.InformationBufferLength;
            return NDIS_STATUS_SUCCESS;
        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }
}

static
VOID
NTAPI
ResetCancelOidRequest(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID RequestId)
{
}

static
NDIS_STATUS
NTAPI
ResetPause(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters)
{
    return NDIS_STATUS_SUCCESS;
}

static
NDIS_STATUS
NTAPI
ResetRestart(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters)
{
    return NDIS_STATUS_SUCCESS;
}

static
VOID
NTAPI
ResetShutdown(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_SHUTDOWN_ACTION ShutdownAction)
{
}

static
VOID
NTAPI
ResetPnpEventNotify(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_DEVICE_PNP_EVENT NetDevicePnPEvent)
{
}

static NTSTATUS NTAPI ControlOpenClose(PDEVICE_OBJECT DeviceObject, PIRP Irp);
static NTSTATUS NTAPI ControlDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp);

static
NDIS_STATUS
NTAPI
ResetInitialize(
    _In_ NDIS_HANDLE NdisMiniportHandle,
    _In_ NDIS_HANDLE MiniportDriverContext,
    _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters)
{
    static NDIS_OID SupportedOids[] =
    {
        OID_GEN_SUPPORTED_LIST, OID_GEN_CURRENT_PACKET_FILTER, OID_GEN_CURRENT_LOOKAHEAD,
        OID_802_3_MULTICAST_LIST
    };
    PDRIVER_DISPATCH Dispatch[IRP_MJ_MAXIMUM_FUNCTION + 1] = { NULL };
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES Registration;
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES General;
    NDIS_DEVICE_OBJECT_ATTRIBUTES DeviceAttributes;
    PDEVICE_OBJECT ControlDevice;
    NDIS_STATUS Status;

    MiniportHandle = NdisMiniportHandle;

    RtlZeroMemory(&Registration, sizeof(Registration));
    Registration.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    Registration.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    Registration.Header.Size = sizeof(Registration);
    Registration.MiniportAdapterContext = &Results;
    Registration.AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_NO_HALT_ON_SUSPEND;
    Registration.InterfaceType = NdisInterfaceInternal;
    Status = NdisMSetMiniportAttributes(NdisMiniportHandle,
                                        (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&Registration);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    RtlZeroMemory(&General, sizeof(General));
    General.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    General.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_1;
    General.Header.Size = sizeof(General);
    General.MediaType = NdisMedium802_3;
    General.PhysicalMediumType = NdisPhysicalMediumUnspecified;
    General.MtuSize = RESET_MTU;
    General.MaxXmitLinkSpeed = RESET_SPEED;
    General.XmitLinkSpeed = RESET_SPEED;
    General.MaxRcvLinkSpeed = RESET_SPEED;
    General.RcvLinkSpeed = RESET_SPEED;
    General.MediaConnectState = MediaConnectStateConnected;
    General.MediaDuplexState = MediaDuplexStateFull;
    General.LookaheadSize = RESET_MTU;
    General.MacOptions = NDIS_MAC_OPTION_NO_LOOPBACK | NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA;
    General.SupportedPacketFilters = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_MULTICAST |
                                     NDIS_PACKET_TYPE_BROADCAST;
    General.MaxMulticastListSize = 32;
    General.MacAddressLength = sizeof(AdapterAddress);
    RtlCopyMemory(General.PermanentMacAddress, AdapterAddress, sizeof(AdapterAddress));
    RtlCopyMemory(General.CurrentMacAddress, AdapterAddress, sizeof(AdapterAddress));
    General.AccessType = NET_IF_ACCESS_BROADCAST;
    General.DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    General.ConnectionType = NET_IF_CONNECTION_DEDICATED;
    General.IfType = IF_TYPE_ETHERNET_CSMACD;
    General.SupportedOidList = SupportedOids;
    General.SupportedOidListLength = sizeof(SupportedOids);
    Status = NdisMSetMiniportAttributes(NdisMiniportHandle,
                                        (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&General);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    Dispatch[IRP_MJ_CREATE] = ControlOpenClose;
    Dispatch[IRP_MJ_CLEANUP] = ControlOpenClose;
    Dispatch[IRP_MJ_CLOSE] = ControlOpenClose;
    Dispatch[IRP_MJ_DEVICE_CONTROL] = ControlDeviceControl;
    RtlZeroMemory(&DeviceAttributes, sizeof(DeviceAttributes));
    DeviceAttributes.Header.Type = NDIS_OBJECT_TYPE_DEVICE_OBJECT_ATTRIBUTES;
    DeviceAttributes.Header.Revision = NDIS_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
    DeviceAttributes.Header.Size = sizeof(DeviceAttributes);
    DeviceAttributes.DeviceName = &DeviceName;
    DeviceAttributes.SymbolicName = &SymbolicName;
    DeviceAttributes.MajorFunctions = Dispatch;
    return NdisRegisterDeviceEx(DriverHandle, &DeviceAttributes, &ControlDevice, &DeviceHandle);
}

static
VOID
NTAPI
ResetHalt(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_HALT_ACTION HaltAction)
{
    NdisDeregisterDeviceEx(DeviceHandle);
}

/* ------------------------------- Protocol ------------------------------- */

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
    KeSetEvent(&CloseEvent, IO_NO_INCREMENT, FALSE);
}

static
VOID
NTAPI
ProtoSendComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_PACKET Packet,
    _In_ NDIS_STATUS Status)
{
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
    InterlockedIncrement(&Results.Completes);
    if (ResetPending)
        InterlockedIncrement(&Results.CompletesBefore);
    Results.CompleteStatus = Status;
}

static
VOID
NTAPI
ProtoRequestComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_REQUEST NdisRequest,
    _In_ NDIS_STATUS Status)
{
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
    return NDIS_STATUS_NOT_ACCEPTED;
}

static
VOID
NTAPI
ProtoBindingOnly(
    _In_ NDIS_HANDLE ProtocolBindingContext)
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
    if (GeneralStatus == NDIS_STATUS_RESET_START)
        InterlockedIncrement(&Results.Starts);
    if (GeneralStatus == NDIS_STATUS_RESET_END)
    {
        InterlockedIncrement(&Results.Ends);
        if (ResetPending)
            InterlockedIncrement(&Results.EndsBeforeComplete);
    }
}

/* The test opens the adapter itself */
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
VOID
TestReset(
    _In_ ULONG Mode)
{
    NDIS_PROTOCOL_CHARACTERISTICS Characteristics;
    NDIS_STRING Name = RTL_CONSTANT_STRING(L"KmtNdis6Reset");
    NDIS_MEDIUM Medium = NdisMedium802_3;
    NDIS_STATUS Status, OpenError;
    LARGE_INTEGER Timeout;
    NDIS_HANDLE Binding;
    UINT Selected;

    RtlZeroMemory(&Results, sizeof(Results));
    ResetMode = Mode;
    ResetPending = 0;
    KeInitializeEvent(&CloseEvent, NotificationEvent, FALSE);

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
    Characteristics.ReceiveCompleteHandler = ProtoBindingOnly;
    Characteristics.StatusHandler = ProtoStatus;
    Characteristics.StatusCompleteHandler = ProtoBindingOnly;
    Characteristics.BindAdapterHandler = ProtoBindAdapter;
    Characteristics.UnbindAdapterHandler = ProtoUnbindAdapter;
    NdisRegisterProtocol(&Status, &ProtocolHandle, &Characteristics, sizeof(Characteristics));
    Results.OpenStatus = Status;
    if (Status != NDIS_STATUS_SUCCESS)
        return;

    NdisOpenAdapter(&Status, &OpenError, &Binding, &Selected, &Medium, 1,
                    ProtocolHandle, &Results, &AdapterName, 0, NULL);
    Results.OpenStatus = Status;
    if (Status == NDIS_STATUS_SUCCESS)
    {
        NdisReset(&Status, Binding);
        Results.ResetStatus = Status;

        if (ResetPending)
        {
            NdisReset(&Status, Binding);
            Results.SecondStatus = Status;
        }
        if (InterlockedExchange(&ResetPending, 0))
        {
            if (Mode == NDIS6RESET_BLOCK)
            {
                ((PNDIS_MINIPORT_BLOCK)MiniportHandle)->ResetCompleteHandler(
                    MiniportHandle, NDIS_STATUS_SUCCESS, FALSE);
            }
            else
            {
                NdisMResetComplete(MiniportHandle, NDIS_STATUS_SUCCESS, FALSE);
            }
        }

        NdisCloseAdapter(&Status, Binding);
        Timeout.QuadPart = -10LL * 10000000;
        if (Status == NDIS_STATUS_PENDING &&
            KeWaitForSingleObject(&CloseEvent, Executive, KernelMode, FALSE, &Timeout) != STATUS_SUCCESS)
        {
            Results.TimedOut++;
            return;
        }
    }
    NdisDeregisterProtocol(&Status, ProtocolHandle);
}

/* -------------------------------- Driver -------------------------------- */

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
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS Status = STATUS_SUCCESS;

    Irp->IoStatus.Information = 0;
    if (IoStack->Parameters.DeviceIoControl.IoControlCode != IOCTL_NDIS6RESET_RESET)
    {
        Status = STATUS_INVALID_DEVICE_REQUEST;
    }
    else if (IoStack->Parameters.DeviceIoControl.InputBufferLength < sizeof(ULONG) ||
             IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(Results) ||
             *(PULONG)Buffer >= NDIS6RESET_MODES)
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    else
    {
        TestReset(*(PULONG)Buffer);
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
ResetUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    NdisMDeregisterMiniportDriver(DriverHandle);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS Characteristics;

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    Characteristics.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_1;
    Characteristics.Header.Size = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_1;
    Characteristics.MajorNdisVersion = 6;
    Characteristics.MinorNdisVersion = 0;
    Characteristics.MajorDriverVersion = 1;
    Characteristics.InitializeHandlerEx = ResetInitialize;
    Characteristics.HaltHandlerEx = ResetHalt;
    Characteristics.UnloadHandler = ResetUnload;
    Characteristics.PauseHandler = ResetPause;
    Characteristics.RestartHandler = ResetRestart;
    Characteristics.OidRequestHandler = ResetOidRequest;
    Characteristics.SendNetBufferListsHandler = ResetSend;
    Characteristics.ReturnNetBufferListsHandler = ResetReturn;
    Characteristics.CancelSendHandler = ResetCancelSend;
    Characteristics.ResetHandlerEx = ResetReset;
    Characteristics.DevicePnPEventNotifyHandler = ResetPnpEventNotify;
    Characteristics.ShutdownHandlerEx = ResetShutdown;
    Characteristics.CancelOidRequestHandler = ResetCancelOidRequest;
    return NdisMRegisterMiniportDriver(DriverObject, RegistryPath, NULL, &Characteristics, &DriverHandle);
}
