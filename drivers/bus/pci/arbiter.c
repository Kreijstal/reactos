/*
 * PROJECT:     ReactOS PCI bus driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     I/O and memory arbiters of the secondary bus of a PCI-to-PCI bridge
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * A PCI-to-PCI bridge forwards to its secondary bus only the ranges of its
 * I/O, memory and prefetchable memory windows. The bridge asks its parent
 * for the windows (PdoQueryResourceRequirements), and the FDO of its
 * secondary bus arbitrates the devices behind it inside them, like Windows'
 * pci.sys does: the windows reach the FDO as the bridge's start resources,
 * marked with the window decode flag, and seed one arbiter per resource type.
 * The PnP manager asks the bus for these arbiters (IRP_MN_QUERY_INTERFACE,
 * GUID_ARBITER_INTERFACE_STANDARD) for every requirement of a child.
 */

#include "pci.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS *****************************************************************/

static
NTSTATUS
NTAPI
PciArbPortUnpackRequirement(
    _In_ PIO_RESOURCE_DESCRIPTOR Descriptor,
    _Out_ PUINT64 Minimum,
    _Out_ PUINT64 Maximum,
    _Out_ PUINT64 Length,
    _Out_ PUINT64 Alignment)
{
    if (Descriptor->Type != CmResourceTypePort)
        return STATUS_INVALID_PARAMETER;

    *Minimum = (UINT64)Descriptor->u.Port.MinimumAddress.QuadPart;
    *Maximum = (UINT64)Descriptor->u.Port.MaximumAddress.QuadPart;
    *Length = Descriptor->u.Port.Length;
    *Alignment = Descriptor->u.Port.Alignment ? Descriptor->u.Port.Alignment : 1;
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
PciArbPortPackResource(
    _In_ PIO_RESOURCE_DESCRIPTOR Descriptor,
    _In_ UINT64 Start,
    _Out_ PCM_PARTIAL_RESOURCE_DESCRIPTOR Resource)
{
    if (Descriptor->Type != CmResourceTypePort)
        return STATUS_INVALID_PARAMETER;

    Resource->Type = CmResourceTypePort;
    Resource->Flags = Descriptor->Flags;
    Resource->ShareDisposition = Descriptor->ShareDisposition;
    Resource->u.Port.Start.QuadPart = (LONGLONG)Start;
    Resource->u.Port.Length = Descriptor->u.Port.Length;
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
PciArbPortUnpackResource(
    _In_ PCM_PARTIAL_RESOURCE_DESCRIPTOR Resource,
    _Out_ PUINT64 Start,
    _Out_ PUINT64 Length)
{
    if (Resource->Type != CmResourceTypePort)
        return STATUS_INVALID_PARAMETER;

    *Start = (UINT64)Resource->u.Port.Start.QuadPart;
    *Length = Resource->u.Port.Length;
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
PciArbMemoryUnpackRequirement(
    _In_ PIO_RESOURCE_DESCRIPTOR Descriptor,
    _Out_ PUINT64 Minimum,
    _Out_ PUINT64 Maximum,
    _Out_ PUINT64 Length,
    _Out_ PUINT64 Alignment)
{
    if (Descriptor->Type != CmResourceTypeMemory &&
        Descriptor->Type != CmResourceTypeMemoryLarge)
    {
        return STATUS_INVALID_PARAMETER;
    }

    *Length = RtlIoDecodeMemIoResource(Descriptor, Alignment, Minimum, Maximum);
    if (*Alignment == 0)
        *Alignment = 1;
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
PciArbMemoryPackResource(
    _In_ PIO_RESOURCE_DESCRIPTOR Descriptor,
    _In_ UINT64 Start,
    _Out_ PCM_PARTIAL_RESOURCE_DESCRIPTOR Resource)
{
    if (Descriptor->Type != CmResourceTypeMemory &&
        Descriptor->Type != CmResourceTypeMemoryLarge)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* The flags say how a large length is scaled, both come across unchanged */
    Resource->Type = Descriptor->Type;
    Resource->Flags = Descriptor->Flags;
    Resource->ShareDisposition = Descriptor->ShareDisposition;
    Resource->u.Memory.Start.QuadPart = (LONGLONG)Start;
    Resource->u.Memory.Length = Descriptor->u.Memory.Length;
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
PciArbMemoryUnpackResource(
    _In_ PCM_PARTIAL_RESOURCE_DESCRIPTOR Resource,
    _Out_ PUINT64 Start,
    _Out_ PUINT64 Length)
{
    if (Resource->Type != CmResourceTypeMemory &&
        Resource->Type != CmResourceTypeMemoryLarge)
    {
        return STATUS_INVALID_PARAMETER;
    }

    *Length = RtlCmDecodeMemIoResource(Resource, Start);
    return STATUS_SUCCESS;
}

static
INT32
NTAPI
PciArbScoreRequirement(
    _In_ PIO_RESOURCE_DESCRIPTOR Descriptor)
{
    UINT64 Minimum, Maximum, Length, Alignment;
    NTSTATUS Status;

    if (Descriptor->Type == CmResourceTypePort)
        Status = PciArbPortUnpackRequirement(Descriptor, &Minimum, &Maximum, &Length, &Alignment);
    else
        Status = PciArbMemoryUnpackRequirement(Descriptor, &Minimum, &Maximum, &Length, &Alignment);

    if (!NT_SUCCESS(Status) || Maximum < Minimum)
        return -1;

    if (Maximum - Minimum >= MAXLONG)
        return MAXLONG;
    return (INT32)(Maximum - Minimum + 1);
}

/* A boot config of a child may overlap ranges reserved by firmware */
static
NTSTATUS
NTAPI
PciArbPreprocessEntry(
    _In_ PARBITER_INSTANCE Arbiter,
    _Inout_ PARBITER_ALLOCATION_STATE State)
{
    UNREFERENCED_PARAMETER(Arbiter);

    PAGED_CODE();

    if (State->Entry == NULL)
        return STATUS_SUCCESS;

    if ((State->Entry->Flags & ARBITER_FLAG_BOOT_CONFIG) ||
        State->Entry->RequestSource == ArbiterRequestLegacyReported ||
        State->Entry->RequestSource == ArbiterRequestLegacyAssigned)
    {
        State->RangeAvailableAttributes |= ARBITER_RANGE_BOOT_ALLOCATED;
    }

    return STATUS_SUCCESS;
}

static
VOID
NTAPI
PciArbReference(
    _In_ PVOID Context)
{
    PPCI_BUS_ARBITER Arbiter = CONTAINING_RECORD(Context, PCI_BUS_ARBITER, Instance);

    InterlockedIncrement(&Arbiter->References);
}

static
VOID
NTAPI
PciArbDereference(
    _In_ PVOID Context)
{
    PPCI_BUS_ARBITER Arbiter = CONTAINING_RECORD(Context, PCI_BUS_ARBITER, Instance);

    InterlockedDecrement(&Arbiter->References);
}

/*
 * The windows of the bridge to this bus: the window decode resources of its
 * start resources, which pci.sys asked for for the bridge's PDO.
 */
static
VOID
PciRecordBusWindows(
    _Inout_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PCM_PARTIAL_RESOURCE_LIST List)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    PPCI_BUS_WINDOW Window;
    ULONGLONG Start, Length;
    ULONG i;

    FdoExtension->WindowCount = 0;
    for (i = 0; i < List->Count; i++)
    {
        Descriptor = &List->PartialDescriptors[i];
        if (Descriptor->Type == CmResourceTypePort)
        {
            if (!(Descriptor->Flags & CM_RESOURCE_PORT_WINDOW_DECODE))
                continue;
            Start = Descriptor->u.Port.Start.QuadPart;
            Length = Descriptor->u.Port.Length;
        }
        else if (Descriptor->Type == CmResourceTypeMemory ||
                 Descriptor->Type == CmResourceTypeMemoryLarge)
        {
            if (!(Descriptor->Flags & CM_RESOURCE_MEMORY_WINDOW_DECODE))
                continue;
            Length = RtlCmDecodeMemIoResource(Descriptor, &Start);
        }
        else
        {
            continue;
        }

        if (Length == 0 || FdoExtension->WindowCount >= PCI_MAX_BUS_WINDOWS)
            continue;

        Window = &FdoExtension->Windows[FdoExtension->WindowCount++];
        Window->Type = (Descriptor->Type == CmResourceTypePort) ? CmResourceTypePort
                                                                : CmResourceTypeMemory;
        Window->Prefetchable = (Window->Type == CmResourceTypeMemory) &&
                               (Descriptor->Flags & CM_RESOURCE_MEMORY_PREFETCHABLE);
        Window->Start = Start;
        Window->End = Start + Length - 1;
        DPRINT1("PCI: bus %lu %s window 0x%I64x-0x%I64x%s\n",
                FdoExtension->BusNumber,
                (Window->Type == CmResourceTypePort) ? "I/O" :
                (Window->Prefetchable ? "prefetchable memory" : "memory"),
                Window->Start, Window->End,
                (Window->Type == CmResourceTypePort && FdoExtension->IsaBit) ? " (ISA)" : "");
    }
}

static
NTSTATUS
PciInitializeBusArbiter(
    _Inout_ PFDO_DEVICE_EXTENSION FdoExtension,
    _Inout_ PPCI_BUS_ARBITER BusArbiter,
    _In_ CM_RESOURCE_TYPE Type,
    _In_ PCWSTR Name,
    _In_ PCM_RESOURCE_LIST Windows)
{
    PARBITER_INSTANCE Instance = &BusArbiter->Instance;
    PPCI_BUS_WINDOW Window;
    BOOLEAN HasWindow = FALSE;
    ULONGLONG Block;
    NTSTATUS Status;
    ULONG i;

    RtlZeroMemory(BusArbiter, sizeof(*BusArbiter));
    if (Type == CmResourceTypePort)
    {
        Instance->UnpackRequirement = PciArbPortUnpackRequirement;
        Instance->PackResource = PciArbPortPackResource;
        Instance->UnpackResource = PciArbPortUnpackResource;
    }
    else
    {
        Instance->UnpackRequirement = PciArbMemoryUnpackRequirement;
        Instance->PackResource = PciArbMemoryPackResource;
        Instance->UnpackResource = PciArbMemoryUnpackResource;
    }
    Instance->ScoreRequirement = PciArbScoreRequirement;
    Instance->PreprocessEntry = PciArbPreprocessEntry;

    /* The ordering of Windows' PCI arbiters: Arbiters\AllocationOrder\Pci */
    Status = ArbiterLibInitializeInstance(Instance,
                                          FdoExtension->Common.DeviceObject,
                                          Type,
                                          Name,
                                          L"Pci",
                                          NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    BusArbiter->Initialized = TRUE;

    /* Everything outside the windows of this type is taken */
    Status = Instance->StartArbiter(Instance, Windows);
    if (!NT_SUCCESS(Status))
        return Status;

    for (i = 0; i < FdoExtension->WindowCount; i++)
    {
        Window = &FdoExtension->Windows[i];
        if (Window->Type != Type)
            continue;
        HasWindow = TRUE;

        /*
         * With the ISA enable bit, the bridge forwards from its I/O window
         * only the first 256 ports of each 1K block, the other 768 are the
         * aliases of ISA ports (PCI-to-PCI Bridge Architecture 1.2, 3.2.5.18)
         */
        if (Type == CmResourceTypePort && FdoExtension->IsaBit)
        {
            for (Block = Window->Start & ~0x3FFULL; Block <= Window->End; Block += 0x400)
            {
                if (Block + 0x100 <= Window->End)
                {
                    ArbiterLibReserveRange(Instance,
                                           max(Block + 0x100, Window->Start),
                                           min(Block + 0x3FF, Window->End),
                                           NULL,
                                           FALSE);
                }
            }
        }
    }

    /* An empty seed leaves every address free: a bridge without a window of
     * this type forwards none */
    if (!HasWindow)
        ArbiterLibReserveRange(Instance, 0, ARBITER_MAXIMUM_ADDRESS, NULL, FALSE);

    return STATUS_SUCCESS;
}

/*
 * Called when the FDO of the secondary bus of a bridge starts, with the
 * resources of the bridge.
 */
NTSTATUS
PciInitializeBusArbiters(
    _Inout_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PCM_RESOURCE_LIST StartResources)
{
    PPDO_DEVICE_EXTENSION BridgeExtension = FdoExtension->Pdo->DeviceExtension;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    PCI_COMMON_CONFIG Config;
    PCM_RESOURCE_LIST Windows;
    NTSTATUS Status;
    ULONG Size, i;

    PAGED_CODE();

    /* The bridge control register as the bridge's PDO left it */
    Size = HalGetBusDataByOffset(PCIConfiguration,
                                 BridgeExtension->PciDevice->BusNumber,
                                 BridgeExtension->PciDevice->SlotNumber.u.AsULONG,
                                 &Config,
                                 0,
                                 PCI_COMMON_HDR_LENGTH);
    FdoExtension->IsaBit = (Size == PCI_COMMON_HDR_LENGTH &&
                            PCI_CONFIGURATION_TYPE(&Config) == PCI_BRIDGE_TYPE &&
                            (Config.u.type1.BridgeControl & PCI_ENABLE_BRIDGE_ISA));

    if (StartResources != NULL && StartResources->Count != 0)
        PciRecordBusWindows(FdoExtension, &StartResources->List[0].PartialResourceList);
    else
        FdoExtension->WindowCount = 0;

    /* The start resources hold the bridge's own BARs too: the arbiters are
     * seeded with the windows only */
    Windows = ExAllocatePoolZero(PagedPool,
                                 FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors) +
                                 PCI_MAX_BUS_WINDOWS * sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR),
                                 TAG_PCI);
    if (Windows == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Windows->Count = 1;
    Windows->List[0].InterfaceType = PCIBus;
    Windows->List[0].BusNumber = FdoExtension->BusNumber;
    Windows->List[0].PartialResourceList.Version = 1;
    Windows->List[0].PartialResourceList.Revision = 1;
    Windows->List[0].PartialResourceList.Count = FdoExtension->WindowCount;
    for (i = 0; i < FdoExtension->WindowCount; i++)
    {
        Descriptor = &Windows->List[0].PartialResourceList.PartialDescriptors[i];
        Descriptor->Type = FdoExtension->Windows[i].Type;
        if (Descriptor->Type == CmResourceTypePort)
        {
            Descriptor->u.Port.Start.QuadPart = FdoExtension->Windows[i].Start;
            Descriptor->u.Port.Length = (ULONG)(FdoExtension->Windows[i].End - FdoExtension->Windows[i].Start + 1);
        }
        else
        {
            RtlCmEncodeMemIoResource(Descriptor,
                                     CmResourceTypeMemory,
                                     FdoExtension->Windows[i].End - FdoExtension->Windows[i].Start + 1,
                                     FdoExtension->Windows[i].Start);
        }
    }

    Status = PciInitializeBusArbiter(FdoExtension, &FdoExtension->PortArbiter,
                                     CmResourceTypePort, L"PCI I/O", Windows);
    if (NT_SUCCESS(Status))
    {
        Status = PciInitializeBusArbiter(FdoExtension, &FdoExtension->MemoryArbiter,
                                         CmResourceTypeMemory, L"PCI Memory", Windows);
    }
    ExFreePoolWithTag(Windows, TAG_PCI);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("PCI: arbiters of bus %lu failed (0x%lx)\n", FdoExtension->BusNumber, Status);
        PciDeleteBusArbiters(FdoExtension);
    }

    return Status;
}

VOID
PciDeleteBusArbiters(
    _Inout_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    PAGED_CODE();

    /* The PnP manager lets go of the arbiters of a device before removing it */
    if (FdoExtension->PortArbiter.Initialized)
    {
        ASSERT(FdoExtension->PortArbiter.References == 0);
        ArbiterLibDeleteInstance(&FdoExtension->PortArbiter.Instance);
        FdoExtension->PortArbiter.Initialized = FALSE;
    }

    if (FdoExtension->MemoryArbiter.Initialized)
    {
        ASSERT(FdoExtension->MemoryArbiter.References == 0);
        ArbiterLibDeleteInstance(&FdoExtension->MemoryArbiter.Instance);
        FdoExtension->MemoryArbiter.Initialized = FALSE;
    }
}

/*
 * IRP_MN_QUERY_INTERFACE for GUID_ARBITER_INTERFACE_STANDARD. Returns
 * STATUS_NOT_SUPPORTED for a bus without arbiters (a root bus) and a type
 * the bus does not arbitrate.
 */
NTSTATUS
PciQueryArbiterInterface(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PIO_STACK_LOCATION IrpSp)
{
    PARBITER_INTERFACE Interface;
    PPCI_BUS_ARBITER Arbiter;

    PAGED_CODE();

    switch ((ULONG_PTR)IrpSp->Parameters.QueryInterface.InterfaceSpecificData)
    {
        case CmResourceTypePort:
            Arbiter = &FdoExtension->PortArbiter;
            break;
        case CmResourceTypeMemory:
            Arbiter = &FdoExtension->MemoryArbiter;
            break;
        default:
            return STATUS_NOT_SUPPORTED;
    }

    if (!Arbiter->Initialized)
        return STATUS_NOT_SUPPORTED;

    if (IrpSp->Parameters.QueryInterface.Size < sizeof(ARBITER_INTERFACE) ||
        IrpSp->Parameters.QueryInterface.Interface == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Interface = (PARBITER_INTERFACE)IrpSp->Parameters.QueryInterface.Interface;
    Interface->Size = sizeof(ARBITER_INTERFACE);
    Interface->Version = 0;
    Interface->Context = &Arbiter->Instance;
    Interface->InterfaceReference = PciArbReference;
    Interface->InterfaceDereference = PciArbDereference;
    Interface->ArbiterHandler = ArbiterLibHandler;
    Interface->Flags = 0;
    Interface->InterfaceReference(Interface->Context);
    return STATUS_SUCCESS;
}

/* EOF */
