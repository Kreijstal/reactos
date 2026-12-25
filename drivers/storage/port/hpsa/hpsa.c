/*
 * PROJECT:     ReactOS HP Smart Array (CISS) Storport Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver entry, Storport callbacks, interrupt and timer
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * HP Smart Array controllers (Gen6 P410 to Gen9 P840, first of all the
 * Gen8 P420i, PCI 103C:323B) speak CISS: commands are blocks in host
 * memory whose address is written to the request port, and completed tags
 * come back through a FIFO (simple transport) or a ring in host memory
 * (performant transport).  The firmware presents every logical volume as a
 * SCSI disk addressed by an 8-byte LUN; here they become LUNs 0..n-1 of
 * bus 0, target 0, and their CDBs pass through unchanged.
 *
 * Written from the Open CISS specification and the behaviour of the Linux
 * hpsa driver, which is GPL-2.0-only and is not copied here.
 */

#include "hpsa.h"

#define NDEBUG
#include <debug.h>

static VOID NTAPI HpsaTimer(_In_ PVOID DeviceExtension);
static VOID NTAPI HpsaCompletionDpc(_In_ PSTOR_DPC Dpc, _In_ PVOID DeviceExtension,
                                    _In_opt_ PVOID SystemArgument1, _In_opt_ PVOID SystemArgument2);

static
VOID
HpsaArmTimer(
    _In_ PHPSA_ADAPTER Adapter)
{
    StorPortNotification(RequestTimerCall, Adapter, HpsaTimer,
                         Adapter->Polling ? HPSA_TIMER_POLL_US : HPSA_TIMER_SLOW_US);
}


ULONG
NTAPI
HpsaFindAdapter(
    _In_ PVOID DeviceExtension,
    _In_ PVOID HwContext,
    _In_ PVOID BusInformation,
    _In_ PCHAR ArgumentString,
    _Inout_ PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    _In_ PBOOLEAN Again)
{
    PHPSA_ADAPTER Adapter = DeviceExtension;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(ArgumentString);

    *Again = FALSE;
    RtlZeroMemory(Adapter, sizeof(*Adapter));
    KeInitializeSpinLock(&Adapter->Lock);
    InitializeListHead(&Adapter->FreeList);
    Adapter->DumpMode = (ConfigInfo->DumpMode != 0);

    if (!HpsaFindController(Adapter, ConfigInfo))
        return SP_RETURN_NOT_FOUND;

    /* Decided here: the DMA adapter behind the uncached extension is sized from it */
    Adapter->ChainedSg = Adapter->MaxSgController > 512;
    Adapter->MaxSg = Adapter->ChainedSg ? HPSA_MAX_SG_CHAINED : HPSA_MAX_SG_PLAIN;

    ConfigInfo->NumberOfBuses = 1;
    ConfigInfo->MaximumNumberOfTargets = 1;
    ConfigInfo->MaximumNumberOfLogicalUnits = HPSA_MAX_VOLUMES;
    ConfigInfo->ScatterGather = TRUE;
    ConfigInfo->Master = TRUE;
    ConfigInfo->CachesData = TRUE;
    ConfigInfo->AlignmentMask = sizeof(ULONG) - 1;
    ConfigInfo->MapBuffers = STOR_MAP_NON_READ_WRITE_BUFFERS;
    ConfigInfo->SynchronizationModel = StorSynchronizeFullDuplex;
    ConfigInfo->ResetTargetSupported = FALSE;
    ConfigInfo->NumberOfPhysicalBreaks = Adapter->MaxSg - 1;
    ConfigInfo->MaximumTransferLength = (Adapter->MaxSg - 1) * PAGE_SIZE;

    /* Data SG entries are 64-bit; command blocks and the reply ring are kept below 4 GB */
    if (ConfigInfo->Dma64BitAddresses == SCSI_DMA64_SYSTEM_SUPPORTED)
        ConfigInfo->Dma64BitAddresses = SCSI_DMA64_MINIPORT_FULL64BIT_SUPPORTED;

    /* Storport reports Latched when it granted MSI */
    if (ConfigInfo->InterruptMode == Latched)
    {
        ConfigInfo->HwMSInterruptRoutine = HpsaMessageInterrupt;
        ConfigInfo->InterruptSynchronizationMode = InterruptSynchronizePerMessage;
        Adapter->MessageInterrupts = TRUE;
        Adapter->HaveInterrupt = TRUE;
    }
    else
    {
        ConfigInfo->InterruptSynchronizationMode = InterruptSynchronizeAll;
        Adapter->HaveInterrupt = (ConfigInfo->BusInterruptLevel != 0 ||
                                  ConfigInfo->BusInterruptVector != 0);
    }

    StorPortInitializeDpc(Adapter, &Adapter->CompletionDpc, HpsaCompletionDpc);

    if (!HpsaStartController(Adapter, ConfigInfo))
    {
        Adapter->State = HpsaAdapterFailed;
        return SP_RETURN_ERROR;
    }

    ConfigInfo->MaxNumberOfIO = Adapter->CommandCount - HPSA_RESERVED_COMMANDS;
    ConfigInfo->MaxIOsPerLun = ConfigInfo->MaxNumberOfIO;
    ConfigInfo->InitialLunQueueDepth = ConfigInfo->MaxNumberOfIO;

    DPRINT1("HPSA: %s ready: %lu volume(s), %s transport, %lu commands, %lu SG entries%s, %s\n",
            Adapter->ProductName, Adapter->VolumeCount,
            Adapter->Performant ? "performant" : "simple", Adapter->CommandCount,
            Adapter->MaxSg, Adapter->ChainedSg ? " (chained)" : "",
            Adapter->MessageInterrupts ? "MSI" :
            (Adapter->HaveInterrupt ? "line interrupt" : "no interrupt"));

    return SP_RETURN_FOUND;
}


