/*
 * PROJECT:         ReactOS PCI bus driver
 * FILE:            pdo.c
 * PURPOSE:         Child device object dispatch routines
 * PROGRAMMERS:     Casper S. Hornstrup (chorns@users.sourceforge.net)
 * UPDATE HISTORY:
 *      10-09-2001  CSH  Created
 */

#include "pci.h"

#include <initguid.h>
#include <wdmguid.h>

#define NDEBUG
#include <debug.h>

#if 0
#define DBGPRINT(...) DbgPrint(__VA_ARGS__)
#else
#define DBGPRINT(...)
#endif

#define PCI_ADDRESS_MEMORY_ADDRESS_MASK_64     0xfffffffffffffff0ull
#define PCI_ADDRESS_IO_ADDRESS_MASK_64         0xfffffffffffffffcull

/*** PRIVATE *****************************************************************/

static NTSTATUS
PdoQueryDeviceText(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;
    UNICODE_STRING String;
    NTSTATUS Status;

    DPRINT("Called\n");

    DeviceExtension = (PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    switch (IrpSp->Parameters.QueryDeviceText.DeviceTextType)
    {
        case DeviceTextDescription:
            Status = PciDuplicateUnicodeString(RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE,
                                               &DeviceExtension->DeviceDescription,
                                               &String);

            DPRINT("DeviceTextDescription\n");
            Irp->IoStatus.Information = (ULONG_PTR)String.Buffer;
            break;

        case DeviceTextLocationInformation:
            Status = PciDuplicateUnicodeString(RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE,
                                               &DeviceExtension->DeviceLocation,
                                               &String);

            DPRINT("DeviceTextLocationInformation\n");
            Irp->IoStatus.Information = (ULONG_PTR)String.Buffer;
            break;

        default:
            Irp->IoStatus.Information = 0;
            Status = STATUS_INVALID_PARAMETER;
            break;
    }

    return Status;
}


static NTSTATUS
PdoQueryId(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;
    UNICODE_STRING String;
    NTSTATUS Status;

    DPRINT("Called\n");

    DeviceExtension = (PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

//    Irp->IoStatus.Information = 0;

    Status = STATUS_SUCCESS;

    RtlInitUnicodeString(&String, NULL);

    switch (IrpSp->Parameters.QueryId.IdType)
    {
        case BusQueryDeviceID:
            Status = PciDuplicateUnicodeString(RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE,
                                               &DeviceExtension->DeviceID,
                                               &String);

            DPRINT("DeviceID: %S\n", String.Buffer);

            Irp->IoStatus.Information = (ULONG_PTR)String.Buffer;
            break;

        case BusQueryHardwareIDs:
            Status = PciDuplicateUnicodeString(RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE,
                                               &DeviceExtension->HardwareIDs,
                                               &String);

            Irp->IoStatus.Information = (ULONG_PTR)String.Buffer;
            break;

        case BusQueryCompatibleIDs:
            Status = PciDuplicateUnicodeString(RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE,
                                               &DeviceExtension->CompatibleIDs,
                                               &String);

            Irp->IoStatus.Information = (ULONG_PTR)String.Buffer;
            break;

        case BusQueryInstanceID:
            Status = PciDuplicateUnicodeString(RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE,
                                               &DeviceExtension->InstanceID,
                                               &String);

            DPRINT("InstanceID: %S\n", String.Buffer);

            Irp->IoStatus.Information = (ULONG_PTR)String.Buffer;
            break;

        case BusQueryDeviceSerialNumber:
        default:
            Status = STATUS_NOT_IMPLEMENTED;
    }

    return Status;
}


static NTSTATUS
PdoQueryBusInformation(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;
    PPNP_BUS_INFORMATION BusInformation;

    UNREFERENCED_PARAMETER(IrpSp);
    DPRINT("Called\n");

    DeviceExtension = (PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    BusInformation = ExAllocatePoolWithTag(PagedPool, sizeof(PNP_BUS_INFORMATION), TAG_PCI);
    Irp->IoStatus.Information = (ULONG_PTR)BusInformation;
    if (BusInformation != NULL)
    {
        BusInformation->BusTypeGuid = GUID_BUS_TYPE_PCI;
        BusInformation->LegacyBusType = PCIBus;
        BusInformation->BusNumber = DeviceExtension->PciDevice->BusNumber;

        return STATUS_SUCCESS;
    }

    return STATUS_INSUFFICIENT_RESOURCES;
}


/* Reads the PMC register of the device's Power Management capability;
 * FALSE when the device has none */
static BOOLEAN
PciReadPowerCapability(
    _In_ PPCI_DEVICE PciDevice,
    _Out_ PPCI_PMC Pmc)
{
    PCI_CAPABILITIES_HEADER Header;
    PCI_PM_CAPABILITY PmCapability;
    UCHAR Offset;
    ULONG Count;

    if (!(PciDevice->PciConfig.Status & PCI_STATUS_CAPABILITIES_LIST))
        return FALSE;

    switch (PCI_CONFIGURATION_TYPE(&PciDevice->PciConfig))
    {
        case PCI_DEVICE_TYPE:
            Offset = PciDevice->PciConfig.u.type0.CapabilitiesPtr;
            break;
        case PCI_BRIDGE_TYPE:
            Offset = PciDevice->PciConfig.u.type1.CapabilitiesPtr;
            break;
        case PCI_CARDBUS_BRIDGE_TYPE:
            Offset = PciDevice->PciConfig.u.type2.CapabilitiesPtr;
            break;
        default:
            return FALSE;
    }

    /* At most 48 capabilities fit behind the header; a longer list loops */
    for (Count = 0; Count < 48 && Offset >= PCI_COMMON_HDR_LENGTH; Count++)
    {
        Offset &= ~3;
        if (HalGetBusDataByOffset(PCIConfiguration,
                                  PciDevice->BusNumber,
                                  PciDevice->SlotNumber.u.AsULONG,
                                  &Header,
                                  Offset,
                                  sizeof(Header)) != sizeof(Header))
        {
            return FALSE;
        }

        if (Header.CapabilityID == PCI_CAPABILITY_ID_POWER_MANAGEMENT)
        {
            if (HalGetBusDataByOffset(PCIConfiguration,
                                      PciDevice->BusNumber,
                                      PciDevice->SlotNumber.u.AsULONG,
                                      &PmCapability,
                                      Offset,
                                      sizeof(PmCapability)) != sizeof(PmCapability))
            {
                return FALSE;
            }

            *Pmc = PmCapability.PMC.Capabilities;
            return TRUE;
        }

        Offset = Header.Next;
    }

    return FALSE;
}

/* Sends IRP_MN_QUERY_CAPABILITIES to the top of the stack of DeviceObject */
static NTSTATUS
PciQueryParentCapabilities(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Out_ PDEVICE_CAPABILITIES Capabilities)
{
    PDEVICE_OBJECT TopDevice;
    IO_STATUS_BLOCK IoStatus;
    PIO_STACK_LOCATION IrpSp;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    PAGED_CODE();

    RtlZeroMemory(Capabilities, sizeof(*Capabilities));
    Capabilities->Size = sizeof(*Capabilities);
    Capabilities->Version = 1;
    Capabilities->Address = MAXULONG;
    Capabilities->UINumber = MAXULONG;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    TopDevice = IoGetAttachedDeviceReference(DeviceObject);

    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, TopDevice, NULL, 0, NULL,
                                       &Event, &IoStatus);
    if (Irp == NULL)
    {
        ObDereferenceObject(TopDevice);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Irp->IoStatus.Information = 0;

    IrpSp = IoGetNextIrpStackLocation(Irp);
    IrpSp->MajorFunction = IRP_MJ_PNP;
    IrpSp->MinorFunction = IRP_MN_QUERY_CAPABILITIES;
    IrpSp->Parameters.DeviceCapabilities.Capabilities = Capabilities;

    Status = IoCallDriver(TopDevice, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    ObDereferenceObject(TopDevice);
    return Status;
}

/*
 * The S->D mapping of a PCI device is the one of its bus (the ACPI host
 * bridge, or the PCI-to-PCI bridge above it), lowered to the D-states the
 * device supports, as Windows' pci.sys computes it.  A bus that maps no state
 * for S0 or S5 gets D0 and D3: a device is never left without one for them,
 * and its function driver reads the D-IRP for a shutdown from this mapping.
 */
static VOID
PciQueryPowerCapabilities(
    _In_ PPDO_DEVICE_EXTENSION DeviceExtension,
    _Inout_ PDEVICE_CAPABILITIES DeviceCapabilities)
{
    PFDO_DEVICE_EXTENSION FdoExtension = DeviceExtension->Fdo->DeviceExtension;
    DEVICE_CAPABILITIES ParentCapabilities;
    DEVICE_POWER_STATE State;
    SYSTEM_POWER_STATE SystemState;
    BOOLEAN HasPowerCapability;
    PCI_PMC Pmc;
    NTSTATUS Status;

    Status = PciQueryParentCapabilities(FdoExtension->Pdo, &ParentCapabilities);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("PCI: parent capabilities query failed (0x%lx)\n", Status);
        RtlZeroMemory(ParentCapabilities.DeviceState, sizeof(ParentCapabilities.DeviceState));
    }

    if (ParentCapabilities.DeviceState[PowerSystemWorking] == PowerDeviceUnspecified)
        ParentCapabilities.DeviceState[PowerSystemWorking] = PowerDeviceD0;
    if (ParentCapabilities.DeviceState[PowerSystemShutdown] == PowerDeviceUnspecified)
        ParentCapabilities.DeviceState[PowerSystemShutdown] = PowerDeviceD3;

    HasPowerCapability = PciReadPowerCapability(DeviceExtension->PciDevice, &Pmc);
    if (!HasPowerCapability)
    {
        /* Only D0 and D3: the bus's mapping as it is */
        RtlZeroMemory(&Pmc, sizeof(Pmc));
        RtlCopyMemory(DeviceCapabilities->DeviceState,
                      ParentCapabilities.DeviceState,
                      sizeof(DeviceCapabilities->DeviceState));
    }

    DeviceCapabilities->DeviceD1 = Pmc.Support.D1;
    DeviceCapabilities->DeviceD2 = Pmc.Support.D2;
    DeviceCapabilities->WakeFromD0 = Pmc.Support.PMED0;
    DeviceCapabilities->WakeFromD1 = Pmc.Support.PMED1;
    DeviceCapabilities->WakeFromD2 = Pmc.Support.PMED2;
    DeviceCapabilities->WakeFromD3 = Pmc.Support.PMED3Hot;

    /* Waking the system needs a wake path through the bus (ACPI _PRW) that
     * is not reported here: no SystemWake/DeviceWake */
    DeviceCapabilities->SystemWake = PowerSystemUnspecified;
    DeviceCapabilities->DeviceWake = PowerDeviceUnspecified;

    if (!HasPowerCapability)
        return;

    for (SystemState = PowerSystemWorking; SystemState < PowerSystemMaximum; SystemState++)
    {
        State = ParentCapabilities.DeviceState[SystemState];

        /* A state the device does not support falls to the next deeper one */
        if (State == PowerDeviceD1 && !Pmc.Support.D1)
            State = PowerDeviceD2;
        if (State == PowerDeviceD2 && !Pmc.Support.D2)
            State = PowerDeviceD3;

        DeviceCapabilities->DeviceState[SystemState] = State;
    }

    DeviceCapabilities->D1Latency = 0;
    DeviceCapabilities->D2Latency = 2;
    DeviceCapabilities->D3Latency = 100;
}

static NTSTATUS
PdoQueryCapabilities(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;
    PDEVICE_CAPABILITIES DeviceCapabilities;
    ULONG DeviceNumber, FunctionNumber;

    UNREFERENCED_PARAMETER(Irp);
    DPRINT("Called\n");

    DeviceExtension = (PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    DeviceCapabilities = IrpSp->Parameters.DeviceCapabilities.Capabilities;

    if (DeviceCapabilities->Version != 1)
        return STATUS_UNSUCCESSFUL;

    DeviceNumber = DeviceExtension->PciDevice->SlotNumber.u.bits.DeviceNumber;
    FunctionNumber = DeviceExtension->PciDevice->SlotNumber.u.bits.FunctionNumber;

    DeviceCapabilities->UniqueID = FALSE;
    DeviceCapabilities->Address = ((DeviceNumber << 16) & 0xFFFF0000) + (FunctionNumber & 0xFFFF);
    DeviceCapabilities->UINumber = MAXULONG; /* FIXME */

    PciQueryPowerCapabilities(DeviceExtension, DeviceCapabilities);

    return STATUS_SUCCESS;
}

/*
 * Whether a function can stop decoding while its BARs are sized. Host bridges
 * and legacy bridges have an ordinary header, but the system needs what they
 * decode at any time. An interrupt that gets lost meanwhile may never come
 * again: without a read of its register C the RTC sends no other one, and the
 * clock stops for good.
 */
static BOOLEAN
PciCanDisableDecodes(
    _In_ ULONG Bus,
    _In_ ULONG Slot)
{
    PCI_COMMON_HEADER Header;
    ULONG Size;

    Size = HalGetBusDataByOffset(PCIConfiguration, Bus, Slot, &Header, 0,
                                 FIELD_OFFSET(PCI_COMMON_HEADER, u));
    if (Size != FIELD_OFFSET(PCI_COMMON_HEADER, u))
        return FALSE;

    /* The devices behind a bridge would be cut off */
    if (PCI_CONFIGURATION_TYPE(&Header) != PCI_DEVICE_TYPE)
        return FALSE;

    return (Header.BaseClass != PCI_CLASS_BRIDGE_DEV);
}

/* Reads a BAR and what it reads back after all ones were written to it */
static BOOLEAN
PciReadBar(
    _In_ ULONG Bus,
    _In_ ULONG Slot,
    _In_ ULONG Offset,
    _Out_ PULONG OriginalValue,
    _Out_ PULONG NewValue)
{
    USHORT Command = 0, Disabled;
    BOOLEAN Success = FALSE;
    ULONG Size;
    ULONG AllOnes;

    /* The debugger's device has to answer at any time */
    if (PciGetDebuggingBarMask(Bus, Slot, Offset, NewValue))
    {
        Size = HalGetBusDataByOffset(PCIConfiguration, Bus, Slot, OriginalValue, Offset, sizeof(ULONG));
        return (Size == sizeof(ULONG));
    }

    /*
     * The register holds no valid address while it is sized, and half of a
     * 64-bit one is sized at a time: the device must not decode what comes out,
     * as on Windows. Bridges go on.
     */
    if (PciCanDisableDecodes(Bus, Slot))
    {
        HalGetBusDataByOffset(PCIConfiguration, Bus, Slot, &Command,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, Command), sizeof(Command));
    }
    Disabled = Command & ~(PCI_ENABLE_IO_SPACE | PCI_ENABLE_MEMORY_SPACE);
    if (Disabled != Command)
    {
        HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &Disabled,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, Command), sizeof(Disabled));
    }

    /* Read the original value */
    Size = HalGetBusDataByOffset(PCIConfiguration, Bus, Slot, OriginalValue, Offset, sizeof(ULONG));
    if (Size != sizeof(ULONG))
        goto Exit;

    /* Write all ones to determine which bits are held to zero */
    AllOnes = MAXULONG;
    Size = HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &AllOnes, Offset, sizeof(ULONG));
    if (Size != sizeof(ULONG))
        goto Exit;

    /* Get the range length */
    Size = HalGetBusDataByOffset(PCIConfiguration, Bus, Slot, NewValue, Offset, sizeof(ULONG));
    Success = (Size == sizeof(ULONG));

    /* Restore original value */
    Size = HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, OriginalValue, Offset, sizeof(ULONG));

