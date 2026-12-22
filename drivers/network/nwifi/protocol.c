/*
 * PROJECT:     ReactOS Native WiFi (802.11) stack
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Lower (protocol) edge: bind/unbind, OID requests, indications
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "nwifi.h"
#include <reactos/nwifi_sae.h>

#define NDEBUG
#include <debug.h>

/* ===========================================================================
 *  Synchronous request plumbing
 * ===========================================================================
 */

/* Synchronous OID round-trip: NdisOidRequest may pend, so wait on an event
 * signalled by the completion callback. */
NDIS_STATUS
NwifiProtocolDoRequest(
    _In_ PNWIFI_ADAPTER Adapter,
    _In_ NDIS_REQUEST_TYPE RequestType,
    _In_ NDIS_OID Oid,
    _Inout_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_opt_ PULONG BytesProcessed)
{
    NWIFI_SYNC_REQUEST Sync;
    PNDIS_OID_REQUEST Request = &Sync.Request;
    NDIS_STATUS Status;

    RtlZeroMemory(Request, sizeof(*Request));
    Request->Header.Type = NDIS_OBJECT_TYPE_OID_REQUEST;
    Request->Header.Revision = NDIS_OID_REQUEST_REVISION_1;
    Request->Header.Size = sizeof(NDIS_OID_REQUEST);
    Request->RequestType = RequestType;

    if (RequestType == NdisRequestSetInformation)
    {
        Request->DATA.SET_INFORMATION.Oid = Oid;
        Request->DATA.SET_INFORMATION.InformationBuffer = Buffer;
        Request->DATA.SET_INFORMATION.InformationBufferLength = Length;
    }
    else
    {
        Request->DATA.QUERY_INFORMATION.Oid = Oid;
        Request->DATA.QUERY_INFORMATION.InformationBuffer = Buffer;
        Request->DATA.QUERY_INFORMATION.InformationBufferLength = Length;
    }

    /* RequestId lets the completion callback recognise our private request. */
    Request->RequestId = (PVOID)(ULONG_PTR)'qNWI';

    /*
     * The event and the status belong to THIS request, not to the adapter.
     * A pended OID (OID_DOT11_DISCONNECT_REQUEST completes only once the
     * miniport has torn the link down) overlaps requests from other threads
     * -- the key-install work item, the scan worker, wlansvc ioctls -- and
     * with one adapter-wide event another request's NdisResetEvent could
     * swallow this completion and leave the caller waiting forever.
     */
    NdisInitializeEvent(&Sync.Event);
    Sync.Status = NDIS_STATUS_PENDING;

    Status = NdisOidRequest(Adapter->BindingHandle, Request);
    if (Status == NDIS_STATUS_PENDING)
    {
        NdisWaitEvent(&Sync.Event, 0);
        Status = Sync.Status;
    }

    if (BytesProcessed != NULL)
    {
        *BytesProcessed = (RequestType == NdisRequestSetInformation)
            ? Request->DATA.SET_INFORMATION.BytesRead
            : Request->DATA.QUERY_INFORMATION.BytesWritten;
    }

    return Status;
}

VOID
NTAPI
NwifiProtocolOidRequestComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_OID_REQUEST OidRequest,
    _In_ NDIS_STATUS Status)
{
    PNWIFI_ADAPTER Adapter = (PNWIFI_ADAPTER)ProtocolBindingContext;

    /* Only synchronous NwifiProtocolDoRequest requests carry the 'qNWI' id,
     * each the first member of its caller's NWIFI_SYNC_REQUEST. */
    if (OidRequest->RequestId == (PVOID)(ULONG_PTR)'qNWI')
    {
        PNWIFI_SYNC_REQUEST Sync =
            CONTAINING_RECORD(OidRequest, NWIFI_SYNC_REQUEST, Request);

        Sync->Status = Status;
        NdisSetEvent(&Sync->Event);
        return;
    }

    /* Asynchronous OID completions belong to the MSM. */
    if (Adapter->MsmContext != NULL)
    {
        NwifiMsmOidComplete(Adapter, OidRequest, Status);
        return;
    }

    DPRINT("NWIFI: stray OID completion 0x%08X\n", Status);
}