BOOLEAN
NTAPI
HpsaInitialize(
    _In_ PVOID DeviceExtension)
{
    PHPSA_ADAPTER Adapter = DeviceExtension;

    Adapter->State = HpsaAdapterRunning;
    Adapter->HeartbeatChanged = HpsaNow();
    Adapter->LastHeartbeat = HpsaReadConfig(Adapter, &Adapter->Config->Heartbeat);

    if (!Adapter->HaveInterrupt)
    {
        DPRINT1("HPSA: no interrupt assigned, polling for completions\n");
        Adapter->Polling = TRUE;
    }

    HpsaSetInterruptMask(Adapter, TRUE);
    HpsaArmTimer(Adapter);
    return TRUE;
}


BOOLEAN
NTAPI
HpsaStartIo(
    _In_ PVOID DeviceExtension,
    _In_ PSCSI_REQUEST_BLOCK Srb)
{
    PHPSA_ADAPTER Adapter = DeviceExtension;
    BOOLEAN Result;

    KeAcquireSpinLockAtDpcLevel(&Adapter->Lock);
    Result = HpsaStartSrb(Adapter, Srb);
    KeReleaseSpinLockFromDpcLevel(&Adapter->Lock);

    return Result;
}


/**
 * @brief Line interrupt: if it is ours, mask it and leave the work to the DPC.
 */
BOOLEAN
NTAPI
HpsaInterrupt(
    _In_ PVOID DeviceExtension)
{
    PHPSA_ADAPTER Adapter = DeviceExtension;
    ULONG Status;

    if (Adapter->Registers == NULL || Adapter->InterruptsMasked ||
        Adapter->State == HpsaAdapterResetting)
    {
        return FALSE;
    }

    Status = HpsaRead(Adapter, CISS_REG_INTR_STATUS);
    if (Adapter->Performant)
    {
        if (Status == 0 || Status == 0xFFFFFFFF ||
            !(HpsaRead(Adapter, CISS_REG_OUTDB_STATUS) & CISS_OUTDB_PERF_BIT))
        {
            return FALSE;
        }
    }
    else if (Status == 0xFFFFFFFF || !(Status & CISS_SIMPLE_INTR_PENDING))
    {
        return FALSE;
    }

    HpsaSetInterruptMask(Adapter, FALSE);
    if (Adapter->InterruptCount++ == 0)
        DPRINT1("HPSA: first interrupt (line)\n");
    StorPortIssueDpc(Adapter, &Adapter->CompletionDpc, NULL, NULL);
    return TRUE;
}


BOOLEAN
NTAPI
HpsaMessageInterrupt(
    _In_ PVOID DeviceExtension,
    _In_ ULONG MessageId)
{
    PHPSA_ADAPTER Adapter = DeviceExtension;

    UNREFERENCED_PARAMETER(MessageId);

    if (Adapter->Registers == NULL || Adapter->State == HpsaAdapterResetting)
        return FALSE;

    HpsaSetInterruptMask(Adapter, FALSE);
    if (Adapter->InterruptCount++ == 0)
        DPRINT1("HPSA: first interrupt (MSI)\n");
    StorPortIssueDpc(Adapter, &Adapter->CompletionDpc, NULL, NULL);
    return TRUE;
}


