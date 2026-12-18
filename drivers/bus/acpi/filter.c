/*
 * PROJECT:     ReactOS ACPI bus driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ACPI bus filters over the PDOs of other bus drivers
 *
 * Like the Windows ACPI driver (ACPIDetectFilterDevices / ACPIBuildFilter /
 * AcpiFilterIrpDispatch), when a device stack ACPI is part of returns its
 * BusRelations, every reported PDO whose IRP_MN_QUERY_CAPABILITIES Address
 * matches the _ADR of a child of our ACPI node gets an ACPI filter attached
 * directly above it. This is how the drivers of PCI devices (and of the
 * children of PCI devices, e.g. IDE channels) reach their ACPI namespace node:
 * IOCTL_ACPI_EVAL_METHOD sent down their own stack is evaluated by the filter.
 * The filter is created before the PnP manager builds the rest of the child's
 * stack, so its FDO and upper filters end up above it.
 */

/* INCLUDES *******************************************************************/

#include "precomp.h"

#define NDEBUG
#include <debug.h>

#define TAG_ACPI_FILTER 'FpcA'

/* The PDO has been deleted by its driver (ndk iotypes.h) */
#ifndef DOE_DELETE_PENDING
#define DOE_DELETE_PENDING 0x2
#endif

/* GLOBALS ********************************************************************/

/* Every filter we have attached, by the ACPI node of its device */
static LIST_ENTRY ACPIFilterList = { &ACPIFilterList, &ACPIFilterList };
static KSPIN_LOCK ACPIFilterListLock;

/* FUNCTIONS ******************************************************************/

static
BOOLEAN
ACPIIsDeviceNodePresent(
    _In_ ACPI_HANDLE AcpiHandle)
{
    ACPI_HANDLE StaHandle;
    unsigned long long Sta;

    /* No _STA means the device is present */
    if (!ACPI_SUCCESS(AcpiGetHandle(AcpiHandle, "_STA", &StaHandle)))
        return TRUE;

    if (!ACPI_SUCCESS(acpi_evaluate_integer(AcpiHandle, "_STA", NULL, &Sta)))
        return FALSE;

    return (Sta & ACPI_STA_DEVICE_PRESENT) != 0;
}

/**
 * @brief Finds the child device node of ParentHandle whose _ADR equals Address.
 */
static
ACPI_HANDLE
ACPIFindChildByAddress(
    _In_ ACPI_HANDLE ParentHandle,
    _In_ ULONG Address)
{
    ACPI_HANDLE Child = NULL, AdrHandle;
    unsigned long long Adr;

    while (ACPI_SUCCESS(AcpiGetNextObject(ACPI_TYPE_DEVICE, ParentHandle, Child, &Child)))
    {
        if (!ACPI_SUCCESS(AcpiGetHandle(Child, "_ADR", &AdrHandle)))
            continue;

        if (!ACPI_SUCCESS(acpi_evaluate_integer(Child, "_ADR", NULL, &Adr)))
            continue;

        if (Adr != Address)
            continue;

        if (!ACPIIsDeviceNodePresent(Child))
            continue;

        return Child;
    }

    return NULL;
}

/**
 * @brief Creates an ACPI filter for AcpiHandle and attaches it directly above Pdo.
 */