Exit:
    if (Size != sizeof(ULONG))
    {
        DPRINT1("Wrong size %lu\n", Size);
        Success = FALSE;
    }
    if (Disabled != Command)
    {
        HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &Command,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, Command), sizeof(Command));
    }
    return Success;
}

static BOOLEAN
PdoReadPciBar(PPDO_DEVICE_EXTENSION DeviceExtension,
              ULONG Offset,
              PULONG OriginalValue,
              PULONG NewValue)
{
    return PciReadBar(DeviceExtension->PciDevice->BusNumber,
                      DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                      Offset,
                      OriginalValue,
                      NewValue);
}

static BOOLEAN
PdoGetRangeLength(PPDO_DEVICE_EXTENSION DeviceExtension,
                  UCHAR Bar,
                  PULONGLONG Base,
                  PULONGLONG Length,
                  PULONG Flags,
                  PUCHAR NextBar,
                  PULONGLONG MaximumAddress)
{
    union {
        struct {
            ULONG Bar0;
            ULONG Bar1;
        } Bars;
        ULONGLONG Bar;
    } OriginalValue;
    union {
        struct {
            ULONG Bar0;
            ULONG Bar1;
        } Bars;
        ULONGLONG Bar;
    } NewValue;
    ULONG Offset;
    ULONGLONG Size;

    /* Compute the offset of this BAR in PCI config space */
    Offset = 0x10 + Bar * 4;

    /* Assume this is a 32-bit BAR until we find wrong */
    *NextBar = Bar + 1;

    /* Initialize BAR values to zero */
    OriginalValue.Bar = 0ULL;
    NewValue.Bar = 0ULL;

    /* Read the first BAR */
    if (!PdoReadPciBar(DeviceExtension, Offset,
                       &OriginalValue.Bars.Bar0,
                       &NewValue.Bars.Bar0))
    {
        return FALSE;
    }

    /* Check if this is a memory BAR */
    if (!(OriginalValue.Bars.Bar0 & PCI_ADDRESS_IO_SPACE))
    {
        /* Write the maximum address if the caller asked for it */
        if (MaximumAddress != NULL)
        {
            if ((OriginalValue.Bars.Bar0 & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_32BIT)
            {
                *MaximumAddress = 0x00000000FFFFFFFFULL;
            }
            else if ((OriginalValue.Bars.Bar0 & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_20BIT)
            {
                *MaximumAddress = 0x00000000000FFFFFULL;
            }
            else if ((OriginalValue.Bars.Bar0 & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT)
            {
                *MaximumAddress = 0xFFFFFFFFFFFFFFFFULL;
            }
        }

        /* Check if this is a 64-bit BAR */
        if ((OriginalValue.Bars.Bar0 & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT)
        {
            /* We've now consumed the next BAR too */
            *NextBar = Bar + 2;

            /* Read the next BAR */
            if (!PdoReadPciBar(DeviceExtension, Offset + 4,
                               &OriginalValue.Bars.Bar1,
                               &NewValue.Bars.Bar1))
            {
                return FALSE;
            }
        }
    }
    else
    {
        /* Write the maximum I/O port address */
        if (MaximumAddress != NULL)
        {
            *MaximumAddress = 0x00000000FFFFFFFFULL;
        }
    }

    if (NewValue.Bar == 0)
    {
        DPRINT("Unused address register\n");
        *Base = 0;
        *Length = 0;
        *Flags = 0;
        return TRUE;
    }

    *Base = ((OriginalValue.Bar & PCI_ADDRESS_IO_SPACE)
             ? (OriginalValue.Bar & PCI_ADDRESS_IO_ADDRESS_MASK_64)
             : (OriginalValue.Bar & PCI_ADDRESS_MEMORY_ADDRESS_MASK_64));

    Size = (NewValue.Bar & PCI_ADDRESS_IO_SPACE)
           ? (NewValue.Bar & PCI_ADDRESS_IO_ADDRESS_MASK_64)
           : (NewValue.Bar & PCI_ADDRESS_MEMORY_ADDRESS_MASK_64);
    *Length = Size & ~(Size - 1);

    *Flags = (NewValue.Bar & PCI_ADDRESS_IO_SPACE)
             ? (NewValue.Bar & ~PCI_ADDRESS_IO_ADDRESS_MASK_64)
             : (NewValue.Bar & ~PCI_ADDRESS_MEMORY_ADDRESS_MASK_64);

    return TRUE;
}


/* A BAR or bridge window requirement: Template with the address range filled in */
static VOID
PdoFillRange(
    _Out_ PIO_RESOURCE_DESCRIPTOR Descriptor,
    _In_ const IO_RESOURCE_DESCRIPTOR *Template,
    _In_ UCHAR Option,
    _In_ ULONGLONG Minimum,
    _In_ ULONGLONG Maximum)
{
    *Descriptor = *Template;
    Descriptor->Option = Option;
    Descriptor->u.Generic.MinimumAddress.QuadPart = Minimum;
    Descriptor->u.Generic.MaximumAddress.QuadPart = Maximum;
}

/* The requirement template of a BAR of Length bytes, aligned on its size */
static VOID
PdoBarTemplate(
    _Out_ PIO_RESOURCE_DESCRIPTOR Template,
    _In_ ULONG Flags,
    _In_ ULONGLONG Length)
{
    RtlZeroMemory(Template, sizeof(*Template));
    Template->ShareDisposition = CmResourceShareDeviceExclusive;
    if (Flags & PCI_ADDRESS_IO_SPACE)
    {
        Template->Type = CmResourceTypePort;
        Template->Flags = CM_RESOURCE_PORT_IO |
                          CM_RESOURCE_PORT_16_BIT_DECODE |
                          CM_RESOURCE_PORT_POSITIVE_DECODE;
    }
    else
    {
        Template->Type = CmResourceTypeMemory;
        Template->Flags = CM_RESOURCE_MEMORY_READ_WRITE |
                          ((Flags & PCI_ADDRESS_MEMORY_PREFETCHABLE) ? CM_RESOURCE_MEMORY_PREFETCHABLE : 0);
    }
    Template->u.Generic.Length = (ULONG)Length;
    Template->u.Generic.Alignment = (ULONG)Length;
}

/*
 * Describes where a BAR or a bridge window may be placed: inside the windows
 * its bus forwards (the _CRS producer ranges of the host bridge, or the
 * windows the bridge to the bus was given), one alternative per window that
 * can hold it, the way Windows' pci.sys arbiters only hand out ranges from
 * the windows of the bus. Memory stays out of the legacy windows below 1 MB.
 * A bus with no window of the type (no ACPI _CRS) leaves the range bounded by
 * MaximumAddress only. With Descriptor NULL, only counts.
 */
static ULONG
PdoAddRanges(
    _In_ PPDO_DEVICE_EXTENSION DeviceExtension,
    _Out_writes_opt_(return) PIO_RESOURCE_DESCRIPTOR Descriptor,
    _In_ UCHAR FirstOption,
    _In_ const IO_RESOURCE_DESCRIPTOR *Template,
    _In_ ULONGLONG MaximumAddress)
{
    PFDO_DEVICE_EXTENSION FdoExtension = DeviceExtension->Fdo->DeviceExtension;
    ULONGLONG Length = Template->u.Generic.Length;
    ULONGLONG Alignment = Template->u.Generic.Alignment;
    BOOLEAN Prefetchable = (Template->Type == CmResourceTypeMemory) &&
                           (Template->Flags & CM_RESOURCE_MEMORY_PREFETCHABLE);
    PPCI_BUS_WINDOW Window, FirstOfType = NULL;
    ULONGLONG Start, End;
    ULONG Count = 0;
    ULONG i;

    for (i = 0; i < FdoExtension->WindowCount; i++)
    {
        Window = &FdoExtension->Windows[i];
        if (Window->Type != Template->Type)
            continue;
        /* A bridge may prefetch from its prefetchable window: no place for
         * a register BAR that has side effects on reads */
        if (Window->Prefetchable && !Prefetchable)
            continue;
        if (Template->Type == CmResourceTypeMemory && Window->End < 0x100000)
            continue;
        if (FirstOfType == NULL)
            FirstOfType = Window;

        /* Alignment is a power of two */
        Start = (Window->Start + Alignment - 1) & ~(Alignment - 1);
        End = min(Window->End, MaximumAddress);
        if (Start < Window->Start || Start > End || End - Start < Length - 1)
            continue;

        if (Descriptor != NULL)
        {
            PdoFillRange(&Descriptor[Count], Template,
                         (Count == 0) ? FirstOption : IO_RESOURCE_ALTERNATIVE,
                         Window->Start, End);
        }
        Count++;
    }

    if (Count != 0)
        return Count;

    if (FirstOfType != NULL)
    {
        /* No window can hold it: on Windows the arbiter finds no range and
         * the device does not start, so ask for one the window cannot give */
        DPRINT1("PCI: no %s window of bus %lu holds 0x%I64x bytes\n",
                (Template->Type == CmResourceTypePort) ? "I/O" : "memory",
                FdoExtension->BusNumber, Length);
        if (Descriptor != NULL)
            PdoFillRange(Descriptor, Template, FirstOption, FirstOfType->Start, FirstOfType->End);
        return 1;
    }

    if (Descriptor != NULL)
        PdoFillRange(Descriptor, Template, FirstOption, 0, MaximumAddress);
    return 1;
}

static ULONG
PdoAddBarRanges(
    _In_ PPDO_DEVICE_EXTENSION DeviceExtension,
    _Out_writes_opt_(return) PIO_RESOURCE_DESCRIPTOR Descriptor,
    _In_ UCHAR FirstOption,
    _In_ ULONG Flags,
    _In_ ULONGLONG Length,
    _In_ ULONGLONG MaximumAddress)
{
    IO_RESOURCE_DESCRIPTOR Template;

    PdoBarTemplate(&Template, Flags, Length);
    return PdoAddRanges(DeviceExtension, Descriptor, FirstOption, &Template, MaximumAddress);
}

/* BRIDGE WINDOWS ************************************************************/

#define PCI_WINDOW_IO           0
#define PCI_WINDOW_MEMORY       1
#define PCI_WINDOW_PREFETCHABLE 2
#define PCI_WINDOW_COUNT        3

/* What the windows of a PCI-to-PCI bridge are programmed to forward
 * (PCI-to-PCI Bridge Architecture 1.2, 3.2.5.6-3.2.5.10) */
typedef struct _PCI_BRIDGE_WINDOWS
{
    // The bridge implements the window
    BOOLEAN Implemented[PCI_WINDOW_COUNT];
    // The window is programmed: a base not above its limit, and not left at 0
    BOOLEAN Open[PCI_WINDOW_COUNT];
    ULONGLONG Start[PCI_WINDOW_COUNT];
    ULONGLONG End[PCI_WINDOW_COUNT];
    // The highest address the window registers can hold
    ULONGLONG Maximum[PCI_WINDOW_COUNT];
} PCI_BRIDGE_WINDOWS, *PPCI_BRIDGE_WINDOWS;

/*
 * Reads the windows of the bridge at Bus/Slot. A window left at base 0 by
 * firmware is not taken as programmed, the way Windows' pci.sys ignores it.
 * Whether a closed I/O or prefetchable window exists at all is found out by
 * writing its base, which keeps it closed.
 */
static VOID
PciGetBridgeWindows(
    _In_ ULONG Bus,
    _In_ ULONG Slot,
    _In_ PPCI_COMMON_CONFIG Config,
    _Out_ PPCI_BRIDGE_WINDOWS Windows)
{
    ULONGLONG Start, End;
    UCHAR Byte;
    USHORT Word;
    ULONG i;

    RtlZeroMemory(Windows, sizeof(*Windows));

    /* I/O: address bits 15:12 in the upper nibbles, 32-bit decode adds the upper 16 bits */
    Start = (Config->u.type1.IOBase & 0xF0) << 8;
    End = ((Config->u.type1.IOLimit & 0xF0) << 8) | 0xFFF;
    Windows->Maximum[PCI_WINDOW_IO] = 0xFFFF;
    if ((Config->u.type1.IOBase & 0x0F) == 1)
    {
        Start |= (ULONGLONG)Config->u.type1.IOBaseUpper16 << 16;
        End |= (ULONGLONG)Config->u.type1.IOLimitUpper16 << 16;
        Windows->Maximum[PCI_WINDOW_IO] = 0xFFFFFFFF;
    }
    Windows->Start[PCI_WINDOW_IO] = Start;
    Windows->End[PCI_WINDOW_IO] = End;
    Windows->Implemented[PCI_WINDOW_IO] = (Config->u.type1.IOBase | Config->u.type1.IOLimit) != 0;
    if (!Windows->Implemented[PCI_WINDOW_IO])
    {
        Byte = 0xF0;
        HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &Byte,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.IOBase), sizeof(Byte));
        HalGetBusDataByOffset(PCIConfiguration, Bus, Slot, &Byte,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.IOBase), sizeof(Byte));
        Windows->Implemented[PCI_WINDOW_IO] = (Byte & 0xF0) != 0;
        HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &Config->u.type1.IOBase,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.IOBase), sizeof(UCHAR));
    }

    /* Memory, address bits 31:20; every bridge has it */
    Windows->Start[PCI_WINDOW_MEMORY] = (ULONGLONG)(Config->u.type1.MemoryBase & 0xFFF0) << 16;
    Windows->End[PCI_WINDOW_MEMORY] = ((ULONGLONG)(Config->u.type1.MemoryLimit & 0xFFF0) << 16) | 0xFFFFF;
    Windows->Maximum[PCI_WINDOW_MEMORY] = 0xFFFFFFFF;
    Windows->Implemented[PCI_WINDOW_MEMORY] = TRUE;

    /* Prefetchable memory: 64-bit decode adds the upper 32 bits */
    Start = (ULONGLONG)(Config->u.type1.PrefetchBase & 0xFFF0) << 16;
    End = ((ULONGLONG)(Config->u.type1.PrefetchLimit & 0xFFF0) << 16) | 0xFFFFF;
    Windows->Maximum[PCI_WINDOW_PREFETCHABLE] = 0xFFFFFFFF;
    if ((Config->u.type1.PrefetchBase & 0x0F) == 1)
    {
        Start |= (ULONGLONG)Config->u.type1.PrefetchBaseUpper32 << 32;
        End |= (ULONGLONG)Config->u.type1.PrefetchLimitUpper32 << 32;
        Windows->Maximum[PCI_WINDOW_PREFETCHABLE] = 0xFFFFFFFFFFFFFFFFULL;
    }
    Windows->Start[PCI_WINDOW_PREFETCHABLE] = Start;
    Windows->End[PCI_WINDOW_PREFETCHABLE] = End;
    Windows->Implemented[PCI_WINDOW_PREFETCHABLE] =
        (Config->u.type1.PrefetchBase | Config->u.type1.PrefetchLimit) != 0;
    if (!Windows->Implemented[PCI_WINDOW_PREFETCHABLE])
    {
        Word = 0xFFF0;
        HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &Word,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.PrefetchBase), sizeof(Word));
        HalGetBusDataByOffset(PCIConfiguration, Bus, Slot, &Word,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.PrefetchBase), sizeof(Word));
        Windows->Implemented[PCI_WINDOW_PREFETCHABLE] = (Word & 0xFFF0) != 0;
        HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &Config->u.type1.PrefetchBase,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.PrefetchBase), sizeof(USHORT));
    }

    for (i = 0; i < PCI_WINDOW_COUNT; i++)
    {
        Windows->Open[i] = Windows->Implemented[i] &&
                           Windows->Start[i] != 0 &&
                           Windows->Start[i] <= Windows->End[i];
    }
}