/* ===========================================================================
 *  Open / close completion
 * ===========================================================================
 */
VOID
NTAPI
NwifiOpenAdapterCompleteEx(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ NDIS_STATUS Status)
{
    PNWIFI_ADAPTER Adapter = (PNWIFI_ADAPTER)ProtocolBindingContext;

    Adapter->RequestStatus = Status;
    NdisSetEvent(&Adapter->RequestEvent);
}

VOID
NTAPI
NwifiCloseAdapterCompleteEx(
    _In_ NDIS_HANDLE ProtocolBindingContext)
{
    PNWIFI_ADAPTER Adapter = (PNWIFI_ADAPTER)ProtocolBindingContext;

    NdisSetEvent(&Adapter->CloseEvent);
}

/* ===========================================================================
 *  Adapter context lifecycle
 * ===========================================================================
 */
static
VOID
NwifiDestroyAdapter(
    _In_ PNWIFI_ADAPTER Adapter)
{
    if (Adapter->TxNblPool != NULL)
    {
        NdisFreeNetBufferListPool(Adapter->TxNblPool);
    }
    if (Adapter->RxNblPool != NULL)
    {
        NdisFreeNetBufferListPool(Adapter->RxNblPool);
    }
    if (Adapter->LowerDeviceNameStore.Buffer != NULL)
    {
        NwifiFree(Adapter->LowerDeviceNameStore.Buffer);
    }
    NdisFreeSpinLock(&Adapter->DataLock);
    NwifiFree(Adapter);
}

static
NDIS_STATUS
NwifiCreateNblPools(
    _In_ PNWIFI_ADAPTER Adapter)
{
    NET_BUFFER_LIST_POOL_PARAMETERS PoolParams;

    RtlZeroMemory(&PoolParams, sizeof(PoolParams));
    PoolParams.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    PoolParams.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParams.Header.Size = sizeof(NET_BUFFER_LIST_POOL_PARAMETERS);
    PoolParams.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    PoolParams.fAllocateNetBuffer = TRUE;
    PoolParams.PoolTag = NWIFI_TAG;
    /* Per-NBL context carries NWIFI_NBL_CONTEXT for the matching free path. */
    PoolParams.ContextSize = sizeof(NWIFI_NBL_CONTEXT);

    /* TX pool: NBLs we build (802.11 frames) and send down to the dot11 NIC. */
    Adapter->TxNblPool = NdisAllocateNetBufferListPool(gNwifi.MiniportDriverHandle,
                                                       &PoolParams);
    if (Adapter->TxNblPool == NULL)
    {
        return NDIS_STATUS_RESOURCES;
    }

    /* RX pool: NBLs we build (802.3 frames) and indicate up to TCP/IP. */
    Adapter->RxNblPool = NdisAllocateNetBufferListPool(gNwifi.MiniportDriverHandle,
                                                       &PoolParams);
    if (Adapter->RxNblPool == NULL)
    {
        NdisFreeNetBufferListPool(Adapter->TxNblPool);
        Adapter->TxNblPool = NULL;
        return NDIS_STATUS_RESOURCES;
    }

    return NDIS_STATUS_SUCCESS;
}

/* Open the lower dot11 miniport, requesting the Native-802.11 medium.
 * Blocks on the open-complete event. */
