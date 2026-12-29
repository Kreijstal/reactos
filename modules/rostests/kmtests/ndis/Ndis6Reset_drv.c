/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     NDIS 6 miniport and NDIS 5 protocol for the reset test
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <ntifs.h>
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

/* Not in ndis.h */
NDISAPI
NDIS_STATUS
NTAPI
NdisOpenAdapterEx(
    _In_ NDIS_HANDLE NdisProtocolHandle,
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_OPEN_PARAMETERS OpenParameters,
    _In_ NDIS_HANDLE BindContext,
    _Out_ PNDIS_HANDLE NdisBindingHandle);

NDISAPI
NDIS_STATUS
NTAPI
NdisCloseAdapterEx(
    _In_ NDIS_HANDLE NdisBindingHandle);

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
/* The packet the miniport keeps when it gets it, and then has */
static PNET_BUFFER_LIST HoldNbl;
static PNET_BUFFER_LIST HeldNbl;

static VOID RegisterEarlyProtocols(VOID);
static volatile BOOLEAN Initializing;

static volatile LONG BurstReturned;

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

    if (HoldNbl != NULL && NetBufferLists == HoldNbl)
    {
        HeldNbl = NetBufferLists;
        return;
    }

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
    PNET_BUFFER_LIST Nbl;

    for (Nbl = NetBufferLists; Nbl != NULL; Nbl = NET_BUFFER_LIST_NEXT_NBL(Nbl))
        InterlockedIncrement(&BurstReturned);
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
    Status = NdisRegisterDeviceEx(DriverHandle, &DeviceAttributes, &ControlDevice, &DeviceHandle);
    if (Status == NDIS_STATUS_SUCCESS)
        RegisterEarlyProtocols();
    return Status;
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

/* ---------------------------- NDIS 6 protocols --------------------------- */

typedef struct _CLOSE_PROTOCOL
{
    NDIS_HANDLE Driver;
    NDIS_HANDLE Binding;
    KEVENT CloseComplete;
    volatile LONG IsClosed;
    volatile LONG InHandler;
    LONG Calls;
} CLOSE_PROTOCOL, *PCLOSE_PROTOCOL;

static CLOSE_PROTOCOL CloseProtocols[NDIS6CLOSE_PROTOCOLS];
static NDIS6CLOSE_RESULTS CloseResults;
static ULONG CloseMode;
static KEVENT HandlerRuns;
static UCHAR ClosePacket[60];

static
NDIS_STATUS
NTAPI
CloseBindAdapter(
    _In_ NDIS_HANDLE ProtocolDriverContext,
    _In_ NDIS_HANDLE BindContext,
    _In_ PNDIS_BIND_PARAMETERS BindParameters)
{
    PCLOSE_PROTOCOL Protocol = ProtocolDriverContext;
    NDIS_MEDIUM Medium = NdisMedium802_3;
    NDIS_OPEN_PARAMETERS OpenParameters;
    NDIS_STATUS Status;
    UINT Selected;

    if (!RtlEqualUnicodeString(BindParameters->AdapterName, &AdapterName, TRUE))
        return NDIS_STATUS_NOT_SUPPORTED;

    RtlZeroMemory(&OpenParameters, sizeof(OpenParameters));
    OpenParameters.Header.Type = NDIS_OBJECT_TYPE_OPEN_PARAMETERS;
    OpenParameters.Header.Revision = 1;
    OpenParameters.Header.Size = sizeof(OpenParameters);
    OpenParameters.AdapterName = BindParameters->AdapterName;
    OpenParameters.MediumArray = &Medium;
    OpenParameters.MediumArraySize = 1;
    OpenParameters.SelectedMediumIndex = &Selected;
    Status = NdisOpenAdapterEx(Protocol->Driver, Protocol, &OpenParameters, BindContext, &Protocol->Binding);
    if (Status == NDIS_STATUS_SUCCESS)
        InterlockedIncrement(&CloseResults.Opened);
    return Status;
}