/* What the devices behind a bridge need of each window */
typedef struct _PCI_WINDOW_NEEDS
{
    ULONGLONG Length[PCI_WINDOW_COUNT];
    ULONGLONG Alignment[PCI_WINDOW_COUNT];
} PCI_WINDOW_NEEDS, *PPCI_WINDOW_NEEDS;

static VOID
PciAddNeed(
    _Inout_ PPCI_WINDOW_NEEDS Needs,
    _In_ ULONG Window,
    _In_ ULONGLONG Length,
    _In_ ULONGLONG Alignment)
{
    Needs->Length[Window] += Length;
    Needs->Alignment[Window] = max(Needs->Alignment[Window], Alignment);
}

static VOID
PciComputeWindowNeeds(
    _In_ ULONG Bus,
    _In_ BOOLEAN IsaBit,
    _In_ BOOLEAN HasPrefetchable,
    _In_ ULONG Depth,
    _Out_ PPCI_WINDOW_NEEDS Needs);

/* Rounds what a bridge needs up to the granularity of its windows */
static VOID
PciRoundWindowNeeds(
    _Inout_ PPCI_WINDOW_NEEDS Needs,
    _In_ BOOLEAN IsaBit)
{
    ULONG i;

    /* With the ISA enable bit only 256 ports of each 1K are forwarded */
    if (IsaBit && Needs->Length[PCI_WINDOW_IO] != 0)
        Needs->Length[PCI_WINDOW_IO] = ((Needs->Length[PCI_WINDOW_IO] + 0xFF) & ~0xFFULL) * 4;

    for (i = 0; i < PCI_WINDOW_COUNT; i++)
    {
        ULONGLONG Granularity = (i == PCI_WINDOW_IO) ? 0x1000 : 0x100000;

        if (Needs->Length[i] == 0)
            continue;
        Needs->Alignment[i] = max(Needs->Alignment[i], Granularity);
        Needs->Length[i] = (Needs->Length[i] + Granularity - 1) & ~(Granularity - 1);
    }
}

/* Adds the BARs of the function at Bus/Slot to Needs */
static VOID
PciAddFunctionNeeds(
    _In_ ULONG Bus,
    _In_ PCI_SLOT_NUMBER Slot,
    _In_ PPCI_COMMON_CONFIG Config,
    _In_ BOOLEAN HasPrefetchable,
    _In_ ULONG Depth,
    _Inout_ PPCI_WINDOW_NEEDS Needs)
{
    union { struct { ULONG Low, High; }; ULONGLONG Value; } Original, Mask;
    PCI_BRIDGE_WINDOWS Windows;
    PCI_WINDOW_NEEDS Behind;
    ULONG BarCount, Bar, Window;
    ULONGLONG Length;

    switch (PCI_CONFIGURATION_TYPE(Config))
    {
        case PCI_DEVICE_TYPE: BarCount = PCI_TYPE0_ADDRESSES; break;
        case PCI_BRIDGE_TYPE: BarCount = PCI_TYPE1_ADDRESSES; break;
        default: return;
    }

    for (Bar = 0; Bar < BarCount; Bar++)
    {
        Original.Value = Mask.Value = 0;
        if (!PciReadBar(Bus, Slot.u.AsULONG, 0x10 + Bar * 4, &Original.Low, &Mask.Low) ||
            Mask.Low == 0)
        {
            continue;
        }

        if (Original.Low & PCI_ADDRESS_IO_SPACE)
        {
            Mask.Value &= PCI_ADDRESS_IO_ADDRESS_MASK & 0xFFFF;
            Window = PCI_WINDOW_IO;
        }
        else
        {
            if ((Original.Low & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT && Bar + 1 < BarCount)
            {
                Bar++;
                PciReadBar(Bus, Slot.u.AsULONG, 0x10 + Bar * 4, &Original.High, &Mask.High);
            }
            else
            {
                Mask.High = MAXULONG;
            }
            Window = (HasPrefetchable && (Original.Low & PCI_ADDRESS_MEMORY_PREFETCHABLE))
                     ? PCI_WINDOW_PREFETCHABLE : PCI_WINDOW_MEMORY;
            Mask.Value &= PCI_ADDRESS_MEMORY_ADDRESS_MASK_64;
        }

        Length = Mask.Value & ~(Mask.Value - 1);
        if (Length != 0)
            PciAddNeed(Needs, Window, Length, Length);
    }

    /* A bridge behind: its windows, as programmed or as its devices need them */
    if (PCI_CONFIGURATION_TYPE(Config) != PCI_BRIDGE_TYPE || Depth >= 8)
        return;

    PciGetBridgeWindows(Bus, Slot.u.AsULONG, Config, &Windows);
    if (Config->u.type1.SecondaryBus > Bus)
    {
        PciComputeWindowNeeds(Config->u.type1.SecondaryBus,
                              (Config->u.type1.BridgeControl & PCI_ENABLE_BRIDGE_ISA) != 0,
                              Windows.Implemented[PCI_WINDOW_PREFETCHABLE],
                              Depth + 1,
                              &Behind);
    }
    else
    {
        RtlZeroMemory(&Behind, sizeof(Behind));
    }

    for (Window = 0; Window < PCI_WINDOW_COUNT; Window++)
    {
        ULONG Target = (Window == PCI_WINDOW_PREFETCHABLE && !HasPrefetchable) ? PCI_WINDOW_MEMORY : Window;

        if (Windows.Open[Window])
        {
            Length = Windows.End[Window] - Windows.Start[Window] + 1;
            PciAddNeed(Needs, Target, max(Length, Behind.Length[Window]),
                       max(Behind.Alignment[Window], (Window == PCI_WINDOW_IO) ? 0x1000 : 0x100000));
        }
        else if (Behind.Length[Window] != 0)
        {
            PciAddNeed(Needs, Target, Behind.Length[Window], Behind.Alignment[Window]);
        }
    }
}

/* What the devices on Bus need of the windows of the bridge to it */
static VOID
PciComputeWindowNeeds(
    _In_ ULONG Bus,
    _In_ BOOLEAN IsaBit,
    _In_ BOOLEAN HasPrefetchable,
    _In_ ULONG Depth,
    _Out_ PPCI_WINDOW_NEEDS Needs)
{
    PCI_COMMON_CONFIG Config;
    PCI_SLOT_NUMBER Slot;
    ULONG Device, Function;

    RtlZeroMemory(Needs, sizeof(*Needs));

    Slot.u.AsULONG = 0;
    for (Device = 0; Device < PCI_MAX_DEVICES; Device++)
    {
        Slot.u.bits.DeviceNumber = Device;
        for (Function = 0; Function < PCI_MAX_FUNCTION; Function++)
        {
            Slot.u.bits.FunctionNumber = Function;
            if (HalGetBusData(PCIConfiguration, Bus, Slot.u.AsULONG, &Config,
                              PCI_COMMON_HDR_LENGTH) != PCI_COMMON_HDR_LENGTH ||
                Config.VendorID == PCI_INVALID_VENDORID || Config.VendorID == 0)
            {
                if (Function == 0)
                    break;
                continue;
            }

            PciAddFunctionNeeds(Bus, Slot, &Config, HasPrefetchable, Depth, Needs);

            if (Function == 0 && !(Config.HeaderType & PCI_MULTIFUNCTION))
                break;
        }
    }

    PciRoundWindowNeeds(Needs, IsaBit);
}

/* The requirement template of window Window of a bridge */
static VOID
PdoWindowTemplate(
    _Out_ PIO_RESOURCE_DESCRIPTOR Template,
    _In_ ULONG Window,
    _In_ ULONGLONG Length,
    _In_ ULONGLONG Alignment)
{
    RtlZeroMemory(Template, sizeof(*Template));
    Template->ShareDisposition = CmResourceShareDeviceExclusive;
    if (Window == PCI_WINDOW_IO)
    {
        Template->Type = CmResourceTypePort;
        Template->Flags = CM_RESOURCE_PORT_IO |
                          CM_RESOURCE_PORT_WINDOW_DECODE |
                          CM_RESOURCE_PORT_POSITIVE_DECODE;
    }
    else
    {
        Template->Type = CmResourceTypeMemory;
        Template->Flags = CM_RESOURCE_MEMORY_READ_WRITE |
                          CM_RESOURCE_MEMORY_WINDOW_DECODE |
                          ((Window == PCI_WINDOW_PREFETCHABLE) ? CM_RESOURCE_MEMORY_PREFETCHABLE : 0);
    }
    Template->u.Generic.Length = (ULONG)Length;
    Template->u.Generic.Alignment = (ULONG)Alignment;
}

/*
 * The windows of a bridge, as resources the bridge asks its parent for, like
 * the BARs of a device: the current window is preferred, and the window may
 * move anywhere in the parent's ranges, at its granularity, with room for
 * everything behind the bridge. A window the firmware did not program is
 * sized for the devices behind the bridge, as Windows' pci.sys does. The BARs of
 * a debugging device do not move, so a window in front of one may not either.
 * With Descriptor NULL, only counts.
 */
static ULONG
PdoAddBridgeWindows(
    _In_ PPDO_DEVICE_EXTENSION DeviceExtension,
    _In_ PPCI_COMMON_CONFIG Config,
    _Out_writes_opt_(return) PIO_RESOURCE_DESCRIPTOR Descriptor)
{
    PCI_BRIDGE_WINDOWS Windows;
    PCI_WINDOW_NEEDS Needs;
    IO_RESOURCE_DESCRIPTOR Template;
    ULONGLONG Length;
    ULONG Count = 0, Window, Added;
    BOOLEAN OnDebugPath = PciIsBridgeOnDebugPath(Config);

    PciGetBridgeWindows(DeviceExtension->PciDevice->BusNumber,
                        DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                        Config,
                        &Windows);

    if (Config->u.type1.SecondaryBus > DeviceExtension->PciDevice->BusNumber)
    {
        PciComputeWindowNeeds(Config->u.type1.SecondaryBus,
                              (Config->u.type1.BridgeControl & PCI_ENABLE_BRIDGE_ISA) != 0,
                              Windows.Implemented[PCI_WINDOW_PREFETCHABLE],
                              0,
                              &Needs);
    }
    else
    {
        RtlZeroMemory(&Needs, sizeof(Needs));
    }

    for (Window = 0; Window < PCI_WINDOW_COUNT; Window++)
    {
        if (!Windows.Implemented[Window])
            continue;

        if (Windows.Open[Window])
        {
            Length = Windows.End[Window] - Windows.Start[Window] + 1;
            if (Descriptor != NULL)
            {
                PdoWindowTemplate(&Template, Window, Length, 1);
                PdoFillRange(&Descriptor[Count], &Template,
                             OnDebugPath ? 0 : IO_RESOURCE_PREFERRED,
                             Windows.Start[Window], Windows.End[Window]);
            }
            Count++;
            if (OnDebugPath)
                continue;
            Length = max(Length, Needs.Length[Window]);
        }
        else if (Needs.Length[Window] != 0)
        {
            Length = Needs.Length[Window];
        }
        else
        {
            /* Nothing behind the bridge needs it: it stays closed */
            continue;
        }

        PdoWindowTemplate(&Template, Window, Length,
                          max(Needs.Alignment[Window], (Window == PCI_WINDOW_IO) ? 0x1000 : 0x100000));
        Added = PdoAddRanges(DeviceExtension,
                             Descriptor ? &Descriptor[Count] : NULL,
                             Windows.Open[Window] ? IO_RESOURCE_ALTERNATIVE : 0,
                             &Template,
                             Windows.Maximum[Window]);
        Count += Added;
    }

    return Count;
}

/* Checks if the bus, or one of the bridges above it, belongs to ACPI */
static BOOLEAN
PciIsBelowAcpi(
    _In_ PDEVICE_OBJECT Fdo)
{
    PFDO_DEVICE_EXTENSION FdoExtension = Fdo->DeviceExtension;

    while (!NT_SUCCESS(PciFdoAcquireRoutingInterface(FdoExtension)))
    {
        if (FdoExtension->Pdo == NULL || FdoExtension->Pdo->DriverObject != Fdo->DriverObject)
            return FALSE;

        FdoExtension = ((PPDO_DEVICE_EXTENSION)FdoExtension->Pdo->DeviceExtension)->Fdo->DeviceExtension;
    }

    return TRUE;
}

static NTSTATUS
PdoQueryResourceRequirements(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;
    PCI_COMMON_CONFIG PciConfig;
    PIO_RESOURCE_REQUIREMENTS_LIST ResourceList;
    PIO_RESOURCE_DESCRIPTOR Descriptor;
    ULONG Size;
    ULONG ResCount = 0;
    ULONG ListSize;
    UCHAR Bar;
    ULONGLONG Base;
    ULONGLONG Length;
    ULONG Flags;
    ULONGLONG MaximumAddress;

    UNREFERENCED_PARAMETER(IrpSp);
    DPRINT("PdoQueryResourceRequirements() called\n");

    DeviceExtension = (PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    /* Get PCI configuration space */
    Size= HalGetBusData(PCIConfiguration,
                        DeviceExtension->PciDevice->BusNumber,
                        DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                        &PciConfig,
                        PCI_COMMON_HDR_LENGTH);
    DPRINT("Size %lu\n", Size);
    if (Size < PCI_COMMON_HDR_LENGTH)
    {
        Irp->IoStatus.Information = 0;
        return STATUS_UNSUCCESSFUL;
    }

    DPRINT("Command register: 0x%04hx\n", PciConfig.Command);

    /* Count required resource descriptors */
    ResCount = 0;
    if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_DEVICE_TYPE)
    {
        for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES;)
        {
            if (!PdoGetRangeLength(DeviceExtension,
                                   Bar,
                                   &Base,
                                   &Length,
                                   &Flags,
                                   &Bar,
                                   &MaximumAddress))
                break;

            if (Length != 0)
                ResCount += ((Base != 0) ? 1 : 0) +
                            PdoAddBarRanges(DeviceExtension, NULL, 0, Flags, Length, MaximumAddress);
        }

        /* FIXME: Check ROM address */

        if (PciConfig.u.type0.InterruptPin != 0)
            ResCount++;
    }
    else if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_BRIDGE_TYPE)
    {
        for (Bar = 0; Bar < PCI_TYPE1_ADDRESSES;)
        {
            if (!PdoGetRangeLength(DeviceExtension,
                                   Bar,
                                   &Base,
                                   &Length,
                                   &Flags,
                                   &Bar,
                                   &MaximumAddress))
                break;

            if (Length != 0)
                ResCount += ((Base != 0) ? 1 : 0) +
                            PdoAddBarRanges(DeviceExtension, NULL, 0, Flags, Length, MaximumAddress);
        }

        if (DeviceExtension->PciDevice->PciConfig.BaseClass == PCI_CLASS_BRIDGE_DEV)
            ResCount += 1 + PdoAddBridgeWindows(DeviceExtension, &PciConfig, NULL);
    }
    else if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_CARDBUS_BRIDGE_TYPE)
    {
        /* FIXME: Count Cardbus bridge resources */
    }
    else
    {
        DPRINT1("Unsupported header type %d\n", PCI_CONFIGURATION_TYPE(&PciConfig));
    }

    if (ResCount == 0)
    {
        Irp->IoStatus.Information = 0;
        return STATUS_SUCCESS;
    }

    /* Calculate the resource list size */
    ListSize = FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List[0].Descriptors) +
               ResCount * sizeof(IO_RESOURCE_DESCRIPTOR);

    DPRINT("ListSize %lu (0x%lx)\n", ListSize, ListSize);

    /* Allocate the resource requirements list */
    ResourceList = ExAllocatePoolWithTag(PagedPool,
                                         ListSize,
                                         TAG_PCI);
    if (ResourceList == NULL)
    {
        Irp->IoStatus.Information = 0;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(ResourceList, ListSize);
    ResourceList->ListSize = ListSize;
    ResourceList->InterfaceType = PCIBus;
    ResourceList->BusNumber = DeviceExtension->PciDevice->BusNumber;
    ResourceList->SlotNumber = DeviceExtension->PciDevice->SlotNumber.u.AsULONG;
    ResourceList->AlternativeLists = 1;

    ResourceList->List[0].Version = 1;
    ResourceList->List[0].Revision = 1;
    ResourceList->List[0].Count = ResCount;

    Descriptor = &ResourceList->List[0].Descriptors[0];
    if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_DEVICE_TYPE)
    {
        for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES;)
        {
            if (!PdoGetRangeLength(DeviceExtension,
                                   Bar,
                                   &Base,
                                   &Length,
                                   &Flags,
                                   &Bar,
                                   &MaximumAddress))
            {
                DPRINT1("PdoGetRangeLength() failed\n");
                break;
            }

            if (Length == 0)
            {
                DPRINT("Unused address register\n");
                continue;
            }

            /* Set preferred descriptor */
            Descriptor->Option = IO_RESOURCE_PREFERRED;
            if (Flags & PCI_ADDRESS_IO_SPACE)
            {
                Descriptor->Type = CmResourceTypePort;
                Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
                Descriptor->Flags = CM_RESOURCE_PORT_IO |
                                    CM_RESOURCE_PORT_16_BIT_DECODE |
                                    CM_RESOURCE_PORT_POSITIVE_DECODE;

                Descriptor->u.Port.Length = Length;
                Descriptor->u.Port.Alignment = 1;
                Descriptor->u.Port.MinimumAddress.QuadPart = Base;
                Descriptor->u.Port.MaximumAddress.QuadPart = Base + Length - 1;
            }
            else
            {
                Descriptor->Type = CmResourceTypeMemory;
                Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
                Descriptor->Flags = CM_RESOURCE_MEMORY_READ_WRITE |
                    ((Flags & PCI_ADDRESS_MEMORY_PREFETCHABLE) ? CM_RESOURCE_MEMORY_PREFETCHABLE : 0);

                Descriptor->u.Memory.Length = Length;
                Descriptor->u.Memory.Alignment = 1;
                Descriptor->u.Memory.MinimumAddress.QuadPart = Base;
                Descriptor->u.Memory.MaximumAddress.QuadPart = Base + Length - 1;
            }
            /* A BAR that reads back zero was never programmed (a hot-added
             * device): there is no address to prefer, the PnP manager picks
             * one and PdoStartDevice writes it to the BAR, as on Windows */
            if (Base != 0)
                Descriptor++;

            /* Set alternative descriptors */
            Descriptor += PdoAddBarRanges(DeviceExtension,
                                          Descriptor,
                                          (Base != 0) ? IO_RESOURCE_ALTERNATIVE : 0,
                                          Flags,
                                          Length,
                                          MaximumAddress);
        }

        /* FIXME: Check ROM address */

        if (PciConfig.u.type0.InterruptPin != 0)
        {
            Descriptor->Option = 0; /* Required */
            Descriptor->Type = CmResourceTypeInterrupt;
            Descriptor->ShareDisposition = CmResourceShareShared;
            Descriptor->Flags = CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;

            Descriptor->u.Interrupt.MinimumVector = 0;
            Descriptor->u.Interrupt.MaximumVector = 0xFF;
        }
    }
    else if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_BRIDGE_TYPE)
    {
        for (Bar = 0; Bar < PCI_TYPE1_ADDRESSES;)
        {
            if (!PdoGetRangeLength(DeviceExtension,
                                   Bar,
                                   &Base,
                                   &Length,
                                   &Flags,
                                   &Bar,
                                   &MaximumAddress))
            {
                DPRINT1("PdoGetRangeLength() failed\n");
                break;
            }

            if (Length == 0)
            {
                DPRINT("Unused address register\n");
                continue;
            }

            /* Set preferred descriptor */
            Descriptor->Option = IO_RESOURCE_PREFERRED;
            if (Flags & PCI_ADDRESS_IO_SPACE)
            {
                Descriptor->Type = CmResourceTypePort;
                Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
                Descriptor->Flags = CM_RESOURCE_PORT_IO |
                                    CM_RESOURCE_PORT_16_BIT_DECODE |
                                    CM_RESOURCE_PORT_POSITIVE_DECODE;

                Descriptor->u.Port.Length = Length;
                Descriptor->u.Port.Alignment = 1;
                Descriptor->u.Port.MinimumAddress.QuadPart = Base;
                Descriptor->u.Port.MaximumAddress.QuadPart = Base + Length - 1;
            }
            else
            {
                Descriptor->Type = CmResourceTypeMemory;
                Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
                Descriptor->Flags = CM_RESOURCE_MEMORY_READ_WRITE |
                    ((Flags & PCI_ADDRESS_MEMORY_PREFETCHABLE) ? CM_RESOURCE_MEMORY_PREFETCHABLE : 0);

                Descriptor->u.Memory.Length = Length;
                Descriptor->u.Memory.Alignment = 1;
                Descriptor->u.Memory.MinimumAddress.QuadPart = Base;
                Descriptor->u.Memory.MaximumAddress.QuadPart = Base + Length - 1;
            }
            /* A BAR that reads back zero was never programmed (a hot-added
             * device): there is no address to prefer, the PnP manager picks
             * one and PdoStartDevice writes it to the BAR, as on Windows */
            if (Base != 0)
                Descriptor++;

            /* Set alternative descriptors */
            Descriptor += PdoAddBarRanges(DeviceExtension,
                                          Descriptor,
                                          (Base != 0) ? IO_RESOURCE_ALTERNATIVE : 0,
                                          Flags,
                                          Length,
                                          MaximumAddress);
        }

        if (DeviceExtension->PciDevice->PciConfig.BaseClass == PCI_CLASS_BRIDGE_DEV)
        {
            /* The windows to the secondary bus */
            Descriptor += PdoAddBridgeWindows(DeviceExtension, &PciConfig, Descriptor);

            Descriptor->Option = 0; /* Required */
            Descriptor->Type = CmResourceTypeBusNumber;
            Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;

            ResourceList->BusNumber =
            Descriptor->u.BusNumber.MinBusNumber =
            Descriptor->u.BusNumber.MaxBusNumber = DeviceExtension->PciDevice->PciConfig.u.type1.SecondaryBus;
            Descriptor->u.BusNumber.Length = 1;
            Descriptor->u.BusNumber.Reserved = 0;
        }
    }
    else if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_CARDBUS_BRIDGE_TYPE)
    {
        /* FIXME: Add Cardbus bridge resources */
    }

    /* Only the ACPI bus gives messages their vectors, and the debugger polls */
    if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_DEVICE_TYPE &&
        !DeviceExtension->PciDevice->IsDebuggingDevice &&
        PciIsBelowAcpi(DeviceExtension->Fdo))
    {
        PciMsiAddRequirements(DeviceObject, &ResourceList);
    }

    Irp->IoStatus.Information = (ULONG_PTR)ResourceList;

    return STATUS_SUCCESS;
}


