/*
 * PROJECT:         ReactOS PCI bus driver
 * FILE:            fdo.c
 * PURPOSE:         PCI device object dispatch routines
 * PROGRAMMERS:     Casper S. Hornstrup (chorns@users.sourceforge.net)
 * UPDATE HISTORY:
 *      10-09-2001  CSH  Created
 */

#include "pci.h"

#include <acpiioct.h>
#include <wdmguid.h>

#define NDEBUG
#include <debug.h>

/*** PRIVATE *****************************************************************/

/*
 * Send a synchronous IRP_MN_QUERY_INTERFACE down the device stack to ask
 * the parent ACPI host-bridge PDO for its _PRT routing service.  Successful
 * queries and definitive NOT_SUPPORTED replies are cached; transient failures
 * remain retryable.
 */
NTSTATUS
PciFdoAcquireRoutingInterface(PFDO_DEVICE_EXTENSION FdoExtension)
{
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    PIRP Irp;
    PIO_STACK_LOCATION IrpSp;
    NTSTATUS Status;

    if (FdoExtension->RoutingQueried)
        return FdoExtension->RoutingValid ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;

    if (FdoExtension->Ldo == NULL)
        return STATUS_DEVICE_NOT_READY;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    RtlZeroMemory(&FdoExtension->Routing, sizeof(FdoExtension->Routing));
    FdoExtension->Routing.Size = sizeof(REACTOS_PCI_ROUTING_INTERFACE);
    FdoExtension->Routing.Version = REACTOS_PCI_ROUTING_INTERFACE_VERSION;

    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP,
                                       FdoExtension->Ldo,
                                       NULL,
                                       0,
                                       NULL,
                                       &Event,
                                       &IoStatus);
    if (Irp == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Irp->IoStatus.Information = 0;

    IrpSp = IoGetNextIrpStackLocation(Irp);
    IrpSp->MajorFunction = IRP_MJ_PNP;
    IrpSp->MinorFunction = IRP_MN_QUERY_INTERFACE;
    IrpSp->Parameters.QueryInterface.InterfaceType = &GUID_REACTOS_PCI_ROUTING_INTERFACE;
    IrpSp->Parameters.QueryInterface.Size = sizeof(REACTOS_PCI_ROUTING_INTERFACE);
    IrpSp->Parameters.QueryInterface.Version = REACTOS_PCI_ROUTING_INTERFACE_VERSION;
    IrpSp->Parameters.QueryInterface.Interface = (PINTERFACE)&FdoExtension->Routing;
    IrpSp->Parameters.QueryInterface.InterfaceSpecificData = NULL;

    Status = IoCallDriver(FdoExtension->Ldo, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    if (NT_SUCCESS(Status) && FdoExtension->Routing.RouteInterrupt != NULL)
    {
        FdoExtension->RoutingValid = TRUE;
        FdoExtension->RoutingQueried = TRUE;
        return STATUS_SUCCESS;
    }

    if (NT_SUCCESS(Status))
        Status = STATUS_NOT_SUPPORTED;
    if (Status == STATUS_NOT_SUPPORTED ||
        Status == STATUS_INVALID_DEVICE_REQUEST)
    {
        FdoExtension->RoutingQueried = TRUE;
        Status = STATUS_NOT_SUPPORTED;
    }

    DPRINT("PCI: ACPI _PRT routing interface unavailable (0x%lx)\n", Status);
    RtlZeroMemory(&FdoExtension->Routing, sizeof(FdoExtension->Routing));
    return Status;
}

static NTSTATUS
FdoLocateChildDevice(
    PPCI_DEVICE *Device,
    PFDO_DEVICE_EXTENSION DeviceExtension,
    PCI_SLOT_NUMBER SlotNumber,
    PPCI_COMMON_CONFIG PciConfig)
{
    PLIST_ENTRY CurrentEntry;
    PPCI_DEVICE CurrentDevice;

    DPRINT("Called\n");

    CurrentEntry = DeviceExtension->DeviceListHead.Flink;
    while (CurrentEntry != &DeviceExtension->DeviceListHead)
    {
        CurrentDevice = CONTAINING_RECORD(CurrentEntry, PCI_DEVICE, ListEntry);

        /*
         * If both vendor ID and device ID match, it is the same device. The
         * IDs of the debugging device are hidden (see FdoEnumerateDevices):
         * it is the device in its slot.
         */
        if ((SlotNumber.u.AsULONG == CurrentDevice->SlotNumber.u.AsULONG) &&
            (CurrentDevice->IsDebuggingDevice ||
             ((PciConfig->VendorID == CurrentDevice->PciConfig.VendorID) &&
              (PciConfig->DeviceID == CurrentDevice->PciConfig.DeviceID))))
        {
            *Device = CurrentDevice;
            DPRINT("Done\n");
            return STATUS_SUCCESS;
        }

        CurrentEntry = CurrentEntry->Flink;
    }

    *Device = NULL;
    DPRINT("Done\n");
    return STATUS_UNSUCCESSFUL;
}

static
BOOLEAN
PciIsDebuggingDevice(
    _In_ ULONG Bus,
    _In_ PCI_SLOT_NUMBER SlotNumber)
{
    ULONG i;

    if (!HasDebuggingDevice)
        return FALSE;

    for (i = 0; i < RTL_NUMBER_OF(PciDebuggingDevice); ++i)
    {
        if (PciDebuggingDevice[i].InUse &&
            PciDebuggingDevice[i].BusNumber == Bus &&
            PciDebuggingDevice[i].DeviceNumber == SlotNumber.u.bits.DeviceNumber &&
            PciDebuggingDevice[i].FunctionNumber == SlotNumber.u.bits.FunctionNumber)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/*
 * One boot log line for each function found on the bus, whether a driver
 * binds to it or not: where it is, what it is, and which bridge it is behind.
 */
static
VOID
FdoLogNewDevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PFDO_DEVICE_EXTENSION DeviceExtension,
    _In_ PCI_SLOT_NUMBER SlotNumber,
    _In_ PPCI_COMMON_CONFIG PciConfig)
{
    PDEVICE_OBJECT Ldo = DeviceExtension->Ldo;
    PPDO_DEVICE_EXTENSION Parent;
    CHAR Bridge[16] = "host";
    CHAR Extra[48] = "";

    /* A secondary bus: the bridge is a PCI device of ours */
    if (Ldo && (Ldo->DriverObject == DeviceObject->DriverObject))
    {
        Parent = (PPDO_DEVICE_EXTENSION)Ldo->DeviceExtension;
        if (!Parent->Common.IsFDO && Parent->PciDevice)
        {
            RtlStringCbPrintfA(Bridge, sizeof(Bridge), "%02lx:%02x.%x",
                               Parent->PciDevice->BusNumber,
                               Parent->PciDevice->SlotNumber.u.bits.DeviceNumber,
                               Parent->PciDevice->SlotNumber.u.bits.FunctionNumber);
        }
    }

    switch (PCI_CONFIGURATION_TYPE(PciConfig))
    {
        case PCI_DEVICE_TYPE:
            RtlStringCbPrintfA(Extra, sizeof(Extra), "subsys %04x:%04x",
                               PciConfig->u.type0.SubVendorID,
                               PciConfig->u.type0.SubSystemID);
            break;
        case PCI_BRIDGE_TYPE:
            RtlStringCbPrintfA(Extra, sizeof(Extra), "buses %02x-%02x",
                               PciConfig->u.type1.SecondaryBus,
                               PciConfig->u.type1.SubordinateBus);
            break;
        case PCI_CARDBUS_BRIDGE_TYPE:
            RtlStringCbPrintfA(Extra, sizeof(Extra), "buses %02x-%02x",
                               PciConfig->u.type2.SecondaryBus,
                               PciConfig->u.type2.SubordinateBus);
            break;
    }

    DPRINT1("PCI: %02lx:%02x.%x %04x:%04x %s rev %02x class %02x/%02x/%02x hdr %02x behind %s\n",
            DeviceExtension->BusNumber,
            SlotNumber.u.bits.DeviceNumber,
            SlotNumber.u.bits.FunctionNumber,
            PciConfig->VendorID,
            PciConfig->DeviceID,
            Extra,
            PciConfig->RevisionID,
            PciConfig->BaseClass,
            PciConfig->SubClass,
            PciConfig->ProgIf,
            PciConfig->HeaderType,
            Bridge);
}

static NTSTATUS
FdoEnumerateDevices(
    PDEVICE_OBJECT DeviceObject)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;
    PCI_COMMON_CONFIG PciConfig;
    PPCI_DEVICE Device;
    PCI_SLOT_NUMBER SlotNumber;
    ULONG DeviceNumber;
    ULONG FunctionNumber;
    ULONG Size;
    NTSTATUS Status;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    DPRINT("Called\n");

    DeviceExtension = (PFDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    DeviceExtension->DeviceListCount = 0;

    /* What this scan does not find again is gone */
    KeAcquireSpinLock(&DeviceExtension->DeviceListLock, &OldIrql);
    for (Entry = DeviceExtension->DeviceListHead.Flink;
         Entry != &DeviceExtension->DeviceListHead;
         Entry = Entry->Flink)
    {
        CONTAINING_RECORD(Entry, PCI_DEVICE, ListEntry)->Present = FALSE;
    }
    KeReleaseSpinLock(&DeviceExtension->DeviceListLock, OldIrql);

    /* Enumerate devices on the PCI bus */
    SlotNumber.u.AsULONG = 0;
    for (DeviceNumber = 0; DeviceNumber < PCI_MAX_DEVICES; DeviceNumber++)
    {
        SlotNumber.u.bits.DeviceNumber = DeviceNumber;
        for (FunctionNumber = 0; FunctionNumber < PCI_MAX_FUNCTION; FunctionNumber++)
        {
            SlotNumber.u.bits.FunctionNumber = FunctionNumber;

            DPRINT("Bus %1lu  Device %2lu  Func %1lu\n",
                   DeviceExtension->BusNumber,
                   DeviceNumber,
                   FunctionNumber);

            RtlZeroMemory(&PciConfig,
                          sizeof(PCI_COMMON_CONFIG));

            Size = HalGetBusData(PCIConfiguration,
                                 DeviceExtension->BusNumber,
                                 SlotNumber.u.AsULONG,
                                 &PciConfig,
                                 PCI_COMMON_HDR_LENGTH);
            DPRINT("Size %lu\n", Size);
            if (Size != PCI_COMMON_HDR_LENGTH ||
                PciConfig.VendorID == PCI_INVALID_VENDORID ||
                PciConfig.VendorID == 0)
            {
                if (FunctionNumber == 0)
                {
                    break;
                }
                else
                {
                    continue;
                }
            }

            DPRINT("Bus %1lu  Device %2lu  Func %1lu  VenID 0x%04hx  DevID 0x%04hx\n",
                   DeviceExtension->BusNumber,
                   DeviceNumber,
                   FunctionNumber,
                   PciConfig.VendorID,
                   PciConfig.DeviceID);

            Status = FdoLocateChildDevice(&Device, DeviceExtension, SlotNumber, &PciConfig);
            if (!NT_SUCCESS(Status))
            {
                Device = ExAllocatePoolWithTag(NonPagedPool, sizeof(PCI_DEVICE), TAG_PCI);
                if (!Device)
                {
                    /* FIXME: Cleanup resources for already discovered devices */
                    return STATUS_INSUFFICIENT_RESOURCES;
                }

                RtlZeroMemory(Device,
                              sizeof(PCI_DEVICE));

                Device->BusNumber = DeviceExtension->BusNumber;

                /* Once, when the device is first found */
                FdoLogNewDevice(DeviceObject, DeviceExtension, SlotNumber, &PciConfig);

                if (PciIsDebuggingDevice(DeviceExtension->BusNumber, SlotNumber))
                {
                    Device->IsDebuggingDevice = TRUE;

                    /*
                     * ReactOS-specific: apply a hack
                     * to prevent driver installation for the debugging device.
                     * NOTE: Nothing to do for IEEE 1394 devices; NT5.1 and NT5.2
                     * support IEEE 1394 debugging.
                     *
                     * FIXME: We should set the device problem code
                     * CM_PROB_USED_BY_DEBUGGER instead.
                     */
                    if (PciConfig.BaseClass != PCI_CLASS_SERIAL_BUS_CTLR ||
                        PciConfig.SubClass != PCI_SUBCLASS_SB_IEEE1394)
                    {
                        PciConfig.VendorID = 0xDEAD;
                        PciConfig.DeviceID = 0xBEEF;
                    }
                }

                RtlCopyMemory(&Device->SlotNumber,
                              &SlotNumber,
                              sizeof(PCI_SLOT_NUMBER));

                RtlCopyMemory(&Device->PciConfig,
                              &PciConfig,
                              sizeof(PCI_COMMON_CONFIG));

                ExInterlockedInsertTailList(
                    &DeviceExtension->DeviceListHead,
                    &Device->ListEntry,
                    &DeviceExtension->DeviceListLock);
            }

            if (!Device->Present)
            {
                Device->Present = TRUE;
                DeviceExtension->DeviceListCount++;
            }

            /* Skip to next device if the current one is not a multifunction device */
            if ((FunctionNumber == 0) &&
                ((PciConfig.HeaderType & 0x80) == 0))
            {
                break;
            }
        }
    }

    /* A device that is gone before it ever got a PDO is simply forgotten */
    KeAcquireSpinLock(&DeviceExtension->DeviceListLock, &OldIrql);
    for (Entry = DeviceExtension->DeviceListHead.Flink;
         Entry != &DeviceExtension->DeviceListHead;
         )
    {
        Device = CONTAINING_RECORD(Entry, PCI_DEVICE, ListEntry);
        Entry = Entry->Flink;
        if (!Device->Present && Device->Pdo == NULL)
        {
            RemoveEntryList(&Device->ListEntry);
            ExFreePoolWithTag(Device, TAG_PCI);
        }
    }
    KeReleaseSpinLock(&DeviceExtension->DeviceListLock, OldIrql);

    DPRINT("Done\n");

    return STATUS_SUCCESS;
}


static NTSTATUS
FdoQueryBusRelations(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    PPDO_DEVICE_EXTENSION PdoDeviceExtension = NULL;
    PFDO_DEVICE_EXTENSION DeviceExtension;
    PDEVICE_RELATIONS Relations;
    PLIST_ENTRY CurrentEntry;
    PPCI_DEVICE Device;
    NTSTATUS Status;
    BOOLEAN ErrorOccurred;
    NTSTATUS ErrorStatus;
    ULONG Size;
    ULONG i;

    UNREFERENCED_PARAMETER(IrpSp);

    DPRINT("Called\n");

    ErrorStatus = STATUS_INSUFFICIENT_RESOURCES;

    Status = STATUS_SUCCESS;

    ErrorOccurred = FALSE;

    FdoEnumerateDevices(DeviceObject);

    DeviceExtension = (PFDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    if (Irp->IoStatus.Information)
    {
        /* FIXME: Another bus driver has already created a DEVICE_RELATIONS
                  structure so we must merge this structure with our own */
        DPRINT1("FIXME: leaking old bus relations\n");
    }

    Size = FIELD_OFFSET(DEVICE_RELATIONS, Objects) +
           sizeof(Relations->Objects[0]) * max(DeviceExtension->DeviceListCount, 1);
    Relations = ExAllocatePoolWithTag(PagedPool, Size, TAG_PCI);
    if (!Relations)
        return STATUS_INSUFFICIENT_RESOURCES;

    Relations->Count = DeviceExtension->DeviceListCount;

    i = 0;
    CurrentEntry = DeviceExtension->DeviceListHead.Flink;
    while (CurrentEntry != &DeviceExtension->DeviceListHead)
    {
        Device = CONTAINING_RECORD(CurrentEntry, PCI_DEVICE, ListEntry);

        /* A device that is gone is not reported: the PnP manager removes it */
        if (!Device->Present)
        {
            CurrentEntry = CurrentEntry->Flink;
            continue;
        }

        PdoDeviceExtension = NULL;

        if (!Device->Pdo)
        {
            /* Create a physical device object for the
               device as it does not already have one */
            Status = IoCreateDevice(DeviceObject->DriverObject,
                                    sizeof(PDO_DEVICE_EXTENSION),
                                    NULL,
                                    FILE_DEVICE_CONTROLLER,
                                    FILE_AUTOGENERATED_DEVICE_NAME,
                                    FALSE,
                                    &Device->Pdo);
            if (!NT_SUCCESS(Status))
            {
                DPRINT("IoCreateDevice() failed with status 0x%X\n", Status);
                ErrorStatus = Status;
                ErrorOccurred = TRUE;
                break;
            }

            Device->Pdo->Flags &= ~DO_DEVICE_INITIALIZING;

            //Device->Pdo->Flags |= DO_POWER_PAGABLE;

            PdoDeviceExtension = (PPDO_DEVICE_EXTENSION)Device->Pdo->DeviceExtension;

            RtlZeroMemory(PdoDeviceExtension, sizeof(PDO_DEVICE_EXTENSION));

            PdoDeviceExtension->Common.IsFDO = FALSE;

            PdoDeviceExtension->Common.DeviceObject = Device->Pdo;

            PdoDeviceExtension->Common.DevicePowerState = PowerDeviceD0;

            PdoDeviceExtension->Fdo = DeviceObject;

            PdoDeviceExtension->PciDevice = Device;

            /* Add Device ID string */
            Status = PciCreateDeviceIDString(&PdoDeviceExtension->DeviceID, Device);
            if (!NT_SUCCESS(Status))
            {
                ErrorStatus = Status;
                ErrorOccurred = TRUE;
                break;
            }

            DPRINT("DeviceID: %S\n", PdoDeviceExtension->DeviceID.Buffer);

            /* Add Instance ID string */
            Status = PciCreateInstanceIDString(&PdoDeviceExtension->InstanceID, Device);
            if (!NT_SUCCESS(Status))
            {
                ErrorStatus = Status;
                ErrorOccurred = TRUE;
                break;
            }

            /* Add Hardware IDs string */
            Status = PciCreateHardwareIDsString(&PdoDeviceExtension->HardwareIDs, Device);
            if (!NT_SUCCESS(Status))
            {
                ErrorStatus = Status;
                ErrorOccurred = TRUE;
                break;
            }

            /* Add Compatible IDs string */
            Status = PciCreateCompatibleIDsString(&PdoDeviceExtension->CompatibleIDs, Device);
            if (!NT_SUCCESS(Status))
            {
                ErrorStatus = Status;
                ErrorOccurred = TRUE;
                break;
            }

             /* Add device description string */
            Status = PciCreateDeviceDescriptionString(&PdoDeviceExtension->DeviceDescription, Device);
            if (!NT_SUCCESS(Status))
            {
                ErrorStatus = Status;
                ErrorOccurred = TRUE;
                break;
            }

            /* Add device location string */
            Status = PciCreateDeviceLocationString(&PdoDeviceExtension->DeviceLocation, Device);
            if (!NT_SUCCESS(Status))
            {
                ErrorStatus = Status;
                ErrorOccurred = TRUE;
                break;
            }
        }

        /* Reference the physical device object. The PnP manager
           will dereference it again when it is no longer needed */
        ObReferenceObject(Device->Pdo);

        Relations->Objects[i] = Device->Pdo;

        i++;

        CurrentEntry = CurrentEntry->Flink;
    }

    if (ErrorOccurred)
    {
        /* FIXME: Cleanup all new PDOs created in this call. Please give me SEH!!! ;-) */
        /* FIXME: Should IoAttachDeviceToDeviceStack() be undone? */
        if (PdoDeviceExtension)
        {
            RtlFreeUnicodeString(&PdoDeviceExtension->DeviceID);
            RtlFreeUnicodeString(&PdoDeviceExtension->InstanceID);
            RtlFreeUnicodeString(&PdoDeviceExtension->HardwareIDs);
            RtlFreeUnicodeString(&PdoDeviceExtension->CompatibleIDs);
            RtlFreeUnicodeString(&PdoDeviceExtension->DeviceDescription);
            RtlFreeUnicodeString(&PdoDeviceExtension->DeviceLocation);
        }

        ExFreePoolWithTag(Relations, TAG_PCI);
        return ErrorStatus;
    }

    Irp->IoStatus.Information = (ULONG_PTR)Relations;

    DPRINT("Done\n");

    return Status;
}


/* Adds one producer address range of a _CRS large resource descriptor */
static
VOID
PciFdoAddWindow(
    _Inout_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ UCHAR AddressSpaceType,
    _In_ UCHAR GeneralFlags,
    _In_ ULONGLONG Minimum,
    _In_ ULONGLONG Maximum,
    _In_ ULONGLONG Length)
{
    PPCI_BUS_WINDOW Window;

    /* Bit 0 of the general flags: 0 = this device produces (forwards) the range */
    if (GeneralFlags & 1)
        return;

    /* 0 = memory, 1 = I/O; bus numbers are not BAR ranges */
    if (AddressSpaceType > 1)
        return;

    if (Length == 0 || Maximum < Minimum)
        return;

    /* A window holds Length bytes from Minimum; a template whose fixed
     * maximum is set uses Maximum too, take the tighter of the two */
    if (Minimum + Length - 1 < Maximum)
        Maximum = Minimum + Length - 1;

    if (FdoExtension->WindowCount >= PCI_MAX_BUS_WINDOWS)
    {
        DPRINT1("PCI: bus %lu has more than %u windows, ignoring 0x%I64x-0x%I64x\n",
                FdoExtension->BusNumber, PCI_MAX_BUS_WINDOWS, Minimum, Maximum);
        return;
    }

    Window = &FdoExtension->Windows[FdoExtension->WindowCount++];
    Window->Type = (AddressSpaceType == 1) ? CmResourceTypePort : CmResourceTypeMemory;
    Window->Prefetchable = FALSE;
    Window->Start = Minimum;
    Window->End = Maximum;
    DPRINT1("PCI: bus %lu %s window 0x%I64x-0x%I64x\n",
            FdoExtension->BusNumber,
            (AddressSpaceType == 1) ? "I/O" : "memory",
            Minimum, Maximum);
}

static
ULONGLONG
PciReadLe(
    _In_reads_bytes_(Size) const UCHAR *Data,
    _In_ ULONG Size)
{
    ULONGLONG Value = 0;

    while (Size--)
        Value = (Value << 8) | Data[Size];

    return Value;
}

/*
 * Reads the windows a host bridge forwards to its bus: the producer address
 * space descriptors of its _CRS, which the ACPI driver below evaluates.
 * Windows' pci.sys arbitrates the root bus children inside the same ranges,
 * which it receives from ACPI as the root bus' resources. A bus without an
 * ACPI _CRS keeps no windows, see PciFdoQueryBridgeWindows for a bridge.
 */
static
VOID
PciFdoQueryWindows(
    _Inout_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    ACPI_EVAL_INPUT_BUFFER Input;
    PACPI_EVAL_OUTPUT_BUFFER Output;
    PACPI_METHOD_ARGUMENT Argument;
    IO_STATUS_BLOCK IoStatus;
    const ULONG OutputSize = PAGE_SIZE;
    const UCHAR *Data;
    ULONG Offset, Size, DescriptorLength;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;
    UCHAR Tag;

    PAGED_CODE();

    FdoExtension->WindowCount = 0;

    Output = ExAllocatePoolZero(PagedPool, OutputSize, TAG_PCI);
    if (Output == NULL)
        return;

    RtlZeroMemory(&Input, sizeof(Input));
    Input.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    Input.MethodNameAsUlong = 'SRC_';

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(IOCTL_ACPI_EVAL_METHOD,
                                        FdoExtension->Ldo,
                                        &Input,
                                        sizeof(Input),
                                        Output,
                                        OutputSize,
                                        FALSE,
                                        &Event,
                                        &IoStatus);
    if (Irp == NULL)
        goto Quit;

    Status = IoCallDriver(FdoExtension->Ldo, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    if (!NT_SUCCESS(Status) ||
        Output->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE ||
        Output->Count < 1)
    {
        DPRINT("PCI: no _CRS for bus %lu (0x%lx)\n", FdoExtension->BusNumber, Status);
        goto Quit;
    }

    Argument = &Output->Argument[0];
    if (Argument->Type != ACPI_METHOD_ARGUMENT_BUFFER ||
        FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument[0].Data) + Argument->DataLength > OutputSize)
    {
        DPRINT1("PCI: _CRS of bus %lu is not a buffer\n", FdoExtension->BusNumber);
        goto Quit;
    }

    /* Walk the resource template (ACPI 6.5, 6.4 Resource Data Types) */
    Data = Argument->Data;
    Size = Argument->DataLength;
    for (Offset = 0; Offset < Size; Offset += DescriptorLength)
    {
        Tag = Data[Offset];
        if (!(Tag & 0x80))
        {
            /* Small descriptor: no windows here, stop at the end tag */
            if (((Tag >> 3) & 0x0F) == 0x0F)
                break;
            DescriptorLength = 1 + (Tag & 0x07);
            continue;
        }

        if (Offset + 3 > Size)
            break;
        DescriptorLength = 3 + (ULONG)PciReadLe(&Data[Offset + 1], 2);
        if (Offset + DescriptorLength > Size)
            break;

        switch (Tag & 0x7F)
        {
            case 0x07: /* DWord Address Space */
                if (DescriptorLength < 26)
                    break;
                PciFdoAddWindow(FdoExtension, Data[Offset + 3], Data[Offset + 4],
                                PciReadLe(&Data[Offset + 10], 4) + PciReadLe(&Data[Offset + 18], 4),
                                PciReadLe(&Data[Offset + 14], 4) + PciReadLe(&Data[Offset + 18], 4),
                                PciReadLe(&Data[Offset + 22], 4));
                break;

            case 0x08: /* Word Address Space */
                if (DescriptorLength < 16)
                    break;
                PciFdoAddWindow(FdoExtension, Data[Offset + 3], Data[Offset + 4],
                                PciReadLe(&Data[Offset + 8], 2) + PciReadLe(&Data[Offset + 12], 2),
                                PciReadLe(&Data[Offset + 10], 2) + PciReadLe(&Data[Offset + 12], 2),
                                PciReadLe(&Data[Offset + 14], 2));
                break;

            case 0x0A: /* QWord Address Space */
                if (DescriptorLength < 46)
                    break;
                PciFdoAddWindow(FdoExtension, Data[Offset + 3], Data[Offset + 4],
                                PciReadLe(&Data[Offset + 14], 8) + PciReadLe(&Data[Offset + 30], 8),
                                PciReadLe(&Data[Offset + 22], 8) + PciReadLe(&Data[Offset + 30], 8),
                                PciReadLe(&Data[Offset + 38], 8));
                break;

            case 0x0B: /* Extended Address Space */
                if (DescriptorLength < 56)
                    break;
                PciFdoAddWindow(FdoExtension, Data[Offset + 3], Data[Offset + 4],
                                PciReadLe(&Data[Offset + 16], 8) + PciReadLe(&Data[Offset + 32], 8),
                                PciReadLe(&Data[Offset + 24], 8) + PciReadLe(&Data[Offset + 32], 8),
                                PciReadLe(&Data[Offset + 40], 8));
                break;

            default:
                break;
        }
    }

Quit:
    ExFreePoolWithTag(Output, TAG_PCI);
}

static NTSTATUS
FdoStartDevice(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;
    PCM_RESOURCE_LIST AllocatedResources;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR ResourceDescriptor;
    ULONG FoundBusNumber = FALSE;
    NTSTATUS Status;
    ULONG i;

    DPRINT("Called\n");

    DeviceExtension = (PFDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    ASSERT(DeviceExtension->State == dsStopped);

    /*
     * Some ACPI-only platforms, including QEMU virt on ARM64, expose the
     * host bridge but do not provide a translated bus-number resource during
     * early boot. The root PCI bus is still usable and HAL config-space access
     * already defaults to segment/bus 0, so keep the bus driver alive.
     */
    DeviceExtension->BusNumber = 0;
    AllocatedResources = IoGetCurrentIrpStackLocation(Irp)->Parameters.StartDevice.AllocatedResources;
    if (AllocatedResources && AllocatedResources->Count >= 1)
    {
        if (AllocatedResources->List[0].PartialResourceList.Version != 1 ||
            AllocatedResources->List[0].PartialResourceList.Revision != 1)
        {
            return STATUS_REVISION_MISMATCH;
        }

        /* By default, use the bus number in the resource list header */
        DeviceExtension->BusNumber = AllocatedResources->List[0].BusNumber;

        for (i = 0; i < AllocatedResources->List[0].PartialResourceList.Count; i++)
        {
            ResourceDescriptor = &AllocatedResources->List[0].PartialResourceList.PartialDescriptors[i];
            switch (ResourceDescriptor->Type)
            {
                case CmResourceTypeBusNumber:
                    if (FoundBusNumber || ResourceDescriptor->u.BusNumber.Length < 1)
                        return STATUS_INVALID_PARAMETER;

                    /* Use this one instead */
                    ASSERT(AllocatedResources->List[0].BusNumber == ResourceDescriptor->u.BusNumber.Start);
                    DeviceExtension->BusNumber = ResourceDescriptor->u.BusNumber.Start;
                    DPRINT("Found bus number resource: %lu\n", DeviceExtension->BusNumber);
                    FoundBusNumber = TRUE;
                    break;

                default:
                    DPRINT("Unknown resource descriptor type 0x%x\n", ResourceDescriptor->Type);
            }
        }
    }
    else
    {
        DPRINT1("PCI: No bus resources, defaulting root bus to 0\n");
    }

    if (DeviceExtension->Pdo != NULL &&
        DeviceExtension->Pdo->DriverObject == DeviceObject->DriverObject)
    {
        /*
         * The secondary bus of one of our bridges: its children are placed
         * inside the windows the bridge was given. Started again after a
         * stop (a rebalance), the bridge may have other windows: the PnP
         * manager let go of the arbiters before the start, and none of the
         * children holds resources (see FdoQueryStopDevice).
         */
        PciDeleteBusArbiters(DeviceExtension);
        Status = PciInitializeBusArbiters(DeviceExtension, AllocatedResources);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    else
    {
        PciFdoQueryWindows(DeviceExtension);
    }

    DeviceExtension->State = dsStarted;

    /* The devices found on the bus stay across a stop */
    if (!DeviceExtension->Initialized)
    {
        InitializeListHead(&DeviceExtension->DeviceListHead);
        KeInitializeSpinLock(&DeviceExtension->DeviceListLock);
        DeviceExtension->DeviceListCount = 0;

        ExInterlockedInsertTailList(
            &DriverExtension->BusListHead,
            &DeviceExtension->ListEntry,
            &DriverExtension->BusListLock);
        DeviceExtension->Initialized = TRUE;
    }

  Irp->IoStatus.Information = 0;

  return STATUS_SUCCESS;
}


/*
 * The bus goes away: the PnP manager removed its children before it, and as
 * on Windows their bus driver deletes their PDOs now, the PnP manager does
 * not send them anything more.
 */
static
VOID
FdoRemoveDevice(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PFDO_DEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
    PPDO_DEVICE_EXTENSION PdoExtension;
    PPCI_DEVICE Device;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    PAGED_CODE();

    if (!DeviceExtension->Initialized)
        return;

    KeAcquireSpinLock(&DriverExtension->BusListLock, &OldIrql);
    RemoveEntryList(&DeviceExtension->ListEntry);
    KeReleaseSpinLock(&DriverExtension->BusListLock, OldIrql);

    PciDeleteBusArbiters(DeviceExtension);

    while (!IsListEmpty(&DeviceExtension->DeviceListHead))
    {
        Entry = RemoveHeadList(&DeviceExtension->DeviceListHead);
        Device = CONTAINING_RECORD(Entry, PCI_DEVICE, ListEntry);
        if (Device->Pdo != NULL)
        {
            PdoExtension = Device->Pdo->DeviceExtension;
            RtlFreeUnicodeString(&PdoExtension->DeviceID);
            RtlFreeUnicodeString(&PdoExtension->InstanceID);
            RtlFreeUnicodeString(&PdoExtension->HardwareIDs);
            RtlFreeUnicodeString(&PdoExtension->CompatibleIDs);
            RtlFreeUnicodeString(&PdoExtension->DeviceDescription);
            RtlFreeUnicodeString(&PdoExtension->DeviceLocation);
            PdoExtension->PciDevice = NULL;
            IoDeleteDevice(Device->Pdo);
        }
        ExFreePoolWithTag(Device, TAG_PCI);
    }
    DeviceExtension->DeviceListCount = 0;
    DeviceExtension->State = dsRemoved;
    DeviceExtension->Initialized = FALSE;
}

/*
 * IRP_MN_QUERY_STOP_DEVICE: the PnP manager stops a bridge to give it other
 * windows (a rebalance, for a device hot-added behind it that does not fit in
 * the windows it has). As Windows' pci.sys, a root bus, whose ranges are
 * fixed, cannot be stopped. Neither can a bus with a started child: it would
 * decode outside the windows the bridge gets.
 */
static
NTSTATUS
FdoQueryStopDevice(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PFDO_DEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
    PPCI_DEVICE Device;
    PLIST_ENTRY Entry;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    if (DeviceExtension->Pdo == NULL ||
        DeviceExtension->Pdo->DriverObject != DeviceObject->DriverObject)
    {
        return STATUS_UNSUCCESSFUL;
    }

    KeAcquireSpinLock(&DeviceExtension->DeviceListLock, &OldIrql);
    for (Entry = DeviceExtension->DeviceListHead.Flink;
         Entry != &DeviceExtension->DeviceListHead;
         Entry = Entry->Flink)
    {
        Device = CONTAINING_RECORD(Entry, PCI_DEVICE, ListEntry);
        if (Device->Pdo != NULL &&
            ((PPDO_DEVICE_EXTENSION)Device->Pdo->DeviceExtension)->Started)
        {
            Status = STATUS_UNSUCCESSFUL;
            break;
        }
    }
    KeReleaseSpinLock(&DeviceExtension->DeviceListLock, OldIrql);

    DPRINT1("PCI: bus %lu %s be stopped\n", DeviceExtension->BusNumber,
            NT_SUCCESS(Status) ? "can" : "cannot");
    return Status;
}

/*** PUBLIC ******************************************************************/

NTSTATUS
FdoPnpControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
/*
 * FUNCTION: Handle Plug and Play IRPs for the PCI device object
 * ARGUMENTS:
 *     DeviceObject = Pointer to functional device object of the PCI driver
 *     Irp          = Pointer to IRP that should be handled
 * RETURNS:
 *     Status
 */
{
    PFDO_DEVICE_EXTENSION DeviceExtension;
    PIO_STACK_LOCATION IrpSp;
    NTSTATUS Status = Irp->IoStatus.Status;

    DPRINT("Called\n");

    DeviceExtension = DeviceObject->DeviceExtension;

    IrpSp = IoGetCurrentIrpStackLocation(Irp);
    switch (IrpSp->MinorFunction)
    {
#if 0
        case IRP_MN_CANCEL_REMOVE_DEVICE:
            Status = STATUS_NOT_IMPLEMENTED;
            break;

        case IRP_MN_CANCEL_STOP_DEVICE:
            Status = STATUS_NOT_IMPLEMENTED;
            break;

        case IRP_MN_DEVICE_USAGE_NOTIFICATION:
            Status = STATUS_NOT_IMPLEMENTED;
            break;

        case IRP_MN_FILTER_RESOURCE_REQUIREMENTS:
            Status = STATUS_NOT_IMPLEMENTED;
            break;
#endif
        case IRP_MN_QUERY_DEVICE_RELATIONS:
            if (IrpSp->Parameters.QueryDeviceRelations.Type != BusRelations)
                break;

            Status = FdoQueryBusRelations(DeviceObject, Irp, IrpSp);
            if (!NT_SUCCESS(Status))
            {
                Irp->IoStatus.Status = Status;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                return Status;
            }

            /*
             * Pass the relations down like any function driver does: the
             * ACPI PDO of a host bridge, or the ACPI filter over the PDO of a
             * PCI-to-PCI bridge, attaches its bus filters to the children.
             */
            break;
#if 0
        case IRP_MN_QUERY_PNP_DEVICE_STATE:
            Status = STATUS_NOT_IMPLEMENTED;
            break;

        case IRP_MN_QUERY_REMOVE_DEVICE:
            Status = STATUS_NOT_IMPLEMENTED;
            break;
#endif
        case IRP_MN_START_DEVICE:
            DPRINT("IRP_MN_START_DEVICE received\n");
            Status = STATUS_UNSUCCESSFUL;

            if (IoForwardIrpSynchronously(DeviceExtension->Ldo, Irp))
            {
                Status = Irp->IoStatus.Status;
                if (NT_SUCCESS(Status))
                {
                    Status = FdoStartDevice(DeviceObject, Irp);
                }
            }

            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;

        case IRP_MN_QUERY_STOP_DEVICE:
            Status = FdoQueryStopDevice(DeviceObject);
            if (!NT_SUCCESS(Status))
            {
                Irp->IoStatus.Status = Status;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                return Status;
            }
            break;

        case IRP_MN_CANCEL_STOP_DEVICE:
            Status = STATUS_SUCCESS;
            break;

        case IRP_MN_STOP_DEVICE:
            /* Started again with the new windows of the bridge */
            DeviceExtension->State = dsStopped;
            Status = STATUS_SUCCESS;
            break;
#if 0
        case IRP_MN_SURPRISE_REMOVAL:
            Status = STATUS_NOT_IMPLEMENTED;
            break;
#endif

        case IRP_MN_FILTER_RESOURCE_REQUIREMENTS:
            break;

        case IRP_MN_QUERY_INTERFACE:
            if (RtlCompareMemory(IrpSp->Parameters.QueryInterface.InterfaceType,
                                 &GUID_ARBITER_INTERFACE_STANDARD,
                                 sizeof(GUID)) == sizeof(GUID))
            {
                /* The arbiters are of this bus, not of the device below */
                Status = PciQueryArbiterInterface(DeviceExtension, IrpSp);
                Irp->IoStatus.Status = Status;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                return Status;
            }
            break;

        case IRP_MN_REMOVE_DEVICE:
            FdoRemoveDevice(DeviceObject);

            /* The device below removes itself */
            Irp->IoStatus.Status = STATUS_SUCCESS;
            IoSkipCurrentIrpStackLocation(Irp);
            Status = IoCallDriver(DeviceExtension->Ldo, Irp);

            /* Detach the device object from the device stack and delete it */
            IoDetachDevice(DeviceExtension->Ldo);
            IoDeleteDevice(DeviceObject);
            return Status;

        case IRP_MN_QUERY_CAPABILITIES:
        case IRP_MN_QUERY_PNP_DEVICE_STATE:
            /* Don't print the warning, too much noise */
            break;

        default:
            DPRINT1("Unknown PNP minor function 0x%x\n", IrpSp->MinorFunction);
            break;
    }

    Irp->IoStatus.Status = Status;
    IoSkipCurrentIrpStackLocation(Irp);
    Status = IoCallDriver(DeviceExtension->Ldo, Irp);

    DPRINT("Leaving. Status 0x%lx\n", Status);

    return Status;
}


NTSTATUS
FdoPowerControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
/*
 * FUNCTION: Handle power management IRPs for the PCI device object
 * ARGUMENTS:
 *     DeviceObject = Pointer to functional device object of the PCI driver
 *     Irp          = Pointer to IRP that should be handled
 * RETURNS:
 *     Status
 */
{
    PFDO_DEVICE_EXTENSION DeviceExtension;
    NTSTATUS Status;

    DPRINT("Called\n");

    DeviceExtension = DeviceObject->DeviceExtension;

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    Status = PoCallDriver(DeviceExtension->Ldo, Irp);

    DPRINT("Leaving. Status 0x%X\n", Status);

    return Status;
}

/* EOF */
