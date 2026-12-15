/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Kernel-Mode Test Suite - IRP_MN_FILTER_RESOURCE_REQUIREMENTS through a video port stack
 *
 * The PnP manager sends IRP_MN_FILTER_RESOURCE_REQUIREMENTS to the top of a
 * device stack with the current list in Irp->IoStatus.Information. Each driver
 * works on the list there, which a driver below it may have replaced, and a
 * driver that replaces the list frees the one it was handed.
 *
 * On an ACPI machine the PCI bus driver replaces the interrupt requirement of a
 * device with the line its _PRT routes the pin to. The video port above it adds
 * the legacy ranges of a VGA-compatible miniport. When the video port started
 * again from the list in the stack location, the routed line was lost: the
 * device asked for any interrupt from 0 to 255, the arbiter handed out a value
 * no I/O APIC input has, and the adapter was not started (a GTX 560 Ti under
 * vga.sys failed with "No vector for interrupt 192").
 */

#include <kmt_test.h>
#include <ntstrsafe.h>

/* Sends a PnP IRP to the top of the stack of DeviceObject, as the PnP manager does */
static
NTSTATUS
SendPnpIrp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ UCHAR MinorFunction,
    _In_opt_ PIO_RESOURCE_REQUIREMENTS_LIST List,
    _Out_ PULONG_PTR Information)
{
    IO_STATUS_BLOCK IoStatus;
    PIO_STACK_LOCATION IoStack;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    *Information = 0;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, DeviceObject, NULL, 0, NULL, &Event, &IoStatus);
    if (Irp == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Irp->IoStatus.Information = (ULONG_PTR)List;

    IoStack = IoGetNextIrpStackLocation(Irp);
    IoStack->MinorFunction = MinorFunction;
    if (MinorFunction == IRP_MN_FILTER_RESOURCE_REQUIREMENTS)
        IoStack->Parameters.FilterResourceRequirements.IoResourceRequirementList = List;

    Status = IoCallDriver(DeviceObject, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    *Information = IoStatus.Information;
    return Status;
}

static
PIO_RESOURCE_REQUIREMENTS_LIST
CopyList(
    _In_ PIO_RESOURCE_REQUIREMENTS_LIST List)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Copy;

    Copy = ExAllocatePoolWithTag(PagedPool, List->ListSize, 'RVmK');
    if (Copy != NULL)
        RtlCopyMemory(Copy, List, List->ListSize);

    return Copy;
}

/* Returns the first interrupt descriptor of the first alternative list */
static
PIO_RESOURCE_DESCRIPTOR
FindInterrupt(
    _In_ PIO_RESOURCE_REQUIREMENTS_LIST List)
{
    ULONG i;

    if (List == NULL || List->AlternativeLists == 0)
        return NULL;

    for (i = 0; i < List->List[0].Count; i++)
    {
        if (List->List[0].Descriptors[i].Type == CmResourceTypeInterrupt)
            return &List->List[0].Descriptors[i];
    }

    return NULL;
}

/* Filters a copy of Requirements on DeviceObject, the stack frees the copy if it replaces it */
static
PIO_RESOURCE_REQUIREMENTS_LIST
FilterCopy(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIO_RESOURCE_REQUIREMENTS_LIST Requirements)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Copy;
    ULONG_PTR Information;
    NTSTATUS Status;

    Copy = CopyList(Requirements);
    if (Copy == NULL)
        return NULL;

    Status = SendPnpIrp(DeviceObject, IRP_MN_FILTER_RESOURCE_REQUIREMENTS, Copy, &Information);
    ok(NT_SUCCESS(Status) || Status == STATUS_NOT_SUPPORTED,
       "Filter on %p failed with 0x%lx\n", DeviceObject, Status);

    /* A stack that leaves the list alone gives the copy back */
    ok(Information != 0, "Filter on %p dropped the list\n", DeviceObject);
    return (PIO_RESOURCE_REQUIREMENTS_LIST)Information;
}