/*
 * Routes an interrupt pin of a device on the bus of FdoExtension: through the
 * _PRT of the bus (ACPI's host bridge, or ACPI's filter of a bridge that has
 * one). A PCI-to-PCI bridge without a _PRT delivers the INTx of its secondary
 * bus on its own pins, rotated by the device number (PCI-to-PCI Bridge
 * Architecture 1.2, 9.1), so the pin is routed again on the primary bus as
 * the bridge's, as Windows does.
 */
static NTSTATUS
PciRouteInterrupt(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ ULONG BusNumber,
    _In_ PCI_SLOT_NUMBER SlotNumber,
    _In_ UCHAR Pin,
    _Out_ PULONG SystemIrq,
    _Out_ PBOOLEAN IsLevelTriggered,
    _Out_ PBOOLEAN IsActiveLow)
{
    PPDO_DEVICE_EXTENSION BridgeExtension;
    NTSTATUS Status;

    Status = PciFdoAcquireRoutingInterface(FdoExtension);
    if (NT_SUCCESS(Status) && FdoExtension->RoutingValid)
    {
        return FdoExtension->Routing.RouteInterrupt(FdoExtension->Routing.Context,
                                                    BusNumber,
                                                    SlotNumber.u.bits.DeviceNumber,
                                                    SlotNumber.u.bits.FunctionNumber,
                                                    Pin,
                                                    SystemIrq,
                                                    IsLevelTriggered,
                                                    IsActiveLow);
    }
    if (Status != STATUS_NOT_SUPPORTED)
        return Status;

    /* Not the secondary bus of one of our bridges: nothing routes it */
    if (FdoExtension->Pdo == NULL || FdoExtension->Pdo->DriverObject != DriverObject)
        return STATUS_NOT_SUPPORTED;

    BridgeExtension = FdoExtension->Pdo->DeviceExtension;
    Pin = (UCHAR)(((Pin - 1 + SlotNumber.u.bits.DeviceNumber) % 4) + 1);
    return PciRouteInterrupt(BridgeExtension->Fdo->DeviceExtension,
                             DriverObject,
                             BridgeExtension->PciDevice->BusNumber,
                             BridgeExtension->PciDevice->SlotNumber,
                             Pin,
                             SystemIrq,
                             IsLevelTriggered,
                             IsActiveLow);
}

static NTSTATUS
PdoGetInterruptRoute(
    IN PPDO_DEVICE_EXTENSION DeviceExtension,
    OUT PULONG SystemIrq,
    OUT PBOOLEAN IsLevelTriggered,
    OUT PBOOLEAN IsActiveLow)
{
    PPCI_COMMON_CONFIG PciConfig;
    NTSTATUS Status;

    PciConfig = &DeviceExtension->PciDevice->PciConfig;
    if (PCI_CONFIGURATION_TYPE(PciConfig) != PCI_DEVICE_TYPE ||
        PciConfig->u.type0.InterruptPin == 0 ||
        PciConfig->u.type0.InterruptPin > 4)
    {
        return STATUS_NOT_SUPPORTED;
    }

    Status = PciRouteInterrupt(DeviceExtension->Fdo->DeviceExtension,
                               DeviceExtension->Fdo->DriverObject,
                               DeviceExtension->PciDevice->BusNumber,
                               DeviceExtension->PciDevice->SlotNumber,
                               PciConfig->u.type0.InterruptPin,
                               SystemIrq,
                               IsLevelTriggered,
                               IsActiveLow);
    if (!NT_SUCCESS(Status) && Status != STATUS_NOT_SUPPORTED)
    {
        DPRINT1("PCI: _PRT lookup for %02lx:%02lx.%lx pin %u failed (0x%lx)\n",
                DeviceExtension->PciDevice->BusNumber,
                DeviceExtension->PciDevice->SlotNumber.u.bits.DeviceNumber,
                DeviceExtension->PciDevice->SlotNumber.u.bits.FunctionNumber,
                PciConfig->u.type0.InterruptPin,
                Status);
    }

    return Status;
}


static NTSTATUS
PdoSetInterruptPolicy(
    IN ULONG SystemIrq,
    IN BOOLEAN IsLevelTriggered,
    IN BOOLEAN IsActiveLow)
{
#ifdef _M_AMD64
    if (!HalpSetIoApicInterruptAttributes(SystemIrq,
                                           TRUE,
                                           IsActiveLow,
                                           TRUE,
                                           IsLevelTriggered))
    {
        DPRINT1("PCI: conflicting IOAPIC attributes for system IRQ %lu\n",
                SystemIrq);
        return STATUS_CONFLICTING_ADDRESSES;
    }
#else
    UNREFERENCED_PARAMETER(SystemIrq);
    UNREFERENCED_PARAMETER(IsLevelTriggered);
    UNREFERENCED_PARAMETER(IsActiveLow);
#endif

    return STATUS_SUCCESS;
}