static
NDIS_STATUS
NwifiOpenLowerAdapter(
    _In_ PNWIFI_ADAPTER Adapter,
    _In_ NDIS_HANDLE BindContext,
    _In_ PNDIS_BIND_PARAMETERS BindParameters)
{
    NDIS_OPEN_PARAMETERS OpenParameters;
#ifdef NWIFI_NDIS26
    NDIS_MEDIUM MediumArray[1] = { NdisMedium802_3 };
    USHORT EapolType = 0x888E;
#else
    NDIS_MEDIUM MediumArray[1] = { NdisMediumNative802_11 };
#endif
    UINT SelectedMedium = 0;
    NDIS_STATUS Status;

    RtlZeroMemory(&OpenParameters, sizeof(OpenParameters));
    OpenParameters.Header.Type = NDIS_OBJECT_TYPE_OPEN_PARAMETERS;
    OpenParameters.Header.Revision = NDIS_OPEN_PARAMETERS_REVISION_1;
    OpenParameters.Header.Size = sizeof(NDIS_OPEN_PARAMETERS);
    OpenParameters.AdapterName = BindParameters->AdapterName;
    OpenParameters.MediumArray = MediumArray;
    OpenParameters.MediumArraySize = ARRAYSIZE(MediumArray);
    OpenParameters.SelectedMediumIndex = &SelectedMedium;
#ifdef NWIFI_NDIS26
    /* NDIS already presents Ethernet to TCP/IP. Only request EAPOL here. */
    OpenParameters.FrameTypeArray = &EapolType;
    OpenParameters.FrameTypeArraySize = 1;
#endif

    NdisResetEvent(&Adapter->RequestEvent);

    Status = NdisOpenAdapterEx(gNwifi.ProtocolHandle,
                               (NDIS_HANDLE)Adapter,
                               &OpenParameters,
                               BindContext,
                               &Adapter->BindingHandle);
    if (Status == NDIS_STATUS_PENDING)
    {
        NdisWaitEvent(&Adapter->RequestEvent, 0);
        Status = Adapter->RequestStatus;
    }

    return Status;
}

/* ===========================================================================
 *  BindAdapterEx
 * ===========================================================================
 */
