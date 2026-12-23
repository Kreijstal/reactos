/*
 * PROJECT:     ReactOS Intel I225/I226 Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     NDIS 6.20 miniport: initialization, interrupt and link
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "igc.h"

#define NDEBUG
#include <debug.h>

static NDIS_HANDLE IgcDriverHandle;

VOID
IgcStall(ULONG Microseconds)
{
    KeStallExecutionProcessor(Microseconds);
}

VOID
IgcSleep(ULONG Milliseconds)
{
    NdisMSleep(Milliseconds * 1000);
}

static VOID
IgcLockHardware(
    _In_ PIGC_ADAPTER Adapter)
{
    KeWaitForSingleObject(&Adapter->HwMutex, Executive, KernelMode, FALSE, NULL);
}

static VOID
IgcUnlockHardware(
    _In_ PIGC_ADAPTER Adapter)
{
    KeSetEvent(&Adapter->HwMutex, IO_NO_INCREMENT, FALSE);
}

/* INTERRUPT ******************************************************************/

static BOOLEAN NTAPI
IgcInterrupt(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _Out_ PBOOLEAN QueueDefaultInterruptDpc,
    _Out_ PULONG TargetProcessors)
{
    PIGC_ADAPTER Adapter = MiniportInterruptContext;
    ULONG Causes;

    *QueueDefaultInterruptDpc = FALSE;
    *TargetProcessors = 0;

    /* All ones: the device is gone or sleeps. MSI-X is for us in any case. */
    Causes = IgcRead(&Adapter->Hw, IGC_ICR);
    if (Causes == 0xFFFFFFFF)
        return FALSE;
    if (!Adapter->Hw.MsiX && !(Causes & IGC_ICR_INT_ASSERTED))
        return FALSE;

    InterlockedOr(&Adapter->PendingCauses, Causes);
    *QueueDefaultInterruptDpc = TRUE;
    return TRUE;
}

static VOID NTAPI
IgcInterruptDpc(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _In_ PVOID MiniportDpcContext,
    _In_ PVOID ReceiveThrottleParameters,
    _In_ PVOID NdisReserved2)
{
    PIGC_ADAPTER Adapter = MiniportInterruptContext;
    ULONG Causes = InterlockedExchange(&Adapter->PendingCauses, 0);

    UNREFERENCED_PARAMETER(MiniportDpcContext);
    UNREFERENCED_PARAMETER(ReceiveThrottleParameters);
    UNREFERENCED_PARAMETER(NdisReserved2);

    if (Causes & (IGC_ICR_LSC | IGC_ICR_RXSEQ | IGC_ICR_DRSTA))
    {
        /* Asking the PHY takes long, and so does a reset */
        InterlockedExchange(&Adapter->CheckLink, TRUE);
        if (Causes & IGC_ICR_DRSTA)
            InterlockedExchange(&Adapter->ResetNeeded, TRUE);
        KeSetEvent(&Adapter->ThreadEvent, IO_NO_INCREMENT, FALSE);
    }

    IgcProcessQueues(Adapter);
}

static VOID NTAPI
IgcDisableInterrupt(
    _In_ NDIS_HANDLE MiniportInterruptContext)
{
    PIGC_ADAPTER Adapter = MiniportInterruptContext;

    IgcHwDisableInterrupts(&Adapter->Hw);
}

static VOID NTAPI
IgcEnableInterrupt(
    _In_ NDIS_HANDLE MiniportInterruptContext)
{
    PIGC_ADAPTER Adapter = MiniportInterruptContext;

    if (Adapter->Ready)
        IgcHwEnableInterrupts(&Adapter->Hw);
}