static
NTSTATUS
ACPIBuildFilter(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT Pdo,
    _In_ ACPI_HANDLE AcpiHandle,
    _In_ ULONG Address)
{
    PDEVICE_OBJECT Filter, LowerDevice;
    PFILTER_DEVICE_DATA FilterData;
    NTSTATUS Status;
    CHAR PathName[128];
    ACPI_BUFFER PathBuffer = { sizeof(PathName), PathName };

    PAGED_CODE();

    Status = IoCreateDevice(DriverObject,
                            sizeof(FILTER_DEVICE_DATA),
                            NULL,
                            FILE_DEVICE_ACPI,
                            FILE_DEVICE_SECURE_OPEN,
                            FALSE,
                            &Filter);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("IoCreateDevice() failed with status 0x%lx\n", Status);
        return Status;
    }

    FilterData = Filter->DeviceExtension;
    FilterData->Common.Self = Filter;
    FilterData->Common.IsFDO = FALSE;
    FilterData->Common.IsFilter = TRUE;
    INITIALIZE_PNP_STATE(FilterData->Common);
    FilterData->Common.DevicePowerState = PowerDeviceUnspecified;
    FilterData->Common.SystemPowerState = PowerSystemWorking;
    FilterData->AcpiHandle = AcpiHandle;
    FilterData->PhysicalDeviceObject = Pdo;
    IoInitializeRemoveLock(&FilterData->RemoveLock, TAG_ACPI_FILTER, 0, 0);

    LowerDevice = IoAttachDeviceToDeviceStack(Filter, Pdo);
    if (!LowerDevice)
    {
        DPRINT1("Failed to attach the ACPI filter to PDO %p\n", Pdo);
        IoDeleteDevice(Filter);
        return STATUS_NO_SUCH_DEVICE;
    }

    /* We only ever attach to a PDO nothing else has been attached to yet */
    ASSERT(LowerDevice == Pdo);
    FilterData->NextLowerDriver = LowerDevice;

    Filter->AlignmentRequirement = LowerDevice->AlignmentRequirement;
    Filter->Flags |= LowerDevice->Flags & (DO_POWER_PAGABLE | DO_DIRECT_IO | DO_BUFFERED_IO);
    Filter->Flags &= ~DO_DEVICE_INITIALIZING;

    ExInterlockedInsertTailList(&ACPIFilterList, &FilterData->Link, &ACPIFilterListLock);

    if (!ACPI_SUCCESS(AcpiGetName(AcpiHandle, ACPI_FULL_PATHNAME, &PathBuffer)))
        strcpy(PathName, "?");

    DPRINT1("ACPI filter %p over PDO %p (%wZ), address 0x%08lx, node %s\n",
            Filter, Pdo, &Pdo->DriverObject->DriverName, Address, PathName);

    return STATUS_SUCCESS;
}

/**
 * @brief Attaches an ACPI filter above every PDO in DeviceRelations that has
 * a matching child node under ParentHandle, the ACPI node of the device whose
 * BusRelations these are.
 */
VOID
ACPIDetectFilterDevices(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ ACPI_HANDLE ParentHandle,
    _In_ PDEVICE_RELATIONS DeviceRelations)
{
    DEVICE_CAPABILITIES Capabilities;
    PDEVICE_OBJECT Pdo;
    ACPI_HANDLE ChildHandle;
    NTSTATUS Status;
    ULONG i;

    PAGED_CODE();
    ASSERT(ParentHandle != NULL);

    for (i = 0; i < DeviceRelations->Count; i++)
    {
        Pdo = DeviceRelations->Objects[i];

        /* One of our own PDOs: it has its ACPI node already */
        if (Pdo->DriverObject == DriverObject)
            continue;

        /*
         * Already filtered by an earlier enumeration. The filter is built the
         * first time the PDO is reported, before the PnP manager attaches
         * anything to it, so any other attached device means we failed then.
         */
        if (Pdo->AttachedDevice != NULL)
        {
            if (Pdo->AttachedDevice->DriverObject != DriverObject)
                DPRINT("PDO %p already has a device stack, not filtered\n", Pdo);
            continue;
        }

        Status = Bus_GetDeviceCapabilities(Pdo, &Capabilities);
        if (!NT_SUCCESS(Status))
        {
            DPRINT("IRP_MN_QUERY_CAPABILITIES on PDO %p failed 0x%lx\n", Pdo, Status);
            continue;
        }

        if (Capabilities.Address == MAXULONG)
            continue;

        ChildHandle = ACPIFindChildByAddress(ParentHandle, Capabilities.Address);
        if (!ChildHandle)
            continue;

        ACPIBuildFilter(DriverObject, Pdo, ChildHandle, Capabilities.Address);
    }
}

/**
 * @brief Returns the (referenced) PDO that the filter of the ACPI node
 * AcpiHandle is attached to, or NULL if we do not filter a device of that node.
 */