NDIS_STATUS
NTAPI
NwifiBindAdapterEx(
    _In_ NDIS_HANDLE ProtocolDriverContext,
    _In_ NDIS_HANDLE BindContext,
    _In_ PNDIS_BIND_PARAMETERS BindParameters)
{
    PNWIFI_ADAPTER Adapter;
    NDIS_STATUS Status;
    ULONG NameBytes;
    ULONG ExtStaOpMode;

    UNREFERENCED_PARAMETER(ProtocolDriverContext);

    DPRINT1("NWIFI: BindAdapterEx '%wZ'\n", BindParameters->AdapterName);

    /* Only bind Native-802.11 miniports; ignore anything else. */
#ifdef NWIFI_NDIS26
    if (BindParameters->MediaType != NdisMedium802_3 ||
        BindParameters->PhysicalMediumType != NdisPhysicalMediumNative802_11)
#else
    if (BindParameters->MediaType != NdisMediumNative802_11)
#endif
    {
        DPRINT1("NWIFI: skipping non-dot11 medium %d\n", BindParameters->MediaType);
        return NDIS_STATUS_NOT_SUPPORTED;
    }

    Adapter = (PNWIFI_ADAPTER)NwifiAllocate(sizeof(NWIFI_ADAPTER));
    if (Adapter == NULL)
    {
        return NDIS_STATUS_RESOURCES;
    }

    InitializeListHead(&Adapter->Link);
    NdisAllocateSpinLock(&Adapter->DataLock);
    NdisInitializeEvent(&Adapter->RequestEvent);
    NdisInitializeEvent(&Adapter->CloseEvent);
    Adapter->State = NwifiStateInitializing;
    Adapter->ProtocolBindContext = BindContext;
    Adapter->InterfaceIndex = (ULONG)InterlockedIncrement(&gNwifi.NextInterfaceIndex) - 1;

#ifdef NWIFI_NDIS26
    /* The 6.20 protocol ABI has no lower miniport handle. DarkFire's
     * NdisAllocateIoWorkItem also accepts a registered driver handle. */
    Adapter->WorkItemOwner = gNwifi.MiniportDriverHandle;
#else
    Adapter->WorkItemOwner = BindParameters->MiniportHandle;
#endif

    /* Copy the lower adapter device name so we keep it past this callback. */
    if (BindParameters->AdapterName != NULL &&
        BindParameters->AdapterName->Buffer != NULL)
    {
        NameBytes = BindParameters->AdapterName->Length;
        Adapter->LowerDeviceNameStore.Buffer = (PWCH)NwifiAllocate(NameBytes + sizeof(WCHAR));
        if (Adapter->LowerDeviceNameStore.Buffer == NULL)
        {
            Status = NDIS_STATUS_RESOURCES;
            goto FailEarly;
        }
        RtlCopyMemory(Adapter->LowerDeviceNameStore.Buffer,
                      BindParameters->AdapterName->Buffer, NameBytes);
        /* NdisIMInitializeDeviceInstanceEx takes it as a C string too */
        Adapter->LowerDeviceNameStore.Buffer[NameBytes / sizeof(WCHAR)] = UNICODE_NULL;
        Adapter->LowerDeviceNameStore.Length = (USHORT)NameBytes;
        Adapter->LowerDeviceNameStore.MaximumLength = (USHORT)(NameBytes + sizeof(WCHAR));
        Adapter->LowerDeviceName = &Adapter->LowerDeviceNameStore;
    }

    Status = NwifiCreateNblPools(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        goto FailEarly;
    }

    Status = NwifiOpenLowerAdapter(Adapter, BindContext, BindParameters);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("NWIFI: NdisOpenAdapterEx failed 0x%08X\n", Status);
        goto FailEarly;
    }

    /* Require a mandatory Native Wi-Fi OID before publishing this binding.
     * Some Ethernet miniports are exposed with an incorrect bind medium; they
     * must not become phantom WLAN interfaces merely because they have a MAC. */
    RtlCopyMemory(Adapter->MacAddress,
                  BindParameters->CurrentMacAddress, IEEE80211_ADDR_LEN);
    {
        DOT11_MAC_ADDRESS QueriedMac;
        ULONG Got = 0;
        Status = NwifiProtocolDoRequest(Adapter, NdisRequestQueryInformation,
                                        OID_DOT11_MAC_ADDRESS,
                                        &QueriedMac, sizeof(QueriedMac), &Got);
        if (Status != NDIS_STATUS_SUCCESS || Got < IEEE80211_ADDR_LEN)
        {
            DPRINT1("NWIFI: lower adapter lacks OID_DOT11_MAC_ADDRESS "
                    "(status 0x%08X, bytes %lu)\n", Status, Got);
            Status = NDIS_STATUS_NOT_SUPPORTED;
            goto FailAfterOpen;
        }
        RtlCopyMemory(Adapter->MacAddress, QueriedMac, IEEE80211_ADDR_LEN);
    }

    /* Preserve the physical miniport identity for WLAN clients.  The upper
     * intermediate miniport is an implementation detail, not the adapter name
     * users should see.  OID_GEN_VENDOR_DESCRIPTION is an ANSI byte string. */
    {
        CHAR LowerDescription[128];
        ULONG Got = 0, i;

        RtlZeroMemory(LowerDescription, sizeof(LowerDescription));
        Status = NwifiProtocolDoRequest(Adapter, NdisRequestQueryInformation,
                                        OID_GEN_VENDOR_DESCRIPTION,
                                        LowerDescription,
                                        sizeof(LowerDescription) - 1,
                                        &Got);
        if (Status == NDIS_STATUS_SUCCESS && Got != 0)
        {
            for (i = 0; i < min(Got, (ULONG)RTL_NUMBER_OF(Adapter->Description) - 1) &&
                        LowerDescription[i] != '\0'; ++i)
                Adapter->Description[i] = (UCHAR)LowerDescription[i];
            Adapter->Description[i] = UNICODE_NULL;
        }
        else
        {
            static const WCHAR Fallback[] = L"Native Wi-Fi Adapter";
            RtlCopyMemory(Adapter->Description, Fallback, sizeof(Fallback));
        }
    }

    /* A MAC address can be synthesized by an NDIS wrapper. Require the
     * Native Wi-Fi operation-mode capability block and ExtSTA support. */
    {
        DOT11_OPERATION_MODE_CAPABILITY Capability;
        ULONG Got = 0;

        RtlZeroMemory(&Capability, sizeof(Capability));
        Status = NwifiProtocolDoRequest(Adapter, NdisRequestQueryInformation,
                                        OID_DOT11_OPERATION_MODE_CAPABILITY,
                                        &Capability, sizeof(Capability), &Got);
        if (Status != NDIS_STATUS_SUCCESS || Got < sizeof(Capability) ||
            !(Capability.uOpModeCapability & DOT11_OPERATION_MODE_EXTENSIBLE_STATION))
        {
            DPRINT1("NWIFI: lower adapter lacks ExtSTA operation capability "
                    "(status 0x%08X, bytes %lu)\n", Status, Got);
            Status = NDIS_STATUS_NOT_SUPPORTED;
            goto FailAfterOpen;
        }
    }

    /* A Native-802.11 miniport has no operating mode until one is selected;
     * ExtSTA must be set before the data path works. */
    {
        DOT11_CURRENT_OPERATION_MODE OpMode;
        RtlZeroMemory(&OpMode, sizeof(OpMode));
        OpMode.uCurrentOpMode = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
        ExtStaOpMode = 0;
        Status = NwifiProtocolDoRequest(Adapter, NdisRequestSetInformation,
                                        OID_DOT11_CURRENT_OPERATION_MODE,
                                        &OpMode, sizeof(OpMode), &ExtStaOpMode);
        if (Status != NDIS_STATUS_SUCCESS)
        {
            DPRINT1("NWIFI: lower adapter rejected mandatory ExtSTA op-mode "
                    "(status 0x%08X)\n", Status);
            Status = NDIS_STATUS_NOT_SUPPORTED;
            goto FailAfterOpen;
        }
    }