static NTSTATUS
PdoQueryResources(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;
    PCI_COMMON_CONFIG PciConfig;
    PCM_RESOURCE_LIST ResourceList;
    PCM_PARTIAL_RESOURCE_LIST PartialList;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    ULONG Size;
    ULONG ResCount = 0;
    ULONG ListSize;
    ULONG SystemIrq = 0;
    UCHAR Bar;
    ULONGLONG Base;
    ULONGLONG Length;
    ULONG Flags;
#ifdef _M_AMD64
    NTSTATUS Status;
    BOOLEAN IsActiveLow = FALSE;
#endif
    BOOLEAN HasInterrupt = FALSE;
    BOOLEAN IsLevelTriggered = TRUE;
    PCI_BRIDGE_WINDOWS BridgeWindows;
    ULONG Window;

    DPRINT("PdoQueryResources() called\n");

    UNREFERENCED_PARAMETER(IrpSp);
    DeviceExtension = (PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    /* Get PCI configuration space */
    Size= HalGetBusData(PCIConfiguration,
                        DeviceExtension->PciDevice->BusNumber,
                        DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                        &PciConfig,
                        PCI_COMMON_HDR_LENGTH);
    DPRINT("Size %lu\n", Size);
    if (Size < PCI_COMMON_HDR_LENGTH)
    {
        Irp->IoStatus.Information = 0;
        return STATUS_UNSUCCESSFUL;
    }

    DPRINT("Command register: 0x%04hx\n", PciConfig.Command);

    if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_DEVICE_TYPE &&
        PciConfig.u.type0.InterruptPin != 0)
    {
#ifdef _M_AMD64
        Status = PdoGetInterruptRoute(DeviceExtension,
                                      &SystemIrq,
                                      &IsLevelTriggered,
                                      &IsActiveLow);
        if (NT_SUCCESS(Status))
        {
            Status = PdoSetInterruptPolicy(SystemIrq,
                                           IsLevelTriggered,
                                           IsActiveLow);
            if (!NT_SUCCESS(Status))
            {
                Irp->IoStatus.Information = 0;
                return Status;
            }

            HasInterrupt = TRUE;
            DPRINT1("PCI: current resource %02lx:%02lx.%lx pin %u uses system IRQ "
                    "%lu (0x%lx) instead of InterruptLine %u (level=%u low=%u)\n",
                    DeviceExtension->PciDevice->BusNumber,
                    DeviceExtension->PciDevice->SlotNumber.u.bits.DeviceNumber,
                    DeviceExtension->PciDevice->SlotNumber.u.bits.FunctionNumber,
                    PciConfig.u.type0.InterruptPin,
                    SystemIrq,
                    SystemIrq,
                    PciConfig.u.type0.InterruptLine,
                    IsLevelTriggered,
                    IsActiveLow);
        }
        else if (Status != STATUS_NOT_SUPPORTED && Status != STATUS_NOT_FOUND)
        {
            Irp->IoStatus.Information = 0;
            return Status;
        }
#endif
        if (!HasInterrupt &&
            PciConfig.u.type0.InterruptLine != 0 &&
            PciConfig.u.type0.InterruptLine != 0xFF)
        {
            SystemIrq = PciConfig.u.type0.InterruptLine;
            HasInterrupt = TRUE;
        }
    }

    /* Count required resource descriptors */
    ResCount = 0;
    if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_DEVICE_TYPE)
    {
        for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES;)
        {
            if (!PdoGetRangeLength(DeviceExtension,
                                   Bar,
                                   &Base,
                                   &Length,
                                   &Flags,
                                   &Bar,
                                   NULL))
                break;

            /* An unprogrammed BAR is no current resource */
            if (Length != 0 && Base != 0)
                ResCount++;
        }

        if (HasInterrupt)
            ResCount++;
    }
    else if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_BRIDGE_TYPE)
    {
        for (Bar = 0; Bar < PCI_TYPE1_ADDRESSES;)
        {
            if (!PdoGetRangeLength(DeviceExtension,
                                   Bar,
                                   &Base,
                                   &Length,
                                   &Flags,
                                   &Bar,
                                   NULL))
                break;

            if (Length != 0 && Base != 0)
                ResCount++;
        }

        if (DeviceExtension->PciDevice->PciConfig.BaseClass == PCI_CLASS_BRIDGE_DEV)
        {
            PciGetBridgeWindows(DeviceExtension->PciDevice->BusNumber,
                                DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                                &PciConfig,
                                &BridgeWindows);
            for (Window = 0; Window < PCI_WINDOW_COUNT; Window++)
            {
                if (BridgeWindows.Open[Window])
                    ResCount++;
            }
            ResCount++;
        }
    }
    else if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_CARDBUS_BRIDGE_TYPE)
    {
        /* FIXME: Count Cardbus bridge resources */
    }
    else
    {
        DPRINT1("Unsupported header type %d\n", PCI_CONFIGURATION_TYPE(&PciConfig));
    }

    if (ResCount == 0)
    {
        Irp->IoStatus.Information = 0;
        return STATUS_SUCCESS;
    }

    /* Calculate the resource list size */
    ListSize = FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors) +
               ResCount * sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR);

    /* Allocate the resource list */
    ResourceList = ExAllocatePoolWithTag(PagedPool,
                                         ListSize,
                                         TAG_PCI);
    if (ResourceList == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(ResourceList, ListSize);
    ResourceList->Count = 1;
    ResourceList->List[0].InterfaceType = PCIBus;
    ResourceList->List[0].BusNumber = DeviceExtension->PciDevice->BusNumber;

    PartialList = &ResourceList->List[0].PartialResourceList;
    PartialList->Version = 1;
    PartialList->Revision = 1;
    PartialList->Count = ResCount;

    Descriptor = &PartialList->PartialDescriptors[0];
    if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_DEVICE_TYPE)
    {
        for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES;)
        {
            if (!PdoGetRangeLength(DeviceExtension,
                                   Bar,
                                   &Base,
                                   &Length,
                                   &Flags,
                                   &Bar,
                                   NULL))
                break;

            if (Length == 0 || Base == 0)
            {
                DPRINT("Unused or unprogrammed address register\n");
                continue;
            }

            if (Flags & PCI_ADDRESS_IO_SPACE)
            {
                Descriptor->Type = CmResourceTypePort;
                Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
                Descriptor->Flags = CM_RESOURCE_PORT_IO |
                                    CM_RESOURCE_PORT_16_BIT_DECODE |
                                    CM_RESOURCE_PORT_POSITIVE_DECODE;
                Descriptor->u.Port.Start.QuadPart = (ULONGLONG)Base;
                Descriptor->u.Port.Length = Length;

                /* Enable IO space access */
                DeviceExtension->PciDevice->EnableIoSpace = TRUE;
            }
            else
            {
                Descriptor->Type = CmResourceTypeMemory;
                Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
                Descriptor->Flags = CM_RESOURCE_MEMORY_READ_WRITE |
                    ((Flags & PCI_ADDRESS_MEMORY_PREFETCHABLE) ? CM_RESOURCE_MEMORY_PREFETCHABLE : 0);
                Descriptor->u.Memory.Start.QuadPart = (ULONGLONG)Base;
                Descriptor->u.Memory.Length = Length;

                /* Enable memory space access */
                DeviceExtension->PciDevice->EnableMemorySpace = TRUE;
            }

            Descriptor++;
        }

        /* Add interrupt resource */
        if (HasInterrupt)
        {
            Descriptor->Type = CmResourceTypeInterrupt;
            Descriptor->ShareDisposition = CmResourceShareShared;
            Descriptor->Flags = IsLevelTriggered ? CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE
                                                 : CM_RESOURCE_INTERRUPT_LATCHED;
            Descriptor->u.Interrupt.Level = SystemIrq;
            Descriptor->u.Interrupt.Vector = SystemIrq;
            Descriptor->u.Interrupt.Affinity = 0xFFFFFFFF;
        }

        /* Allow bus master mode */
       DeviceExtension->PciDevice->EnableBusMaster = TRUE;
    }
    else if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_BRIDGE_TYPE)
    {
        for (Bar = 0; Bar < PCI_TYPE1_ADDRESSES;)
        {
            if (!PdoGetRangeLength(DeviceExtension,
                                   Bar,
                                   &Base,
                                   &Length,
                                   &Flags,
                                   &Bar,
                                   NULL))
                break;

            if (Length == 0 || Base == 0)
            {
                DPRINT("Unused or unprogrammed address register\n");
                continue;
            }

            if (Flags & PCI_ADDRESS_IO_SPACE)
            {
                Descriptor->Type = CmResourceTypePort;
                Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
                Descriptor->Flags = CM_RESOURCE_PORT_IO |
                                    CM_RESOURCE_PORT_16_BIT_DECODE |
                                    CM_RESOURCE_PORT_POSITIVE_DECODE;
                Descriptor->u.Port.Start.QuadPart = (ULONGLONG)Base;
                Descriptor->u.Port.Length = Length;

                /* Enable IO space access */
                DeviceExtension->PciDevice->EnableIoSpace = TRUE;
            }
            else
            {
                Descriptor->Type = CmResourceTypeMemory;
                Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
                Descriptor->Flags = CM_RESOURCE_MEMORY_READ_WRITE |
                    ((Flags & PCI_ADDRESS_MEMORY_PREFETCHABLE) ? CM_RESOURCE_MEMORY_PREFETCHABLE : 0);
                Descriptor->u.Memory.Start.QuadPart = (ULONGLONG)Base;
                Descriptor->u.Memory.Length = Length;

                /* Enable memory space access */
                DeviceExtension->PciDevice->EnableMemorySpace = TRUE;
            }

            Descriptor++;
        }

        if (DeviceExtension->PciDevice->PciConfig.BaseClass == PCI_CLASS_BRIDGE_DEV)
        {
            /* The windows the firmware programmed, so that nothing else on
             * the parent bus gets placed inside them */
            for (Window = 0; Window < PCI_WINDOW_COUNT; Window++)
            {
                if (!BridgeWindows.Open[Window])
                    continue;

                Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
                if (Window == PCI_WINDOW_IO)
                {
                    Descriptor->Type = CmResourceTypePort;
                    Descriptor->Flags = CM_RESOURCE_PORT_IO |
                                        CM_RESOURCE_PORT_WINDOW_DECODE |
                                        CM_RESOURCE_PORT_POSITIVE_DECODE;
                    Descriptor->u.Port.Start.QuadPart = BridgeWindows.Start[Window];
                    Descriptor->u.Port.Length = (ULONG)(BridgeWindows.End[Window] -
                                                        BridgeWindows.Start[Window] + 1);
                    DeviceExtension->PciDevice->EnableIoSpace = TRUE;
                }
                else
                {
                    Descriptor->Type = CmResourceTypeMemory;
                    Descriptor->Flags = CM_RESOURCE_MEMORY_READ_WRITE |
                                        CM_RESOURCE_MEMORY_WINDOW_DECODE |
                                        ((Window == PCI_WINDOW_PREFETCHABLE) ? CM_RESOURCE_MEMORY_PREFETCHABLE : 0);
                    Descriptor->u.Memory.Start.QuadPart = BridgeWindows.Start[Window];
                    Descriptor->u.Memory.Length = (ULONG)(BridgeWindows.End[Window] -
                                                          BridgeWindows.Start[Window] + 1);
                    DeviceExtension->PciDevice->EnableMemorySpace = TRUE;
                }
                Descriptor++;
            }

            Descriptor->Type = CmResourceTypeBusNumber;
            Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;

            ResourceList->List[0].BusNumber =
            Descriptor->u.BusNumber.Start = DeviceExtension->PciDevice->PciConfig.u.type1.SecondaryBus;
            Descriptor->u.BusNumber.Length = 1;
            Descriptor->u.BusNumber.Reserved = 0;
        }
    }
    else if (PCI_CONFIGURATION_TYPE(&PciConfig) == PCI_CARDBUS_BRIDGE_TYPE)
    {
        /* FIXME: Add Cardbus bridge resources */
    }

    Irp->IoStatus.Information = (ULONG_PTR)ResourceList;

    return STATUS_SUCCESS;
}


static VOID NTAPI
InterfaceReference(
    IN PVOID Context)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;

    DPRINT("InterfaceReference(%p)\n", Context);

    DeviceExtension = (PPDO_DEVICE_EXTENSION)((PDEVICE_OBJECT)Context)->DeviceExtension;
    InterlockedIncrement(&DeviceExtension->References);
}


static VOID NTAPI
InterfaceDereference(
    IN PVOID Context)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;

    DPRINT("InterfaceDereference(%p)\n", Context);

    DeviceExtension = (PPDO_DEVICE_EXTENSION)((PDEVICE_OBJECT)Context)->DeviceExtension;
    InterlockedDecrement(&DeviceExtension->References);
}

static TRANSLATE_BUS_ADDRESS InterfaceBusTranslateBusAddress;

static
BOOLEAN
NTAPI
InterfaceBusTranslateBusAddress(
    IN PVOID Context,
    IN PHYSICAL_ADDRESS BusAddress,
    IN ULONG Length,
    IN OUT PULONG AddressSpace,
    OUT PPHYSICAL_ADDRESS TranslatedAddress)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;

    DPRINT("InterfaceBusTranslateBusAddress(%p %p 0x%lx %p %p)\n",
           Context, BusAddress, Length, AddressSpace, TranslatedAddress);

    DeviceExtension = (PPDO_DEVICE_EXTENSION)((PDEVICE_OBJECT)Context)->DeviceExtension;

    return HalTranslateBusAddress(PCIBus,
                                  DeviceExtension->PciDevice->BusNumber,
                                  BusAddress,
                                  AddressSpace,
                                  TranslatedAddress);
}

static GET_DMA_ADAPTER InterfaceBusGetDmaAdapter;

static
PDMA_ADAPTER
NTAPI
InterfaceBusGetDmaAdapter(
    IN PVOID Context,
    IN PDEVICE_DESCRIPTION DeviceDescription,
    OUT PULONG NumberOfMapRegisters)
{
    DPRINT("InterfaceBusGetDmaAdapter(%p %p %p)\n",
           Context, DeviceDescription, NumberOfMapRegisters);
    return (PDMA_ADAPTER)HalGetAdapter(DeviceDescription, NumberOfMapRegisters);
}

static GET_SET_DEVICE_DATA InterfaceBusSetBusData;