PDEVICE_OBJECT
ACPIFilterGetPdo(
    _In_ ACPI_HANDLE AcpiHandle)
{
    PFILTER_DEVICE_DATA FilterData;
    PDEVICE_OBJECT Pdo = NULL;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    KeAcquireSpinLock(&ACPIFilterListLock, &OldIrql);
    for (Entry = ACPIFilterList.Flink; Entry != &ACPIFilterList; Entry = Entry->Flink)
    {
        FilterData = CONTAINING_RECORD(Entry, FILTER_DEVICE_DATA, Link);
        if (FilterData->AcpiHandle == AcpiHandle)
        {
            Pdo = FilterData->PhysicalDeviceObject;
            ObReferenceObject(Pdo);
            break;
        }
    }
    KeReleaseSpinLock(&ACPIFilterListLock, OldIrql);

    return Pdo;
}

/**
 * @brief Asks the PnP manager to eject the device whose ACPI node is
 * AcpiHandle, if it is a device we filter (a PCI device in a hot-plug slot).
 *
 * @return TRUE if AcpiHandle is the node of a filtered device.
 */
BOOLEAN
ACPIFilterRequestEject(
    _In_ ACPI_HANDLE AcpiHandle)
{
    PFILTER_DEVICE_DATA FilterData;
    PDEVICE_OBJECT Pdo = NULL;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    KeAcquireSpinLock(&ACPIFilterListLock, &OldIrql);
    for (Entry = ACPIFilterList.Flink; Entry != &ACPIFilterList; Entry = Entry->Flink)
    {
        FilterData = CONTAINING_RECORD(Entry, FILTER_DEVICE_DATA, Link);
        if (FilterData->AcpiHandle == AcpiHandle)
        {
            FilterData->EjectPending = TRUE;
            Pdo = FilterData->PhysicalDeviceObject;
            ObReferenceObject(Pdo);
            break;
        }
    }
    KeReleaseSpinLock(&ACPIFilterListLock, OldIrql);

    if (Pdo == NULL)
        return FALSE;

    DPRINT1("ACPI: eject PDO %p\n", Pdo);
    IoRequestDeviceEject(Pdo);
    ObDereferenceObject(Pdo);
    return TRUE;
}

/**
 * @brief Asks the PnP manager to enumerate again the device whose ACPI node is
 * AcpiHandle, if it is a device we filter (e.g. a PCI-to-PCI bridge, after a
 * device was hot-added behind it).
 *
 * @return TRUE if AcpiHandle is the node of a filtered device.
 */
BOOLEAN
ACPIFilterInvalidateRelations(
    _In_ ACPI_HANDLE AcpiHandle)
{
    PDEVICE_OBJECT Pdo = ACPIFilterGetPdo(AcpiHandle);

    if (Pdo == NULL)
        return FALSE;

    DPRINT1("ACPI: enumerate again the devices of PDO %p\n", Pdo);
    IoInvalidateDeviceRelations(Pdo, BusRelations);
    ObDereferenceObject(Pdo);
    return TRUE;
}

/**
 * @brief Ejects the device of the ACPI node AcpiHandle: _EJ0(1), on IRP_MN_EJECT.
 */
NTSTATUS
ACPIEjectDevice(
    _In_ ACPI_HANDLE AcpiHandle)
{
    ACPI_OBJECT Arg;
    ACPI_OBJECT_LIST Args = { 1, &Arg };
    ACPI_HANDLE Ej0;
    ACPI_STATUS AcpiStatus;

    PAGED_CODE();

    if (ACPI_FAILURE(AcpiGetHandle(AcpiHandle, "_EJ0", &Ej0)))
        return STATUS_NOT_SUPPORTED;

    Arg.Type = ACPI_TYPE_INTEGER;
    Arg.Integer.Value = 1;
    AcpiStatus = AcpiEvaluateObject(AcpiHandle, "_EJ0", &Args, NULL);
    if (ACPI_FAILURE(AcpiStatus))
    {
        DPRINT1("_EJ0 of node %p failed: 0x%x\n", AcpiHandle, AcpiStatus);
        return STATUS_UNSUCCESSFUL;
    }

    DPRINT1("ACPI: node %p ejected\n", AcpiHandle);
    return STATUS_SUCCESS;
}

/**
 * @brief What the ACPI node of a device adds to the capabilities its bus
 * driver reports: a device with _EJ0 can be ejected, and is removable unless
 * its _RMV says it is not.
 */