#ifdef NWIFI_NDIS26
    {
        ULONG Filter = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST;
        Status = NwifiProtocolDoRequest(Adapter, NdisRequestSetInformation,
                                        OID_GEN_CURRENT_PACKET_FILTER,
                                        &Filter, sizeof(Filter), NULL);
        if (Status != NDIS_STATUS_SUCCESS)
            goto FailAfterOpen;
    }
#endif

    /* Create the MSM before publishing the adapter so control-channel callers
     * and indication paths always see it. */
    Status = NwifiMsmCreate(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("NWIFI: NwifiMsmCreate failed 0x%08X\n", Status);
        goto FailAfterOpen;
    }

    /* Publish the adapter before creating the upper miniport, so the miniport
     * InitializeEx callback can find it. */
    NdisAcquireSpinLock(&gNwifi.AdapterLock);
    InsertTailList(&gNwifi.AdapterList, &Adapter->Link);
    NdisReleaseSpinLock(&gNwifi.AdapterLock);

#ifndef NWIFI_NDIS26
    /*
     * Create the paired upper virtual miniport; NDIS responds by calling
     * NwifiMiniportInitializeEx, which recovers this NWIFI_ADAPTER via
     * NdisIMGetDeviceContext.  The upper miniport takes the lower adapter's own name,
     * \Device\{NetCfgInstanceId}: on Windows the Native Wi-Fi filter sits
     * inside the miniport's stack, so the interface protocols bind keeps
     * the adapter's identity -- its connection name, its Tcpip interface
     * key, one per NIC.  NDIS leaves the device object name with the lower
     * adapter and hands the 802.3 instance to whoever opens the name.
     */
    if (Adapter->LowerDeviceName != NULL)
    {
        Status = NdisIMInitializeDeviceInstanceEx(gNwifi.MiniportDriverHandle,
                                                  Adapter->LowerDeviceName,
                                                  (NDIS_HANDLE)Adapter);
    }
    else
    {
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    if (Status != NDIS_STATUS_SUCCESS)
    {
        /* Non-fatal: the lower binding and MSM stay up for the control path
         * (enumerate/scan/BSS lists); only the 802.3 data path is offline
         * while NdisIMInitializeDeviceInstanceEx is unimplemented. */
        DPRINT1("NWIFI: NdisIMInitializeDeviceInstanceEx failed 0x%08X - "
                "control/scan path only, no 802.3 data path yet\n", Status);
        Status = NDIS_STATUS_SUCCESS;
    }

#endif
    DPRINT1("NWIFI: bound interface %u MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
            Adapter->InterfaceIndex,
            Adapter->MacAddress[0], Adapter->MacAddress[1], Adapter->MacAddress[2],
            Adapter->MacAddress[3], Adapter->MacAddress[4], Adapter->MacAddress[5]);

    /* Scans are driven by the consumer via IOCTL_NWIFI_SCAN; the bind
     * callback must not block on an asynchronous scan request. */
    NwifiMsmInterfaceArrival(Adapter);
    return NDIS_STATUS_SUCCESS;

FailAfterOpen:
    /* Unpublish (if published) and close the lower adapter. */
    NdisAcquireSpinLock(&gNwifi.AdapterLock);
    if (!IsListEmpty(&Adapter->Link) && Adapter->Link.Flink != &Adapter->Link)
    {
        RemoveEntryList(&Adapter->Link);
        InitializeListHead(&Adapter->Link);
    }
    NdisReleaseSpinLock(&gNwifi.AdapterLock);

    if (Adapter->MsmContext != NULL)
    {
        NwifiMsmDestroy(Adapter);
    }

    NdisResetEvent(&Adapter->CloseEvent);
    if (NdisCloseAdapterEx(Adapter->BindingHandle) == NDIS_STATUS_PENDING)
    {
        NdisWaitEvent(&Adapter->CloseEvent, 0);
    }
    Adapter->BindingHandle = NULL;

FailEarly:
    NwifiDestroyAdapter(Adapter);
    return Status;
}