static
ULONG
NTAPI
InterfaceBusSetBusData(
    IN PVOID Context,
    IN ULONG DataType,
    IN PVOID Buffer,
    IN ULONG Offset,
    IN ULONG Length)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;
    ULONG Size;

    DPRINT("InterfaceBusSetBusData(%p 0x%lx %p 0x%lx 0x%lx)\n",
           Context, DataType, Buffer, Offset, Length);

    if (DataType != PCI_WHICHSPACE_CONFIG && DataType != PCIConfiguration)
    {
        DPRINT("Unknown DataType %lu\n", DataType);
        return 0;
    }

    DeviceExtension = (PPDO_DEVICE_EXTENSION)((PDEVICE_OBJECT)Context)->DeviceExtension;

    /* Get PCI configuration space */
    Size = HalSetBusDataByOffset(PCIConfiguration,
                                 DeviceExtension->PciDevice->BusNumber,
                                 DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                                 Buffer,
                                 Offset,
                                 Length);
    return Size;
}

static GET_SET_DEVICE_DATA InterfaceBusGetBusData;

static
ULONG
NTAPI
InterfaceBusGetBusData(
    IN PVOID Context,
    IN ULONG DataType,
    IN PVOID Buffer,
    IN ULONG Offset,
    IN ULONG Length)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;
    ULONG Size;

    DPRINT("InterfaceBusGetBusData(%p 0x%lx %p 0x%lx 0x%lx) called\n",
           Context, DataType, Buffer, Offset, Length);

    if (DataType != PCI_WHICHSPACE_CONFIG && DataType != PCIConfiguration)
    {
        DPRINT("Unknown DataType %lu\n", DataType);
        return 0;
    }

    DeviceExtension = (PPDO_DEVICE_EXTENSION)((PDEVICE_OBJECT)Context)->DeviceExtension;

    /* Get PCI configuration space */
    Size = HalGetBusDataByOffset(PCIConfiguration,
                                 DeviceExtension->PciDevice->BusNumber,
                                 DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                                 Buffer,
                                 Offset,
                                 Length);
    return Size;
}


static BOOLEAN NTAPI
InterfacePciDevicePresent(
    IN USHORT VendorID,
    IN USHORT DeviceID,
    IN UCHAR RevisionID,
    IN USHORT SubVendorID,
    IN USHORT SubSystemID,
    IN ULONG Flags)
{
    PFDO_DEVICE_EXTENSION FdoDeviceExtension;
    PPCI_DEVICE PciDevice;
    PLIST_ENTRY CurrentBus, CurrentEntry;
    KIRQL OldIrql;
    BOOLEAN Found = FALSE;

    KeAcquireSpinLock(&DriverExtension->BusListLock, &OldIrql);
    CurrentBus = DriverExtension->BusListHead.Flink;
    while (!Found && CurrentBus != &DriverExtension->BusListHead)
    {
        FdoDeviceExtension = CONTAINING_RECORD(CurrentBus, FDO_DEVICE_EXTENSION, ListEntry);

        KeAcquireSpinLockAtDpcLevel(&FdoDeviceExtension->DeviceListLock);
        CurrentEntry = FdoDeviceExtension->DeviceListHead.Flink;
        while (!Found && CurrentEntry != &FdoDeviceExtension->DeviceListHead)
        {
            PciDevice = CONTAINING_RECORD(CurrentEntry, PCI_DEVICE, ListEntry);
            if (PciDevice->PciConfig.VendorID == VendorID &&
                PciDevice->PciConfig.DeviceID == DeviceID)
            {
                if (!(Flags & PCI_USE_SUBSYSTEM_IDS) ||
                    (PciDevice->PciConfig.u.type0.SubVendorID == SubVendorID &&
                     PciDevice->PciConfig.u.type0.SubSystemID == SubSystemID))
                {
                    if (!(Flags & PCI_USE_REVISION) ||
                        PciDevice->PciConfig.RevisionID == RevisionID)
                    {
                        DPRINT("Found the PCI device\n");
                        Found = TRUE;
                    }
                }
            }

            CurrentEntry = CurrentEntry->Flink;
        }

        KeReleaseSpinLockFromDpcLevel(&FdoDeviceExtension->DeviceListLock);
        CurrentBus = CurrentBus->Flink;
    }
    KeReleaseSpinLock(&DriverExtension->BusListLock, OldIrql);

    return Found;
}


static BOOLEAN
CheckPciDevice(
    IN PPCI_COMMON_CONFIG PciConfig,
    IN PPCI_DEVICE_PRESENCE_PARAMETERS Parameters)
{
    if ((Parameters->Flags & PCI_USE_VENDEV_IDS) &&
        (PciConfig->VendorID != Parameters->VendorID ||
         PciConfig->DeviceID != Parameters->DeviceID))
    {
        return FALSE;
    }

    if ((Parameters->Flags & PCI_USE_CLASS_SUBCLASS) &&
        (PciConfig->BaseClass != Parameters->BaseClass ||
         PciConfig->SubClass != Parameters->SubClass))
    {
        return FALSE;
    }

    if ((Parameters->Flags & PCI_USE_PROGIF) &&
         PciConfig->ProgIf != Parameters->ProgIf)
    {
        return FALSE;
    }

    if ((Parameters->Flags & PCI_USE_SUBSYSTEM_IDS) &&
        (PciConfig->u.type0.SubVendorID != Parameters->SubVendorID ||
         PciConfig->u.type0.SubSystemID != Parameters->SubSystemID))
    {
        return FALSE;
    }

    if ((Parameters->Flags & PCI_USE_REVISION) &&
        PciConfig->RevisionID != Parameters->RevisionID)
    {
        return FALSE;
    }

    return TRUE;
}


static BOOLEAN NTAPI
InterfacePciDevicePresentEx(
    IN PVOID Context,
    IN PPCI_DEVICE_PRESENCE_PARAMETERS Parameters)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;
    PFDO_DEVICE_EXTENSION MyFdoDeviceExtension;
    PFDO_DEVICE_EXTENSION FdoDeviceExtension;
    PPCI_DEVICE PciDevice;
    PLIST_ENTRY CurrentBus, CurrentEntry;
    KIRQL OldIrql;
    BOOLEAN Found = FALSE;
    BOOLEAN LocalBus, LocalDevice;
    ULONG MyDeviceNumber;

    DPRINT("InterfacePciDevicePresentEx(%p %p) called\n",
           Context, Parameters);

    if (!Parameters || Parameters->Size != sizeof(PCI_DEVICE_PRESENCE_PARAMETERS))
        return FALSE;

    DeviceExtension = (PPDO_DEVICE_EXTENSION)((PDEVICE_OBJECT)Context)->DeviceExtension;
    MyFdoDeviceExtension = (PFDO_DEVICE_EXTENSION)DeviceExtension->Fdo->DeviceExtension;

    /*
     * PCI_USE_LOCAL_DEVICE searches every function of the caller's device,
     * not the caller alone, and implies PCI_USE_LOCAL_BUS. USBPORT relies on
     * it to find the EHCI function next to an OHCI/UHCI one, which makes the
     * latter a companion controller.
     */
    LocalDevice = !!(Parameters->Flags & PCI_USE_LOCAL_DEVICE);
    LocalBus = LocalDevice || (Parameters->Flags & PCI_USE_LOCAL_BUS);
    MyDeviceNumber = DeviceExtension->PciDevice->SlotNumber.u.bits.DeviceNumber;

    KeAcquireSpinLock(&DriverExtension->BusListLock, &OldIrql);
    CurrentBus = DriverExtension->BusListHead.Flink;
    while (!Found && CurrentBus != &DriverExtension->BusListHead)
    {
        FdoDeviceExtension = CONTAINING_RECORD(CurrentBus, FDO_DEVICE_EXTENSION, ListEntry);
        if (!LocalBus || FdoDeviceExtension == MyFdoDeviceExtension)
        {
            KeAcquireSpinLockAtDpcLevel(&FdoDeviceExtension->DeviceListLock);
            CurrentEntry = FdoDeviceExtension->DeviceListHead.Flink;
            while (!Found && CurrentEntry != &FdoDeviceExtension->DeviceListHead)
            {
                PciDevice = CONTAINING_RECORD(CurrentEntry, PCI_DEVICE, ListEntry);

                if ((!LocalDevice ||
                     PciDevice->SlotNumber.u.bits.DeviceNumber == MyDeviceNumber) &&
                    CheckPciDevice(&PciDevice->PciConfig, Parameters))
                {
                    DPRINT("Found the PCI device\n");
                    Found = TRUE;
                }

                CurrentEntry = CurrentEntry->Flink;
            }

            KeReleaseSpinLockFromDpcLevel(&FdoDeviceExtension->DeviceListLock);
        }
        CurrentBus = CurrentBus->Flink;
    }
    KeReleaseSpinLock(&DriverExtension->BusListLock, OldIrql);

    return Found;
}


static NTSTATUS
PdoQueryInterface(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(Irp);

    if (RtlCompareMemory(IrpSp->Parameters.QueryInterface.InterfaceType,
                         &GUID_BUS_INTERFACE_STANDARD, sizeof(GUID)) == sizeof(GUID))
    {
        /* BUS_INTERFACE_STANDARD */
        if (IrpSp->Parameters.QueryInterface.Version < 1)
            Status = STATUS_NOT_SUPPORTED;
        else if (IrpSp->Parameters.QueryInterface.Size < sizeof(BUS_INTERFACE_STANDARD))
            Status = STATUS_BUFFER_TOO_SMALL;
        else
        {
            PBUS_INTERFACE_STANDARD BusInterface;
            BusInterface = (PBUS_INTERFACE_STANDARD)IrpSp->Parameters.QueryInterface.Interface;
            BusInterface->Size = sizeof(BUS_INTERFACE_STANDARD);
            BusInterface->Version = 1;
            BusInterface->TranslateBusAddress = InterfaceBusTranslateBusAddress;
            BusInterface->GetDmaAdapter = InterfaceBusGetDmaAdapter;
            BusInterface->SetBusData = InterfaceBusSetBusData;
            BusInterface->GetBusData = InterfaceBusGetBusData;
            Status = STATUS_SUCCESS;
        }
    }
    else if (RtlCompareMemory(IrpSp->Parameters.QueryInterface.InterfaceType,
                              &GUID_PCI_DEVICE_PRESENT_INTERFACE, sizeof(GUID)) == sizeof(GUID))
    {
        /* PCI_DEVICE_PRESENT_INTERFACE */
        if (IrpSp->Parameters.QueryInterface.Version < 1)
            Status = STATUS_NOT_SUPPORTED;
        else if (IrpSp->Parameters.QueryInterface.Size < sizeof(PCI_DEVICE_PRESENT_INTERFACE))
            Status = STATUS_BUFFER_TOO_SMALL;
        else
        {
            PPCI_DEVICE_PRESENT_INTERFACE PciDevicePresentInterface;
            PciDevicePresentInterface = (PPCI_DEVICE_PRESENT_INTERFACE)IrpSp->Parameters.QueryInterface.Interface;
            PciDevicePresentInterface->Size = sizeof(PCI_DEVICE_PRESENT_INTERFACE);
            PciDevicePresentInterface->Version = 1;
            PciDevicePresentInterface->IsDevicePresent = InterfacePciDevicePresent;
            PciDevicePresentInterface->IsDevicePresentEx = InterfacePciDevicePresentEx;
            Status = STATUS_SUCCESS;
        }
    }
    else
    {
        /* Not a supported interface */
        return STATUS_NOT_SUPPORTED;
    }

    if (NT_SUCCESS(Status))
    {
        /* Add a reference for the returned interface */
        PINTERFACE Interface;
        Interface = (PINTERFACE)IrpSp->Parameters.QueryInterface.Interface;
        Interface->Context = DeviceObject;
        Interface->InterfaceReference = InterfaceReference;
        Interface->InterfaceDereference = InterfaceDereference;
        Interface->InterfaceReference(Interface->Context);
    }

    return Status;
}

/*
 * Writes the addresses the PnP manager assigned into the BARs, as Windows
 * pci.sys does. Firmware programs the devices present at boot, but a hot-added
 * function comes up with every BAR zero and decoding off; without this its
 * driver maps addresses the device does not decode. Each BAR takes the next
 * unused assigned range of its type and size, in BAR order, which is the
 * order PdoQueryResourceRequirements asked for them in.
 */
static VOID
PdoAssignBars(
    IN PPDO_DEVICE_EXTENSION DeviceExtension,
    IN PCM_RESOURCE_LIST RawResList)
{
    PCM_FULL_RESOURCE_DESCRIPTOR FullDesc;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Partial[PCI_TYPE0_ADDRESSES * 2];
    BOOLEAN Used[PCI_TYPE0_ADDRESSES * 2] = { FALSE };
    ULONG PartialCount = 0;
    ULONG BarCount, i, ii;
    UCHAR Bar, NextBar;
    ULONGLONG Base, Length;
    ULONG Flags;

    switch (PCI_CONFIGURATION_TYPE(&DeviceExtension->PciDevice->PciConfig))
    {
        case PCI_DEVICE_TYPE: BarCount = PCI_TYPE0_ADDRESSES; break;
        case PCI_BRIDGE_TYPE: BarCount = PCI_TYPE1_ADDRESSES; break;
        default: return;
    }

    FullDesc = &RawResList->List[0];
    for (i = 0; i < RawResList->Count; i++, FullDesc = CmiGetNextResourceDescriptor(FullDesc))
    {
        for (ii = 0; ii < FullDesc->PartialResourceList.Count; ii++)
        {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc = &FullDesc->PartialResourceList.PartialDescriptors[ii];

            /* The windows of a bridge are not BARs, see PdoProgramBridgeWindows */
            if ((Desc->Type == CmResourceTypePort && (Desc->Flags & CM_RESOURCE_PORT_WINDOW_DECODE)) ||
                (Desc->Type == CmResourceTypeMemory && (Desc->Flags & CM_RESOURCE_MEMORY_WINDOW_DECODE)))
            {
                continue;
            }

            if ((Desc->Type == CmResourceTypePort || Desc->Type == CmResourceTypeMemory) &&
                PartialCount < RTL_NUMBER_OF(Partial))
            {
                Partial[PartialCount++] = Desc;
            }
        }
    }

    for (Bar = 0; Bar < BarCount; Bar = NextBar)
    {
        UCHAR Type;
        ULONG Offset = FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.BaseAddresses) + Bar * sizeof(ULONG);

        if (!PdoGetRangeLength(DeviceExtension, Bar, &Base, &Length, &Flags, &NextBar, NULL))
            break;
        if (Length == 0)
            continue;

        Type = (Flags & PCI_ADDRESS_IO_SPACE) ? CmResourceTypePort : CmResourceTypeMemory;
        for (i = 0; i < PartialCount; i++)
        {
            if (!Used[i] && Partial[i]->Type == Type &&
                (ULONGLONG)Partial[i]->u.Generic.Length == Length)
            {
                break;
            }
        }
        if (i == PartialCount)
        {
            DPRINT1("PCI: %02lx:%02lx.%lx BAR%u (length 0x%I64x) got no resource\n",
                    DeviceExtension->PciDevice->BusNumber,
                    DeviceExtension->PciDevice->SlotNumber.u.bits.DeviceNumber,
                    DeviceExtension->PciDevice->SlotNumber.u.bits.FunctionNumber,
                    Bar, Length);
            continue;
        }
        Used[i] = TRUE;

        if (Type == CmResourceTypePort)
            DeviceExtension->PciDevice->EnableIoSpace = TRUE;
        else
            DeviceExtension->PciDevice->EnableMemorySpace = TRUE;

        if ((ULONGLONG)Partial[i]->u.Generic.Start.QuadPart == Base)
            continue;

        DPRINT1("PCI: %02lx:%02lx.%lx BAR%u %s 0x%I64x -> 0x%I64x (length 0x%I64x)\n",
                DeviceExtension->PciDevice->BusNumber,
                DeviceExtension->PciDevice->SlotNumber.u.bits.DeviceNumber,
                DeviceExtension->PciDevice->SlotNumber.u.bits.FunctionNumber,
                Bar, (Type == CmResourceTypePort) ? "I/O" : "memory",
                Base, Partial[i]->u.Generic.Start.QuadPart, Length);

        HalSetBusDataByOffset(PCIConfiguration,
                              DeviceExtension->PciDevice->BusNumber,
                              DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                              &Partial[i]->u.Generic.Start.LowPart,
                              Offset,
                              sizeof(ULONG));
        if (NextBar == Bar + 2)
        {
            /* The upper half of a 64-bit memory BAR */
            HalSetBusDataByOffset(PCIConfiguration,
                                  DeviceExtension->PciDevice->BusNumber,
                                  DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                                  &Partial[i]->u.Generic.Start.HighPart,
                                  Offset + sizeof(ULONG),
                                  sizeof(ULONG));
        }
    }
}