static
VOID
NTAPI
CloseOpenComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ NDIS_STATUS Status)
{
}

static
VOID
NTAPI
CloseCloseComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext)
{
    PCLOSE_PROTOCOL Protocol = ProtocolBindingContext;

    KeSetEvent(&Protocol->CloseComplete, IO_NO_INCREMENT, FALSE);
}

static
NDIS_STATUS
NTAPI
CloseUnbindAdapter(
    _In_ NDIS_HANDLE UnbindContext,
    _In_ NDIS_HANDLE ProtocolBindingContext)
{
    PCLOSE_PROTOCOL Protocol = ProtocolBindingContext;

    InterlockedIncrement(&CloseResults.Unbinds);
    if (NdisCloseAdapterEx(Protocol->Binding) == NDIS_STATUS_PENDING)
        KeWaitForSingleObject(&Protocol->CloseComplete, Executive, KernelMode, FALSE, NULL);

    /* From here on nobody may use the protocol */
    if (Protocol->InHandler)
        InterlockedIncrement(&CloseResults.ClosedInHandler);
    Protocol->IsClosed = TRUE;
    InterlockedIncrement(&CloseResults.Closed);
    return NDIS_STATUS_SUCCESS;
}

/* The first protocol is slow */
static
VOID
CloseHandler(
    _In_ PCLOSE_PROTOCOL Protocol)
{
    LARGE_INTEGER Delay;

    if (InterlockedIncrement(&Protocol->Calls) == 1)
        InterlockedIncrement(&CloseResults.Handled);
    if (Protocol != &CloseProtocols[0])
        return;

    Protocol->InHandler = TRUE;
    KeSetEvent(&HandlerRuns, IO_NO_INCREMENT, FALSE);
    Delay.QuadPart = -5000000;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    Protocol->InHandler = FALSE;
}

static
VOID
NTAPI
CloseStatus(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_STATUS_INDICATION StatusIndication)
{
    if (CloseMode == NDIS6CLOSE_STATUS &&
        StatusIndication->StatusCode == NDIS_STATUS_MEDIA_SPECIFIC_INDICATION)
    {
        CloseHandler(ProtocolBindingContext);
    }
}

static
VOID
NTAPI
CloseReceive(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG NumberOfNetBufferLists,
    _In_ ULONG ReceiveFlags)
{
    /* The miniport keeps the packet, so there is nothing to return */
    if (CloseMode == NDIS6CLOSE_RECEIVE)
        CloseHandler(ProtocolBindingContext);
}

static
VOID
NTAPI
CloseSendComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG SendCompleteFlags)
{
    InterlockedIncrement(&CloseResults.SendCompletes);
}

static
VOID
NTAPI
CloseOidRequestComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_OID_REQUEST OidRequest,
    _In_ NDIS_STATUS Status)
{
}

static
NDIS_STATUS
NTAPI
CloseNetPnPEvent(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PVOID NetPnPEventNotification)
{
    return NDIS_STATUS_SUCCESS;
}