static
VOID
ACPIFilterQueryCapabilities(
    _In_ ACPI_HANDLE AcpiHandle,
    _Inout_ PDEVICE_CAPABILITIES Capabilities)
{
    ACPI_HANDLE Handle;
    unsigned long long Rmv;

    if (ACPI_SUCCESS(AcpiGetHandle(AcpiHandle, "_EJ0", &Handle)))
    {
        Capabilities->EjectSupported = TRUE;
        Capabilities->Removable = TRUE;
    }

    if (ACPI_SUCCESS(AcpiGetHandle(AcpiHandle, "_RMV", &Handle)) &&
        ACPI_SUCCESS(acpi_evaluate_integer(AcpiHandle, "_RMV", NULL, &Rmv)))
    {
        Capabilities->Removable = (Rmv != 0);
    }
}

NTSTATUS
ACPIFilterDispatchPassThrough(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PFILTER_DEVICE_DATA FilterData = DeviceObject->DeviceExtension;
    NTSTATUS Status;

    ASSERT(FilterData->Common.IsFilter);

    Status = IoAcquireRemoveLock(&FilterData->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
    {
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    Status = IoCallDriver(FilterData->NextLowerDriver, Irp);

    IoReleaseRemoveLock(&FilterData->RemoveLock, Irp);
    return Status;
}

NTSTATUS
ACPIFilterDispatchPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PFILTER_DEVICE_DATA FilterData = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PDEVICE_RELATIONS DeviceRelations;
    NTSTATUS Status;

    PAGED_CODE();
    ASSERT(FilterData->Common.IsFilter);

    Status = IoAcquireRemoveLock(&FilterData->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
    {
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    switch (IoStack->MinorFunction)
    {
        case IRP_MN_QUERY_INTERFACE:
        {
            ACPI_HANDLE Prt;

            /* PCI queries the stack below its bus FDO. On a secondary bus
             * this filter owns the bridge's _PRT, not the host bridge PDO. */
            if (!IsEqualGUID(IoStack->Parameters.QueryInterface.InterfaceType,
                             &GUID_REACTOS_PCI_ROUTING_INTERFACE) ||
                ACPI_FAILURE(AcpiGetHandle(FilterData->AcpiHandle, "_PRT", &Prt)))
            {
                break;
            }

            Status = AcpiQueryPciRoutingInterface(&FilterData->Routing,
                                                  FilterData->AcpiHandle,
                                                  IoStack);
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            IoReleaseRemoveLock(&FilterData->RemoveLock, Irp);
            return Status;
        }

        case IRP_MN_CANCEL_REMOVE_DEVICE:
            /* The eject was vetoed */
            FilterData->EjectPending = FALSE;
            break;

        case IRP_MN_REMOVE_DEVICE:
        {
            KIRQL OldIrql;
            PDEVICE_OBJECT Pdo = FilterData->PhysicalDeviceObject;

            IoSkipCurrentIrpStackLocation(Irp);
            Status = IoCallDriver(FilterData->NextLowerDriver, Irp);

            /*
             * The device is being ejected: IRP_MN_EJECT, on which _EJ0 runs,
             * comes after its removal, so we stay with its PDO, which its bus
             * driver keeps as the device is still there. We go with the PDO
             * once its bus driver deletes it (the second removal, once the
             * bus no longer reports the device). The PnP manager references
             * the PDO across the IRP.
             */
            if (FilterData->EjectPending &&
                !(Pdo->DeviceObjectExtension->ExtensionFlags & DOE_DELETE_PENDING))
            {
                IoReleaseRemoveLock(&FilterData->RemoveLock, Irp);
                return Status;
            }

            /* Wait for all outstanding requests, then go away with the PDO */
            IoReleaseRemoveLockAndWait(&FilterData->RemoveLock, Irp);

            KeAcquireSpinLock(&ACPIFilterListLock, &OldIrql);
            RemoveEntryList(&FilterData->Link);
            KeReleaseSpinLock(&ACPIFilterListLock, OldIrql);

            if (FilterData->Routing.Table)
                ExFreePoolWithTag(FilterData->Routing.Table, 'PpcA');

            IoDetachDevice(FilterData->NextLowerDriver);
            IoDeleteDevice(DeviceObject);
            return Status;
        }

        case IRP_MN_QUERY_DEVICE_RELATIONS:
        {
            if (IoStack->Parameters.QueryDeviceRelations.Type != BusRelations)
                break;

            /*
             * The function driver above us has filled in the relations; let
             * the PDO see them, then filter the children that are in our
             * part of the ACPI namespace (e.g. the devices behind a PCI-to-PCI
             * bridge, or the channels of an IDE controller).
             */
            Status = Bus_SendIrpSynchronously(FilterData->NextLowerDriver, Irp);
            DeviceRelations = (PDEVICE_RELATIONS)Irp->IoStatus.Information;
            if (NT_SUCCESS(Status) && DeviceRelations)
            {
                ACPIDetectFilterDevices(DeviceObject->DriverObject,
                                        FilterData->AcpiHandle,
                                        DeviceRelations);
            }

            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            IoReleaseRemoveLock(&FilterData->RemoveLock, Irp);
            return Status;
        }

        case IRP_MN_QUERY_CAPABILITIES:
        {
            /* The bus driver of the device fills them in, we add ours */
            Status = Bus_SendIrpSynchronously(FilterData->NextLowerDriver, Irp);
            if (NT_SUCCESS(Status))
            {
                ACPIFilterQueryCapabilities(FilterData->AcpiHandle,
                                            IoStack->Parameters.DeviceCapabilities.Capabilities);
            }

            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            IoReleaseRemoveLock(&FilterData->RemoveLock, Irp);
            return Status;
        }

        case IRP_MN_EJECT:
        {
            /*
             * The device is removed already; its bus driver sees the IRP
             * first, then the slot is ejected (QEMU takes the device away)
             */
            Bus_SendIrpSynchronously(FilterData->NextLowerDriver, Irp);
            Status = ACPIEjectDevice(FilterData->AcpiHandle);
            Irp->IoStatus.Status = Status;

            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            IoReleaseRemoveLock(&FilterData->RemoveLock, Irp);
            return Status;
        }

        case IRP_MN_DEVICE_USAGE_NOTIFICATION:
        {
            /*
             * On the way down DO_POWER_PAGABLE may become set: mimic the
             * driver above us. On the way up it may become clear: mimic the
             * driver below us.
             */
            if (!DeviceObject->AttachedDevice ||
                (DeviceObject->AttachedDevice->Flags & DO_POWER_PAGABLE))
            {
                DeviceObject->Flags |= DO_POWER_PAGABLE;
            }

            Status = Bus_SendIrpSynchronously(FilterData->NextLowerDriver, Irp);

            if (!(FilterData->NextLowerDriver->Flags & DO_POWER_PAGABLE))
                DeviceObject->Flags &= ~DO_POWER_PAGABLE;

            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            IoReleaseRemoveLock(&FilterData->RemoveLock, Irp);
            return Status;
        }

        default:
            break;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    Status = IoCallDriver(FilterData->NextLowerDriver, Irp);

    IoReleaseRemoveLock(&FilterData->RemoveLock, Irp);
    return Status;
}

NTSTATUS
ACPIFilterDispatchPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PFILTER_DEVICE_DATA FilterData = DeviceObject->DeviceExtension;
    NTSTATUS Status;

    ASSERT(FilterData->Common.IsFilter);

    Status = IoAcquireRemoveLock(&FilterData->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
    {
        PoStartNextPowerIrp(Irp);
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    Status = PoCallDriver(FilterData->NextLowerDriver, Irp);

    IoReleaseRemoveLock(&FilterData->RemoveLock, Irp);
    return Status;
}

NTSTATUS
ACPIFilterDispatchDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PFILTER_DEVICE_DATA FilterData = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    ASSERT(FilterData->Common.IsFilter);

    switch (IoStack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_ACPI_ASYNC_EVAL_METHOD:
            ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
            break;

        case IOCTL_ACPI_EVAL_METHOD:
            ASSERT(KeGetCurrentIrql() < DISPATCH_LEVEL);
            break;

        default:
            /* Not ours, the PDO's driver may know it */
            return ACPIFilterDispatchPassThrough(DeviceObject, Irp);
    }

    Status = IoAcquireRemoveLock(&FilterData->RemoveLock, Irp);
    if (NT_SUCCESS(Status))
    {
        Irp->IoStatus.Information = 0;
        Status = Bus_EvalMethod(FilterData->AcpiHandle, Irp);
        IoReleaseRemoveLock(&FilterData->RemoveLock, Irp);
    }

    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

/* EOF */