/*
 * Programs the windows of a bridge with what the PnP manager assigned, and
 * closes the ones it was given nothing for (base above limit). The windows
 * are closed while they move, as Windows' pci.sys does. The debugger can need a
 * device behind the bridge at any time: then only what is assigned is written,
 * and the bridge goes on. PdoAddBridgeWindows keeps its open windows in place.
 */
static VOID
PdoProgramBridgeWindows(
    IN PPDO_DEVICE_EXTENSION DeviceExtension,
    IN PCM_RESOURCE_LIST RawResList)
{
    ULONG Bus = DeviceExtension->PciDevice->BusNumber;
    ULONG Slot = DeviceExtension->PciDevice->SlotNumber.u.AsULONG;
    PCM_FULL_RESOURCE_DESCRIPTOR FullDesc;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc;
    PCI_COMMON_CONFIG Config, Old;
    BOOLEAN Assigned[PCI_WINDOW_COUNT] = { FALSE };
    ULONGLONG Start[PCI_WINDOW_COUNT], End[PCI_WINDOW_COUNT];
    ULONG i, ii, Window;
    USHORT Command;
    BOOLEAN OnDebugPath;

    if (HalGetBusData(PCIConfiguration, Bus, Slot, &Config, PCI_COMMON_HDR_LENGTH) != PCI_COMMON_HDR_LENGTH)
        return;
    Old = Config;
    OnDebugPath = PciIsBridgeOnDebugPath(&Config);

    FullDesc = &RawResList->List[0];
    for (i = 0; i < RawResList->Count; i++, FullDesc = CmiGetNextResourceDescriptor(FullDesc))
    {
        for (ii = 0; ii < FullDesc->PartialResourceList.Count; ii++)
        {
            Desc = &FullDesc->PartialResourceList.PartialDescriptors[ii];
            if (Desc->Type == CmResourceTypePort && (Desc->Flags & CM_RESOURCE_PORT_WINDOW_DECODE))
                Window = PCI_WINDOW_IO;
            else if (Desc->Type == CmResourceTypeMemory && (Desc->Flags & CM_RESOURCE_MEMORY_WINDOW_DECODE))
                Window = (Desc->Flags & CM_RESOURCE_MEMORY_PREFETCHABLE) ? PCI_WINDOW_PREFETCHABLE : PCI_WINDOW_MEMORY;
            else
                continue;

            if (Desc->u.Generic.Length == 0)
                continue;
            Assigned[Window] = TRUE;
            Start[Window] = Desc->u.Generic.Start.QuadPart;
            End[Window] = Start[Window] + Desc->u.Generic.Length - 1;
        }
    }

    /* I/O: a closed window has its base above its limit */
    if (Assigned[PCI_WINDOW_IO])
    {
        Config.u.type1.IOBase = (Config.u.type1.IOBase & 0x0F) | (UCHAR)((Start[PCI_WINDOW_IO] >> 8) & 0xF0);
        Config.u.type1.IOLimit = (Config.u.type1.IOLimit & 0x0F) | (UCHAR)((End[PCI_WINDOW_IO] >> 8) & 0xF0);
        Config.u.type1.IOBaseUpper16 = (USHORT)(Start[PCI_WINDOW_IO] >> 16);
        Config.u.type1.IOLimitUpper16 = (USHORT)(End[PCI_WINDOW_IO] >> 16);
        DeviceExtension->PciDevice->EnableIoSpace = TRUE;
    }
    else if (!OnDebugPath)
    {
        Config.u.type1.IOBase = (Config.u.type1.IOBase & 0x0F) | 0xF0;
        Config.u.type1.IOLimit &= 0x0F;
        Config.u.type1.IOBaseUpper16 = 0;
        Config.u.type1.IOLimitUpper16 = 0;
    }

    if (Assigned[PCI_WINDOW_MEMORY])
    {
        Config.u.type1.MemoryBase = (USHORT)(Start[PCI_WINDOW_MEMORY] >> 16) & 0xFFF0;
        Config.u.type1.MemoryLimit = (USHORT)(End[PCI_WINDOW_MEMORY] >> 16) & 0xFFF0;
        DeviceExtension->PciDevice->EnableMemorySpace = TRUE;
    }
    else if (!OnDebugPath)
    {
        Config.u.type1.MemoryBase = 0xFFF0;
        Config.u.type1.MemoryLimit = 0;
    }

    if (Assigned[PCI_WINDOW_PREFETCHABLE])
    {
        Config.u.type1.PrefetchBase = (Config.u.type1.PrefetchBase & 0x0F) |
                                      ((USHORT)(Start[PCI_WINDOW_PREFETCHABLE] >> 16) & 0xFFF0);
        Config.u.type1.PrefetchLimit = (Config.u.type1.PrefetchLimit & 0x0F) |
                                       ((USHORT)(End[PCI_WINDOW_PREFETCHABLE] >> 16) & 0xFFF0);
        Config.u.type1.PrefetchBaseUpper32 = (ULONG)(Start[PCI_WINDOW_PREFETCHABLE] >> 32);
        Config.u.type1.PrefetchLimitUpper32 = (ULONG)(End[PCI_WINDOW_PREFETCHABLE] >> 32);
        DeviceExtension->PciDevice->EnableMemorySpace = TRUE;
    }
    else if (!OnDebugPath)
    {
        Config.u.type1.PrefetchBase = (Config.u.type1.PrefetchBase & 0x0F) | 0xFFF0;
        Config.u.type1.PrefetchLimit &= 0x0F;
        Config.u.type1.PrefetchBaseUpper32 = 0;
        Config.u.type1.PrefetchLimitUpper32 = 0;
    }

    /* The window registers: I/O base and limit (0x1C), then the memory base
     * (0x20) up to the upper 16 bits of the I/O limit (0x33); the secondary
     * status in between is write-1-to-clear */
    if (Config.u.type1.IOBase == Old.u.type1.IOBase &&
        Config.u.type1.IOLimit == Old.u.type1.IOLimit &&
        RtlCompareMemory(&Config.u.type1.MemoryBase, &Old.u.type1.MemoryBase,
                         FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.CapabilitiesPtr) -
                         FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.MemoryBase)) ==
            FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.CapabilitiesPtr) -
            FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.MemoryBase))
    {
        return;
    }

    DPRINT1("PCI: %02lx:%02lx.%lx windows I/O %s0x%I64x-0x%I64x, memory %s0x%I64x-0x%I64x, "
            "prefetchable %s0x%I64x-0x%I64x\n",
            Bus, DeviceExtension->PciDevice->SlotNumber.u.bits.DeviceNumber,
            DeviceExtension->PciDevice->SlotNumber.u.bits.FunctionNumber,
            Assigned[0] ? "" : "closed ", Assigned[0] ? Start[0] : 0, Assigned[0] ? End[0] : 0,
            Assigned[1] ? "" : "closed ", Assigned[1] ? Start[1] : 0, Assigned[1] ? End[1] : 0,
            Assigned[2] ? "" : "closed ", Assigned[2] ? Start[2] : 0, Assigned[2] ? End[2] : 0);

    /* Stop forwarding while the windows move */
    if (!OnDebugPath)
    {
        Command = Old.Command & ~(PCI_ENABLE_IO_SPACE | PCI_ENABLE_MEMORY_SPACE);
        HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &Command,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, Command), sizeof(Command));
    }
    HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &Config.u.type1.IOBase,
                          FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.IOBase), 2 * sizeof(UCHAR));
    HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &Config.u.type1.MemoryBase,
                          FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.MemoryBase),
                          FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.CapabilitiesPtr) -
                          FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.MemoryBase));
    HalSetBusDataByOffset(PCIConfiguration, Bus, Slot, &Old.Command,
                          FIELD_OFFSET(PCI_COMMON_CONFIG, Command), sizeof(Command));
}