/* Tells whether the bus driver enabled MSI-X, rather than MSI */
static BOOLEAN
IgcIsMsiXEnabled(
    _In_ PIGC_ADAPTER Adapter)
{
    USHORT Header, Control = 0;
    UCHAR Offset = 0;
    ULONG i;

    NdisMGetBusData(Adapter->MiniportHandle, PCI_WHICHSPACE_CONFIG,
                    FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.CapabilitiesPtr),
                    &Offset, sizeof(Offset));
    for (i = 0; i < 48 && (Offset & ~3) >= PCI_COMMON_HDR_LENGTH; i++)
    {
        Offset &= ~3;
        Header = 0;
        NdisMGetBusData(Adapter->MiniportHandle, PCI_WHICHSPACE_CONFIG,
                        Offset, &Header, sizeof(Header));
        if ((UCHAR)Header == PCI_CAPABILITY_ID_MSIX)
        {
            NdisMGetBusData(Adapter->MiniportHandle, PCI_WHICHSPACE_CONFIG,
                            Offset + 2, &Control, sizeof(Control));
            return (Control & 0x8000) != 0;
        }
        Offset = (UCHAR)(Header >> 8);
    }
    return FALSE;
}

static NDIS_STATUS
IgcRegisterInterrupt(
    _In_ PIGC_ADAPTER Adapter)
{
    NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS Characteristics;
    NDIS_STATUS Status;
    BOOLEAN Message;

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_INTERRUPT;
    Characteristics.Header.Revision = NDIS_MINIPORT_INTERRUPT_REVISION_1;
    Characteristics.Header.Size = sizeof(Characteristics);
    Characteristics.InterruptHandler = IgcInterrupt;
    Characteristics.InterruptDpcHandler = IgcInterruptDpc;
    Characteristics.DisableInterruptHandler = IgcDisableInterrupt;
    Characteristics.EnableInterruptHandler = IgcEnableInterrupt;
    Characteristics.MsiSupported = TRUE;
    Characteristics.MsiSyncWithAllMessages = TRUE;

    Status = NdisMRegisterInterruptEx(Adapter->MiniportHandle,
                                      Adapter,
                                      &Characteristics,
                                      &Adapter->InterruptHandle);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    Message = Characteristics.InterruptType == NDIS_CONNECT_MESSAGE_BASED;
    Adapter->Hw.MsiX = Message && IgcIsMsiXEnabled(Adapter);
    DPRINT1("igc: interrupts by %s\n", Adapter->Hw.MsiX ? "MSI-X" : Message ? "MSI" : "line");
    return NDIS_STATUS_SUCCESS;
}

/* LINK ***********************************************************************/

static VOID
IgcIndicateLink(
    _In_ PIGC_ADAPTER Adapter)
{
    NDIS_STATUS_INDICATION Indication;
    NDIS_LINK_STATE State;
    PIGC_HW Hw = &Adapter->Hw;

    if (Hw->LinkUp == Adapter->IndicatedLinkUp &&
        (!Hw->LinkUp || Hw->Speed == Adapter->IndicatedSpeed))
    {
        return;
    }
    Adapter->IndicatedLinkUp = Hw->LinkUp;
    Adapter->IndicatedSpeed = Hw->Speed;

    RtlZeroMemory(&State, sizeof(State));
    State.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    State.Header.Revision = NDIS_LINK_STATE_REVISION_1;
    State.Header.Size = sizeof(State);
    if (Hw->LinkUp)
    {
        DPRINT1("igc: link up, %lu Mb/s, %s duplex\n",
                Hw->Speed, Hw->FullDuplex ? "full" : "half");
        State.MediaConnectState = MediaConnectStateConnected;
        State.MediaDuplexState = Hw->FullDuplex ? MediaDuplexStateFull : MediaDuplexStateHalf;
        State.XmitLinkSpeed = Hw->Speed * 1000000ULL;
    }
    else
    {
        DPRINT1("igc: link down\n");
        State.MediaConnectState = MediaConnectStateDisconnected;
        State.MediaDuplexState = MediaDuplexStateUnknown;
        State.XmitLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    }
    State.RcvLinkSpeed = State.XmitLinkSpeed;
    State.PauseFunctions = NdisPauseFunctionsSendAndReceive;

    RtlZeroMemory(&Indication, sizeof(Indication));
    Indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    Indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    Indication.Header.Size = sizeof(Indication);
    Indication.SourceHandle = Adapter->MiniportHandle;
    Indication.StatusCode = NDIS_STATUS_LINK_STATE;
    Indication.StatusBuffer = &State;
    Indication.StatusBufferSize = sizeof(State);
    NdisMIndicateStatusEx(Adapter->MiniportHandle, &Indication);
}