static
VOID
TestAdapter(
    _In_ PDEVICE_OBJECT Fdo)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Requirements = NULL, ByBus = NULL, ByStack = NULL;
    PIO_RESOURCE_DESCRIPTOR BusInterrupt, StackInterrupt;
    PDEVICE_OBJECT Pdo, Top;
    INTERFACE_TYPE BusType;
    ULONG_PTR Information;
    ULONG Length;
    NTSTATUS Status;

    Pdo = IoGetDeviceAttachmentBaseRef(Fdo);
    Top = IoGetAttachedDeviceReference(Pdo);

    Status = IoGetDeviceProperty(Pdo, DevicePropertyLegacyBusType, sizeof(BusType), &BusType, &Length);
    if (!NT_SUCCESS(Status) || BusType != PCIBus)
    {
        trace("Adapter PDO %p is not on PCI (0x%lx), skipped\n", Pdo, Status);
        goto Cleanup;
    }

    Status = SendPnpIrp(Pdo, IRP_MN_QUERY_RESOURCE_REQUIREMENTS, NULL, &Information);
    Requirements = (PIO_RESOURCE_REQUIREMENTS_LIST)Information;
    if (!NT_SUCCESS(Status) || Requirements == NULL || FindInterrupt(Requirements) == NULL)
    {
        trace("Adapter PDO %p has no interrupt requirement (0x%lx), skipped\n", Pdo, Status);
        goto Cleanup;
    }

    /* What the bus alone makes of the list, then the whole stack */
    ByBus = FilterCopy(Pdo, Requirements);
    ByStack = FilterCopy(Top, Requirements);

    BusInterrupt = FindInterrupt(ByBus);
    StackInterrupt = FindInterrupt(ByStack);
    ok(BusInterrupt != NULL, "The bus dropped the interrupt of PDO %p\n", Pdo);
    ok(StackInterrupt != NULL, "The stack dropped the interrupt of PDO %p\n", Pdo);
    if (BusInterrupt == NULL || StackInterrupt == NULL)
        goto Cleanup;

    trace("PDO %p: bus interrupt %lu-%lu flags 0x%x, stack interrupt %lu-%lu flags 0x%x\n",
          Pdo,
          BusInterrupt->u.Interrupt.MinimumVector, BusInterrupt->u.Interrupt.MaximumVector,
          BusInterrupt->Flags,
          StackInterrupt->u.Interrupt.MinimumVector, StackInterrupt->u.Interrupt.MaximumVector,
          StackInterrupt->Flags);

    /* The function driver keeps what the bus filtered */
    ok_eq_ulong(StackInterrupt->u.Interrupt.MinimumVector, BusInterrupt->u.Interrupt.MinimumVector);
    ok_eq_ulong(StackInterrupt->u.Interrupt.MaximumVector, BusInterrupt->u.Interrupt.MaximumVector);
    ok_eq_hex(StackInterrupt->Flags, BusInterrupt->Flags);
    ok_eq_int(StackInterrupt->ShareDisposition, BusInterrupt->ShareDisposition);

Cleanup:
    if (ByStack != NULL)
        ExFreePool(ByStack);
    if (ByBus != NULL)
        ExFreePool(ByBus);
    if (Requirements != NULL)
        ExFreePool(Requirements);
    ObDereferenceObject(Top);
    ObDereferenceObject(Pdo);
}

/* Tests every video adapter FDO of a driver, returns how many there were */
static
ULONG
TestDriver(
    _In_ PCUNICODE_STRING DriverName)
{
    PDRIVER_OBJECT DriverObject;
    PDEVICE_OBJECT *Devices;
    UNICODE_STRING Name;
    WCHAR Buffer[128];
    ULONG Count = 0, Adapters = 0, i;
    NTSTATUS Status;

    RtlInitEmptyUnicodeString(&Name, Buffer, sizeof(Buffer));
    if (!NT_SUCCESS(RtlUnicodeStringPrintf(&Name, L"\\Driver\\%wZ", DriverName)))
        return 0;

    Status = ObReferenceObjectByName(&Name,
                                     OBJ_CASE_INSENSITIVE,
                                     NULL,
                                     0,
                                     IoDriverObjectType,
                                     KernelMode,
                                     NULL,
                                     (PVOID*)&DriverObject);
    if (!NT_SUCCESS(Status))
        return 0;

    Status = IoEnumerateDeviceObjectList(DriverObject, NULL, 0, &Count);
    if (Status != STATUS_BUFFER_TOO_SMALL || Count == 0)
        goto Exit;

    Devices = ExAllocatePoolWithTag(PagedPool, Count * sizeof(*Devices), 'RVmK');
    if (Devices == NULL)
        goto Exit;

    Status = IoEnumerateDeviceObjectList(DriverObject, Devices, Count * sizeof(*Devices), &Count);
    if (NT_SUCCESS(Status))
    {
        for (i = 0; i < Count; i++)
        {
            PDEVICE_OBJECT Base = IoGetDeviceAttachmentBaseRef(Devices[i]);

            /* A function device of a display adapter, not a child or a legacy device */
            if (Devices[i]->DeviceType == FILE_DEVICE_VIDEO && Base != Devices[i])
            {
                trace("Video adapter %p of %wZ\n", Devices[i], &Name);
                Adapters++;
                TestAdapter(Devices[i]);
            }

            ObDereferenceObject(Base);
            ObDereferenceObject(Devices[i]);
        }
    }

    ExFreePoolWithTag(Devices, 'RVmK');

Exit:
    ObDereferenceObject(DriverObject);
    return Adapters;
}

START_TEST(VideoPortFilterRequirements)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING DirectoryName = RTL_CONSTANT_STRING(L"\\Driver");
    POBJECT_DIRECTORY_INFORMATION Info;
    HANDLE Directory;
    ULONG Context = 0, Length, Adapters = 0;
    NTSTATUS Status;

    /* Referenced, not opened: opening a video device initializes the adapter */
    InitializeObjectAttributes(&ObjectAttributes, &DirectoryName, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenDirectoryObject(&Directory, DIRECTORY_QUERY, &ObjectAttributes);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    Info = ExAllocatePoolWithTag(PagedPool, PAGE_SIZE, 'RVmK');
    if (Info == NULL)
    {
        ZwClose(Directory);
        return;
    }

    while (NT_SUCCESS(ZwQueryDirectoryObject(Directory, Info, PAGE_SIZE, TRUE, FALSE, &Context, &Length)))
        Adapters += TestDriver(&Info->Name);

    ExFreePoolWithTag(Info, 'RVmK');
    ZwClose(Directory);

    if (Adapters == 0)
        skip(FALSE, "No video adapter\n");
}