static
VOID
NTAPI
IndicateThread(
    _In_ PVOID Context)
{
    NDIS_STATUS_INDICATION Indication;

    if (CloseMode == NDIS6CLOSE_RECEIVE)
    {
        NdisMIndicateReceiveNetBufferLists(MiniportHandle, Context, NDIS_DEFAULT_PORT_NUMBER, 1,
                                           NDIS_RECEIVE_FLAGS_RESOURCES);
    }
    else
    {
        RtlZeroMemory(&Indication, sizeof(Indication));
        Indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
        Indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
        Indication.Header.Size = sizeof(Indication);
        Indication.SourceHandle = MiniportHandle;
        Indication.StatusCode = NDIS_STATUS_MEDIA_SPECIFIC_INDICATION;
        NdisMIndicateStatusEx(MiniportHandle, &Indication);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
VOID
NTAPI
DeregisterThread(
    _In_ PVOID Context)
{
    PCLOSE_PROTOCOL Protocol = Context;

    NdisDeregisterProtocolDriver(Protocol->Driver);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
BOOLEAN
WaitForThread(
    _In_ HANDLE Handle)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    Timeout.QuadPart = -10LL * 10000000;
    Status = ZwWaitForSingleObject(Handle, FALSE, &Timeout);
    ZwClose(Handle);
    if (Status == STATUS_SUCCESS)
        return TRUE;
    CloseResults.TimedOut++;
    return FALSE;
}

static
VOID
TestClose(
    _In_ ULONG Mode)
{
    static NDIS_STRING Names[NDIS6CLOSE_PROTOCOLS] =
    {
        RTL_CONSTANT_STRING(L"KmtClose0"), RTL_CONSTANT_STRING(L"KmtClose1"),
        RTL_CONSTANT_STRING(L"KmtClose2"), RTL_CONSTANT_STRING(L"KmtClose3"),
        RTL_CONSTANT_STRING(L"KmtClose4"), RTL_CONSTANT_STRING(L"KmtClose5"),
        RTL_CONSTANT_STRING(L"KmtClose6"), RTL_CONSTANT_STRING(L"KmtClose7"),
        RTL_CONSTANT_STRING(L"KmtClose8"), RTL_CONSTANT_STRING(L"KmtClose9")
    };
    NDIS_PROTOCOL_DRIVER_CHARACTERISTICS Characteristics;
    NET_BUFFER_LIST_POOL_PARAMETERS PoolParameters;
    PNET_BUFFER_LIST Nbl = NULL;
    NDIS_HANDLE Pool = NULL;
    LARGE_INTEGER Timeout;
    PMDL Mdl = NULL;
    HANDLE Thread;
    ULONG i, Registered = 0, First = 0;

    RtlZeroMemory(&CloseResults, sizeof(CloseResults));
    RtlZeroMemory(CloseProtocols, sizeof(CloseProtocols));
    CloseMode = Mode;
    HeldNbl = NULL;
    KeInitializeEvent(&HandlerRuns, NotificationEvent, FALSE);

    /* A broadcast of a protocol nobody knows */
    RtlFillMemory(ClosePacket, 6, 0xFF);
    RtlCopyMemory(&ClosePacket[6], AdapterAddress, sizeof(AdapterAddress));
    ClosePacket[12] = 0x88;
    ClosePacket[13] = 0xB5;

    RtlZeroMemory(&PoolParameters, sizeof(PoolParameters));
    PoolParameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    PoolParameters.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParameters.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParameters.fAllocateNetBuffer = TRUE;
    PoolParameters.PoolTag = 'CtmK';
    Pool = NdisAllocateNetBufferListPool(MiniportHandle, &PoolParameters);
    Mdl = IoAllocateMdl(ClosePacket, sizeof(ClosePacket), FALSE, FALSE, NULL);
    if (Mdl)
        MmBuildMdlForNonPagedPool(Mdl);
    if (Pool && Mdl)
        Nbl = NdisAllocateNetBufferAndNetBufferList(Pool, 0, 0, Mdl, 0, sizeof(ClosePacket));
    if (!Nbl)
    {
        CloseResults.Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.Header.Type = NDIS_OBJECT_TYPE_PROTOCOL_DRIVER_CHARACTERISTICS;
    Characteristics.Header.Revision = NDIS_PROTOCOL_DRIVER_CHARACTERISTICS_REVISION_1;
    Characteristics.Header.Size = NDIS_SIZEOF_PROTOCOL_DRIVER_CHARACTERISTICS_REVISION_1;
    Characteristics.MajorNdisVersion = 6;
    Characteristics.MajorDriverVersion = 1;
    Characteristics.BindAdapterHandlerEx = CloseBindAdapter;
    Characteristics.UnbindAdapterHandlerEx = CloseUnbindAdapter;
    Characteristics.OpenAdapterCompleteHandlerEx = CloseOpenComplete;
    Characteristics.CloseAdapterCompleteHandlerEx = CloseCloseComplete;
    Characteristics.NetPnPEventHandler = CloseNetPnPEvent;
    Characteristics.OidRequestCompleteHandler = CloseOidRequestComplete;
    Characteristics.StatusHandlerEx = CloseStatus;
    Characteristics.ReceiveNetBufferListsHandler = CloseReceive;
    Characteristics.SendNetBufferListsCompleteHandler = CloseSendComplete;
    for (; Registered < NDIS6CLOSE_PROTOCOLS; Registered++)
    {
        KeInitializeEvent(&CloseProtocols[Registered].CloseComplete, NotificationEvent, FALSE);
        Characteristics.Name = Names[Registered];
        CloseResults.Status = NdisRegisterProtocolDriver(&CloseProtocols[Registered], &Characteristics,
                                                         &CloseProtocols[Registered].Driver);
        if (CloseResults.Status != NDIS_STATUS_SUCCESS)
            goto Cleanup;
    }

    /* The binds can come later */
    Timeout.QuadPart = -100 * 10000;
    for (i = 0; i < 50 && CloseResults.Opened < NDIS6CLOSE_PROTOCOLS; i++)
        KeDelayExecutionThread(KernelMode, FALSE, &Timeout);
    if (CloseResults.Opened < NDIS6CLOSE_PROTOCOLS)
        goto Cleanup;

    First = 1;
    if (Mode == NDIS6CLOSE_SEND)
    {
        HoldNbl = Nbl;
        NdisSendNetBufferLists(CloseProtocols[0].Binding, Nbl, NDIS_DEFAULT_PORT_NUMBER, 0);
        HoldNbl = NULL;
        CloseResults.Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                                   DeregisterThread, &CloseProtocols[0]);
        if (!NT_SUCCESS(CloseResults.Status))
            goto Cleanup;
        Timeout.QuadPart = -5000000;
        KeDelayExecutionThread(KernelMode, FALSE, &Timeout);
        CloseResults.ClosedBeforeSend = CloseProtocols[0].IsClosed;
        if (HeldNbl)
        {
            NET_BUFFER_LIST_STATUS(HeldNbl) = NDIS_STATUS_SUCCESS;
            NdisMSendNetBufferListsComplete(MiniportHandle, HeldNbl, 0);
        }
    }
    else
    {
        CloseResults.Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                                   IndicateThread, Nbl);
        if (!NT_SUCCESS(CloseResults.Status))
        {
            First = 0;
            goto Cleanup;
        }
        Timeout.QuadPart = -5LL * 10000000;
        if (KeWaitForSingleObject(&HandlerRuns, Executive, KernelMode, FALSE, &Timeout) != STATUS_SUCCESS)
            CloseResults.TimedOut++;
        NdisDeregisterProtocolDriver(CloseProtocols[0].Driver);
    }
    if (!WaitForThread(Thread))
        return;

Cleanup:
    for (i = First; i < Registered; i++)
        NdisDeregisterProtocolDriver(CloseProtocols[i].Driver);
    if (Nbl)
        NdisFreeNetBufferList(Nbl);
    if (Mdl)
        IoFreeMdl(Mdl);
    if (Pool)
        NdisFreeNetBufferListPool(Pool);
}

/* --------------------------------- Bind --------------------------------- */

static NDIS6BIND_RESULTS BindResults;
static NDIS_HANDLE EarlyProtocols[NDIS6BIND_PROTOCOLS];
static NDIS_HANDLE LateProtocol;
static PVOID LateThread;

static
VOID
NTAPI
LateDeregisterThread(
    _In_ PVOID Context)
{
    NdisDeregisterProtocolDriver(LateProtocol);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* None of these protocols wants the adapter */
static
NDIS_STATUS
NTAPI
EarlyBindAdapter(
    _In_ NDIS_HANDLE ProtocolDriverContext,
    _In_ NDIS_HANDLE BindContext,
    _In_ PNDIS_BIND_PARAMETERS BindParameters)
{
    if (BindParameters->MiniportHandle != MiniportHandle && BindContext != MiniportHandle)
        return NDIS_STATUS_NOT_RECOGNIZED;
    InterlockedIncrement((PLONG)ProtocolDriverContext);
    if (Initializing)
        InterlockedIncrement(&BindResults.EarlyBinds);
    return NDIS_STATUS_NOT_RECOGNIZED;
}

static
NDIS_STATUS
NTAPI
LateBindAdapter(
    _In_ NDIS_HANDLE ProtocolDriverContext,
    _In_ NDIS_HANDLE BindContext,
    _In_ PNDIS_BIND_PARAMETERS BindParameters)
{
    LARGE_INTEGER Timeout;
    HANDLE Thread;
    NTSTATUS Status;

    if (BindParameters->MiniportHandle != MiniportHandle && BindContext != MiniportHandle)
        return NDIS_STATUS_NOT_RECOGNIZED;
    if (InterlockedIncrement(&BindResults.LateBinds) != 1)
        return NDIS_STATUS_NOT_RECOGNIZED;

    /* The protocol has to stay as long as this handler runs */
    Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, LateDeregisterThread, NULL);
    if (!NT_SUCCESS(Status))
    {
        BindResults.Status = Status;
        return NDIS_STATUS_NOT_RECOGNIZED;
    }
    Status = ObReferenceObjectByHandle(Thread, SYNCHRONIZE, NULL, KernelMode, &LateThread, NULL);
    ZwClose(Thread);
    if (!NT_SUCCESS(Status))
    {
        BindResults.Status = Status;
        return NDIS_STATUS_NOT_RECOGNIZED;
    }
    Timeout.QuadPart = -500 * 10000;
    if (KeWaitForSingleObject(LateThread, Executive, KernelMode, FALSE, &Timeout) == STATUS_SUCCESS)
        BindResults.GoneInHandler++;
    return NDIS_STATUS_NOT_RECOGNIZED;
}

static
VOID
InitializeBindCharacteristics(
    _Out_ PNDIS_PROTOCOL_DRIVER_CHARACTERISTICS Characteristics)
{
    static NDIS_STRING Name = RTL_CONSTANT_STRING(L"KmtBind");

    RtlZeroMemory(Characteristics, sizeof(*Characteristics));
    Characteristics->Header.Type = NDIS_OBJECT_TYPE_PROTOCOL_DRIVER_CHARACTERISTICS;
    Characteristics->Header.Revision = NDIS_PROTOCOL_DRIVER_CHARACTERISTICS_REVISION_1;
    Characteristics->Header.Size = NDIS_SIZEOF_PROTOCOL_DRIVER_CHARACTERISTICS_REVISION_1;
    Characteristics->MajorNdisVersion = 6;
    Characteristics->MajorDriverVersion = 1;
    Characteristics->Name = Name;
    Characteristics->BindAdapterHandlerEx = EarlyBindAdapter;
    Characteristics->UnbindAdapterHandlerEx = CloseUnbindAdapter;
    Characteristics->OpenAdapterCompleteHandlerEx = CloseOpenComplete;
    Characteristics->CloseAdapterCompleteHandlerEx = CloseCloseComplete;
    Characteristics->NetPnPEventHandler = CloseNetPnPEvent;
    Characteristics->OidRequestCompleteHandler = CloseOidRequestComplete;
    Characteristics->StatusHandlerEx = CloseStatus;
    Characteristics->ReceiveNetBufferListsHandler = CloseReceive;
    Characteristics->SendNetBufferListsCompleteHandler = CloseSendComplete;
}

static
VOID
RegisterEarlyProtocols(VOID)
{
    NDIS_PROTOCOL_DRIVER_CHARACTERISTICS Characteristics;
    ULONG i;

    if (BindResults.Registered)
        return;
    Initializing = TRUE;
    InitializeBindCharacteristics(&Characteristics);
    for (i = 0; i < NDIS6BIND_PROTOCOLS; i++)
    {
        if (NdisRegisterProtocolDriver(&BindResults.Binds[i], &Characteristics,
                                       &EarlyProtocols[i]) != NDIS_STATUS_SUCCESS)
        {
            EarlyProtocols[i] = NULL;
            break;
        }
        BindResults.Registered++;
    }
    Initializing = FALSE;
}

static
VOID
DeregisterEarlyProtocols(VOID)
{
    ULONG i;

    for (i = 0; i < NDIS6BIND_PROTOCOLS; i++)
    {
        if (EarlyProtocols[i])
            NdisDeregisterProtocolDriver(EarlyProtocols[i]);
        EarlyProtocols[i] = NULL;
    }
}

static
VOID
TestBind(VOID)
{
    NDIS_PROTOCOL_DRIVER_CHARACTERISTICS Characteristics;

    DeregisterEarlyProtocols();

    InitializeBindCharacteristics(&Characteristics);
    Characteristics.BindAdapterHandlerEx = LateBindAdapter;
    BindResults.Status = NdisRegisterProtocolDriver(NULL, &Characteristics, &LateProtocol);
    if (LateThread)
    {
        KeWaitForSingleObject(LateThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(LateThread);
        LateThread = NULL;
    }
    else if (BindResults.Status == NDIS_STATUS_SUCCESS)
    {
        NdisDeregisterProtocolDriver(LateProtocol);
    }
}

/* --------------------------------- Burst -------------------------------- */

static NDIS6BURST_RESULTS BurstResults;
static PNDIS_PACKET BurstPackets[NDIS6BURST_PACKETS];
static KEVENT BurstRequestEvent;

static
VOID
NTAPI
BurstRequestComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_REQUEST NdisRequest,
    _In_ NDIS_STATUS Status)
{
    KeSetEvent(&BurstRequestEvent, IO_NO_INCREMENT, FALSE);
}

/* Gets the packets that the miniport only lends */
static
NDIS_STATUS
NTAPI
BurstReceive(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ NDIS_HANDLE MacReceiveContext,
    _In_ PVOID HeaderBuffer,
    _In_ UINT HeaderBufferSize,
    _In_ PVOID LookaheadBuffer,
    _In_ UINT LookaheadBufferSize,
    _In_ UINT PacketSize)
{
    InterlockedIncrement(&BurstResults.LentReceived);
    return NDIS_STATUS_NOT_ACCEPTED;
}

/* Keeps the packets, as TCP/IP does until its thread gets to them */
static
INT
NTAPI
BurstReceivePacket(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_PACKET Packet)
{
    LONG Index = InterlockedIncrement(&BurstResults.Received) - 1;

    if (Index >= NDIS6BURST_PACKETS)
        return 0;
    BurstPackets[Index] = Packet;
    return 1;
}

static
VOID
TestBurst(VOID)
{
    static PNET_BUFFER_LIST Nbls[NDIS6BURST_PACKETS];
    static NDIS_REQUEST Request;
    static ULONG Filter;
    NDIS_PROTOCOL_CHARACTERISTICS Characteristics;
    NET_BUFFER_LIST_POOL_PARAMETERS PoolParameters;
    NDIS_STRING Name = RTL_CONSTANT_STRING(L"KmtNdis6Burst");
    NDIS_MEDIUM Medium = NdisMedium802_3;
    NDIS_STATUS Status, OpenError;
    NDIS_HANDLE Pool, Binding = NULL, Protocol = NULL;
    PNET_BUFFER_LIST Nbl;
    LARGE_INTEGER Timeout;
    PMDL Mdl;
    KIRQL OldIrql;
    UINT Selected;
    LONG i, Count = 0;

    RtlZeroMemory(&BurstResults, sizeof(BurstResults));
    KeInitializeEvent(&CloseEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&BurstRequestEvent, NotificationEvent, FALSE);

    /* A broadcast of a protocol nobody knows */
    RtlFillMemory(ClosePacket, 6, 0xFF);
    RtlCopyMemory(&ClosePacket[6], AdapterAddress, sizeof(AdapterAddress));
    ClosePacket[12] = 0x88;
    ClosePacket[13] = 0xB5;

    RtlZeroMemory(&PoolParameters, sizeof(PoolParameters));
    PoolParameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    PoolParameters.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParameters.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParameters.fAllocateNetBuffer = TRUE;
    PoolParameters.PoolTag = 'BtmK';
    Pool = NdisAllocateNetBufferListPool(MiniportHandle, &PoolParameters);
    Mdl = IoAllocateMdl(ClosePacket, sizeof(ClosePacket), FALSE, FALSE, NULL);
    if (Mdl)
        MmBuildMdlForNonPagedPool(Mdl);
    for (; Pool && Mdl && Count < NDIS6BURST_PACKETS; Count++)
    {
        Nbls[Count] = NdisAllocateNetBufferAndNetBufferList(Pool, 0, 0, Mdl, 0, sizeof(ClosePacket));
        if (!Nbls[Count])
            break;
        Nbls[Count]->SourceHandle = MiniportHandle;
        if (Count)
            NET_BUFFER_LIST_NEXT_NBL(Nbls[Count - 1]) = Nbls[Count];
    }
    if (Count < NDIS6BURST_PACKETS)
    {
        BurstResults.Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.MajorNdisVersion = 4;
    Characteristics.Name = Name;
    Characteristics.OpenAdapterCompleteHandler = ProtoOpenAdapterComplete;
    Characteristics.CloseAdapterCompleteHandler = ProtoCloseAdapterComplete;
    Characteristics.SendCompleteHandler = ProtoSendComplete;
    Characteristics.TransferDataCompleteHandler = ProtoTransferDataComplete;
    Characteristics.ResetCompleteHandler = ProtoResetComplete;
    Characteristics.RequestCompleteHandler = BurstRequestComplete;
    Characteristics.ReceiveHandler = BurstReceive;
    Characteristics.ReceiveCompleteHandler = ProtoBindingOnly;
    Characteristics.StatusHandler = ProtoStatus;
    Characteristics.StatusCompleteHandler = ProtoBindingOnly;
    Characteristics.ReceivePacketHandler = BurstReceivePacket;
    Characteristics.BindAdapterHandler = ProtoBindAdapter;
    Characteristics.UnbindAdapterHandler = ProtoUnbindAdapter;
    NdisRegisterProtocol(&Status, &Protocol, &Characteristics, sizeof(Characteristics));
    BurstResults.Status = Status;
    if (Status != NDIS_STATUS_SUCCESS)
        goto Cleanup;
    NdisOpenAdapter(&Status, &OpenError, &Binding, &Selected, &Medium, 1,
                    Protocol, &BurstResults, &AdapterName, 0, NULL);
    BurstResults.Status = Status;
    if (Status != NDIS_STATUS_SUCCESS)
        goto Deregister;

    Filter = NDIS_PACKET_TYPE_BROADCAST;
    RtlZeroMemory(&Request, sizeof(Request));
    Request.RequestType = NdisRequestSetInformation;
    Request.DATA.SET_INFORMATION.Oid = OID_GEN_CURRENT_PACKET_FILTER;
    Request.DATA.SET_INFORMATION.InformationBuffer = &Filter;
    Request.DATA.SET_INFORMATION.InformationBufferLength = sizeof(Filter);
    NdisRequest(&Status, Binding, &Request);
    if (Status == NDIS_STATUS_PENDING)
        KeWaitForSingleObject(&BurstRequestEvent, Executive, KernelMode, FALSE, NULL);

    /* The first ones are only lent, the miniport keeps them */
    NET_BUFFER_LIST_NEXT_NBL(Nbls[NDIS6BURST_LENT - 1]) = NULL;
    BurstReturned = 0;
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    NdisMIndicateReceiveNetBufferLists(MiniportHandle, Nbls[0], NDIS_DEFAULT_PORT_NUMBER, NDIS6BURST_LENT,
                                       NDIS_RECEIVE_FLAGS_DISPATCH_LEVEL | NDIS_RECEIVE_FLAGS_RESOURCES);
    KeLowerIrql(OldIrql);
    BurstResults.LentReturned = BurstReturned;
    for (Nbl = Nbls[0]; Nbl; Nbl = NET_BUFFER_LIST_NEXT_NBL(Nbl))
        BurstResults.LentChained++;
    for (i = 0; i < NDIS6BURST_LENT; i++)
        NET_BUFFER_LIST_NEXT_NBL(Nbls[i]) = Nbls[i + 1];

    BurstReturned = 0;
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    NdisMIndicateReceiveNetBufferLists(MiniportHandle, Nbls[0], NDIS_DEFAULT_PORT_NUMBER, Count,
                                       NDIS_RECEIVE_FLAGS_DISPATCH_LEVEL);
    KeLowerIrql(OldIrql);

    BurstResults.Early = BurstReturned;
    for (i = 0; i < min(BurstResults.Received, NDIS6BURST_PACKETS); i++)
        NdisReturnPackets(&BurstPackets[i], 1);

    /* TCP/IP has them as well */
    Timeout.QuadPart = -100 * 10000;
    for (i = 0; i < 100 && BurstReturned < Count; i++)
        KeDelayExecutionThread(KernelMode, FALSE, &Timeout);
    BurstResults.Returned = BurstReturned;

    NdisCloseAdapter(&Status, Binding);
    if (Status == NDIS_STATUS_PENDING)
        KeWaitForSingleObject(&CloseEvent, Executive, KernelMode, FALSE, NULL);
Deregister:
    NdisDeregisterProtocol(&Status, Protocol);
Cleanup:
    /* Somebody still uses them */
    if (Binding && BurstResults.Returned < Count)
        return;
    for (i = 0; i < Count; i++)
        NdisFreeNetBufferList(Nbls[i]);
    if (Mdl)
        IoFreeMdl(Mdl);
    if (Pool)
        NdisFreeNetBufferListPool(Pool);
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
    if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_NDIS6RESET_CLOSE)
    {
        if (IoStack->Parameters.DeviceIoControl.InputBufferLength < sizeof(ULONG) ||
            IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(CloseResults) ||
            *(PULONG)Buffer >= NDIS6CLOSE_MODES)
        {
            Status = STATUS_INVALID_PARAMETER;
        }
        else
        {
            TestClose(*(PULONG)Buffer);
            RtlCopyMemory(Buffer, &CloseResults, sizeof(CloseResults));
            Irp->IoStatus.Information = sizeof(CloseResults);
        }
    }
    else if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_NDIS6RESET_BIND)
    {
        if (IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(BindResults))
        {
            Status = STATUS_BUFFER_TOO_SMALL;
        }
        else
        {
            TestBind();
            RtlCopyMemory(Buffer, &BindResults, sizeof(BindResults));
            Irp->IoStatus.Information = sizeof(BindResults);
        }
    }
    else if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_NDIS6RESET_BURST)
    {
        if (IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(BurstResults))
        {
            Status = STATUS_BUFFER_TOO_SMALL;
        }
        else
        {
            TestBurst();
            RtlCopyMemory(Buffer, &BurstResults, sizeof(BurstResults));
            Irp->IoStatus.Information = sizeof(BurstResults);
        }
    }
    else if (IoStack->Parameters.DeviceIoControl.IoControlCode != IOCTL_NDIS6RESET_RESET)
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
    DeregisterEarlyProtocols();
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