/* TRUE if frames wait that the device does not send */
static BOOLEAN
IgcIsTransmitterStuck(
    _In_ PIGC_ADAPTER Adapter)
{
    BOOLEAN Stuck = FALSE;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->TxLock, &OldIrql);
    if (Adapter->TxUsed == 0 || Adapter->TxTail != Adapter->StuckHead ||
        (IgcRead(&Adapter->Hw, IGC_STATUS) & IGC_STATUS_TXOFF))
    {
        Adapter->StuckHead = Adapter->TxTail;
        Adapter->StuckTicks = 0;
    }
    else if (++Adapter->StuckTicks >= 3)
    {
        Stuck = TRUE;
    }
    KeReleaseSpinLock(&Adapter->TxLock, OldIrql);
    return Stuck;
}

/* What the thread does every two seconds, and when an interrupt asks for it.
 * Called with HwMutex held, while the adapter runs. */
static VOID
IgcWatch(
    _In_ PIGC_ADAPTER Adapter)
{
    BOOLEAN Reset = InterlockedExchange(&Adapter->ResetNeeded, FALSE) != 0;
    BOOLEAN WasUp = Adapter->Hw.LinkUp;
    ULONG Status = IgcRead(&Adapter->Hw, IGC_STATUS);

    /* The device was removed */
    if (Status == 0xFFFFFFFF)
        return;

    /* It loses its state when it sleeps, or was stopped by IgcPause */
    if (!Adapter->Ready || Reset)
    {
        if (Reset)
            DPRINT1("igc: the device was reset\n");
        IgcStartDevice(Adapter);
        InterlockedExchange(&Adapter->CheckLink, TRUE);
    }

    if (InterlockedExchange(&Adapter->CheckLink, FALSE) || !WasUp || !(Status & IGC_STATUS_LU))
        IgcHwCheckLink(&Adapter->Hw);
    IgcHwUpdateStatistics(&Adapter->Hw);

    if (WasUp && !Adapter->Hw.LinkUp && Adapter->TxUsed != 0)
    {
        /* These will not be sent anymore */
        IgcStartDevice(Adapter);
    }
    else if (Adapter->Hw.LinkUp && IgcIsTransmitterStuck(Adapter))
    {
        DPRINT1("igc: the transmitter is stuck at %lu (head %lu, tail %lu), resetting\n",
                Adapter->TxTail, IgcRead(&Adapter->Hw, IGC_TDH(0)),
                IgcRead(&Adapter->Hw, IGC_TDT(0)));
        IgcStartDevice(Adapter);
    }

    /* As Linux does, in case an interrupt got lost */
    IgcHwTriggerInterrupt(&Adapter->Hw);
}