static NTSTATUS
PdoStartDevice(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    PCM_RESOURCE_LIST RawResList = IrpSp->Parameters.StartDevice.AllocatedResources;
    PCM_FULL_RESOURCE_DESCRIPTOR RawFullDesc;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR RawPartialDesc;
    ULONG i, ii;
    PPDO_DEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
    UCHAR Irq;
    USHORT Command;

    UNREFERENCED_PARAMETER(Irp);

    if (!RawResList)
        return STATUS_SUCCESS;

    if (!DeviceExtension->PciDevice->IsDebuggingDevice)
        PdoAssignBars(DeviceExtension, RawResList);

    if (PCI_CONFIGURATION_TYPE(&DeviceExtension->PciDevice->PciConfig) == PCI_BRIDGE_TYPE &&
        DeviceExtension->PciDevice->PciConfig.BaseClass == PCI_CLASS_BRIDGE_DEV)
    {
        PdoProgramBridgeWindows(DeviceExtension, RawResList);

        /* A bridge forwards the transactions of the devices behind it */
        DeviceExtension->PciDevice->EnableBusMaster = TRUE;
    }

    RawFullDesc = &RawResList->List[0];
    for (i = 0; i < RawResList->Count; i++, RawFullDesc = CmiGetNextResourceDescriptor(RawFullDesc))
    {
        for (ii = 0; ii < RawFullDesc->PartialResourceList.Count; ii++)
        {
            /* Partial resource descriptors can be of variable size (CmResourceTypeDeviceSpecific),
               but only one is allowed and it must be the last one in the list! */
            RawPartialDesc = &RawFullDesc->PartialResourceList.PartialDescriptors[ii];

            if (RawPartialDesc->Type == CmResourceTypeInterrupt &&
                !(RawPartialDesc->Flags & CM_RESOURCE_INTERRUPT_MESSAGE))
            {
                DPRINT("Assigning IRQ %u to PCI device 0x%x on bus 0x%x\n",
                        RawPartialDesc->u.Interrupt.Vector,
                        DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                        DeviceExtension->PciDevice->BusNumber);

                if (RawPartialDesc->u.Interrupt.Vector <= 0xFF)
                {
                    Irq = (UCHAR)RawPartialDesc->u.Interrupt.Vector;
                }
                else
                {
                    DPRINT1("PCI: system IRQ %lu cannot fit in InterruptLine; writing 0xFF\n",
                            RawPartialDesc->u.Interrupt.Vector);
                    Irq = 0xFF;
                }

                HalSetBusDataByOffset(PCIConfiguration,
                                      DeviceExtension->PciDevice->BusNumber,
                                      DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                                      &Irq,
                                      0x3c /* PCI_INTERRUPT_LINE */,
                                      sizeof(UCHAR));
            }
        }
    }

    Command = 0;

    DBGPRINT("pci!PdoStartDevice: Enabling command flags for PCI device 0x%x on bus 0x%x: ",
            DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
            DeviceExtension->PciDevice->BusNumber);
    if (DeviceExtension->PciDevice->EnableBusMaster)
    {
        Command |= PCI_ENABLE_BUS_MASTER;
        DBGPRINT("[Bus master] ");
    }

    if (DeviceExtension->PciDevice->EnableMemorySpace)
    {
        Command |= PCI_ENABLE_MEMORY_SPACE;
        DBGPRINT("[Memory space enable] ");
    }

    if (DeviceExtension->PciDevice->EnableIoSpace)
    {
        Command |= PCI_ENABLE_IO_SPACE;
        DBGPRINT("[I/O space enable] ");
    }

    if (Command != 0)
    {
        DBGPRINT("\n");

        /* OR with the previous value */
        Command |= DeviceExtension->PciDevice->PciConfig.Command;

        HalSetBusDataByOffset(PCIConfiguration,
                              DeviceExtension->PciDevice->BusNumber,
                              DeviceExtension->PciDevice->SlotNumber.u.AsULONG,
                              &Command,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, Command),
                              sizeof(USHORT));
    }
    else
    {
        DBGPRINT("None\n");
    }

    if (PCI_CONFIGURATION_TYPE(&DeviceExtension->PciDevice->PciConfig) == PCI_DEVICE_TYPE &&
        !DeviceExtension->PciDevice->IsDebuggingDevice)
    {
        return PciMsiStart(DeviceObject,
                           RawResList,
                           IrpSp->Parameters.StartDevice.AllocatedResourcesTranslated);
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
PdoReadConfig(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    ULONG Size;

    DPRINT("PdoReadConfig() called\n");

    Size = InterfaceBusGetBusData(DeviceObject,
                                  IrpSp->Parameters.ReadWriteConfig.WhichSpace,
                                  IrpSp->Parameters.ReadWriteConfig.Buffer,
                                  IrpSp->Parameters.ReadWriteConfig.Offset,
                                  IrpSp->Parameters.ReadWriteConfig.Length);

    if (Size != IrpSp->Parameters.ReadWriteConfig.Length)
    {
        DPRINT1("Size %lu  Length %lu\n", Size, IrpSp->Parameters.ReadWriteConfig.Length);
        Irp->IoStatus.Information = 0;
        return STATUS_UNSUCCESSFUL;
    }

    Irp->IoStatus.Information = Size;

    return STATUS_SUCCESS;
}


static NTSTATUS
PdoWriteConfig(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    ULONG Size;

    DPRINT1("PdoWriteConfig() called\n");

    /* Get PCI configuration space */
    Size = InterfaceBusSetBusData(DeviceObject,
                                  IrpSp->Parameters.ReadWriteConfig.WhichSpace,
                                  IrpSp->Parameters.ReadWriteConfig.Buffer,
                                  IrpSp->Parameters.ReadWriteConfig.Offset,
                                  IrpSp->Parameters.ReadWriteConfig.Length);

    if (Size != IrpSp->Parameters.ReadWriteConfig.Length)
    {
        DPRINT1("Size %lu  Length %lu\n", Size, IrpSp->Parameters.ReadWriteConfig.Length);
        Irp->IoStatus.Information = 0;
        return STATUS_UNSUCCESSFUL;
    }

    Irp->IoStatus.Information = Size;

    return STATUS_SUCCESS;
}

static NTSTATUS
PdoQueryDeviceRelations(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    PDEVICE_RELATIONS DeviceRelations;

    /* We only support TargetDeviceRelation for child PDOs */
    if (IrpSp->Parameters.QueryDeviceRelations.Type != TargetDeviceRelation)
        return Irp->IoStatus.Status;

    /* We can do this because we only return 1 PDO for TargetDeviceRelation */
    DeviceRelations = ExAllocatePoolWithTag(PagedPool, sizeof(*DeviceRelations), TAG_PCI);
    if (!DeviceRelations)
        return STATUS_INSUFFICIENT_RESOURCES;

    DeviceRelations->Count = 1;
    DeviceRelations->Objects[0] = DeviceObject;

    /* The PnP manager will remove this when it is done with the PDO */
    ObReferenceObject(DeviceObject);

    Irp->IoStatus.Information = (ULONG_PTR)DeviceRelations;

    return STATUS_SUCCESS;
}


/*
 * Walk an IO_RESOURCE_REQUIREMENTS_LIST and narrow every CmResourceTypeInterrupt
 * descriptor to the single system IRQ that ACPI says routes this device's INTx
 * pin.  Without this, the PCI bus driver hands the PnP arbiter
 * MinimumVector=0 / MaximumVector=0xFF for every PCI device, which it satisfies
 * by linearly walking the integer space and picking whatever vector happens
 * to be free -- on a hot-plugged device with all legacy IRQs already claimed
 * that lands well outside the IO-APIC's redirection-entry count and bug-checks
 * the HAL.
 */
static NTSTATUS
PdoFilterResourceRequirements(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    PPDO_DEVICE_EXTENSION DeviceExtension;
    PIO_RESOURCE_REQUIREMENTS_LIST OldList, NewList;
    PIO_RESOURCE_LIST AltList;
    PIO_RESOURCE_DESCRIPTOR Descriptor;
    NTSTATUS Status;
    ULONG SystemIrq;
    BOOLEAN IsLevelTriggered, IsActiveLow;
    BOOLEAN HasInterruptDescriptor = FALSE;
    ULONG i, j;

    DeviceExtension = (PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    /* Reject bridges (no INTx routing of their own to apply). */
    if (PCI_CONFIGURATION_TYPE(&DeviceExtension->PciDevice->PciConfig) != PCI_DEVICE_TYPE)
        return Irp->IoStatus.Status;

    if (DeviceExtension->PciDevice->PciConfig.u.type0.InterruptPin == 0)
        return Irp->IoStatus.Status;

    /* The PnP manager seeds Irp->IoStatus.Information with the existing
     * IO_RESOURCE_REQUIREMENTS_LIST (see IopInitiatePnpIrp).  An upstream
     * filter may have already replaced it. */
    OldList = (PIO_RESOURCE_REQUIREMENTS_LIST)Irp->IoStatus.Information;
    if (OldList == NULL)
        OldList = IrpSp->Parameters.FilterResourceRequirements.IoResourceRequirementList;
    if (OldList == NULL || OldList->ListSize == 0)
        return Irp->IoStatus.Status;

    AltList = &OldList->List[0];
    for (i = 0; i < OldList->AlternativeLists; i++)
    {
        for (j = 0; j < AltList->Count; j++)
        {
            if (AltList->Descriptors[j].Type == CmResourceTypeInterrupt)
            {
                HasInterruptDescriptor = TRUE;
                break;
            }
        }

        if (HasInterruptDescriptor)
            break;

        AltList = (PIO_RESOURCE_LIST)((PUCHAR)AltList +
                                      FIELD_OFFSET(IO_RESOURCE_LIST, Descriptors) +
                                      AltList->Count * sizeof(IO_RESOURCE_DESCRIPTOR));
    }

    if (!HasInterruptDescriptor)
        return Irp->IoStatus.Status;

    Status = PdoGetInterruptRoute(DeviceExtension,
                                  &SystemIrq,
                                  &IsLevelTriggered,
                                  &IsActiveLow);
    if (!NT_SUCCESS(Status))
    {
        if (Status != STATUS_NOT_SUPPORTED && Status != STATUS_NOT_FOUND)
            Irp->IoStatus.Status = Status;
        return Irp->IoStatus.Status;
    }

    NewList = ExAllocatePoolWithTag(PagedPool, OldList->ListSize, TAG_PCI);
    if (NewList == NULL)
    {
        Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlCopyMemory(NewList, OldList, OldList->ListSize);

    AltList = &NewList->List[0];
    for (i = 0; i < NewList->AlternativeLists; i++)
    {
        for (j = 0; j < AltList->Count; j++)
        {
            Descriptor = &AltList->Descriptors[j];
            if (Descriptor->Type != CmResourceTypeInterrupt ||
                (Descriptor->Flags & CM_RESOURCE_INTERRUPT_MESSAGE))
            {
                continue;
            }

            Descriptor->ShareDisposition = CmResourceShareShared;
            Descriptor->Flags = IsLevelTriggered ? CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE
                                                 : CM_RESOURCE_INTERRUPT_LATCHED;
            Descriptor->u.Interrupt.MinimumVector = SystemIrq;
            Descriptor->u.Interrupt.MaximumVector = SystemIrq;
        }

        AltList = (PIO_RESOURCE_LIST)((PUCHAR)AltList +
                                      FIELD_OFFSET(IO_RESOURCE_LIST, Descriptors) +
                                      AltList->Count * sizeof(IO_RESOURCE_DESCRIPTOR));
    }

    Status = PdoSetInterruptPolicy(SystemIrq,
                                   IsLevelTriggered,
                                   IsActiveLow);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(NewList, TAG_PCI);
        Irp->IoStatus.Status = Status;
        return Status;
    }

    DPRINT1("PCI: %02lx:%02lx.%lx pin %u routed to system IRQ %lu (0x%lx) "
            "(level=%u low=%u)\n",
            DeviceExtension->PciDevice->BusNumber,
            DeviceExtension->PciDevice->SlotNumber.u.bits.DeviceNumber,
            DeviceExtension->PciDevice->SlotNumber.u.bits.FunctionNumber,
            DeviceExtension->PciDevice->PciConfig.u.type0.InterruptPin,
            SystemIrq, SystemIrq, IsLevelTriggered, IsActiveLow);

    /* Whoever replaces the list frees the one it was handed, as on Windows.
     * The PnP manager keeps the list it gets back and drops the old one. */
    ExFreePool(OldList);
    Irp->IoStatus.Information = (ULONG_PTR)NewList;
    return STATUS_SUCCESS;
}


/*
 * IRP_MN_REMOVE_DEVICE: the PDO of a device that the last scan of its bus did
 * not find any more goes away, as on Windows; the PDO of a device that is
 * still there (disabled, failed) is kept for when it starts again. Returns
 * TRUE if the caller is to delete the PDO.
 */
static BOOLEAN
PdoRemoveDevice(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PPDO_DEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
    PFDO_DEVICE_EXTENSION FdoExtension;
    PPCI_DEVICE Device = DeviceExtension->PciDevice;
    KIRQL OldIrql;

    if (Device == NULL || Device->Present)
        return FALSE;

    FdoExtension = DeviceExtension->Fdo->DeviceExtension;
    KeAcquireSpinLock(&FdoExtension->DeviceListLock, &OldIrql);
    RemoveEntryList(&Device->ListEntry);
    KeReleaseSpinLock(&FdoExtension->DeviceListLock, OldIrql);

    DPRINT1("PCI: %02lx:%02x.%x is gone\n",
            Device->BusNumber,
            Device->SlotNumber.u.bits.DeviceNumber,
            Device->SlotNumber.u.bits.FunctionNumber);

    RtlFreeUnicodeString(&DeviceExtension->DeviceID);
    RtlFreeUnicodeString(&DeviceExtension->InstanceID);
    RtlFreeUnicodeString(&DeviceExtension->HardwareIDs);
    RtlFreeUnicodeString(&DeviceExtension->CompatibleIDs);
    RtlFreeUnicodeString(&DeviceExtension->DeviceDescription);
    RtlFreeUnicodeString(&DeviceExtension->DeviceLocation);
    DeviceExtension->PciDevice = NULL;
    ExFreePoolWithTag(Device, TAG_PCI);
    return TRUE;
}

/* A device that signals no messages keeps its configuration as it is */
static VOID
PdoStopMessages(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    if (((PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension)->Messages != NULL)
        PciMsiStop(DeviceObject);
}

/*** PUBLIC ******************************************************************/

NTSTATUS
PdoPnpControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
/*
 * FUNCTION: Handle Plug and Play IRPs for the child device
 * ARGUMENTS:
 *     DeviceObject = Pointer to physical device object of the child device
 *     Irp          = Pointer to IRP that should be handled
 * RETURNS:
 *     Status
 */
{
    PIO_STACK_LOCATION IrpSp;
    NTSTATUS Status;

    DPRINT("Called\n");

    Status = Irp->IoStatus.Status;

    IrpSp = IoGetCurrentIrpStackLocation(Irp);

    switch (IrpSp->MinorFunction)
    {
        case IRP_MN_DEVICE_USAGE_NOTIFICATION:
            DPRINT("Unimplemented IRP_MN_DEVICE_USAGE_NOTIFICATION received\n");
            break;

        case IRP_MN_EJECT:
            DPRINT("Unimplemented IRP_MN_EJECT received\n");
            break;

        case IRP_MN_QUERY_BUS_INFORMATION:
            Status = PdoQueryBusInformation(DeviceObject, Irp, IrpSp);
            break;

        case IRP_MN_QUERY_CAPABILITIES:
            Status = PdoQueryCapabilities(DeviceObject, Irp, IrpSp);
            break;

        case IRP_MN_QUERY_DEVICE_RELATIONS:
            Status = PdoQueryDeviceRelations(DeviceObject, Irp, IrpSp);
            break;

        case IRP_MN_QUERY_DEVICE_TEXT:
            DPRINT("IRP_MN_QUERY_DEVICE_TEXT received\n");
            Status = PdoQueryDeviceText(DeviceObject, Irp, IrpSp);
            break;

        case IRP_MN_QUERY_ID:
            DPRINT("IRP_MN_QUERY_ID received\n");
            Status = PdoQueryId(DeviceObject, Irp, IrpSp);
            break;

        case IRP_MN_QUERY_PNP_DEVICE_STATE:
            DPRINT("Unimplemented IRP_MN_QUERY_ID received\n");
            break;

        case IRP_MN_QUERY_RESOURCE_REQUIREMENTS:
            DPRINT("IRP_MN_QUERY_RESOURCE_REQUIREMENTS received\n");
            Status = PdoQueryResourceRequirements(DeviceObject, Irp, IrpSp);
            break;

        case IRP_MN_QUERY_RESOURCES:
            DPRINT("IRP_MN_QUERY_RESOURCES received\n");
            Status = PdoQueryResources(DeviceObject, Irp, IrpSp);
            break;

        case IRP_MN_SET_LOCK:
            DPRINT("Unimplemented IRP_MN_SET_LOCK received\n");
            break;

        case IRP_MN_START_DEVICE:
            Status = PdoStartDevice(DeviceObject, Irp, IrpSp);
            ((PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension)->Started = NT_SUCCESS(Status);
            break;

        case IRP_MN_REMOVE_DEVICE:
            ((PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension)->Started = FALSE;
            PdoStopMessages(DeviceObject);
            if (PdoRemoveDevice(DeviceObject))
            {
                /* The device is gone and so is its PDO */
                Irp->IoStatus.Status = STATUS_SUCCESS;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                IoDeleteDevice(DeviceObject);
                return STATUS_SUCCESS;
            }
            Status = STATUS_SUCCESS;
            break;

        case IRP_MN_STOP_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
            ((PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension)->Started = FALSE;
            PdoStopMessages(DeviceObject);
            Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
            Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_INTERFACE:
            DPRINT("IRP_MN_QUERY_INTERFACE received\n");
            Status = PdoQueryInterface(DeviceObject, Irp, IrpSp);
            break;

        case IRP_MN_READ_CONFIG:
            DPRINT("IRP_MN_READ_CONFIG received\n");
            Status = PdoReadConfig(DeviceObject, Irp, IrpSp);
            break;

        case IRP_MN_WRITE_CONFIG:
            DPRINT("IRP_MN_WRITE_CONFIG received\n");
            Status = PdoWriteConfig(DeviceObject, Irp, IrpSp);
            break;

        case IRP_MN_FILTER_RESOURCE_REQUIREMENTS:
            DPRINT("IRP_MN_FILTER_RESOURCE_REQUIREMENTS received\n");
            Status = PdoFilterResourceRequirements(DeviceObject, Irp, IrpSp);
            break;

        default:
            DPRINT1("Unknown IOCTL 0x%lx\n", IrpSp->MinorFunction);
            break;
    }

    if (Status != STATUS_PENDING)
    {
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }

    DPRINT("Leaving. Status 0x%X\n", Status);

    return Status;
}

NTSTATUS
PdoPowerControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
/*
 * FUNCTION: Handle power management IRPs for the child device
 * ARGUMENTS:
 *     DeviceObject = Pointer to physical device object of the child device
 *     Irp          = Pointer to IRP that should be handled
 * RETURNS:
 *     Status
 */
{
    PIO_STACK_LOCATION IrpSp;
    NTSTATUS Status = Irp->IoStatus.Status;

    DPRINT("Called\n");

    IrpSp = IoGetCurrentIrpStackLocation(Irp);

    switch (IrpSp->MinorFunction)
    {
        case IRP_MN_SET_POWER:
            if (IrpSp->Parameters.Power.Type == DevicePowerState &&
                IrpSp->Parameters.Power.State.DeviceState == PowerDeviceD0)
            {
                PciMsiPowerUp(DeviceObject);
            }
            Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_POWER:
            Status = STATUS_SUCCESS;
            break;
    }

    PoStartNextPowerIrp(Irp);
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    DPRINT("Leaving. Status 0x%X\n", Status);

    return Status;
}

/* EOF */