static
VOID
NTAPI
HpsaCompletionDpc(
    _In_ PSTOR_DPC Dpc,
    _In_ PVOID DeviceExtension,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PHPSA_ADAPTER Adapter = DeviceExtension;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    KeAcquireSpinLockAtDpcLevel(&Adapter->Lock);
    if (Adapter->State == HpsaAdapterRunning)
    {
        HpsaDrainCompletions(Adapter);
        HpsaSetInterruptMask(Adapter, TRUE);
        /* Anything that came in before the unmask raised no interrupt */
        HpsaDrainCompletions(Adapter);
    }
    KeReleaseSpinLockFromDpcLevel(&Adapter->Lock);
}


/**
 * @brief Runs every second, or every 10 ms while completions have to be polled for.
 */
static
VOID
NTAPI
HpsaTimer(
    _In_ PVOID DeviceExtension)
{
    PHPSA_ADAPTER Adapter = DeviceExtension;
    ULONG Found = 0;

    KeAcquireSpinLockAtDpcLevel(&Adapter->Lock);

    if (Adapter->State == HpsaAdapterRunning)
    {
        Found = HpsaDrainCompletions(Adapter);
        Adapter->PolledCompletions += Found;

        /*
         * Completions sitting in the queue while no interrupt came for a whole
         * period, three periods running: the interrupt is not reaching us.
         */
        if (!Adapter->Polling)
        {
            if (Found && Adapter->InterruptCount == Adapter->LastInterruptCount)
            {
                if (++Adapter->PollHits >= 3)
                {
                    DPRINT1("HPSA: completions raise no interrupt (%lu seen), polling every %u ms\n",
                            Adapter->InterruptCount, HPSA_TIMER_POLL_US / 1000);
                    Adapter->Polling = TRUE;
                }
            }
            else
            {
                Adapter->PollHits = 0;
            }
        }
        Adapter->LastInterruptCount = Adapter->InterruptCount;
    }

    /* Timeouts are checked once a second even while polling fast */
    if (!Adapter->Polling || ++Adapter->SlowTicks >= HPSA_TIMER_SLOW_US / HPSA_TIMER_POLL_US)
    {
        Adapter->SlowTicks = 0;
        HpsaCheckTimeouts(Adapter);
    }

    KeReleaseSpinLockFromDpcLevel(&Adapter->Lock);

    if (Adapter->State != HpsaAdapterStopped)
        HpsaArmTimer(Adapter);
}


BOOLEAN
NTAPI
HpsaResetBus(
    _In_ PVOID DeviceExtension,
    _In_ ULONG PathId)
{
    PHPSA_ADAPTER Adapter = DeviceExtension;
    KIRQL OldIrql;
    ULONG Index;

    UNREFERENCED_PARAMETER(PathId);

    DPRINT1("HPSA: bus reset requested\n");
    if (Adapter->DumpMode)
        return TRUE;

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
    for (Index = 0; Index < HPSA_MAX_VOLUMES; Index++)
    {
        ULONG C;

        if (!Adapter->Volumes[Index].Present || Adapter->Volumes[Index].ResetPending)
            continue;

        /* Everything outstanding on the LUN is given back once its reset is done */
        for (C = 0; C < Adapter->CommandCount; C++)
        {
            if (Adapter->Commands[C].State == HpsaCommandActive &&
                Adapter->Commands[C].Kind == HpsaKindScsi &&
                Adapter->Commands[C].Lun == Index)
            {
                Adapter->Commands[C].TimedOut = TRUE;
            }
        }
        HpsaStartLunReset(Adapter, (UCHAR)Index, NULL);
    }
    KeReleaseSpinLock(&Adapter->Lock, OldIrql);

    return TRUE;
}