static VOID NTAPI
IgcThread(
    _In_ PVOID Context)
{
    PIGC_ADAPTER Adapter = Context;
    LARGE_INTEGER Interval;

    Interval.QuadPart = -2 * 10000000LL;
    for (;;)
    {
        KeWaitForSingleObject(&Adapter->ThreadEvent, Executive, KernelMode, FALSE, &Interval);
        if (Adapter->ThreadStop)
            break;

        IgcLockHardware(Adapter);
        if (Adapter->Running)
        {
            IgcWatch(Adapter);
            IgcIndicateLink(Adapter);
        }
        IgcUnlockHardware(Adapter);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NDIS_STATUS
IgcStartThread(
    _In_ PIGC_ADAPTER Adapter)
{
    HANDLE Handle;
    NTSTATUS Status;

    Status = PsCreateSystemThread(&Handle, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                  IgcThread, Adapter);
    if (!NT_SUCCESS(Status))
        return NDIS_STATUS_RESOURCES;

    Status = ObReferenceObjectByHandle(Handle, THREAD_ALL_ACCESS, NULL, KernelMode,
                                       (PVOID *)&Adapter->Thread, NULL);
    ASSERT(NT_SUCCESS(Status));
    ZwClose(Handle);
    return NDIS_STATUS_SUCCESS;
}

/* MINIPORT *******************************************************************/

static NDIS_STATUS
IgcMapRegisters(
    _In_ PIGC_ADAPTER Adapter,
    _In_opt_ PNDIS_RESOURCE_LIST Resources)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Resource;
    ULONG i;

    for (i = 0; Resources != NULL && i < Resources->Count; i++)
    {
        /* The other one is the MSI-X table, which is smaller */
        Resource = &Resources->PartialDescriptors[i];
        if (Resource->Type != CmResourceTypeMemory ||
            Resource->u.Memory.Length < IGC_REGISTER_LENGTH)
        {
            continue;
        }

        Adapter->Hw.Registers = MmMapIoSpace(Resource->u.Memory.Start,
                                             Resource->u.Memory.Length,
                                             MmNonCached);
        Adapter->RegisterLength = Resource->u.Memory.Length;
        return Adapter->Hw.Registers ? NDIS_STATUS_SUCCESS : NDIS_STATUS_RESOURCES;
    }
    return NDIS_STATUS_RESOURCE_CONFLICT;
}

static NDIS_STATUS
IgcSetAttributes(
    _In_ PIGC_ADAPTER Adapter)
{
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES General;

    RtlZeroMemory(&General, sizeof(General));
    General.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    General.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    General.Header.Size = sizeof(General);
    General.MediaType = NdisMedium802_3;
    General.PhysicalMediumType = NdisPhysicalMedium802_3;
    General.MtuSize = IGC_MTU;
    General.MaxXmitLinkSpeed = IGC_MAX_LINK_SPEED;
    General.MaxRcvLinkSpeed = IGC_MAX_LINK_SPEED;
    General.XmitLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    General.RcvLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    General.MediaConnectState = MediaConnectStateDisconnected;
    General.MediaDuplexState = MediaDuplexStateUnknown;
    General.LookaheadSize = IGC_MTU;
    General.MacOptions = IGC_MAC_OPTIONS;
    General.SupportedPacketFilters = IGC_SUPPORTED_FILTERS;
    General.MaxMulticastListSize = IGC_MAX_MULTICAST;
    General.MacAddressLength = IGC_MAC_LENGTH;
    RtlCopyMemory(General.PermanentMacAddress, Adapter->PermanentAddress, IGC_MAC_LENGTH);
    RtlCopyMemory(General.CurrentMacAddress, Adapter->Hw.MacAddress, IGC_MAC_LENGTH);
    General.AccessType = NET_IF_ACCESS_BROADCAST;
    General.DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    General.ConnectionType = NET_IF_CONNECTION_DEDICATED;
    General.IfType = IF_TYPE_ETHERNET_CSMACD;
    General.IfConnectorPresent = TRUE;
    General.SupportedStatistics = NDIS_STATISTICS_XMIT_OK_SUPPORTED |
                                  NDIS_STATISTICS_RCV_OK_SUPPORTED |
                                  NDIS_STATISTICS_XMIT_ERROR_SUPPORTED |
                                  NDIS_STATISTICS_RCV_ERROR_SUPPORTED |
                                  NDIS_STATISTICS_RCV_NO_BUFFER_SUPPORTED |
                                  NDIS_STATISTICS_GEN_STATISTICS_SUPPORTED;
    General.SupportedPauseFunctions = NdisPauseFunctionsSendAndReceive;
    General.SupportedOidList = (PNDIS_OID)IgcSupportedOids;
    General.SupportedOidListLength = IgcSupportedOidsLength;

    return NdisMSetMiniportAttributes(Adapter->MiniportHandle,
                                      (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&General);
}

/* Undoes as much of IgcInitializeEx as was done */
static VOID
IgcDestroyAdapter(
    _In_ PIGC_ADAPTER Adapter)
{
    if (Adapter->Thread != NULL)
    {
        Adapter->ThreadStop = TRUE;
        KeSetEvent(&Adapter->ThreadEvent, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(Adapter->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Adapter->Thread);
    }

    if (Adapter->Hw.Registers != NULL)
    {
        IgcStopDataPath(Adapter);
        IgcHwStop(&Adapter->Hw);
        IgcFlushTransmits(Adapter, NDIS_STATUS_PAUSED);
    }
    if (Adapter->InterruptHandle != NULL)
        NdisMDeregisterInterruptEx(Adapter->InterruptHandle);
    IgcFreeMemory(Adapter);
    if (Adapter->Hw.Registers != NULL)
        MmUnmapIoSpace((PVOID)Adapter->Hw.Registers, Adapter->RegisterLength);
    ExFreePoolWithTag(Adapter, IGC_TAG);
}

static NDIS_STATUS NTAPI
IgcInitializeEx(
    _In_ NDIS_HANDLE MiniportAdapterHandle,
    _In_ NDIS_HANDLE MiniportDriverContext,
    _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters)
{
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES Registration;
    PIGC_ADAPTER Adapter;
    NDIS_STATUS Status;

    UNREFERENCED_PARAMETER(MiniportDriverContext);

    Adapter = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Adapter), IGC_TAG);
    if (Adapter == NULL)
        return NDIS_STATUS_RESOURCES;
    RtlZeroMemory(Adapter, sizeof(*Adapter));

    Adapter->MiniportHandle = MiniportAdapterHandle;
    Adapter->Lookahead = IGC_MTU;
    KeInitializeSpinLock(&Adapter->TxLock);
    KeInitializeSpinLock(&Adapter->RxLock);
    KeInitializeEvent(&Adapter->HwMutex, SynchronizationEvent, TRUE);
    KeInitializeEvent(&Adapter->ThreadEvent, SynchronizationEvent, FALSE);

    RtlZeroMemory(&Registration, sizeof(Registration));
    Registration.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    Registration.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    Registration.Header.Size = sizeof(Registration);
    Registration.MiniportAdapterContext = Adapter;
    Registration.AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE |
                                  NDIS_MINIPORT_ATTRIBUTES_BUS_MASTER |
                                  NDIS_MINIPORT_ATTRIBUTES_SURPRISE_REMOVE_OK;
    Registration.InterfaceType = NdisInterfacePci;
    Status = NdisMSetMiniportAttributes(MiniportAdapterHandle,
                                        (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&Registration);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Status = IgcMapRegisters(Adapter, MiniportInitParameters->AllocatedResources);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    if (!IgcHwInitialize(&Adapter->Hw))
    {
        DPRINT1("igc: the device does not work, status 0x%08lx, address %02x-%02x-%02x-%02x-%02x-%02x\n",
                IgcRead(&Adapter->Hw, IGC_STATUS),
                Adapter->Hw.MacAddress[0], Adapter->Hw.MacAddress[1], Adapter->Hw.MacAddress[2],
                Adapter->Hw.MacAddress[3], Adapter->Hw.MacAddress[4], Adapter->Hw.MacAddress[5]);
        Status = NDIS_STATUS_HARD_ERRORS;
        goto Failure;
    }
    RtlCopyMemory(Adapter->PermanentAddress, Adapter->Hw.MacAddress, IGC_MAC_LENGTH);

    Status = IgcAllocateMemory(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;
    Adapter->Hw.TxRing = Adapter->TxRingAddress.QuadPart;
    Adapter->Hw.TxCount = IGC_TX_COUNT;
    Adapter->Hw.RxRing = Adapter->RxRingAddress.QuadPart;
    Adapter->Hw.RxCount = IGC_RX_COUNT;

    Status = IgcSetAttributes(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Status = IgcRegisterInterrupt(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    /* The thread starts the device once NDIS lets the adapter run */
    Status = IgcStartThread(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    DPRINT1("igc: %02x-%02x-%02x-%02x-%02x-%02x, PHY 0x%08lx\n",
            Adapter->Hw.MacAddress[0], Adapter->Hw.MacAddress[1], Adapter->Hw.MacAddress[2],
            Adapter->Hw.MacAddress[3], Adapter->Hw.MacAddress[4], Adapter->Hw.MacAddress[5],
            Adapter->Hw.PhyId);
    return NDIS_STATUS_SUCCESS;

Failure:
    DPRINT1("igc: initialization failed, 0x%08x\n", Status);
    IgcDestroyAdapter(Adapter);
    return Status;
}

static NDIS_STATUS NTAPI
IgcPause(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters)
{
    PIGC_ADAPTER Adapter = MiniportAdapterContext;
    ULONG i;

    UNREFERENCED_PARAMETER(PauseParameters);

    /* No new frames from now on */
    IgcLockHardware(Adapter);
    Adapter->Running = FALSE;

    /* Let the device send what it has */
    for (i = 0; i < 50 && Adapter->Ready && Adapter->Hw.LinkUp &&
                (Adapter->TxUsed != 0 || Adapter->TxPending.Head != NULL); i++)
    {
        IgcSleep(10);
    }

    IgcStopDataPath(Adapter);
    IgcHwStop(&Adapter->Hw);
    IgcFlushTransmits(Adapter, NDIS_STATUS_PAUSED);
    IgcUnlockHardware(Adapter);

    /* The protocols have to give all frames back */
    for (i = 1; *(volatile ULONG *)&Adapter->RxIndicated != 0; i++)
    {
        IgcSleep(10);
        if (i % 500 == 0)
            DPRINT1("igc: still waiting for %lu received frames\n", Adapter->RxIndicated);
    }
    return NDIS_STATUS_SUCCESS;
}

/* May be called at DISPATCH_LEVEL when the system wakes up */
static NDIS_STATUS NTAPI
IgcRestart(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters)
{
    PIGC_ADAPTER Adapter = MiniportAdapterContext;

    UNREFERENCED_PARAMETER(RestartParameters);

    Adapter->Running = TRUE;
    KeSetEvent(&Adapter->ThreadEvent, IO_NO_INCREMENT, FALSE);
    return NDIS_STATUS_SUCCESS;
}

static VOID NTAPI
IgcHaltEx(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_HALT_ACTION HaltAction)
{
    PIGC_ADAPTER Adapter = MiniportAdapterContext;

    UNREFERENCED_PARAMETER(HaltAction);

    ASSERT(!Adapter->Running);
    IgcDestroyAdapter(Adapter);
}

/* Called at any IRQL: the system goes down, or crashed */
static VOID NTAPI
IgcShutdownEx(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_SHUTDOWN_ACTION ShutdownAction)
{
    PIGC_ADAPTER Adapter = MiniportAdapterContext;

    UNREFERENCED_PARAMETER(ShutdownAction);

    Adapter->Running = FALSE;
    Adapter->Ready = FALSE;
    IgcHwQuiesce(&Adapter->Hw);
}

static VOID NTAPI
IgcDevicePnPEventNotify(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_DEVICE_PNP_EVENT NetDevicePnPEvent)
{
    /* Reading a removed device gives all ones, which every user copes with */
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(NetDevicePnPEvent);
}

static VOID NTAPI
IgcUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);

    NdisMDeregisterMiniportDriver(IgcDriverHandle);
}

NTSTATUS NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS Characteristics;

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    Characteristics.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    Characteristics.Header.Size = sizeof(Characteristics);
    Characteristics.MajorNdisVersion = 6;
    Characteristics.MinorNdisVersion = 20;
    Characteristics.MajorDriverVersion = 1;
    Characteristics.MinorDriverVersion = 0;
    Characteristics.InitializeHandlerEx = IgcInitializeEx;
    Characteristics.HaltHandlerEx = IgcHaltEx;
    Characteristics.UnloadHandler = IgcUnload;
    Characteristics.PauseHandler = IgcPause;
    Characteristics.RestartHandler = IgcRestart;
    Characteristics.OidRequestHandler = IgcOidRequest;
    Characteristics.CancelOidRequestHandler = IgcCancelOidRequest;
    Characteristics.SendNetBufferListsHandler = IgcSendNetBufferLists;
    Characteristics.ReturnNetBufferListsHandler = IgcReturnNetBufferLists;
    Characteristics.CancelSendHandler = IgcCancelSend;
    Characteristics.DevicePnPEventNotifyHandler = IgcDevicePnPEventNotify;
    Characteristics.ShutdownHandlerEx = IgcShutdownEx;

    return NdisMRegisterMiniportDriver(DriverObject,
                                       RegistryPath,
                                       NULL,
                                       &Characteristics,
                                       &IgcDriverHandle);
}