/* ===========================================================================
 *  UnbindAdapterEx
 * ===========================================================================
 */
NDIS_STATUS
NTAPI
NwifiUnbindAdapterEx(
    _In_ NDIS_HANDLE UnbindContext,
    _In_ NDIS_HANDLE ProtocolBindingContext)
{
    PNWIFI_ADAPTER Adapter = (PNWIFI_ADAPTER)ProtocolBindingContext;
    NDIS_STATUS Status;

    UNREFERENCED_PARAMETER(UnbindContext);

    DPRINT1("NWIFI: UnbindAdapterEx interface %u\n", Adapter->InterfaceIndex);

    Adapter->State = NwifiStateHalting;

    /* Tear the upper miniport down first: NdisIMDeInitializeDeviceInstance
     * drives NwifiMiniportHaltEx, which drains the data path before the
     * lower binding is closed. */
    if (Adapter->MiniportInitialized && Adapter->MiniportAdapterHandle != NULL)
    {
        Status = NdisIMDeInitializeDeviceInstance(Adapter->MiniportAdapterHandle);
        if (Status != NDIS_STATUS_SUCCESS)
        {
            DPRINT1("NWIFI: IMDeInitialize failed 0x%08X\n", Status);
        }
    }

    /* Notify the control channel, then tear the MSM down (stops any
     * supplicant session). */
    NwifiMsmInterfaceRemoval(Adapter);
    NwifiMsmDestroy(Adapter);

    NdisAcquireSpinLock(&gNwifi.AdapterLock);
    RemoveEntryList(&Adapter->Link);
    NdisReleaseSpinLock(&gNwifi.AdapterLock);

    NdisResetEvent(&Adapter->CloseEvent);
    Status = NdisCloseAdapterEx(Adapter->BindingHandle);
    if (Status == NDIS_STATUS_PENDING)
    {
        NdisWaitEvent(&Adapter->CloseEvent, 0);
        Status = NDIS_STATUS_SUCCESS;
    }
    Adapter->BindingHandle = NULL;

    NwifiDestroyAdapter(Adapter);
    return NDIS_STATUS_SUCCESS;
}

/* ===========================================================================
 *  SetOptions / NetPnPEvent / Uninstall
 * ===========================================================================
 */
NDIS_STATUS
NTAPI
NwifiProtocolSetOptions(
    _In_ NDIS_HANDLE NdisDriverHandle,
    _In_ NDIS_HANDLE DriverContext)
{
    UNREFERENCED_PARAMETER(NdisDriverHandle);
    UNREFERENCED_PARAMETER(DriverContext);
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS
NTAPI
NwifiProtocolNetPnPEvent(
    _In_ NDIS_HANDLE ProtocolBindingContext,
#ifdef NWIFI_NDIS26
    _In_ PNET_PNP_EVENT_NOTIFICATION NetPnPEventNotification)
#else
    _In_ PVOID NetPnPEventNotification)
#endif
{
    PNET_PNP_EVENT_NOTIFICATION Notification =
        (PNET_PNP_EVENT_NOTIFICATION)NetPnPEventNotification;

    UNREFERENCED_PARAMETER(ProtocolBindingContext);

    if (Notification == NULL)
    {
        return NDIS_STATUS_SUCCESS;
    }

    /* TODO: pause/restart the data path on power transitions. */
    switch (Notification->NetPnPEvent.NetEvent)
    {
        case NetEventSetPower:
        case NetEventQueryPower:
        case NetEventQueryRemoveDevice:
        case NetEventCancelRemoveDevice:
        case NetEventReconfigure:
        case NetEventBindList:
        case NetEventBindsComplete:
            return NDIS_STATUS_SUCCESS;
        default:
            DPRINT("NWIFI: unhandled NetPnPEvent %d\n",
                   Notification->NetPnPEvent.NetEvent);
            return NDIS_STATUS_SUCCESS;
    }
}