SCSI_ADAPTER_CONTROL_STATUS
NTAPI
HpsaAdapterControl(
    _In_ PVOID DeviceExtension,
    _In_ SCSI_ADAPTER_CONTROL_TYPE ControlType,
    _In_ PVOID Parameters)
{
    PHPSA_ADAPTER Adapter = DeviceExtension;
    PSCSI_SUPPORTED_CONTROL_TYPE_LIST List;

    switch (ControlType)
    {
        case ScsiQuerySupportedControlTypes:
            List = Parameters;
            if (List->MaxControlType > ScsiStopAdapter)
                List->SupportedTypeList[ScsiStopAdapter] = TRUE;
            if (List->MaxControlType > ScsiRestartAdapter)
                List->SupportedTypeList[ScsiRestartAdapter] = TRUE;
            return ScsiAdapterControlSuccess;

        case ScsiStopAdapter:
            /* Power down or removal: the write cache goes to the disks first */
            if (Adapter->State == HpsaAdapterRunning && KeGetCurrentIrql() <= DISPATCH_LEVEL)
            {
                DPRINT1("HPSA: adapter stop, flushing the controller cache\n");
                if (!HpsaFlushCachePolled(Adapter))
                    DPRINT1("HPSA: cache flush on stop failed\n");
            }
            HpsaSetInterruptMask(Adapter, FALSE);
            Adapter->State = HpsaAdapterStopped;
            return ScsiAdapterControlSuccess;

        case ScsiRestartAdapter:
            if (!HpsaWaitForReady(Adapter, HPSA_READY_TIMEOUT_MS) || !HpsaEnterTransport(Adapter))
            {
                Adapter->State = HpsaAdapterFailed;
                return ScsiAdapterControlUnsuccessful;
            }
            HpsaFailOutstanding(Adapter, SRB_STATUS_BUS_RESET);
            Adapter->State = HpsaAdapterRunning;
            HpsaSetInterruptMask(Adapter, TRUE);
            HpsaArmTimer(Adapter);
            return ScsiAdapterControlSuccess;

        default:
            return ScsiAdapterControlUnsuccessful;
    }
}


SCSI_UNIT_CONTROL_STATUS
NTAPI
HpsaUnitControl(
    _In_ PVOID DeviceExtension,
    _In_ SCSI_UNIT_CONTROL_TYPE ControlType,
    _In_ PVOID Parameters)
{
    PSCSI_SUPPORTED_CONTROL_TYPE_LIST List;

    UNREFERENCED_PARAMETER(DeviceExtension);

    switch (ControlType)
    {
        case ScsiQuerySupportedUnitControlTypes:
            List = Parameters;
            if (List->MaxControlType > ScsiUnitStart)
                List->SupportedTypeList[ScsiUnitStart] = TRUE;
            if (List->MaxControlType > ScsiUnitRemove)
                List->SupportedTypeList[ScsiUnitRemove] = TRUE;
            return ScsiUnitControlSuccess;

        case ScsiUnitStart:
        case ScsiUnitRemove:
            return ScsiUnitControlSuccess;

        default:
            return ScsiUnitControlNotSupported;
    }
}


NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    HW_INITIALIZATION_DATA InitData;

    RtlZeroMemory(&InitData, sizeof(InitData));
    InitData.HwInitializationDataSize = sizeof(InitData);
    InitData.AdapterInterfaceType = PCIBus;
    InitData.HwFindAdapter = HpsaFindAdapter;
    InitData.HwInitialize = HpsaInitialize;
    InitData.HwStartIo = HpsaStartIo;
    InitData.HwInterrupt = HpsaInterrupt;
    InitData.HwResetBus = HpsaResetBus;
    InitData.HwAdapterControl = HpsaAdapterControl;
    InitData.HwUnitControl = HpsaUnitControl;
    InitData.DeviceExtensionSize = sizeof(HPSA_ADAPTER);
    InitData.SrbExtensionSize = sizeof(ULONG);
    InitData.NumberOfAccessRanges = PCI_TYPE0_ADDRESSES;
    InitData.MapBuffers = STOR_MAP_NON_READ_WRITE_BUFFERS;
    InitData.TaggedQueuing = TRUE;
    InitData.AutoRequestSense = TRUE;
    InitData.MultipleRequestPerLu = TRUE;
    InitData.NeedPhysicalAddresses = TRUE;
    InitData.SrbTypeFlags = SRB_TYPE_FLAG_STORAGE_REQUEST_BLOCK;
    InitData.AddressTypeFlags = ADDRESS_TYPE_FLAG_BTL8;
    InitData.FeatureSupport = STOR_FEATURE_DEVICE_NAME_NO_SUFFIX;

    return StorPortInitialize(DriverObject, RegistryPath, &InitData, NULL);
}