VOID
NTAPI
NwifiProtocolUninstall(VOID)
{
    /* Nothing to free. */
}

/* ===========================================================================
 *  Status indications from the lower dot11 miniport
 * ===========================================================================
 */
VOID
NTAPI
NwifiProtocolStatusEx(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_STATUS_INDICATION StatusIndication)
{
    PNWIFI_ADAPTER Adapter = (PNWIFI_ADAPTER)ProtocolBindingContext;

    if (Adapter == NULL || StatusIndication == NULL)
    {
        return;
    }

    switch (StatusIndication->StatusCode)
    {
        case NDIS_STATUS_LINK_STATE:
            /* Mirror the lower link state to the upper miniport so TCP/IP
             * sees media connect/disconnect. */
            if (StatusIndication->StatusBuffer != NULL &&
                StatusIndication->StatusBufferSize >= sizeof(NDIS_LINK_STATE))
            {
                PNDIS_LINK_STATE LinkState =
                    (PNDIS_LINK_STATE)StatusIndication->StatusBuffer;
                BOOLEAN Connected =
                    (LinkState->MediaConnectState == MediaConnectStateConnected);

                /* Treat a connected lower link as associated so the TX path
                 * goes live; the MSM is the authoritative writer of
                 * Bssid/Ssid/Associated during a connect. */
                NdisAcquireSpinLock(&Adapter->DataLock);
                Adapter->Associated = Connected;
                NdisReleaseSpinLock(&Adapter->DataLock);

                NwifiIndicateLinkState(Adapter, Connected);
            }
            break;

        /* dot11 indications drive the station state machine (msm.c). */
        case NDIS_STATUS_DOT11_SCAN_CONFIRM:
        case NDIS_STATUS_DOT11_ASSOCIATION_START:
        case NDIS_STATUS_DOT11_ASSOCIATION_COMPLETION:
        case NDIS_STATUS_DOT11_CONNECTION_START:
        case NDIS_STATUS_DOT11_CONNECTION_COMPLETION:
        case NDIS_STATUS_DOT11_ROAMING_START:
        case NDIS_STATUS_DOT11_ROAMING_COMPLETION:
        case NDIS_STATUS_DOT11_DISASSOCIATION:
        case NDIS_STATUS_DOT11_LINK_QUALITY:
        case NDIS_STATUS_DOT11_ROS_SAE_AUTH_REQUIRED:
        case NDIS_STATUS_DOT11_ROS_SAE_FRAME_RECEIVED:
            NwifiMsmIndicateStatus(Adapter, StatusIndication);
            break;

        case NDIS_STATUS_DOT11_PHY_STATE_CHANGED:
            DPRINT("NWIFI: dot11 PHY state changed\n");
            break;

        default:
            DPRINT("NWIFI: status 0x%08X\n", StatusIndication->StatusCode);
            break;
    }
}

/* ===========================================================================
 *  Data-path entry points (thin shims into datapath.c)
 * ===========================================================================
 */
VOID
NTAPI
NwifiProtocolReceiveNbl(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG NumberOfNetBufferLists,
    _In_ ULONG ReceiveFlags)
{
    PNWIFI_ADAPTER Adapter = (PNWIFI_ADAPTER)ProtocolBindingContext;

    UNREFERENCED_PARAMETER(PortNumber);

    NwifiReceiveFromLower(Adapter, NetBufferLists,
                          NumberOfNetBufferLists, ReceiveFlags);
}

VOID
NTAPI
NwifiProtocolSendNblComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG SendCompleteFlags)
{
    PNWIFI_ADAPTER Adapter = (PNWIFI_ADAPTER)ProtocolBindingContext;

    NwifiSendCompleteFromLower(Adapter, NetBufferLists, SendCompleteFlags);
}
