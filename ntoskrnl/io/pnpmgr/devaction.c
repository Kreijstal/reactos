/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     PnP manager device manipulation functions
 * COPYRIGHT:   Casper S. Hornstrup (chorns@users.sourceforge.net)
 *              2007 Hervé Poussineau (hpoussin@reactos.org)
 *              2014-2017 Thomas Faber (thomas.faber@reactos.org)
 *              2020 Victor Perevertkin (victor.perevertkin@reactos.org)
 */

/* Device tree is a resource shared among all system services: hal, kernel, drivers etc.
 * Thus all code which interacts with the tree needs to be synchronized.
 * Here it's done via a list of DEVICE_ACTION_REQUEST structures, which represents
 * the device action queue. It is being processed exclusively by the PipDeviceActionWorker.
 *
 * Operation queuing can be done with the PiQueueDeviceAction function or with
 * the PiPerfomSyncDeviceAction for synchronous operations.
 * All device manipulation like starting, removing, enumeration (see DEVICE_ACTION enum)
 * have to be done with the PiQueueDeviceAction in order to avoid race conditions.
 *
 * Note: there is one special operation here - PiActionEnumRootDevices. It is meant to be done
 * during initialization process (and be the first device tree operation executed) and
 * is always executed synchronously.
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#include <devpkey.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

extern ERESOURCE IopDriverLoadResource;
extern BOOLEAN PnpSystemInit;
extern BOOLEAN PiTraceUsbPnp;
extern PDEVICE_NODE IopRootDeviceNode;
extern BOOLEAN PnPBootDriversLoaded;
extern BOOLEAN PnPBootDriversInitialized;

#define MAX_DEVICE_ID_LEN          200
#define MAX_SEPARATORS_INSTANCEID  0
#define MAX_SEPARATORS_DEVICEID    1

/* DATA **********************************************************************/

LIST_ENTRY IopDeviceActionRequestList;
WORK_QUEUE_ITEM IopDeviceActionWorkItem;
BOOLEAN IopDeviceActionInProgress;
KSPIN_LOCK IopDeviceActionLock;
KEVENT PiEnumerationFinished;

/* How long a shutdown waits for the running device actions, as Windows 10 does */
#define PIP_SHUTDOWN_TIMEOUT_SECONDS 300

/* Both protected by IopDeviceActionLock */
static BOOLEAN PipDeviceActionsShutDown;
static PKTHREAD PipDeviceActionThread;
static const WCHAR ServicesKeyName[] = L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\";

/* TYPES *********************************************************************/

typedef struct _DEVICE_ACTION_REQUEST
{
    LIST_ENTRY RequestListEntry;
    PDEVICE_OBJECT DeviceObject;
    PKEVENT CompletionEvent;
    NTSTATUS *CompletionStatus;
    DEVICE_ACTION Action;
} DEVICE_ACTION_REQUEST, *PDEVICE_ACTION_REQUEST;

typedef enum _ADD_DEV_DRIVER_TYPE
{
    LowerFilter,
    LowerClassFilter,
    DeviceDriver,
    UpperFilter,
    UpperClassFilter
} ADD_DEV_DRIVER_TYPE;

typedef struct _ADD_DEV_DRIVERS_LIST
{
    LIST_ENTRY ListEntry;
    PDRIVER_OBJECT DriverObject;
    ADD_DEV_DRIVER_TYPE DriverType;
} ADD_DEV_DRIVERS_LIST, *PADD_DEV_DRIVERS_LIST;

typedef struct _ATTACH_FILTER_DRIVERS_CONTEXT
{
    ADD_DEV_DRIVER_TYPE DriverType;
    PDEVICE_NODE DeviceNode;
    PLIST_ENTRY DriversListHead;
} ATTACH_FILTER_DRIVERS_CONTEXT, *PATTACH_FILTER_DRIVERS_CONTEXT;

/* FUNCTIONS *****************************************************************/

PDEVICE_OBJECT
IopGetDeviceObjectFromDeviceInstance(PUNICODE_STRING DeviceInstance);

NTSTATUS
IopGetParentIdPrefix(PDEVICE_NODE DeviceNode, PUNICODE_STRING ParentIdPrefix);

USHORT
NTAPI
IopGetBusTypeGuidIndex(LPGUID BusTypeGuid);

NTSTATUS
IopSetDeviceInstanceData(HANDLE InstanceKey, PDEVICE_NODE DeviceNode);

VOID
NTAPI
IopInstallCriticalDevice(PDEVICE_NODE DeviceNode);

static
VOID
IopCancelPrepareDeviceForRemoval(PDEVICE_OBJECT DeviceObject);

static
NTSTATUS
IopPrepareDeviceForRemoval(PDEVICE_OBJECT DeviceObject, BOOLEAN Force);

static
NTSTATUS
IopSetServiceEnumData(
    _In_ PDEVICE_NODE DeviceNode,
    _In_ HANDLE InstanceHandle);

static
BOOLEAN
IopValidateID(
    _In_ PWCHAR Id,
    _In_ BUS_QUERY_ID_TYPE QueryType)
{
    PWCHAR PtrChar;
    PWCHAR StringEnd;
    WCHAR Char;
    ULONG SeparatorsCount = 0;
    PWCHAR PtrPrevChar = NULL;
    ULONG MaxSeparators;
    BOOLEAN IsMultiSz;

    PAGED_CODE();

    /* A driver can complete the query with success and no string */
    if (!Id)
        return FALSE;

    switch (QueryType)
    {
        case BusQueryDeviceID:
            MaxSeparators = MAX_SEPARATORS_DEVICEID;
            IsMultiSz = FALSE;
            break;
        case BusQueryInstanceID:
            MaxSeparators = MAX_SEPARATORS_INSTANCEID;
            IsMultiSz = FALSE;
            break;

        case BusQueryHardwareIDs:
        case BusQueryCompatibleIDs:
            MaxSeparators = MAX_SEPARATORS_DEVICEID;
            IsMultiSz = TRUE;
            break;

        default:
            DPRINT1("IopValidateID: Not handled QueryType - %x\n", QueryType);
            return FALSE;
    }

    StringEnd = Id + MAX_DEVICE_ID_LEN;

    for (PtrChar = Id; PtrChar < StringEnd; PtrChar++)
    {
        Char = *PtrChar;

        if (Char == UNICODE_NULL)
        {
            if (!IsMultiSz || (PtrPrevChar && PtrChar == PtrPrevChar + 1))
            {
                if (MaxSeparators == SeparatorsCount || IsMultiSz)
                {
                    return TRUE;
                }

                DPRINT1("IopValidateID: SeparatorsCount - %lu, MaxSeparators - %lu\n",
                        SeparatorsCount, MaxSeparators);
                goto ErrorExit;
            }

            StringEnd = PtrChar + MAX_DEVICE_ID_LEN + 1;
            PtrPrevChar = PtrChar;
            SeparatorsCount = 0;
        }
        else if (Char < ' ' || Char > 0x7F || Char == ',')
        {
            DPRINT1("IopValidateID: Invalid character - %04X\n", Char);
            goto ErrorExit;
        }
        else if (Char == ' ')
        {
            *PtrChar = '_';
        }
        else if (Char == '\\')
        {
            SeparatorsCount++;

            if (SeparatorsCount > MaxSeparators)
            {
                DPRINT1("IopValidateID: SeparatorsCount - %lu, MaxSeparators - %lu\n",
                        SeparatorsCount, MaxSeparators);
                goto ErrorExit;
            }
        }
    }

    DPRINT1("IopValidateID: Not terminated ID\n");

ErrorExit:
    // FIXME logging
    return FALSE;
}

static
NTSTATUS
IopCreateDeviceInstancePath(
    _In_ PDEVICE_NODE DeviceNode,
    _Out_ PUNICODE_STRING InstancePath)
{
    IO_STATUS_BLOCK IoStatusBlock;
    UNICODE_STRING DeviceId;
    UNICODE_STRING InstanceId;
    IO_STACK_LOCATION Stack;
    NTSTATUS Status;
    UNICODE_STRING ParentIdPrefix = { 0, 0, NULL };
    DEVICE_CAPABILITIES DeviceCapabilities;
    BOOLEAN IsValidID;

    DPRINT("Sending IRP_MN_QUERY_ID.BusQueryDeviceID to device stack\n");

    Stack.Parameters.QueryId.IdType = BusQueryDeviceID;
    Status = IopInitiatePnpIrp(DeviceNode->PhysicalDeviceObject,
                               &IoStatusBlock,
                               IRP_MN_QUERY_ID,
                               &Stack);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("IopInitiatePnpIrp(BusQueryDeviceID) failed (Status %x)\n", Status);
        return Status;
    }

    /* Without a device ID there is no instance path to give the device */
    if (!IoStatusBlock.Information)
    {
        DPRINT1("No DeviceID from %wZ for DeviceNode %p\n",
                &DeviceNode->PhysicalDeviceObject->DriverObject->DriverName, DeviceNode);
        return STATUS_UNSUCCESSFUL;
    }

    IsValidID = IopValidateID((PWCHAR)IoStatusBlock.Information, BusQueryDeviceID);

    if (!IsValidID)
    {
        DPRINT1("Invalid DeviceID. DeviceNode - %p\n", DeviceNode);
    }

    /* Save the device id string */
    RtlInitUnicodeString(&DeviceId, (PWSTR)IoStatusBlock.Information);

    DPRINT("Sending IRP_MN_QUERY_CAPABILITIES to device stack (after enumeration)\n");

    Status = IopQueryDeviceCapabilities(DeviceNode, &DeviceCapabilities);
    if (!NT_SUCCESS(Status))
    {
        if (Status != STATUS_NOT_SUPPORTED)
        {
            DPRINT1("IopQueryDeviceCapabilities() failed (Status 0x%08lx)\n", Status);
        }

        /* A bus driver need not know them: then the device has no special ones */
        RtlZeroMemory(&DeviceCapabilities, sizeof(DeviceCapabilities));
    }

    /* This bit is only check after enumeration */
    if (DeviceCapabilities.HardwareDisabled)
    {
        /* FIXME: Cleanup device */
        RtlFreeUnicodeString(&DeviceId);
        return STATUS_PLUGPLAY_NO_DEVICE;
    }

    if (!DeviceCapabilities.UniqueID)
    {
        /* Device has not a unique ID. We need to prepend parent bus unique identifier */
        DPRINT("Instance ID is not unique\n");
        Status = IopGetParentIdPrefix(DeviceNode, &ParentIdPrefix);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("IopGetParentIdPrefix() failed (Status 0x%08lx)\n", Status);
            RtlFreeUnicodeString(&DeviceId);
            return Status;
        }
    }

    DPRINT("Sending IRP_MN_QUERY_ID.BusQueryInstanceID to device stack\n");

    Stack.Parameters.QueryId.IdType = BusQueryInstanceID;
    Status = IopInitiatePnpIrp(DeviceNode->PhysicalDeviceObject,
                               &IoStatusBlock,
                               IRP_MN_QUERY_ID,
                               &Stack);
    if (!NT_SUCCESS(Status))
    {
        DPRINT("IopInitiatePnpIrp(BusQueryInstanceID) failed (Status %lx)\n", Status);
        ASSERT(IoStatusBlock.Information == 0);
    }

    if (IoStatusBlock.Information)
    {
        IsValidID = IopValidateID((PWCHAR)IoStatusBlock.Information, BusQueryInstanceID);

        if (!IsValidID)
        {
            DPRINT1("Invalid InstanceID. DeviceNode - %p\n", DeviceNode);
        }
    }

    RtlInitUnicodeString(&InstanceId,
                         (PWSTR)IoStatusBlock.Information);

    InstancePath->Length = 0;
    InstancePath->MaximumLength = DeviceId.Length + sizeof(WCHAR) +
                                  ParentIdPrefix.Length +
                                  InstanceId.Length +
                                  sizeof(UNICODE_NULL);
    if (ParentIdPrefix.Length && InstanceId.Length)
    {
        InstancePath->MaximumLength += sizeof(WCHAR);
    }

    InstancePath->Buffer = ExAllocatePoolWithTag(PagedPool,
                                                 InstancePath->MaximumLength,
                                                 TAG_IO);
    if (!InstancePath->Buffer)
    {
        RtlFreeUnicodeString(&InstanceId);
        RtlFreeUnicodeString(&ParentIdPrefix);
        RtlFreeUnicodeString(&DeviceId);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Start with the device id */
    RtlCopyUnicodeString(InstancePath, &DeviceId);
    RtlAppendUnicodeToString(InstancePath, L"\\");

    /* Add information from parent bus device to InstancePath */
    RtlAppendUnicodeStringToString(InstancePath, &ParentIdPrefix);
    if (ParentIdPrefix.Length && InstanceId.Length)
    {
        RtlAppendUnicodeToString(InstancePath, L"&");
    }

    /* Finally, add the id returned by the driver stack */
    RtlAppendUnicodeStringToString(InstancePath, &InstanceId);

    /*
     * FIXME: Check for valid characters, if there is invalid characters
     * then bugcheck
     */

    RtlFreeUnicodeString(&InstanceId);
    RtlFreeUnicodeString(&DeviceId);
    RtlFreeUnicodeString(&ParentIdPrefix);

    return STATUS_SUCCESS;
}

/**
 * @brief      Loads and/or returns the driver associated with the registry entry if the driver
 *             is enabled. In case of an error, sets up a corresponding Problem to the DeviceNode
 */
static
NTSTATUS
NTAPI
PiAttachFilterDriversCallback(
    PWSTR ValueName,
    ULONG ValueType,
    PVOID ValueData,
    ULONG ValueLength,
    PVOID Ctx,
    PVOID EntryContext)
{
    PATTACH_FILTER_DRIVERS_CONTEXT context = Ctx;
    PDRIVER_OBJECT DriverObject;
    NTSTATUS Status;
    BOOLEAN loadDrivers = (BOOLEAN)(ULONG_PTR)EntryContext;

    PAGED_CODE();

    // No filter value present
    if (ValueType != REG_SZ)
        return STATUS_SUCCESS;

    if (ValueLength <= sizeof(WCHAR))
        return STATUS_OBJECT_NAME_NOT_FOUND;

    // open the service registry key
    UNICODE_STRING serviceName = { .Length = 0 }, servicesKeyName;
    RtlInitUnicodeString(&serviceName, ValueData);
    RtlInitUnicodeString(&servicesKeyName, ServicesKeyName);

    HANDLE ccsServicesHandle, serviceHandle = NULL;

    Status = IopOpenRegistryKeyEx(&ccsServicesHandle, NULL, &servicesKeyName, KEY_READ);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Failed to open a registry key for \"%wZ\" (status %x)\n", &serviceName, Status);
        return Status;
    }

    Status = IopOpenRegistryKeyEx(&serviceHandle, ccsServicesHandle, &serviceName, KEY_READ);
    ZwClose(ccsServicesHandle);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Failed to open a registry key for \"%wZ\" (status %x)\n", &serviceName, Status);
        return Status;
    }

    PADD_DEV_DRIVERS_LIST driverEntry = ExAllocatePoolWithTag(PagedPool,
                                                              sizeof(*driverEntry),
                                                              TAG_PNP_DEVACTION);

    if (!driverEntry)
    {
        DPRINT1("Failed to allocate driverEntry for \"%wZ\"\n", &serviceName);
        ZwClose(serviceHandle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // check if the driver is disabled
    PKEY_VALUE_FULL_INFORMATION kvInfo;
    SERVICE_LOAD_TYPE startType = DisableLoad;

    Status = IopGetRegistryValue(serviceHandle, L"Start", &kvInfo);
    if (NT_SUCCESS(Status))
    {
        if (kvInfo->Type == REG_DWORD)
        {
            RtlMoveMemory(&startType,
                          (PVOID)((ULONG_PTR)kvInfo + kvInfo->DataOffset),
                          sizeof(startType));
        }

        ExFreePool(kvInfo);
    }

    // TODO: take into account other start types (like SERVICE_DEMAND_START)
    if (startType >= DisableLoad)
    {
        if (!(context->DeviceNode->Flags & DNF_HAS_PROBLEM))
        {
            PiSetDevNodeProblem(context->DeviceNode, CM_PROB_DISABLED_SERVICE);
        }

        DPRINT("Service \"%wZ\" is disabled (start type %u)\n", &serviceName, startType);
        Status = STATUS_UNSUCCESSFUL;
        goto Cleanup;
    }

    // check if the driver is already loaded
    UNICODE_STRING driverName;
    Status = IopGetDriverNames(serviceHandle, &driverName, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Unable to obtain the driver name for \"%wZ\"\n", &serviceName);
        goto Cleanup;
    }

    // try to open it
    Status = ObReferenceObjectByName(&driverName,
                                     OBJ_OPENIF | OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                                     NULL, /* PassedAccessState */
                                     0, /* DesiredAccess */
                                     IoDriverObjectType,
                                     KernelMode,
                                     NULL, /* ParseContext */
                                     (PVOID*)&DriverObject);
    RtlFreeUnicodeString(&driverName);

    // the driver was not probably loaded, try to load
    if (!NT_SUCCESS(Status))
    {
        /* Like Windows, no driver image is read from the boot volume before
         * it is ready (PnPBootDriversInitialized), not even a boot-start one
         * the loader did not load: the device is retried by the enumeration
         * IopInitializeSystemDrivers starts with. */
        if (loadDrivers)
        {
            Status = IopLoadDriver(serviceHandle, &DriverObject);
        }
        else
        {
            DPRINT("Service \"%wZ\" will not be loaded now\n", &serviceName);
            // return failure, the driver will be loaded later (in a subsequent call)
            Status = STATUS_UNSUCCESSFUL;
            goto Cleanup;
        }
    }

    if (NT_SUCCESS(Status))
    {
        driverEntry->DriverObject = DriverObject;
        driverEntry->DriverType = context->DriverType;
        InsertTailList(context->DriversListHead, &driverEntry->ListEntry);
        ZwClose(serviceHandle);
        return STATUS_SUCCESS;
    }
    else
    {
        if (!(context->DeviceNode->Flags & DNF_HAS_PROBLEM))
        {
            switch (Status)
            {
                case STATUS_INSUFFICIENT_RESOURCES:
                    PiSetDevNodeProblem(context->DeviceNode, CM_PROB_OUT_OF_MEMORY);
                    break;
                case STATUS_FAILED_DRIVER_ENTRY:
                    PiSetDevNodeProblem(context->DeviceNode, CM_PROB_FAILED_DRIVER_ENTRY);
                    break;
                case STATUS_ILL_FORMED_SERVICE_ENTRY:
                    PiSetDevNodeProblem(context->DeviceNode, CM_PROB_DRIVER_SERVICE_KEY_INVALID);
                    break;
                default:
                    PiSetDevNodeProblem(context->DeviceNode, CM_PROB_DRIVER_FAILED_LOAD);
                    break;
            }
        }

        DPRINT1("Failed to load driver \"%wZ\" for %wZ (status %x)\n",
            &serviceName, &context->DeviceNode->InstancePath, Status);
    }

Cleanup:
    ExFreePoolWithTag(driverEntry, TAG_PNP_DEVACTION);
    if (serviceHandle)
    {
        ZwClose(serviceHandle);
    }
    return Status;
}


/**
 * @brief      Calls PiAttachFilterDriversCallback for filter drivers (if any)
 */
static
NTSTATUS
PiAttachFilterDrivers(
    PLIST_ENTRY DriversListHead,
    PDEVICE_NODE DeviceNode,
    HANDLE EnumSubKey,
    HANDLE ClassKey,
    BOOLEAN Lower,
    BOOLEAN LoadDrivers)
{
    RTL_QUERY_REGISTRY_TABLE QueryTable[2] = { { NULL, 0, NULL, NULL, 0, NULL, 0 }, };
    ATTACH_FILTER_DRIVERS_CONTEXT routineContext;
    NTSTATUS Status;

    PAGED_CODE();

    routineContext.DriversListHead = DriversListHead;
    routineContext.DeviceNode = DeviceNode;

    // First add device filters
    routineContext.DriverType = Lower ? LowerFilter : UpperFilter;
    QueryTable[0] = (RTL_QUERY_REGISTRY_TABLE){
        .QueryRoutine = PiAttachFilterDriversCallback,
        .Name = Lower ? L"LowerFilters" : L"UpperFilters",
        .DefaultType = REG_NONE,
        .EntryContext = (PVOID)(ULONG_PTR)LoadDrivers
    };

    Status = RtlQueryRegistryValues(RTL_REGISTRY_HANDLE,
                                    (PWSTR)EnumSubKey,
                                    QueryTable,
                                    &routineContext,
                                    NULL);
    if (ClassKey == NULL)
    {
        return Status;
    }

    // Then add device class filters
    routineContext.DriverType = Lower ? LowerClassFilter : UpperClassFilter;
    QueryTable[0] = (RTL_QUERY_REGISTRY_TABLE){
        .QueryRoutine = PiAttachFilterDriversCallback,
        .Name = Lower ? L"LowerFilters" : L"UpperFilters",
        .DefaultType = REG_NONE,
        .EntryContext = (PVOID)(ULONG_PTR)LoadDrivers
    };

    Status = RtlQueryRegistryValues(RTL_REGISTRY_HANDLE,
                                    (PWSTR)ClassKey,
                                    QueryTable,
                                    &routineContext,
                                    NULL);
    return Status;
}

/**
 * @brief      Checks whether a device's drivers declared they can share it with the kernel debugger.
 *
 * @param[in]  Pdo   The physical device object of the device
 *
 * @return     TRUE if DEVPKEY_Device_DebuggerSafe holds a nonzero UINT32.
 */
static
BOOLEAN
PiIsDeviceDebuggerSafe(
    _In_ PDEVICE_OBJECT Pdo)
{
    DEVPROPTYPE Type;
    ULONG Size;
    ULONG Value = 0;
    NTSTATUS Status;

    Status = IoGetDevicePropertyData(Pdo,
                                     &DEVPKEY_Device_DebuggerSafe,
                                     0,
                                     0,
                                     sizeof(Value),
                                     &Value,
                                     &Size,
                                     &Type);
    if (!NT_SUCCESS(Status))
        return FALSE;

    return ((Type == DEVPROP_TYPE_UINT32) && (Size == sizeof(Value)) && (Value != 0));
}

/**
 * @brief      Loads all drivers for a device node (actual service and filters)
 *             and calls their AddDevice routine
 *
 * @param[in]  DeviceNode   The device node
 * @param[in]  LoadDrivers  Whether to load drivers if they are not loaded yet
 *                          (used when storage subsystem is not yet initialized)
 */
static
NTSTATUS
PiCallDriverAddDevice(
    _In_ PDEVICE_NODE DeviceNode,
    _In_ BOOLEAN LoadDrivers)
{
    NTSTATUS Status;
    HANDLE EnumRootKey, SubKey;
    HANDLE ClassKey = NULL;
    UNICODE_STRING EnumRoot = RTL_CONSTANT_STRING(ENUM_ROOT);
    static UNICODE_STRING ccsControlClass =
    RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Class");
    PKEY_VALUE_FULL_INFORMATION kvInfo = NULL;

    PAGED_CODE();

    // open the enumeration root key
    Status = IopOpenRegistryKeyEx(&EnumRootKey, NULL, &EnumRoot, KEY_READ);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("IopOpenRegistryKeyEx() failed for \"%wZ\" (status %x)\n", &EnumRoot, Status);
        return Status;
    }

    // open an instance subkey
    Status = IopOpenRegistryKeyEx(&SubKey, EnumRootKey, &DeviceNode->InstancePath, KEY_READ);
    ZwClose(EnumRootKey);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Failed to open a devnode instance key for \"%wZ\" (status %x)\n",
                &DeviceNode->InstancePath, Status);
        return Status;
    }

    // a device disabled through its ConfigFlags (SetupDi DICS_DISABLE) gets no drivers
    Status = IopGetRegistryValue(SubKey, REGSTR_VAL_CONFIGFLAGS, &kvInfo);
    if (NT_SUCCESS(Status))
    {
        BOOLEAN Disabled = (kvInfo->Type == REG_DWORD &&
                            kvInfo->DataLength == sizeof(ULONG) &&
                            (*(PULONG)((ULONG_PTR)kvInfo + kvInfo->DataOffset) &
                             CONFIGFLAG_DISABLED));

        ExFreePool(kvInfo);
        kvInfo = NULL;
        if (Disabled)
        {
            DPRINT("%wZ is disabled\n", &DeviceNode->InstancePath);
            PiSetDevNodeProblem(DeviceNode, CM_PROB_DISABLED);
            ZwClose(SubKey);
            return STATUS_UNSUCCESSFUL;
        }
    }

    // the kernel debugger owns this function, so no driver is loaded unless it can share it
    if ((DeviceNode->PhysicalDeviceObject->Flags & DO_DEVICE_ON_DEBUG_PATH) &&
        !PiIsDeviceDebuggerSafe(DeviceNode->PhysicalDeviceObject))
    {
        DPRINT1("\"%wZ\" is in use by the kernel debugger\n", &DeviceNode->InstancePath);
        ZwClose(SubKey);
        PiSetDevNodeProblem(DeviceNode, CM_PROB_USED_BY_DEBUGGER);
        return STATUS_PNP_RESTART_ENUMERATION;
    }

    // try to get the class GUID of an instance and its registry key
    Status = IopGetRegistryValue(SubKey, REGSTR_VAL_CLASSGUID, &kvInfo);
    if (NT_SUCCESS(Status))
    {
        if ((kvInfo->Type == REG_SZ) &&
            (kvInfo->DataLength > sizeof(UNICODE_NULL)) &&
            (kvInfo->DataLength <= UNICODE_STRING_MAX_BYTES) &&
            ((kvInfo->DataLength % sizeof(WCHAR)) == 0))
        {
            UNICODE_STRING classGUID = {
                .MaximumLength = kvInfo->DataLength,
                .Length = (USHORT)(kvInfo->DataLength - sizeof(UNICODE_NULL)),
                .Buffer = (PVOID)((ULONG_PTR)kvInfo + kvInfo->DataOffset)
            };
            HANDLE ccsControlHandle;

            Status = IopOpenRegistryKeyEx(&ccsControlHandle, NULL, &ccsControlClass, KEY_READ);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("IopOpenRegistryKeyEx() failed for \"%wZ\" (status %x)\n",
                        &ccsControlClass, Status);
            }
            else
            {
                // open the CCS\Control\Class\<ClassGUID> key
                Status = IopOpenRegistryKeyEx(&ClassKey, ccsControlHandle, &classGUID, KEY_READ);
                ZwClose(ccsControlHandle);
                if (!NT_SUCCESS(Status))
                {
                    DPRINT1("Failed to open class key \"%wZ\" (status %x)\n", &classGUID, Status);
                }
            }

            if (ClassKey)
            {
                // Check the Properties key of a class too
                // Windows fills some device properties from this key (which is protected)
                // TODO: add the device properties from this key

                UNICODE_STRING properties = RTL_CONSTANT_STRING(REGSTR_KEY_DEVICE_PROPERTIES);
                HANDLE propertiesHandle;

                Status = IopOpenRegistryKeyEx(&propertiesHandle, ClassKey, &properties, KEY_READ);
                if (!NT_SUCCESS(Status))
                {
                    DPRINT("Properties key failed to open for \"%wZ\" (status %x)\n",
                           &classGUID, Status);
                }
                else
                {
                    ZwClose(propertiesHandle);
                }
            }
        }

        ExFreePool(kvInfo);
    }

    // the driver loading order:
    // 1. LowerFilters
    // 2. LowerClassFilters
    // 3. Device driver (only one service!)
    // 4. UpperFilters
    // 5. UpperClassFilters

    LIST_ENTRY drvListHead;
    InitializeListHead(&drvListHead);

    // lower (class) filters
    Status = PiAttachFilterDrivers(&drvListHead, DeviceNode, SubKey, ClassKey, TRUE, LoadDrivers);
    if (!NT_SUCCESS(Status))
    {
        goto Cleanup;
    }

    ATTACH_FILTER_DRIVERS_CONTEXT routineContext = {
        .DriversListHead = &drvListHead,
        .DriverType = DeviceDriver,
        .DeviceNode = DeviceNode
    };

    RTL_QUERY_REGISTRY_TABLE queryTable[2] = {{
        .QueryRoutine = PiAttachFilterDriversCallback,
        .Name = L"Service",
        .Flags = RTL_QUERY_REGISTRY_REQUIRED,
        .DefaultType = REG_SZ, // REG_MULTI_SZ is not allowed here
        .DefaultData = L"",
        .EntryContext = (PVOID)(ULONG_PTR)LoadDrivers
    },};

    // device driver
    Status = RtlQueryRegistryValues(RTL_REGISTRY_HANDLE,
                                    (PWSTR)SubKey,
                                    queryTable,
                                    &routineContext,
                                    NULL);
    if (NT_SUCCESS(Status))
    {
        // do nothing
    }
    // if a driver is not found, but a device allows raw access -> proceed
    else if (Status == STATUS_OBJECT_NAME_NOT_FOUND &&
             (DeviceNode->CapabilityFlags & 0x00000040)) // CM_DEVCAP_RAWDEVICEOK
    {
        // add a dummy entry to the drivers list (need for later processing)
        PADD_DEV_DRIVERS_LIST driverEntry = ExAllocatePoolZero(PagedPool,
                                                               sizeof(*driverEntry),
                                                               TAG_PNP_DEVACTION);
        driverEntry->DriverType = DeviceDriver;
        InsertTailList(&drvListHead, &driverEntry->ListEntry);
        DPRINT("No service for \"%wZ\" (RawDeviceOK)\n", &DeviceNode->InstancePath);
    }
    else
    {
        if (Status == STATUS_OBJECT_TYPE_MISMATCH && !(DeviceNode->Flags & DNF_HAS_PROBLEM))
        {
            PiSetDevNodeProblem(DeviceNode, CM_PROB_REGISTRY);
        }
        DPRINT("PNP: No service for \"%wZ\" (loadDrv: %u, status: 0x%lx)\n",
               &DeviceNode->InstancePath, LoadDrivers, Status);
        goto Cleanup;
    }

    // upper (class) filters
    Status = PiAttachFilterDrivers(&drvListHead, DeviceNode, SubKey, ClassKey, FALSE, LoadDrivers);
    if (!NT_SUCCESS(Status))
    {
        goto Cleanup;
    }

    // finally loop through the stack and call AddDevice for every driver
    for (PLIST_ENTRY listEntry = drvListHead.Flink;
         listEntry != &drvListHead;
         listEntry = listEntry->Flink)
    {
        PADD_DEV_DRIVERS_LIST driverEntry;
        driverEntry = CONTAINING_RECORD(listEntry, ADD_DEV_DRIVERS_LIST, ListEntry);
        PDRIVER_OBJECT driverObject = driverEntry->DriverObject;

        // FIXME: ReactOS is not quite ready for this assert
        // (legacy drivers should not have AddDevice routine)
        // ASSERT(!(DriverObject->Flags & DRVO_LEGACY_DRIVER));

        if (driverObject && driverObject->DriverExtension->AddDevice)
        {
            DPRINT1("PNP: AddDevice \"%wZ\" -> \"%wZ\"\n",
                    &DeviceNode->InstancePath,
                    &driverObject->DriverName);
            Status = driverObject->DriverExtension->AddDevice(driverEntry->DriverObject,
                                                              DeviceNode->PhysicalDeviceObject);
            DPRINT1("PNP: AddDevice status 0x%lx for \"%wZ\"\n",
                    Status,
                    &DeviceNode->InstancePath);
        }
        else if (driverObject == NULL)
        {
            // valid only for DeviceDriver
            ASSERT(driverEntry->DriverType == DeviceDriver);
            ASSERT(DeviceNode->CapabilityFlags & 0x00000040); // CM_DEVCAP_RAWDEVICEOK
            Status = STATUS_SUCCESS;
        }
        else
        {
            // HACK: the driver doesn't have a AddDevice routine. We shouldn't be here,
            // but ReactOS' PnP stack is not that correct yet
            DeviceNode->Flags |= DNF_LEGACY_DRIVER;
            Status = STATUS_UNSUCCESSFUL;
        }

        // for filter drivers we don't care about the AddDevice result
        if (driverEntry->DriverType == DeviceDriver)
        {
            if (NT_SUCCESS(Status))
            {
                DPRINT("PNPTRACE: AddDevice succeeded; examining stack for \"%wZ\"\n",
                        &DeviceNode->InstancePath);
                PDEVICE_OBJECT fdo = IoGetAttachedDeviceReference(DeviceNode->PhysicalDeviceObject);
                DPRINT("PNPTRACE: top device %p type 0x%lx for \"%wZ\"\n",
                        fdo,
                        fdo->DeviceType,
                        &DeviceNode->InstancePath);

                // HACK: Check if we have a ACPI device (needed for power management)
                if (fdo->DeviceType == FILE_DEVICE_ACPI)
                {
                    static BOOLEAN SystemPowerDeviceNodeCreated = FALSE;

                    // There can be only one system power device
                    if (!SystemPowerDeviceNodeCreated)
                    {
                        PopSystemPowerDeviceNode = DeviceNode;
                        ObReferenceObject(PopSystemPowerDeviceNode->PhysicalDeviceObject);
                        SystemPowerDeviceNodeCreated = TRUE;
                    }
                }

                ObDereferenceObject(fdo);
                PiSetDevNodeState(DeviceNode, DeviceNodeDriversAdded);
                DPRINT("PNPTRACE: state is DriversAdded for \"%wZ\"\n",
                        &DeviceNode->InstancePath);
            }
            else
            {
                // lower filters (if already started) will be removed upon this request
                PiSetDevNodeProblem(DeviceNode, CM_PROB_FAILED_ADD);
                PiSetDevNodeState(DeviceNode, DeviceNodeAwaitingQueuedRemoval);
                break;
            }
        }

#if DBG
        PDEVICE_OBJECT attachedDO = IoGetAttachedDevice(DeviceNode->PhysicalDeviceObject);
        if (attachedDO->Flags & DO_DEVICE_INITIALIZING)
        {
            DPRINT1("DO_DEVICE_INITIALIZING is not cleared on a device 0x%p!\n", attachedDO);
        }
#endif
    }

    /* Find out if the drivers of the device provide a legacy bus */
    if (DeviceNode->State == DeviceNodeDriversAdded)
        IopRegisterLegacyBus(DeviceNode);

Cleanup:
    while (!IsListEmpty(&drvListHead))
    {
        PLIST_ENTRY listEntry = RemoveHeadList(&drvListHead);
        PADD_DEV_DRIVERS_LIST driverEntry;
        driverEntry = CONTAINING_RECORD(listEntry, ADD_DEV_DRIVERS_LIST, ListEntry);

        // drivers which don't have any devices (in case of failure) will be cleaned up
        if (driverEntry->DriverObject)
        {
            ObDereferenceObject(driverEntry->DriverObject);
        }
        ExFreePoolWithTag(driverEntry, TAG_PNP_DEVACTION);
    }

    ZwClose(SubKey);
    if (ClassKey != NULL)
    {
        ZwClose(ClassKey);
    }

    return Status;
}

NTSTATUS
NTAPI
IopQueryDeviceCapabilities(PDEVICE_NODE DeviceNode,
                           PDEVICE_CAPABILITIES DeviceCaps)
{
    IO_STATUS_BLOCK StatusBlock;
    IO_STACK_LOCATION Stack;
    NTSTATUS Status;
    HANDLE InstanceKey;
    UNICODE_STRING ValueName;

    /* Set up the Header */
    RtlZeroMemory(DeviceCaps, sizeof(DEVICE_CAPABILITIES));
    DeviceCaps->Size = sizeof(DEVICE_CAPABILITIES);
    DeviceCaps->Version = 1;
    DeviceCaps->Address = -1;
    DeviceCaps->UINumber = -1;

    /* Set up the Stack */
    RtlZeroMemory(&Stack, sizeof(IO_STACK_LOCATION));
    Stack.Parameters.DeviceCapabilities.Capabilities = DeviceCaps;

    /* Send the IRP */
    Status = IopInitiatePnpIrp(DeviceNode->PhysicalDeviceObject,
                               &StatusBlock,
                               IRP_MN_QUERY_CAPABILITIES,
                               &Stack);
    if (!NT_SUCCESS(Status))
    {
        if (Status != STATUS_NOT_SUPPORTED)
        {
            DPRINT1("IRP_MN_QUERY_CAPABILITIES failed with status 0x%lx\n", Status);
        }
        return Status;
    }

    /* Map device capabilities to capability flags */
    DeviceNode->CapabilityFlags = 0;
    if (DeviceCaps->LockSupported)
        DeviceNode->CapabilityFlags |= 0x00000001;    // CM_DEVCAP_LOCKSUPPORTED

    if (DeviceCaps->EjectSupported)
        DeviceNode->CapabilityFlags |= 0x00000002;    // CM_DEVCAP_EJECTSUPPORTED

    if (DeviceCaps->Removable)
        DeviceNode->CapabilityFlags |= 0x00000004;    // CM_DEVCAP_REMOVABLE

    if (DeviceCaps->DockDevice)
        DeviceNode->CapabilityFlags |= 0x00000008;    // CM_DEVCAP_DOCKDEVICE

    if (DeviceCaps->UniqueID)
        DeviceNode->CapabilityFlags |= 0x00000010;    // CM_DEVCAP_UNIQUEID

    if (DeviceCaps->SilentInstall)
        DeviceNode->CapabilityFlags |= 0x00000020;    // CM_DEVCAP_SILENTINSTALL

    if (DeviceCaps->RawDeviceOK)
        DeviceNode->CapabilityFlags |= 0x00000040;    // CM_DEVCAP_RAWDEVICEOK

    if (DeviceCaps->SurpriseRemovalOK)
        DeviceNode->CapabilityFlags |= 0x00000080;    // CM_DEVCAP_SURPRISEREMOVALOK

    if (DeviceCaps->HardwareDisabled)
        DeviceNode->CapabilityFlags |= 0x00000100;    // CM_DEVCAP_HARDWAREDISABLED

    if (DeviceCaps->NonDynamic)
        DeviceNode->CapabilityFlags |= 0x00000200;    // CM_DEVCAP_NONDYNAMIC

    if (DeviceCaps->NoDisplayInUI)
        DeviceNode->UserFlags |= DNUF_DONT_SHOW_IN_UI;
    else
        DeviceNode->UserFlags &= ~DNUF_DONT_SHOW_IN_UI;

    Status = IopCreateDeviceKeyPath(&DeviceNode->InstancePath, REG_OPTION_NON_VOLATILE, &InstanceKey);
    if (NT_SUCCESS(Status))
    {
        /* Set 'Capabilities' value */
        RtlInitUnicodeString(&ValueName, L"Capabilities");
        Status = ZwSetValueKey(InstanceKey,
                               &ValueName,
                               0,
                               REG_DWORD,
                               &DeviceNode->CapabilityFlags,
                               sizeof(ULONG));

        /* Set 'UINumber' value */
        if (DeviceCaps->UINumber != MAXULONG)
        {
            RtlInitUnicodeString(&ValueName, L"UINumber");
            Status = ZwSetValueKey(InstanceKey,
                                   &ValueName,
                                   0,
                                   REG_DWORD,
                                   &DeviceCaps->UINumber,
                                   sizeof(ULONG));
        }

        ZwClose(InstanceKey);
    }

    return Status;
}

static
NTSTATUS
IopQueryHardwareIds(PDEVICE_NODE DeviceNode,
                    HANDLE InstanceKey)
{
    IO_STACK_LOCATION Stack;
    IO_STATUS_BLOCK IoStatusBlock;
    PWSTR Ptr;
    UNICODE_STRING ValueName;
    NTSTATUS Status;
    ULONG Length, TotalLength;
    BOOLEAN IsValidID;

    DPRINT("Sending IRP_MN_QUERY_ID.BusQueryHardwareIDs to device stack\n");

    RtlZeroMemory(&Stack, sizeof(Stack));
    Stack.Parameters.QueryId.IdType = BusQueryHardwareIDs;
    Status = IopInitiatePnpIrp(DeviceNode->PhysicalDeviceObject,
                               &IoStatusBlock,
                               IRP_MN_QUERY_ID,
                               &Stack);
    if (NT_SUCCESS(Status) && IoStatusBlock.Information)
    {
        IsValidID = IopValidateID((PWCHAR)IoStatusBlock.Information, BusQueryHardwareIDs);

        if (!IsValidID)
        {
            DPRINT1("Invalid HardwareIDs. DeviceNode - %p\n", DeviceNode);
        }

        TotalLength = 0;

        Ptr = (PWSTR)IoStatusBlock.Information;
        DPRINT("Hardware IDs:\n");
        while (*Ptr)
        {
            DPRINT("  %S\n", Ptr);
            Length = (ULONG)wcslen(Ptr) + 1;

            Ptr += Length;
            TotalLength += Length;
        }
        DPRINT("TotalLength: %hu\n", TotalLength);
        DPRINT("\n");

        RtlInitUnicodeString(&ValueName, L"HardwareID");
        Status = ZwSetValueKey(InstanceKey,
                               &ValueName,
                               0,
                               REG_MULTI_SZ,
                               (PVOID)IoStatusBlock.Information,
                               (TotalLength + 1) * sizeof(WCHAR));
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ZwSetValueKey() failed (Status %lx)\n", Status);
        }
    }
    else
    {
        DPRINT("IopInitiatePnpIrp() failed (Status %x)\n", Status);
    }

    return Status;
}

static
NTSTATUS
IopQueryCompatibleIds(PDEVICE_NODE DeviceNode,
                      HANDLE InstanceKey)
{
    IO_STACK_LOCATION Stack;
    IO_STATUS_BLOCK IoStatusBlock;
    PWSTR Ptr;
    UNICODE_STRING ValueName;
    NTSTATUS Status;
    ULONG Length, TotalLength;
    BOOLEAN IsValidID;

    DPRINT("Sending IRP_MN_QUERY_ID.BusQueryCompatibleIDs to device stack\n");

    RtlZeroMemory(&Stack, sizeof(Stack));
    Stack.Parameters.QueryId.IdType = BusQueryCompatibleIDs;
    Status = IopInitiatePnpIrp(DeviceNode->PhysicalDeviceObject,
                               &IoStatusBlock,
                               IRP_MN_QUERY_ID,
                               &Stack);
    if (NT_SUCCESS(Status) && IoStatusBlock.Information)
    {
        IsValidID = IopValidateID((PWCHAR)IoStatusBlock.Information, BusQueryCompatibleIDs);

        if (!IsValidID)
        {
            DPRINT1("Invalid CompatibleIDs. DeviceNode - %p\n", DeviceNode);
        }

        TotalLength = 0;

        Ptr = (PWSTR)IoStatusBlock.Information;
        DPRINT("Compatible IDs:\n");
        while (*Ptr)
        {
            DPRINT("  %S\n", Ptr);
            Length = (ULONG)wcslen(Ptr) + 1;

            Ptr += Length;
            TotalLength += Length;
        }
        DPRINT("TotalLength: %hu\n", TotalLength);
        DPRINT("\n");

        RtlInitUnicodeString(&ValueName, L"CompatibleIDs");
        Status = ZwSetValueKey(InstanceKey,
                               &ValueName,
                               0,
                               REG_MULTI_SZ,
                               (PVOID)IoStatusBlock.Information,
                               (TotalLength + 1) * sizeof(WCHAR));
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ZwSetValueKey() failed (Status %lx) or no Compatible ID returned\n", Status);
        }
    }
    else
    {
        DPRINT("IopInitiatePnpIrp() failed (Status %x)\n", Status);
    }

    return Status;
}

/**
 * @brief      Sets the DeviceNode's DeviceDesc and LocationInformation registry values
 */
VOID
PiSetDevNodeText(
    _In_ PDEVICE_NODE DeviceNode,
    _In_ HANDLE InstanceKey)
{
    PAGED_CODE();

    LCID localeId;

    // Get the Locale ID
    NTSTATUS status = ZwQueryDefaultLocale(FALSE, &localeId);
    if (!NT_SUCCESS(status))
    {
        DPRINT1("ZwQueryDefaultLocale() failed with status %x\n", status);
        return;
    }

    // Step 1: Write the DeviceDesc value if does not exist

    UNICODE_STRING valDeviceDesc = RTL_CONSTANT_STRING(L"DeviceDesc");
    ULONG len;

    status = ZwQueryValueKey(InstanceKey, &valDeviceDesc, KeyValueBasicInformation, NULL, 0, &len);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND)
    {
        PWSTR deviceDesc = NULL;
        status = PiIrpQueryDeviceText(DeviceNode, localeId, DeviceTextDescription, &deviceDesc);

        if (deviceDesc && deviceDesc[0] != UNICODE_NULL)
        {
            status = ZwSetValueKey(InstanceKey,
                                   &valDeviceDesc,
                                   0,
                                   REG_SZ,
                                   deviceDesc,
                                   ((ULONG)wcslen(deviceDesc) + 1) * sizeof(WCHAR));

            if (!NT_SUCCESS(status))
            {
                DPRINT1("ZwSetValueKey() failed (Status %x)\n", status);
            }
        }
        else
        {
            // This key is mandatory, so even if the Irp fails, we still write it
            UNICODE_STRING unknownDeviceDesc = RTL_CONSTANT_STRING(L"Unknown device");
            DPRINT("Driver didn't return DeviceDesc (status %x)\n", status);

            status = ZwSetValueKey(InstanceKey,
                                   &valDeviceDesc,
                                   0,
                                   REG_SZ,
                                   unknownDeviceDesc.Buffer,
                                   unknownDeviceDesc.MaximumLength);
            if (!NT_SUCCESS(status))
            {
                DPRINT1("ZwSetValueKey() failed (Status %x)\n", status);
            }
        }

        if (deviceDesc)
        {
            ExFreePoolWithTag(deviceDesc, 0);
        }
    }

    // Step 2: LocaltionInformation is overwritten unconditionally

    PWSTR deviceLocationInfo = NULL;
    status = PiIrpQueryDeviceText(DeviceNode,
                                  localeId,
                                  DeviceTextLocationInformation,
                                  &deviceLocationInfo);

    if (deviceLocationInfo && deviceLocationInfo[0] != UNICODE_NULL)
    {
        UNICODE_STRING valLocationInfo = RTL_CONSTANT_STRING(L"LocationInformation");

        status = ZwSetValueKey(InstanceKey,
                               &valLocationInfo,
                               0,
                               REG_SZ,
                               deviceLocationInfo,
                               ((ULONG)wcslen(deviceLocationInfo) + 1) * sizeof(WCHAR));
        if (!NT_SUCCESS(status))
        {
            DPRINT1("ZwSetValueKey() failed (Status %x)\n", status);
        }
    }

    if (deviceLocationInfo)
    {
        ExFreePoolWithTag(deviceLocationInfo, 0);
    }
    else
    {
        DPRINT("Driver didn't return LocationInformation (status %x)\n", status);
    }
}

static
NTSTATUS
PiInitializeDevNode(
    _In_ PDEVICE_NODE DeviceNode)
{
    IO_STATUS_BLOCK IoStatusBlock;
    NTSTATUS Status;
    HANDLE InstanceKey = NULL;
    BOOLEAN IsBootConfigQueried;
    UNICODE_STRING InstancePathU;
    PDEVICE_OBJECT OldDeviceObject;

    DPRINT("PiProcessNewDevNode(%p)\n", DeviceNode);
    DPRINT("PDO 0x%p\n", DeviceNode->PhysicalDeviceObject);

    /*
     * FIXME: For critical errors, cleanup and disable device, but always
     * return STATUS_SUCCESS.
     */

    Status = IopCreateDeviceInstancePath(DeviceNode, &InstancePathU);
    if (!NT_SUCCESS(Status))
    {
        if (Status != STATUS_PLUGPLAY_NO_DEVICE)
        {
            DPRINT1("IopCreateDeviceInstancePath() failed with status 0x%lx\n", Status);
        }
        return Status;
    }

    /*
     * Verify that this is not a duplicate. A device of that instance that
     * is gone (its bus driver no longer reports it) and only waits for its
     * removal is not: the bus driver may report the device again meanwhile.
     */
    OldDeviceObject = IopGetDeviceObjectFromDeviceInstance(&InstancePathU);
    if (OldDeviceObject != NULL &&
        (IopGetDeviceNode(OldDeviceObject)->Flags & DNF_DEVICE_GONE))
    {
        DPRINT("Device instance '%wZ' replaces a removed one\n", &InstancePathU);
        ObDereferenceObject(OldDeviceObject);
        OldDeviceObject = NULL;
    }
    if (OldDeviceObject != NULL)
    {
        PDEVICE_NODE OldDeviceNode = IopGetDeviceNode(OldDeviceObject);

        DPRINT1("Duplicate device instance '%wZ'\n", &InstancePathU);
        DPRINT1("Current instance parent: '%wZ'\n", &DeviceNode->Parent->InstancePath);
        DPRINT1("Old instance parent: '%wZ'\n", &OldDeviceNode->Parent->InstancePath);

        KeBugCheckEx(PNP_DETECTED_FATAL_ERROR,
                     0x01,
                     (ULONG_PTR)DeviceNode->PhysicalDeviceObject,
                     (ULONG_PTR)OldDeviceObject,
                     0);
    }

    DeviceNode->InstancePath = InstancePathU;

    DPRINT("InstancePath is %S\n", DeviceNode->InstancePath.Buffer);

    /*
     * Create registry key for the instance id, if it doesn't exist yet
     */
    Status = IopCreateDeviceKeyPath(&DeviceNode->InstancePath, REG_OPTION_NON_VOLATILE, &InstanceKey);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Failed to create the instance key! (Status %lx)\n", Status);

        /* We have to return success otherwise we abort the traverse operation */
        return STATUS_SUCCESS;
    }

    IopQueryHardwareIds(DeviceNode, InstanceKey);

    IopQueryCompatibleIds(DeviceNode, InstanceKey);

    DeviceNode->Flags |= DNF_IDS_QUERIED;

    // Set the device's DeviceDesc and LocationInformation fields
    PiSetDevNodeText(DeviceNode, InstanceKey);

    DPRINT("Sending IRP_MN_QUERY_BUS_INFORMATION to device stack\n");

    Status = IopInitiatePnpIrp(DeviceNode->PhysicalDeviceObject,
                               &IoStatusBlock,
                               IRP_MN_QUERY_BUS_INFORMATION,
                               NULL);
    if (NT_SUCCESS(Status) && IoStatusBlock.Information)
    {
        PPNP_BUS_INFORMATION BusInformation = (PPNP_BUS_INFORMATION)IoStatusBlock.Information;

        DeviceNode->ChildBusNumber = BusInformation->BusNumber;
        DeviceNode->ChildInterfaceType = BusInformation->LegacyBusType;
        DeviceNode->ChildBusTypeIndex = IopGetBusTypeGuidIndex(&BusInformation->BusTypeGuid);
        ExFreePoolWithTag(BusInformation, 0);
    }
    else
    {
        DPRINT("IopInitiatePnpIrp() failed (Status %x) or IoStatusBlock.Information=NULL\n", Status);

        DeviceNode->ChildBusNumber = 0xFFFFFFF0;
        DeviceNode->ChildInterfaceType = InterfaceTypeUndefined;
        DeviceNode->ChildBusTypeIndex = -1;
    }

    /* Free the requirements left from a previous initialization */
    if (DeviceNode->ResourceRequirements != NULL)
    {
        ExFreePool(DeviceNode->ResourceRequirements);
        DeviceNode->ResourceRequirements = NULL;
    }

    /* A boot configuration that is already known is kept */
    IsBootConfigQueried = (DeviceNode->BootResources == NULL);
    if (IsBootConfigQueried)
    {
        DPRINT("Sending IRP_MN_QUERY_RESOURCES to device stack\n");

        Status = IopInitiatePnpIrp(DeviceNode->PhysicalDeviceObject,
                                   &IoStatusBlock,
                                   IRP_MN_QUERY_RESOURCES,
                                   NULL);
        if (NT_SUCCESS(Status) && IoStatusBlock.Information)
            DeviceNode->BootResources = (PCM_RESOURCE_LIST)IoStatusBlock.Information;
        else
            DPRINT("IopInitiatePnpIrp() failed (Status %x) or IoStatusBlock.Information=NULL\n",
                   Status);
    }

    DPRINT("Sending IRP_MN_QUERY_RESOURCE_REQUIREMENTS to device stack\n");

    Status = IopInitiatePnpIrp(DeviceNode->PhysicalDeviceObject,
                               &IoStatusBlock,
                               IRP_MN_QUERY_RESOURCE_REQUIREMENTS,
                               NULL);
    if (NT_SUCCESS(Status))
    {
        DeviceNode->ResourceRequirements = (PIO_RESOURCE_REQUIREMENTS_LIST)IoStatusBlock.Information;
        IopDeviceNodeSetFlag(DeviceNode, DNF_RESOURCE_REQUIREMENTS_NEED_FILTERED);
    }
    else
    {
        DPRINT("IopInitiatePnpIrp() failed (Status %08lx)\n", Status);
        DeviceNode->ResourceRequirements = NULL;
    }

    if (InstanceKey != NULL)
    {
        IopSetDeviceInstanceData(InstanceKey, DeviceNode);
    }

    /* Keep other devices from being assigned the boot configuration */
    if (IsBootConfigQueried && DeviceNode->BootResources != NULL)
    {
        Status = IopReserveBootConfig(DeviceNode);
        if (NT_SUCCESS(Status))
            IopDeviceNodeSetFlag(DeviceNode, DNF_HAS_BOOT_CONFIG);
        else
            DPRINT1("Failed to reserve the boot config of %wZ (Status 0x%08lx)\n",
                    &DeviceNode->InstancePath, Status);
    }

    // Try installing a critical device, so its Service key is populated
    // then call IopSetServiceEnumData to populate service's Enum key.
    // That allows us to start devices during an early boot
    IopInstallCriticalDevice(DeviceNode);
    IopSetServiceEnumData(DeviceNode, InstanceKey);

    ZwClose(InstanceKey);

    PiSetDevNodeState(DeviceNode, DeviceNodeInitialized);

    if (!IopDeviceNodeHasFlag(DeviceNode, DNF_LEGACY_DRIVER))
    {
        /* Report the device to the user-mode pnp manager */
        IopQueueDeviceInstallEvent(&GUID_DEVICE_ENUMERATED,
                                   &DeviceNode->InstancePath);
    }

    return STATUS_SUCCESS;
}

static
NTSTATUS
IopSetServiceEnumData(
    _In_ PDEVICE_NODE DeviceNode,
    _In_ HANDLE InstanceHandle)
{
    UNICODE_STRING ServicesKeyPath = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\");
    UNICODE_STRING ServiceKeyName;
    UNICODE_STRING EnumKeyName;
    UNICODE_STRING ValueName;
    UNICODE_STRING ServiceName;
    PKEY_VALUE_FULL_INFORMATION KeyValueInformation, kvInfo2;
    HANDLE ServiceKey = NULL, ServiceEnumKey = NULL;
    ULONG Disposition;
    ULONG Count = 0, NextInstance = 0;
    WCHAR ValueBuffer[6];
    NTSTATUS Status = STATUS_SUCCESS;

    // obtain the device node's ServiceName
    Status = IopGetRegistryValue(InstanceHandle, L"Service", &kvInfo2);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    if ((kvInfo2->Type != REG_SZ) ||
        (kvInfo2->DataLength <= sizeof(UNICODE_NULL)) ||
        (kvInfo2->DataLength > UNICODE_STRING_MAX_BYTES) ||
        ((kvInfo2->DataLength % sizeof(WCHAR)) != 0))
    {
        DPRINT1("ObjectName invalid (Type = %lu, DataLength = %lu)\n",
                kvInfo2->Type,
                kvInfo2->DataLength);
        ExFreePool(kvInfo2);
        return STATUS_UNSUCCESSFUL;
    }

    ServiceName.MaximumLength = kvInfo2->DataLength;
    ServiceName.Length = (USHORT)(kvInfo2->DataLength - sizeof(UNICODE_NULL));
    ServiceName.Buffer = (PVOID)((ULONG_PTR)kvInfo2 + kvInfo2->DataOffset);

    DPRINT("IopSetServiceEnumData(%p)\n", DeviceNode);
    DPRINT("Instance: %wZ\n", &DeviceNode->InstancePath);
    DPRINT("Service: %wZ\n", &ServiceName);

    ServiceKeyName.MaximumLength = ServicesKeyPath.Length + ServiceName.Length + sizeof(UNICODE_NULL);
    ServiceKeyName.Length = 0;
    ServiceKeyName.Buffer = ExAllocatePool(PagedPool, ServiceKeyName.MaximumLength);
    if (ServiceKeyName.Buffer == NULL)
    {
        DPRINT1("No ServiceKeyName.Buffer!\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlAppendUnicodeStringToString(&ServiceKeyName, &ServicesKeyPath);
    RtlAppendUnicodeStringToString(&ServiceKeyName, &ServiceName);

    DPRINT("ServiceKeyName: %wZ\n", &ServiceKeyName);

    Status = IopOpenRegistryKeyEx(&ServiceKey, NULL, &ServiceKeyName, KEY_CREATE_SUB_KEY);
    if (!NT_SUCCESS(Status))
    {
        goto done;
    }

    Status = RtlDuplicateUnicodeString(RTL_DUPLICATE_UNICODE_STRING_ALLOCATE_NULL_STRING,
                                       &ServiceName,
                                       &DeviceNode->ServiceName);
    if (!NT_SUCCESS(Status))
    {
        goto done;
    }

    RtlInitUnicodeString(&EnumKeyName, L"Enum");
    Status = IopCreateRegistryKeyEx(&ServiceEnumKey,
                                    ServiceKey,
                                    &EnumKeyName,
                                    KEY_SET_VALUE,
                                    REG_OPTION_VOLATILE,
                                    &Disposition);
    if (NT_SUCCESS(Status))
    {
        if (Disposition == REG_OPENED_EXISTING_KEY)
        {
            /* Read the NextInstance value */
            Status = IopGetRegistryValue(ServiceEnumKey,
                                         L"Count",
                                         &KeyValueInformation);
            if (!NT_SUCCESS(Status))
                goto done;

            if ((KeyValueInformation->Type == REG_DWORD) &&
                (KeyValueInformation->DataLength))
            {
                /* Read it */
                Count = *(PULONG)((ULONG_PTR)KeyValueInformation +
                                  KeyValueInformation->DataOffset);
            }

            ExFreePool(KeyValueInformation);
            KeyValueInformation = NULL;

            /* Read the NextInstance value */
            Status = IopGetRegistryValue(ServiceEnumKey,
                                         L"NextInstance",
                                         &KeyValueInformation);
            if (!NT_SUCCESS(Status))
                goto done;

            if ((KeyValueInformation->Type == REG_DWORD) &&
                (KeyValueInformation->DataLength))
            {
                NextInstance = *(PULONG)((ULONG_PTR)KeyValueInformation +
                                         KeyValueInformation->DataOffset);
            }

            ExFreePool(KeyValueInformation);
            KeyValueInformation = NULL;
        }

        /* Set the instance path */
        _swprintf(ValueBuffer, L"%lu", NextInstance);
        RtlInitUnicodeString(&ValueName, ValueBuffer);
        Status = ZwSetValueKey(ServiceEnumKey,
                               &ValueName,
                               0,
                               REG_SZ,
                               DeviceNode->InstancePath.Buffer,
                               DeviceNode->InstancePath.MaximumLength);
        if (!NT_SUCCESS(Status))
            goto done;

        /* Increment Count and NextInstance */
        Count++;
        NextInstance++;

        /* Set the new Count value */
        RtlInitUnicodeString(&ValueName, L"Count");
        Status = ZwSetValueKey(ServiceEnumKey,
                               &ValueName,
                               0,
                               REG_DWORD,
                               &Count,
                               sizeof(Count));
        if (!NT_SUCCESS(Status))
            goto done;

        /* Set the new NextInstance value */
        RtlInitUnicodeString(&ValueName, L"NextInstance");
        Status = ZwSetValueKey(ServiceEnumKey,
                               &ValueName,
                               0,
                               REG_DWORD,
                               &NextInstance,
                               sizeof(NextInstance));
    }

done:
    if (ServiceEnumKey != NULL)
        ZwClose(ServiceEnumKey);

    if (ServiceKey != NULL)
        ZwClose(ServiceKey);

    ExFreePool(ServiceKeyName.Buffer);
    ExFreePool(kvInfo2);

    return Status;
}

/**
 * @brief      Processes the IoInvalidateDeviceState request
 *
 * Sends IRP_MN_QUERY_PNP_DEVICE_STATE request and sets device node's flags
 * according to the result.
 * Tree reenumeration should be started upon a successful return of the function.
 *
 * @todo       Do not return STATUS_SUCCESS if nothing is changed.
 */
static
NTSTATUS
PiUpdateDeviceState(
    _In_ PDEVICE_NODE DeviceNode)
{
    PNP_DEVICE_STATE PnPFlags;
    NTSTATUS Status;

    Status = PiIrpQueryPnPDeviceState(DeviceNode, &PnPFlags);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    if (PnPFlags & PNP_DEVICE_NOT_DISABLEABLE)
        DeviceNode->UserFlags |= DNUF_NOT_DISABLEABLE;
    else
        DeviceNode->UserFlags &= ~DNUF_NOT_DISABLEABLE;

    if (PnPFlags & PNP_DEVICE_DONT_DISPLAY_IN_UI)
        DeviceNode->UserFlags |= DNUF_DONT_SHOW_IN_UI;
    else
        DeviceNode->UserFlags &= ~DNUF_DONT_SHOW_IN_UI;

    if (PnPFlags & PNP_DEVICE_REMOVED || PnPFlags & PNP_DEVICE_DISABLED)
    {
        PiSetDevNodeProblem(DeviceNode,
                            PnPFlags & PNP_DEVICE_DISABLED
                            ? CM_PROB_HARDWARE_DISABLED
                            : CM_PROB_DEVICE_NOT_THERE);

        PiSetDevNodeState(DeviceNode, DeviceNodeAwaitingQueuedRemoval);
    }
    else if (PnPFlags & PNP_DEVICE_RESOURCE_REQUIREMENTS_CHANGED)
    {
        // Query resource rebalance

        if (PnPFlags & PNP_DEVICE_FAILED)
            DeviceNode->Flags &= ~DNF_NON_STOPPED_REBALANCE;
        else
            DeviceNode->Flags |= DNF_NON_STOPPED_REBALANCE;

        // Clear DNF_NO_RESOURCE_REQUIRED just in case (will be set back if needed)
        DeviceNode->Flags &= ~DNF_NO_RESOURCE_REQUIRED;

        // This will be caught up later by enumeration
        DeviceNode->Flags |= DNF_RESOURCE_REQUIREMENTS_CHANGED;
    }
    else if (PnPFlags & PNP_DEVICE_FAILED)
    {
        PiSetDevNodeProblem(DeviceNode, CM_PROB_FAILED_POST_START);
        PiSetDevNodeState(DeviceNode, DeviceNodeAwaitingQueuedRemoval);
    }

    return STATUS_SUCCESS;
}

static
NTSTATUS
PiStartDeviceFinal(
    _In_ PDEVICE_NODE DeviceNode)
{
    DEVICE_CAPABILITIES DeviceCapabilities;
    NTSTATUS Status;

    if (!(DeviceNode->Flags & DNF_IDS_QUERIED))
    {
        // query ids (for reported devices)
        UNICODE_STRING enumRoot = RTL_CONSTANT_STRING(ENUM_ROOT);
        HANDLE enumRootHandle, instanceHandle;

        // open the enumeration root key
        Status = IopOpenRegistryKeyEx(&enumRootHandle, NULL, &enumRoot, KEY_READ);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("IopOpenRegistryKeyEx() failed for \"%wZ\" (status %x)\n", &enumRoot, Status);
            return Status;
        }

        // open an instance subkey
        Status = IopOpenRegistryKeyEx(&instanceHandle, enumRootHandle, &DeviceNode->InstancePath, KEY_READ);
        ZwClose(enumRootHandle);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Failed to open a devnode instance key for \"%wZ\" (status %x)\n",
                    &DeviceNode->InstancePath, Status);
            return Status;
        }

        IopQueryHardwareIds(DeviceNode, instanceHandle);
        IopQueryCompatibleIds(DeviceNode, instanceHandle);

        DeviceNode->Flags |= DNF_IDS_QUERIED;
        ZwClose(instanceHandle);

        // a reported device never went through AddDevice, where the legacy bus is queried
        IopRegisterLegacyBus(DeviceNode);
    }

    // we're about to start - needs enumeration
    DeviceNode->Flags |= DNF_REENUMERATE;

    DPRINT("Sending IRP_MN_QUERY_CAPABILITIES to device stack (after start)\n");

    Status = IopQueryDeviceCapabilities(DeviceNode, &DeviceCapabilities);
    if (!NT_SUCCESS(Status))
    {
        DPRINT("IopInitiatePnpIrp() failed (Status 0x%08lx)\n", Status);
    }

    // Query the device state (IRP_MN_QUERY_PNP_DEVICE_STATE)
    PiUpdateDeviceState(DeviceNode);

    DPRINT("Sending GUID_DEVICE_ARRIVAL %wZ\n", &DeviceNode->InstancePath);
    IopQueueTargetDeviceEvent(&GUID_DEVICE_ARRIVAL, &DeviceNode->InstancePath);

    PiSetDevNodeState(DeviceNode, DeviceNodeStarted);

    return STATUS_SUCCESS;
}

/* PUBLIC FUNCTIONS **********************************************************/

/**
 * @brief      Sends one of the remove IRPs to the device stack
 *
 * If there is a mounted VPB attached to a one of the stack devices, the IRP
 * should be send to a VPB's DeviceObject first (which belongs to a FS driver).
 * FS driver will then forward it down to the volume device.
 * While walking the device stack, the function sets (or unsets) VPB_REMOVE_PENDING flag
 * thus blocking all further mounts on a soon-to-be-removed devices
 */
static
NTSTATUS
PiIrpSendRemoveCheckVpb(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ UCHAR MinorFunction)
{
    KIRQL oldIrql;

    ASSERT(MinorFunction == IRP_MN_QUERY_REMOVE_DEVICE ||
           MinorFunction == IRP_MN_CANCEL_REMOVE_DEVICE ||
           MinorFunction == IRP_MN_SURPRISE_REMOVAL ||
           MinorFunction == IRP_MN_REMOVE_DEVICE);

    PDEVICE_OBJECT vpbDevObj = DeviceObject, targetDevice = DeviceObject;

    // walk the device stack down, stop on a first mounted device
    do
    {
        if (vpbDevObj->Vpb)
        {
            // two locks are needed here
            KeWaitForSingleObject(&vpbDevObj->DeviceLock, Executive, KernelMode, FALSE, NULL);
            IoAcquireVpbSpinLock(&oldIrql);

            if (MinorFunction == IRP_MN_CANCEL_REMOVE_DEVICE)
            {
                vpbDevObj->Vpb->Flags &= ~VPB_REMOVE_PENDING;
            }
            else
            {
                vpbDevObj->Vpb->Flags |= VPB_REMOVE_PENDING;
            }

            BOOLEAN isMounted = (_Bool)(vpbDevObj->Vpb->Flags & VPB_MOUNTED);

            if (isMounted)
            {
                targetDevice = vpbDevObj->Vpb->DeviceObject;
                /* The file system frees the volume once nobody uses it */
                ObReferenceObject(targetDevice);
            }

            IoReleaseVpbSpinLock(oldIrql);
            KeSetEvent(&vpbDevObj->DeviceLock, IO_NO_INCREMENT, FALSE);

            if (isMounted)
            {
                break;
            }
        }

        oldIrql = KeAcquireQueuedSpinLock(LockQueueIoDatabaseLock);
        vpbDevObj = vpbDevObj->AttachedDevice;
        KeReleaseQueuedSpinLock(LockQueueIoDatabaseLock, oldIrql);
    } while (vpbDevObj);

    ASSERT(targetDevice);

    PVOID info;
    IO_STACK_LOCATION stack = {.MajorFunction = IRP_MJ_PNP, .MinorFunction = MinorFunction};

    NTSTATUS status = IopSynchronousCall(targetDevice, &stack, &info);
    if (targetDevice != DeviceObject)
        ObDereferenceObject(targetDevice);
    return status;
}

/**
 * @brief      Checks whether any device object of a device stack is open
 *
 * Every file object opened on a device holds a reference on the device object
 * it was opened through (DEVICE_OBJECT::ReferenceCount), see IopCheckDeviceAndDriver.
 */
static
BOOLEAN
PiDeviceStackHasOpenHandles(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PDEVICE_OBJECT Current;
    BOOLEAN Open = FALSE;
    KIRQL OldIrql;

    OldIrql = KeAcquireQueuedSpinLock(LockQueueIoDatabaseLock);
    for (Current = DeviceObject; Current != NULL; Current = Current->AttachedDevice)
    {
        if (Current->ReferenceCount != 0)
        {
            Open = TRUE;
            break;
        }
    }
    KeReleaseQueuedSpinLock(LockQueueIoDatabaseLock, OldIrql);

    return Open;
}

/**
 * @brief      Checks whether a device stack that agreed to its removal has handles left
 *
 * The file system of a mounted volume answers for the files opened through it
 * (they hold a reference on the VPB as well), and for its own streams. What
 * remains are the handles to the devices themselves.
 */
static
BOOLEAN
PiDeviceStackIsInUse(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PDEVICE_OBJECT Current;
    BOOLEAN InUse = FALSE;
    LONG FileSystemReferences;
    KIRQL VpbIrql, OldIrql;

    IoAcquireVpbSpinLock(&VpbIrql);
    OldIrql = KeAcquireQueuedSpinLock(LockQueueIoDatabaseLock);
    for (Current = DeviceObject; Current != NULL; Current = Current->AttachedDevice)
    {
        FileSystemReferences = 0;
        if (Current->Vpb && (Current->Vpb->Flags & VPB_MOUNTED))
            FileSystemReferences = (LONG)Current->Vpb->ReferenceCount;

        if (Current->ReferenceCount > FileSystemReferences)
        {
            InUse = TRUE;
            break;
        }
    }
    KeReleaseQueuedSpinLock(LockQueueIoDatabaseLock, OldIrql);
    IoReleaseVpbSpinLock(VpbIrql);

    return InUse;
}

/**
 * @brief      Tells whether IRP_MN_REMOVE_DEVICE has to wait for a surprise-removed device
 *
 * As on Windows, a surprise-removed device gets its IRP_MN_REMOVE_DEVICE only once
 * the handles to its stack are closed and all of its children have been removed:
 * its drivers tear down their device objects on IRP_MN_REMOVE_DEVICE, while the
 * stacks above (or the file objects of the open handles) still point at them.
 */
static
BOOLEAN
PiDeviceRemovalBlocked(
    _In_ PDEVICE_NODE DeviceNode)
{
    PDEVICE_NODE Child;
    BOOLEAN Blocked = FALSE;
    KIRQL OldIrql;

    KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);
    for (Child = DeviceNode->Child; Child != NULL; Child = Child->Sibling)
    {
        if (Child->State != DeviceNodeRemoved)
        {
            Blocked = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);

    return Blocked || PiDeviceStackHasOpenHandles(DeviceNode->PhysicalDeviceObject);
}

/**
 * @brief      Sets or clears DOE_REMOVE_PENDING on every device object of a device stack
 *
 * Once a device stack is query-removed or surprise-removed, the I/O manager fails
 * new opens of it (IopCheckDeviceAndDriver), so that no handle is opened between
 * the decision to remove the device and IRP_MN_REMOVE_DEVICE.
 */
static
VOID
PiSetDeviceStackRemovePending(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ BOOLEAN RemovePending)
{
    PDEVICE_OBJECT Current;
    KIRQL OldIrql;

    OldIrql = KeAcquireQueuedSpinLock(LockQueueIoDatabaseLock);
    for (Current = DeviceObject; Current != NULL; Current = Current->AttachedDevice)
    {
        if (RemovePending)
            IoGetDevObjExtension(Current)->ExtensionFlags |= DOE_REMOVE_PENDING;
        else
            IoGetDevObjExtension(Current)->ExtensionFlags &= ~DOE_REMOVE_PENDING;
    }
    KeReleaseQueuedSpinLock(LockQueueIoDatabaseLock, OldIrql);
}

/**
 * @brief      Makes what is left of a removed device stack usable again
 *
 * IRP_MN_REMOVE_DEVICE of a device that is still there leaves its PDO, and a
 * bus filter that goes with the PDO (ACPI over a PCI device), for when the
 * device starts again. They get a new stack above them, which may be opened.
 */
static
VOID
PiClearDeviceStackRemoved(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PDEVICE_OBJECT Current;
    KIRQL OldIrql;

    /* Its volume may be mounted again */
    IoAcquireVpbSpinLock(&OldIrql);
    if (DeviceObject->Vpb)
        DeviceObject->Vpb->Flags &= ~VPB_REMOVE_PENDING;
    IoReleaseVpbSpinLock(OldIrql);

    OldIrql = KeAcquireQueuedSpinLock(LockQueueIoDatabaseLock);
    for (Current = DeviceObject; Current != NULL; Current = Current->AttachedDevice)
    {
        ASSERT(!(IoGetDevObjExtension(Current)->ExtensionFlags & DOE_DELETE_PENDING));
        IoGetDevObjExtension(Current)->ExtensionFlags &= ~(DOE_REMOVE_PENDING | DOE_REMOVE_PROCESSED);
    }
    KeReleaseQueuedSpinLock(LockQueueIoDatabaseLock, OldIrql);
}

/**
 * @brief      Called by the I/O manager when the last open of a device object is gone
 *
 * A surprise-removed device gets its IRP_MN_REMOVE_DEVICE only once all handles
 * to its stack are closed. Queue the device so that the removal is finished.
 *
 * @param[in]  BaseDevice
 * The base of the stack, which the caller referenced when it saw the last open
 * go: the removal may then proceed at once and its drivers delete their devices.
 * Dereferenced here.
 */
VOID
PiNotifyDeviceObjectClosed(
    _In_ PDEVICE_OBJECT BaseDevice)
{
    PDEVICE_NODE DeviceNode;

    DeviceNode = IopGetDeviceNode(BaseDevice);
    if (DeviceNode && DeviceNode->State == DeviceNodeRemovePendingCloses)
    {
        PiQueueDeviceAction(BaseDevice, PiActionRemovePendingCloses, NULL, NULL);
    }
    ObDereferenceObject(BaseDevice);
}

NTSTATUS
IopUpdateResourceMapForPnPDevice(
    IN PDEVICE_NODE DeviceNode);
/* Checks if a device and its parents are still present */
static
BOOLEAN
NTAPI
PiIsDeviceStillPresent(
    _In_ PDEVICE_NODE DeviceNode)
{
    PDEVICE_NODE Node;

    if (!(DeviceNode->Flags & DNF_ENUMERATED))
        return FALSE;

    for (Node = DeviceNode; Node != NULL; Node = Node->Parent)
    {
        if (Node->Flags & DNF_DEVICE_GONE)
            return FALSE;
    }

    return TRUE;
}

/**
 * @brief      Unlinks the (removed) children of a device node from the device tree
 *
 * A device node is freed with its PDO (IopDeleteDevice), which outlives its
 * IRP_MN_REMOVE_DEVICE as long as anybody references it. An unlinked child
 * has no parent; IopFreeDeviceNode frees it alone.
 */
static
VOID
PiUnlinkRemovedChildren(
    _In_ PDEVICE_NODE DeviceNode)
{
    PDEVICE_NODE Child, Next;
    KIRQL OldIrql;

    KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);
    for (Child = DeviceNode->Child; Child != NULL; Child = Next)
    {
        Next = Child->Sibling;
        ASSERT(Child->Child == NULL);
        ASSERT(Child->State == DeviceNodeRemoved);
        Child->Parent = NULL;
        Child->Sibling = NULL;
    }
    DeviceNode->Child = NULL;
    DeviceNode->LastChild = NULL;
    KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);
}

static
VOID
NTAPI
IopSendRemoveDevice(IN PDEVICE_OBJECT DeviceObject)
{
    PDEVICE_NODE DeviceNode = IopGetDeviceNode(DeviceObject);
    PDEVICE_OBJECT StackDevices[16], Current;
    ULONG StackCount = 0, i;
    KIRQL OldIrql;

    ASSERT(DeviceNode->State == DeviceNodeAwaitingQueuedRemoval ||
           DeviceNode->State == DeviceNodeRemovePendingCloses);

    /* Its drivers are about to delete device objects that open handles point at */
    if (PiDeviceStackIsInUse(DeviceObject))
        DPRINT1("IRP_MN_REMOVE_DEVICE for %wZ while its stack is open\n", &DeviceNode->InstancePath);

    /*
     * Keep the device objects of the stack while their drivers process the
     * IRP: they get deleted, and their drivers get unloaded once the IRP has
     * returned, not from within the drivers' IoDeleteDevice.
     */
    OldIrql = KeAcquireQueuedSpinLock(LockQueueIoDatabaseLock);
    for (Current = DeviceObject;
         Current != NULL && StackCount < RTL_NUMBER_OF(StackDevices);
         Current = Current->AttachedDevice)
    {
        IoGetDevObjExtension(Current)->ExtensionFlags |= DOE_REMOVE_PENDING;
        ObReferenceObject(Current);
        StackDevices[StackCount++] = Current;
    }
    KeReleaseQueuedSpinLock(LockQueueIoDatabaseLock, OldIrql);

    /* The arbiters and translators of the device go away with its drivers */
    IopUncacheResourceHandlers(DeviceNode);

    /* Drivers should never fail a IRP_MN_REMOVE_DEVICE request */
    PiIrpSendRemoveCheckVpb(DeviceObject, IRP_MN_REMOVE_DEVICE);

    /*
     * The children were removed before their parent, and its bus driver has
     * now deleted their PDOs. A child's device node goes away with its PDO,
     * but that PDO may still be referenced and outlive this one: take the
     * children out of the tree now, as Windows deletes a removed device node
     * before the REMOVE of its parent completes.
     */
    PiUnlinkRemovedChildren(DeviceNode);

    OldIrql = KeAcquireQueuedSpinLock(LockQueueIoDatabaseLock);
    for (i = 0; i < StackCount; i++)
    {
        IoGetDevObjExtension(StackDevices[i])->ExtensionFlags |= DOE_REMOVE_PROCESSED;
    }
    KeReleaseQueuedSpinLock(LockQueueIoDatabaseLock, OldIrql);

    for (i = 0; i < StackCount; i++)
    {
        IopCheckUnloadDriver(StackDevices[i]->DriverObject);
        ObDereferenceObject(StackDevices[i]);
    }

    /* Give the resources of the device back to the arbiters */
    IopFreeDeviceResources(DeviceNode, PiIsDeviceStillPresent(DeviceNode));

    PiSetDevNodeState(DeviceNode, DeviceNodeRemoved);

    /* A surprise-removed parent may have been waiting for this child */
    if (DeviceNode->Parent && DeviceNode->Parent->State == DeviceNodeRemovePendingCloses)
    {
        PiQueueDeviceAction(DeviceNode->Parent->PhysicalDeviceObject,
                            PiActionRemovePendingCloses, NULL, NULL);
    }

    PiNotifyTargetDeviceChange(&GUID_TARGET_DEVICE_REMOVE_COMPLETE, DeviceObject, NULL);
    /*
     * The device tree lets go of the PDO. The bus driver of a device that is
     * still there (failed AddDevice, disabled, query-removed) keeps its PDO,
     * and the tree references it again when the device restarts
     * (PiRestartDevNode). Only the PDO of a device that is gone must have no
     * references left but those of the handles still open to it.
     */
    LONG_PTR refCount = ObDereferenceObject(DeviceObject);
    if (refCount != 0 && (DeviceNode->Flags & DNF_DEVICE_GONE) &&
        !PiDeviceStackHasOpenHandles(DeviceObject))
    {
        /* Not a leak: the caller and the file system may only be about to let go */
        DPRINT("%wZ is still referenced, refCount = %d\n", &DeviceNode->InstancePath, (INT32)refCount);
    }
}

static
VOID
NTAPI
IopSendSurpriseRemoval(IN PDEVICE_OBJECT DeviceObject)
{
    ASSERT(IopGetDeviceNode(DeviceObject)->State == DeviceNodeAwaitingQueuedRemoval);
    /* Drivers should never fail a IRP_MN_SURPRISE_REMOVAL request */
    PiIrpSendRemoveCheckVpb(DeviceObject, IRP_MN_SURPRISE_REMOVAL);
}

static
VOID
NTAPI
IopCancelRemoveDevice(IN PDEVICE_OBJECT DeviceObject)
{
    /* The drivers may open the device again when they get the IRP */
    PiSetDeviceStackRemovePending(DeviceObject, FALSE);

    /* Drivers should never fail a IRP_MN_CANCEL_REMOVE_DEVICE request */
    PiIrpSendRemoveCheckVpb(DeviceObject, IRP_MN_CANCEL_REMOVE_DEVICE);

    PiNotifyTargetDeviceChange(&GUID_TARGET_DEVICE_REMOVE_CANCELLED, DeviceObject, NULL);
}

static
NTSTATUS
NTAPI
IopQueryRemoveDevice(IN PDEVICE_OBJECT DeviceObject)
{
    PDEVICE_NODE DeviceNode = IopGetDeviceNode(DeviceObject);
    NTSTATUS Status;

    ASSERT(DeviceNode);

    IopQueueTargetDeviceEvent(&GUID_DEVICE_REMOVE_PENDING,
                              &DeviceNode->InstancePath);

    /* Whoever asked to be told closes its handles now, before the drivers are asked */
    PiNotifyTargetDeviceChange(&GUID_TARGET_DEVICE_QUERY_REMOVE, DeviceObject, NULL);

    Status = PiIrpSendRemoveCheckVpb(DeviceObject, IRP_MN_QUERY_REMOVE_DEVICE);
    if (NT_SUCCESS(Status))
    {
        /* No new opens from now on */
        PiSetDeviceStackRemovePending(DeviceObject, TRUE);
    }

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Removal vetoed by %wZ\n", &DeviceNode->InstancePath);
        IopQueueTargetDeviceEvent(&GUID_DEVICE_REMOVAL_VETOED,
                                  &DeviceNode->InstancePath);
    }

    return Status;
}

/**
 * @brief      Asks a device for its RemovalRelations: the devices that go when it goes
 */
static
PDEVICE_RELATIONS
PiGetRemovalRelations(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    IO_STACK_LOCATION Stack = {0};
    IO_STATUS_BLOCK IoStatusBlock;
    NTSTATUS Status;

    Stack.Parameters.QueryDeviceRelations.Type = RemovalRelations;
    Status = IopInitiatePnpIrp(DeviceObject,
                               &IoStatusBlock,
                               IRP_MN_QUERY_DEVICE_RELATIONS,
                               &Stack);
    if (!NT_SUCCESS(Status))
        return NULL;

    return (PDEVICE_RELATIONS)IoStatusBlock.Information;
}

/**
 * @brief      Takes the query-remove of a device and of everything below it back
 */
static
VOID
IopCancelPrepareDeviceForRemoval(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PDEVICE_NODE DeviceNode = IopGetDeviceNode(DeviceObject);
    PDEVICE_NODE Node, NextNode;
    PDEVICE_RELATIONS Relations;
    KIRQL OldIrql;
    ULONG i;

    IopCancelRemoveDevice(DeviceObject);

    /* Only the devices that agreed are in DeviceNodeAwaitingQueuedRemoval */
    Relations = PiGetRemovalRelations(DeviceObject);
    if (Relations)
    {
        for (i = 0; i < Relations->Count; i++)
        {
            Node = IopGetDeviceNode(Relations->Objects[i]);
            if (Node && Node->State == DeviceNodeAwaitingQueuedRemoval)
            {
                PiSetDevNodeState(Node, Node->PreviousState);
                IopCancelPrepareDeviceForRemoval(Relations->Objects[i]);
            }
            ObDereferenceObject(Relations->Objects[i]);
        }
        ExFreePool(Relations);
    }

    KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);
    for (Node = DeviceNode->Child; Node != NULL; Node = NextNode)
    {
        NextNode = Node->Sibling;
        KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);

        if (Node->State == DeviceNodeAwaitingQueuedRemoval)
        {
            PiSetDevNodeState(Node, Node->PreviousState);
            IopCancelPrepareDeviceForRemoval(Node->PhysicalDeviceObject);
        }

        KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);
    }
    KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);
}

/**
 * @brief      Asks a device and everything that goes with it whether it can be removed
 *
 * Nothing is removed yet: a device further on may refuse, and then all of them
 * stay as they were. The devices that agreed are left in
 * DeviceNodeAwaitingQueuedRemoval.
 *
 * @param[in]  Force
 * The device is gone or failed, nobody is asked
 */
static
NTSTATUS
PiQueryRemoveDeviceTree(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ BOOLEAN Force)
{
    PDEVICE_NODE DeviceNode = IopGetDeviceNode(DeviceObject);
    PDEVICE_NODE Node, NextNode;
    PDEVICE_RELATIONS Relations;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;
    ULONG i;

    if (!Force)
    {
        if (IopQueryRemoveDevice(DeviceObject) != STATUS_SUCCESS)
        {
            DPRINT1("Removal vetoed by failing the query remove request\n");
            /* It is also sent to the device that failed IRP_MN_QUERY_REMOVE_DEVICE */
            IopCancelRemoveDevice(DeviceObject);
            return STATUS_UNSUCCESSFUL;
        }

        /* Nobody can open it any more, but somebody did not close their handles */
        if (PiDeviceStackIsInUse(DeviceObject))
        {
            DPRINT1("Removal vetoed: %wZ is open\n", &DeviceNode->InstancePath);
            IopCancelRemoveDevice(DeviceObject);
            return STATUS_FILES_OPEN;
        }
    }

    Relations = PiGetRemovalRelations(DeviceObject);
    if (Relations)
    {
        for (i = 0; i < Relations->Count; i++)
        {
            Node = IopGetDeviceNode(Relations->Objects[i]);
            if (NT_SUCCESS(Status) && Node &&
                Node->State != DeviceNodeAwaitingQueuedRemoval &&
                Node->State != DeviceNodeRemoved &&
                Node->State != DeviceNodeRemovePendingCloses)
            {
                PiSetDevNodeState(Node, DeviceNodeAwaitingQueuedRemoval);
                Status = PiQueryRemoveDeviceTree(Relations->Objects[i], Force);
                if (!NT_SUCCESS(Status))
                    PiSetDevNodeState(Node, Node->PreviousState);
            }
            ObDereferenceObject(Relations->Objects[i]);
        }
        ExFreePool(Relations);
    }

    KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);
    for (Node = DeviceNode->Child; Node != NULL && NT_SUCCESS(Status); Node = NextNode)
    {
        NextNode = Node->Sibling;
        KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);

        /*
         * A child that is removed already, or a surprise-removed one that waits
         * for its handles (IopRemoveDevice did it first), must not be removed
         * a second time, nor before its handles are closed
         */
        if (Node->State != DeviceNodeRemoved &&
            Node->State != DeviceNodeRemovePendingCloses)
        {
            PiSetDevNodeState(Node, DeviceNodeAwaitingQueuedRemoval);
            Status = PiQueryRemoveDeviceTree(Node->PhysicalDeviceObject, Force);
            if (!NT_SUCCESS(Status))
                PiSetDevNodeState(Node, Node->PreviousState);
        }

        KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);
    }
    KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);

    if (!NT_SUCCESS(Status))
        IopCancelPrepareDeviceForRemoval(DeviceObject);

    return Status;
}

/**
 * @brief      Removes everything below a device that PiQueryRemoveDeviceTree prepared, bottom-up
 */
static
VOID
PiRemoveDeviceDescendants(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PDEVICE_NODE DeviceNode = IopGetDeviceNode(DeviceObject);
    PDEVICE_NODE Node, NextNode;
    PDEVICE_RELATIONS Relations;
    KIRQL OldIrql;
    ULONG i;

    Relations = PiGetRemovalRelations(DeviceObject);
    if (Relations)
    {
        for (i = 0; i < Relations->Count; i++)
        {
            Node = IopGetDeviceNode(Relations->Objects[i]);
            if (Node && Node != DeviceNode && Node->State == DeviceNodeAwaitingQueuedRemoval)
            {
                PiRemoveDeviceDescendants(Relations->Objects[i]);
                IopSendRemoveDevice(Relations->Objects[i]);
            }
            ObDereferenceObject(Relations->Objects[i]);
        }
        ExFreePool(Relations);
    }

    KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);
    for (Node = DeviceNode->Child; Node != NULL; Node = NextNode)
    {
        NextNode = Node->Sibling;
        KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);

        /* Only the children that were prepared */
        if (Node->State == DeviceNodeAwaitingQueuedRemoval)
        {
            PiRemoveDeviceDescendants(Node->PhysicalDeviceObject);
            IopSendRemoveDevice(Node->PhysicalDeviceObject);
        }

        KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);
    }
    KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);
}

/**
 * @brief      Prepares a device for its removal, and removes everything below it
 */
static
NTSTATUS
IopPrepareDeviceForRemoval(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ BOOLEAN Force)
{
    NTSTATUS Status = PiQueryRemoveDeviceTree(DeviceObject, Force);

    if (NT_SUCCESS(Status))
        PiRemoveDeviceDescendants(DeviceObject);

    return Status;
}

static
NTSTATUS
IopRemoveDevice(PDEVICE_NODE DeviceNode)
{
    NTSTATUS Status;

    // This function removes the device subtree, with the root in DeviceNode
    // atm everyting is in fact done inside this function, which is completely wrong.
    // The right implementation should have a separate removal worker thread and
    // properly do device node state transitions

    DPRINT("Removing device: %wZ\n", &DeviceNode->InstancePath);

    /*
     * A device that its driver reports removed, disabled or failed
     * (IoInvalidateDeviceState) is surprise-removed, like one its bus
     * driver no longer reports. Its IRP_MN_REMOVE_DEVICE waits for the
     * handles to its stack to be closed.
     */
    BOOLEAN reportedRemoval = !(DeviceNode->Flags & DNF_DEVICE_GONE) &&
                              (DeviceNode->Flags & DNF_HAS_PROBLEM) &&
                              (DeviceNode->Problem == CM_PROB_DEVICE_NOT_THERE ||
                               DeviceNode->Problem == CM_PROB_HARDWARE_DISABLED ||
                               DeviceNode->Problem == CM_PROB_FAILED_POST_START);
    BOOLEAN surpriseRemoval = (DeviceNode->Flags & DNF_DEVICE_GONE) || reportedRemoval;

    /*
     * Remove children bottom-up before removing the parent.  Otherwise
     * IopFreeDeviceNode asserts on DeviceNode->Child == NULL when a
     * surprise-removed parent (e.g. USBSTOR) still has mounted children
     * (e.g. STORAGE\Partition holding a FAT volume).
     */
    {
        PDEVICE_NODE child = DeviceNode->Child;
        while (child)
        {
            PDEVICE_NODE next = child->Sibling;

            /* A child whose removal is done or under way needs nothing more */
            if (child->State != DeviceNodeRemoved &&
                child->State != DeviceNodeRemovePendingCloses)
            {
                /* Mark as surprise-removed if the parent was surprise-removed */
                if (surpriseRemoval)
                    child->Flags |= DNF_DEVICE_GONE;
                PiSetDevNodeState(child, DeviceNodeAwaitingQueuedRemoval);
                IopRemoveDevice(child);
            }
            child = next;
        }
    }

    /* No new opens of a surprise-removed device */
    if (surpriseRemoval)
        PiSetDeviceStackRemovePending(DeviceNode->PhysicalDeviceObject, TRUE);

    Status = IopPrepareDeviceForRemoval(DeviceNode->PhysicalDeviceObject, surpriseRemoval);

    if (surpriseRemoval)
    {
        IopSendSurpriseRemoval(DeviceNode->PhysicalDeviceObject);
        IopQueueTargetDeviceEvent(&GUID_DEVICE_SURPRISE_REMOVAL, &DeviceNode->InstancePath);

        /* The hardware is gone, so its resources can be given to others */
        IopFreeDeviceResources(DeviceNode, FALSE);
    }

    if (NT_SUCCESS(Status) && surpriseRemoval && PiDeviceRemovalBlocked(DeviceNode))
    {
        /*
         * PiNotifyDeviceObjectClosed, or IopSendRemoveDevice of the last child,
         * brings us back once nothing holds the device any more
         */
        PiSetDevNodeState(DeviceNode, DeviceNodeRemovePendingCloses);
        if (PiDeviceRemovalBlocked(DeviceNode))
        {
            DPRINT("Removal of %wZ waits for open handles or children\n", &DeviceNode->InstancePath);
            return STATUS_SUCCESS;
        }
        /* The last one went away in the meantime */
    }

    if (NT_SUCCESS(Status))
    {
        IopSendRemoveDevice(DeviceNode->PhysicalDeviceObject);
        if (surpriseRemoval)
        {
            IopQueueTargetDeviceEvent(&GUID_DEVICE_SAFE_REMOVAL, &DeviceNode->InstancePath);
        }
        return STATUS_SUCCESS;
    }

    return Status;
}

/**
 * @brief      Tells whether a device can be disabled. PNP_DEVICE_NOT_DISABLEABLE
 *             of a device counts for all its ancestors, which would take it away.
 */
BOOLEAN
PiIsDevNodeDisableable(
    _In_ PDEVICE_NODE DeviceNode)
{
    PDEVICE_NODE Node = DeviceNode;
    BOOLEAN Disableable = TRUE;
    KIRQL OldIrql;

    KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);

    for (;;)
    {
        if (Node->State != DeviceNodeRemoved && (Node->UserFlags & DNUF_NOT_DISABLEABLE))
        {
            Disableable = FALSE;
            break;
        }

        if (Node->Child)
        {
            Node = Node->Child;
            continue;
        }

        while (Node != DeviceNode && !Node->Sibling)
            Node = Node->Parent;
        if (Node == DeviceNode)
            break;
        Node = Node->Sibling;
    }

    KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);

    return Disableable;
}

/**
 * @brief      Removes a started device on behalf of user mode (CM_Query_And_Remove_SubTree,
 *             CM_Disable_DevNode)
 *
 * The removal is vetoed while there are open handles to the device stack or when
 * a driver fails IRP_MN_QUERY_REMOVE_DEVICE. A disabled device stays in the tree
 * with CM_PROB_DISABLED, which keeps the PnP manager from starting it again until
 * user mode clears the problem (CM_Enable_DevNode).
 *
 * @return     STATUS_SUCCESS, STATUS_FILES_OPEN for open handles, STATUS_CANNOT_DELETE for
 *             disabling a device that is not disableable, STATUS_PLUGPLAY_QUERY_VETOED for a driver veto
 */
static
NTSTATUS
PiQueryRemoveDevice(
    _In_ PDEVICE_NODE DeviceNode,
    _In_ BOOLEAN Disable)
{
    PDEVICE_OBJECT DeviceObject = DeviceNode->PhysicalDeviceObject;
    BOOLEAN DisabledRootDevice;
    NTSTATUS Status;

    /*
     * The root bus keeps the PDO of a disabled device. It has to go when the
     * device is removed: a device that is present can't be uninstalled.
     */
    DisabledRootDevice = !Disable &&
                         DeviceNode->Parent == IopRootDeviceNode &&
                         (DeviceNode->Flags & DNF_HAS_PROBLEM) &&
                         DeviceNode->Problem == CM_PROB_DISABLED;

    if (DeviceNode->State == DeviceNodeRemoved)
    {
        if (DisabledRootDevice)
        {
            /* Its drivers are gone already, only the PDO is left. The device
             * tree references it again, see IopSendRemoveDevice */
            PiClearDevNodeProblem(DeviceNode);
            ObReferenceObject(DeviceObject);
            PiClearDeviceStackRemoved(DeviceObject);
            PiSetDevNodeState(DeviceNode, DeviceNodeAwaitingQueuedRemoval);
            IopSendRemoveDevice(DeviceObject);
        }
        return STATUS_SUCCESS;
    }

    /*
     * A device that a user-mode installer made on the root bus, but that
     * never got a driver (a software device without one, for instance), has
     * nothing that could veto its removal: the root enumerator deletes its
     * PDO, and the device node goes with it.
     */
    if ((DeviceNode->State == DeviceNodeUninitialized ||
         DeviceNode->State == DeviceNodeInitialized) &&
        DeviceNode->Parent == IopRootDeviceNode &&
        DeviceNode->Child == NULL &&
        DeviceObject->AttachedDevice == NULL)
    {
        if (Disable && !PiIsDevNodeDisableable(DeviceNode))
            return STATUS_CANNOT_DELETE;
        if (PiDeviceStackHasOpenHandles(DeviceObject))
            return STATUS_FILES_OPEN;

        if (DisabledRootDevice)
            PiClearDevNodeProblem(DeviceNode);
        PiSetDevNodeState(DeviceNode, DeviceNodeAwaitingQueuedRemoval);
        IopSendRemoveDevice(DeviceObject);
        return STATUS_SUCCESS;
    }

    if (DeviceNode->State != DeviceNodeStarted)
    {
        DPRINT1("Cannot remove %wZ in state %u\n", &DeviceNode->InstancePath, DeviceNode->State);
        return STATUS_PLUGPLAY_QUERY_VETOED;
    }

    /* It can be removed (restarted, uninstalled, ejected) nevertheless */
    if (Disable && !PiIsDevNodeDisableable(DeviceNode))
        return STATUS_CANNOT_DELETE;

    PiSetDevNodeState(DeviceNode, DeviceNodeAwaitingQueuedRemoval);

    Status = IopPrepareDeviceForRemoval(DeviceObject, FALSE);
    if (!NT_SUCCESS(Status))
    {
        PiSetDevNodeState(DeviceNode, DeviceNodeStarted);
        return (Status == STATUS_FILES_OPEN) ? Status : STATUS_PLUGPLAY_QUERY_VETOED;
    }

    /* Before the IRP, so that the bus sees a disabled device: it keeps the
     * PDO, and the node stays in the tree, DeviceNodeRemoved */
    if (Disable)
        PiSetDevNodeProblem(DeviceNode, CM_PROB_DISABLED);
    IopSendRemoveDevice(DeviceObject);
    return STATUS_SUCCESS;
}

/**
 * @brief      Makes a device removed on behalf of user mode ready to be started again
 *
 * CM_Disable_DevNode and CM_Query_And_Remove_SubTree remove a device that is
 * still there: its bus driver keeps the PDO, and the device node stays in the
 * tree in DeviceNodeRemoved. As on Windows, a later start request for it
 * (CM_Enable_DevNode, CM_Setup_DevNode) starts the device again on that PDO: the
 * class installer of network adapters disables and enables a started adapter
 * this way to have NDIS bind the protocols anew. The device has been
 * initialized already; what its removal left behind is reset, and it gets its
 * drivers added, its resources assigned and its IRP_MN_START_DEVICE anew.
 */
static
VOID
PiRestartDevNode(
    _In_ PDEVICE_NODE DeviceNode)
{
    PDEVICE_OBJECT DeviceObject = DeviceNode->PhysicalDeviceObject;

    ASSERT(DeviceNode->State == DeviceNodeRemoved);
    ASSERT(!(DeviceNode->Flags & DNF_DEVICE_GONE));
    /*
     * IRP_MN_REMOVE_DEVICE took the function driver and the filters above the
     * PDO, and the children. A bus filter (ACPI over a PCI device) may stay
     * with the PDO of a device that is still there.
     */
    ASSERT(DeviceNode->Child == NULL);
    ASSERT(!(IoGetDevObjExtension(DeviceObject)->ExtensionFlags & DOE_DELETE_PENDING));

    DPRINT("Restarting %wZ\n", &DeviceNode->InstancePath);

    /* The device tree references the PDO of a device again, see IopSendRemoveDevice */
    ObReferenceObject(DeviceObject);

    /* The PDO gets a new stack, which may be opened */
    PiClearDeviceStackRemoved(DeviceObject);

    /* The resources of the previous start were released with its removal */
    if (DeviceNode->ResourceList)
    {
        ExFreePool(DeviceNode->ResourceList);
        DeviceNode->ResourceList = NULL;
    }
    if (DeviceNode->ResourceListTranslated)
    {
        ExFreePool(DeviceNode->ResourceListTranslated);
        DeviceNode->ResourceListTranslated = NULL;
    }
    DeviceNode->Flags &= ~(DNF_LEGACY_DRIVER | DNF_NO_RESOURCE_REQUIRED | DNF_REENUMERATE |
                           DNF_RESOURCE_REQUIREMENTS_CHANGED | DNF_NON_STOPPED_REBALANCE);

    PiSetDevNodeState(DeviceNode, DeviceNodeInitialized);
}

/**
 * @brief      Clears the problem of a device on behalf of user mode
 *
 * CM_Setup_DevNode(CM_SETUP_DEVNODE_READY) restarts a device that does not
 * run because of a problem: the PnP manager leaves such a device alone, and
 * a start request for it then finds it as it was before the failed attempt.
 * A device whose driver failed AddDevice before the device was installed
 * (bound through the CriticalDeviceDatabase, NDIS without the adapter's
 * Linkage key) is in DeviceNodeRemoved with CM_PROB_FAILED_ADD, and starts
 * again once the installation is done. A device that is started, or whose
 * removal is under way, has no problem to clear yet.
 */
static
NTSTATUS
PiClearDevNodeProblemOnRequest(
    _In_ PDEVICE_NODE DeviceNode)
{
    if (!(DeviceNode->Flags & DNF_HAS_PROBLEM))
        return STATUS_SUCCESS;

    /* Its bus no longer reports it */
    if (DeviceNode->Flags & DNF_DEVICE_GONE)
        return STATUS_NO_SUCH_DEVICE;

    switch (DeviceNode->State)
    {
        case DeviceNodeUninitialized:
        case DeviceNodeInitialized:
        case DeviceNodeDriversAdded:
        case DeviceNodeResourcesAssigned:
        case DeviceNodeRemoved:
            DPRINT("Clearing problem %u of %wZ\n", DeviceNode->Problem, &DeviceNode->InstancePath);
            PiClearDevNodeProblem(DeviceNode);
            return STATUS_SUCCESS;

        default:
            DPRINT1("Not clearing problem %u of %wZ in state %u\n",
                    DeviceNode->Problem, &DeviceNode->InstancePath, DeviceNode->State);
            return STATUS_INVALID_DEVICE_STATE;
    }
}

/**
 * @brief      Lets the bus driver of a removed device that is now gone delete its PDO
 *
 * A device that was removed while it was still there (ejected, disabled,
 * query-removed) has had its IRP_MN_REMOVE_DEVICE, and its bus driver kept the
 * PDO. Once the bus no longer reports it, the PnP manager sends the PDO a
 * second IRP_MN_REMOVE_DEVICE, on which the bus driver deletes it; the device
 * node goes with the PDO. The device tree let go of the PDO at the first one.
 */
static
VOID
PiRemoveGoneDevice(
    _In_ PDEVICE_NODE DeviceNode)
{
    PDEVICE_OBJECT DeviceObject = DeviceNode->PhysicalDeviceObject;

    ASSERT(DeviceNode->State == DeviceNodeRemoved);
    ASSERT(DeviceNode->Flags & DNF_DEVICE_GONE);
    ASSERT(DeviceNode->Child == NULL);

    DPRINT("%wZ is gone\n", &DeviceNode->InstancePath);

    /* The device node may be freed with the PDO from here on */
    ObReferenceObject(DeviceObject);
    PiIrpSendRemoveCheckVpb(DeviceObject, IRP_MN_REMOVE_DEVICE);
    ObDereferenceObject(DeviceObject);
}

static
NTSTATUS
PiEnumerateDevice(
    _In_ PDEVICE_NODE DeviceNode)
{
    PDEVICE_OBJECT ChildDeviceObject;
    PDEVICE_NODE ChildDeviceNode;
    ULONG i;

    // bus relations are already obtained for this device node

    if (!NT_SUCCESS(DeviceNode->CompletionStatus))
    {
        DPRINT("QDR request failed for %wZ, status %x\n",
            &DeviceNode->InstancePath, DeviceNode->CompletionStatus);
        // treat as if there are no child objects
    }

    PDEVICE_RELATIONS DeviceRelations = DeviceNode->OverUsed1.PendingDeviceRelations;
    DeviceNode->OverUsed1.PendingDeviceRelations = NULL;

    // it's acceptable not to have PDOs
    if (!DeviceRelations)
    {
        PiSetDevNodeState(DeviceNode, DeviceNodeStarted);
        DPRINT("No PDOs\n");
        return STATUS_SUCCESS;
    }

    // mark children nodes as non-present (those not returned in DR request will be removed)
    for (PDEVICE_NODE child = DeviceNode->Child; child != NULL; child = child->Sibling)
    {
        child->Flags &= ~DNF_ENUMERATED;
    }

    DPRINT("PiEnumerateDevice: enumerating %u children\n", DeviceRelations->Count);

    // create device nodes for all new children and set DNF_ENUMERATED back for old ones
    for (i = 0; i < DeviceRelations->Count; i++)
    {
        ChildDeviceObject = DeviceRelations->Objects[i];
        ASSERT((ChildDeviceObject->Flags & DO_DEVICE_INITIALIZING) == 0);

        ChildDeviceNode = IopGetDeviceNode(ChildDeviceObject);
        if (!ChildDeviceNode)
        {
            /* One doesn't exist, create it */
            ChildDeviceNode = PipAllocateDeviceNode(ChildDeviceObject);
            if (ChildDeviceNode)
            {
                PiInsertDevNode(ChildDeviceNode, DeviceNode);

                /* Mark the node as enumerated */
                ChildDeviceNode->Flags |= DNF_ENUMERATED;

                /* Root enumerated devices are made up */
                if (DeviceNode == IopRootDeviceNode)
                    ChildDeviceNode->Flags |= DNF_MADEUP;

                /* Mark the DO as bus enumerated */
                ChildDeviceObject->Flags |= DO_BUS_ENUMERATED_DEVICE;
            }
            else
            {
                /* Ignore this DO */
                DPRINT1("PipAllocateDeviceNode() failed. Skipping PDO %u\n", i);
                ObDereferenceObject(ChildDeviceObject);
            }
        }
        else
        {
            /* Mark it as enumerated */
            ChildDeviceNode->Flags |= DNF_ENUMERATED;
            ObDereferenceObject(ChildDeviceObject);
        }
    }
    ExFreePool(DeviceRelations);

    // time to remove non-reported devices
    for (PDEVICE_NODE child = DeviceNode->Child, next; child != NULL; child = next)
    {
        next = child->Sibling;
        if (!(child->Flags & (DNF_ENUMERATED|DNF_DEVICE_GONE)))
        {
            // this flag indicates that this is a surprise removal
            child->Flags |= DNF_DEVICE_GONE;
            if (child->State == DeviceNodeRemoved)
                PiRemoveGoneDevice(child);
            else
                PiSetDevNodeState(child, DeviceNodeAwaitingQueuedRemoval);
        }
    }

    PiSetDevNodeState(DeviceNode, DeviceNodeStarted);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
IopSendEject(IN PDEVICE_OBJECT DeviceObject)
{
    IO_STACK_LOCATION Stack;
    PVOID Dummy;

    RtlZeroMemory(&Stack, sizeof(IO_STACK_LOCATION));
    Stack.MajorFunction = IRP_MJ_PNP;
    Stack.MinorFunction = IRP_MN_EJECT;

    return IopSynchronousCall(DeviceObject, &Stack, &Dummy);
}

/**
 * @brief      Ejects a device on behalf of its bus (IoRequestDeviceEject)
 *
 * As on Windows: the device and the devices below it are query-removed (a
 * driver or an open handle vetoes the eject), removed, and the device gets
 * IRP_MN_EJECT if it can eject itself (ACPI runs the _EJ0 of its slot). The
 * device stays held for eject (CM_PROB_HELD_FOR_EJECT) until its bus no longer
 * reports it: its parent is enumerated again, and the bus driver deletes the
 * PDO of a device that is gone on the second IRP_MN_REMOVE_DEVICE.
 */
static
NTSTATUS
PiEjectDevice(
    _In_ PDEVICE_NODE DeviceNode)
{
    PDEVICE_OBJECT DeviceObject = DeviceNode->PhysicalDeviceObject;
    DEVICE_CAPABILITIES Capabilities;
    NTSTATUS Status;

    /* Its bus has forgotten it already */
    if (DeviceNode->Flags & DNF_DEVICE_GONE)
        return STATUS_NO_SUCH_DEVICE;

    IopQueueTargetDeviceEvent(&GUID_DEVICE_KERNEL_INITIATED_EJECT,
                              &DeviceNode->InstancePath);

    Status = IopQueryDeviceCapabilities(DeviceNode, &Capabilities);
    if (!NT_SUCCESS(Status))
        goto Vetoed;

    Status = PiQueryRemoveDevice(DeviceNode, FALSE);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Eject of %wZ vetoed: 0x%lx\n", &DeviceNode->InstancePath, Status);
        goto Vetoed;
    }
    ASSERT(DeviceNode->State == DeviceNodeRemoved);

    /* Not to be started again while it is (being) taken away */
    if (!(DeviceNode->Flags & DNF_HAS_PROBLEM))
        PiSetDevNodeProblem(DeviceNode, CM_PROB_HELD_FOR_EJECT);

    if (Capabilities.EjectSupported)
    {
        Status = IopSendEject(DeviceObject);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("IRP_MN_EJECT for %wZ failed: 0x%lx\n", &DeviceNode->InstancePath, Status);
            goto Vetoed;
        }
    }

    IopQueueTargetDeviceEvent(&GUID_DEVICE_EJECT, &DeviceNode->InstancePath);

    /* Its bus finds out that it is gone */
    if (DeviceNode->Parent)
        IoInvalidateDeviceRelations(DeviceNode->Parent->PhysicalDeviceObject, BusRelations);

    return STATUS_SUCCESS;

Vetoed:
    IopQueueTargetDeviceEvent(&GUID_DEVICE_EJECT_VETOED, &DeviceNode->InstancePath);
    return Status;
}

/*
 * @implemented
 */
VOID
NTAPI
IoRequestDeviceEject(IN PDEVICE_OBJECT PhysicalDeviceObject)
{
    /* Callable at DISPATCH_LEVEL: the PnP manager ejects the device later */
    PiQueueDeviceAction(PhysicalDeviceObject, PiActionEjectDevice, NULL, NULL);
}

/**
 * @brief      Rebalances the bus of a device that found no room for its resources
 *
 * A device hot-added behind a bridge may need a range the bridge does not
 * forward (QEMU's PCIe root ports have no I/O window unless the firmware gave
 * them one). As on Windows, the PnP manager then stops the bus device, asks it
 * for its resource requirements again (pci.sys sizes the windows of a bridge
 * for the devices behind it), gives it new resources and starts it again; the
 * device is then assigned resources once more. The bus driver vetoes the stop
 * if that cannot be done (a root bus, a bus with started devices), and the
 * device keeps its problem. Once per device.
 */
VOID
PiRequestParentRebalance(
    _In_ PDEVICE_NODE DeviceNode)
{
    PDEVICE_NODE Parent = DeviceNode->Parent;

    if (Parent == NULL || Parent == IopRootDeviceNode ||
        (DeviceNode->Flags & DNF_NEEDS_REBALANCE) ||
        Parent->State != DeviceNodeStarted ||
        (Parent->Flags & (DNF_HAS_PROBLEM | DNF_RESOURCE_REQUIREMENTS_CHANGED | DNF_LOCKED_FOR_REBALANCE)))
    {
        return;
    }

    DPRINT1("Rebalancing %wZ for %wZ\n", &Parent->InstancePath, &DeviceNode->InstancePath);

    /* Tried once for this device; its problem is cleared when its bus restarts */
    DeviceNode->Flags |= DNF_NEEDS_REBALANCE;

    /* A stopped rebalance of the bus, see PiDevNodeStateMachine */
    Parent->Flags &= ~DNF_NON_STOPPED_REBALANCE;
    Parent->Flags |= DNF_RESOURCE_REQUIREMENTS_CHANGED | DNF_LOCKED_FOR_REBALANCE;
    PiQueueDeviceAction(Parent->PhysicalDeviceObject, PiActionEnumDeviceTree, NULL, NULL);
}

/* The bus of devices that waited for its rebalance has started again */
static
VOID
PiRebalanceDone(
    _In_ PDEVICE_NODE DeviceNode)
{
    PDEVICE_NODE Child;
    KIRQL OldIrql;

    DeviceNode->Flags &= ~DNF_LOCKED_FOR_REBALANCE;

    KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);
    for (Child = DeviceNode->Child; Child != NULL; Child = Child->Sibling)
    {
        if (Child->State == DeviceNodeDriversAdded &&
            (Child->Flags & DNF_NEEDS_REBALANCE) &&
            (Child->Flags & DNF_HAS_PROBLEM) &&
            Child->Problem == CM_PROB_NORMAL_CONFLICT)
        {
            PiClearDevNodeProblem(Child);
        }
    }
    KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);
}

static
VOID
PiFakeResourceRebalance(
    _In_ PDEVICE_NODE DeviceNode)
{
    ASSERT(DeviceNode->Flags & DNF_RESOURCE_REQUIREMENTS_CHANGED);

    PIO_RESOURCE_REQUIREMENTS_LIST resourceRequirements = NULL;

    /* Only the requirements change, the boot configuration stays */
    PiIrpQueryResourceRequirements(DeviceNode, &resourceRequirements);

    /* The new requirements replace the old ones */
    if (DeviceNode->ResourceRequirements)
        ExFreePool(DeviceNode->ResourceRequirements);

    DeviceNode->ResourceRequirements = resourceRequirements;
    DeviceNode->Flags |= DNF_RESOURCE_REQUIREMENTS_NEED_FILTERED;

    DeviceNode->Flags &= ~DNF_RESOURCE_REQUIREMENTS_CHANGED;
}

/**
 * @brief
 * Gives new resources to a started device whose requirements changed, and
 * starts it again with them.
 */
static
VOID
NTAPI
PiReallocateStartedDevice(
    _In_ PDEVICE_NODE DeviceNode)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Requirements = NULL;
    ULONG Problem;

    PiIrpQueryResourceRequirements(DeviceNode, &Requirements);

    if (DeviceNode->ResourceRequirements)
        ExFreePool(DeviceNode->ResourceRequirements);

    DeviceNode->ResourceRequirements = Requirements;
    IopDeviceNodeSetFlag(DeviceNode, DNF_RESOURCE_REQUIREMENTS_NEED_FILTERED);

    if (IopReallocateDeviceResources(DeviceNode, &Problem))
    {
        // the new resources reach the driver with another start request
        IopUncacheResourceHandlers(DeviceNode);
        PiSetDevNodeState(DeviceNode, DeviceNodeResourcesAssigned);

        if (NT_SUCCESS(PiIrpStartDevice(DeviceNode)))
            PiSetDevNodeState(DeviceNode, DeviceNodeStarted);
        else
            Problem = CM_PROB_NORMAL_CONFLICT;
    }

    if (Problem != 0)
    {
        PiSetDevNodeProblem(DeviceNode, Problem);
        PiSetDevNodeState(DeviceNode, DeviceNodeAwaitingQueuedRemoval);
    }
}

static BOOLEAN
PiIsUsbNode(_In_ PDEVICE_NODE Node)
{
    static const UNICODE_STRING Usb = RTL_CONSTANT_STRING(L"USB");
    static const UNICODE_STRING Hid = RTL_CONSTANT_STRING(L"HID\\");

    return RtlPrefixUnicodeString(&Usb, &Node->InstancePath, TRUE) ||
           RtlPrefixUnicodeString(&Hid, &Node->InstancePath, TRUE) ||
           RtlPrefixUnicodeString(&Usb, &Node->ServiceName, TRUE);
}

static
VOID
PiDevNodeStateMachine(
    _In_ PDEVICE_NODE RootNode)
{
    NTSTATUS status;
    BOOLEAN doProcessAgain;
    PDEVICE_NODE currentNode = RootNode;
    BOOLEAN traceUsb;
    PDEVICE_OBJECT referencedObject;

    do
    {
        doProcessAgain = FALSE;

        // The device can be removed during processing, but we still need its Parent and Sibling
        // links to continue the tree traversal. So keep the link till the and of a cycle
        referencedObject = currentNode->PhysicalDeviceObject;
        ObReferenceObject(referencedObject);

        // Devices with problems are skipped (unless they are not being removed)
        if (currentNode->Flags & DNF_HAS_PROBLEM &&
            currentNode->State != DeviceNodeAwaitingQueuedRemoval &&
            currentNode->State != DeviceNodeRemovePendingCloses)
        {
            goto skipEnum;
        }

        traceUsb = PiTraceUsbPnp && PiIsUsbNode(currentNode);
        switch (currentNode->State)
        {
            case DeviceNodeUnspecified: // this state is not used
                break;
            case DeviceNodeUninitialized:
                DPRINT("DeviceNodeUninitialized %wZ\n", &currentNode->InstancePath);
                status = PiInitializeDevNode(currentNode);
                doProcessAgain = NT_SUCCESS(status);
                break;
            case DeviceNodeInitialized:
                DPRINT("DeviceNodeInitialized %wZ\n", &currentNode->InstancePath);
                if (traceUsb)
                    DPRINT1("USBPNP add begin %wZ %wZ\n", &currentNode->ServiceName, &currentNode->InstancePath);
                status = PiCallDriverAddDevice(currentNode, PnPBootDriversInitialized);
                if (traceUsb)
                    DPRINT1("USBPNP add end %08lx %wZ\n", status, &currentNode->InstancePath);
                // a device whose driver failed AddDevice is removed right away, as one that failed to start
                doProcessAgain = NT_SUCCESS(status) ||
                                 currentNode->State == DeviceNodeAwaitingQueuedRemoval;
                break;
            case DeviceNodeDriversAdded:
                DPRINT("DeviceNodeDriversAdded %wZ\n", &currentNode->InstancePath);
                // all devices of the subtree waiting for resources are assigned together
                IopAssignResourcesToSubtree(RootNode);
                doProcessAgain = (currentNode->State != DeviceNodeDriversAdded ||
                                  (currentNode->Flags & DNF_HAS_PROBLEM));
                break;
            case DeviceNodeResourcesAssigned:
                DPRINT("DeviceNodeResourcesAssigned %wZ\n", &currentNode->InstancePath);
                // the started drivers may provide other arbiters and translators
                IopUncacheResourceHandlers(currentNode);

                // send IRP_MN_START_DEVICE
                if (traceUsb)
                    DPRINT1("USBPNP start begin %wZ %wZ\n", &currentNode->ServiceName, &currentNode->InstancePath);
                status = PiIrpStartDevice(currentNode);
                if (traceUsb)
                    DPRINT1("USBPNP start end %08lx %wZ\n", status, &currentNode->InstancePath);

                // skip DeviceNodeStartPending, it is probably used for an async IRP_MN_START_DEVICE
                PiSetDevNodeState(currentNode, DeviceNodeStartCompletion);
                doProcessAgain = TRUE;
                break;
            case DeviceNodeStartPending: // skipped on XP/2003
                break;
            case DeviceNodeStartCompletion:
                DPRINT("DeviceNodeStartCompletion %wZ\n", &currentNode->InstancePath);
                status = currentNode->CompletionStatus;
                doProcessAgain = TRUE;
                if (!NT_SUCCESS(status))
                {
                    UINT32 problem = (status == STATUS_PNP_REBOOT_REQUIRED)
                                     ? CM_PROB_NEED_RESTART
                                     : CM_PROB_FAILED_START;

                    PiSetDevNodeProblem(currentNode, problem);
                    PiSetDevNodeState(currentNode, DeviceNodeAwaitingQueuedRemoval);
                }
                else
                {
                    // TODO: IopDoDeferredSetInterfaceState is called here too

                    // the legacy bus of a started bus can take the boot configs held for it
                    IopReserveLegacyBusBootConfigs(currentNode);

                    // restarted by a rebalance: its children try again
                    if (currentNode->Flags & DNF_LOCKED_FOR_REBALANCE)
                        PiRebalanceDone(currentNode);

                    PiSetDevNodeState(currentNode, DeviceNodeStartPostWork);
                }
                break;
            case DeviceNodeStartPostWork:
                DPRINT("DeviceNodeStartPostWork %wZ\n", &currentNode->InstancePath);
                // TODO: inspect the status
                if (traceUsb)
                    DPRINT1("USBPNP final begin %wZ %wZ\n", &currentNode->ServiceName, &currentNode->InstancePath);
                status = PiStartDeviceFinal(currentNode);
                if (traceUsb)
                    DPRINT1("USBPNP final end %08lx %wZ\n", status, &currentNode->InstancePath);
                doProcessAgain = TRUE;
                break;
            case DeviceNodeStarted:
                if (currentNode->Flags & DNF_REENUMERATE)
                {
                    DPRINT("DeviceNodeStarted REENUMERATE %wZ\n", &currentNode->InstancePath);
                    currentNode->Flags &= ~DNF_REENUMERATE;
                    if (traceUsb)
                        DPRINT1("USBPNP enum begin %wZ %wZ\n", &currentNode->ServiceName, &currentNode->InstancePath);
                    status = PiIrpQueryDeviceRelations(currentNode, BusRelations);
                    if (traceUsb)
                        DPRINT1("USBPNP enum end %08lx %wZ\n", status, &currentNode->InstancePath);

                    // again, skip DeviceNodeEnumeratePending as with the starting sequence
                    PiSetDevNodeState(currentNode, DeviceNodeEnumerateCompletion);
                    doProcessAgain = TRUE;
                }
                else if (currentNode->Flags & DNF_RESOURCE_REQUIREMENTS_CHANGED)
                {
                    if (currentNode->Flags & DNF_NON_STOPPED_REBALANCE)
                    {
                        PiReallocateStartedDevice(currentNode);
                        currentNode->Flags &= ~(DNF_RESOURCE_REQUIREMENTS_CHANGED |
                                                DNF_NON_STOPPED_REBALANCE);
                    }
                    else
                    {
                        PiIrpQueryStopDevice(currentNode);
                        PiSetDevNodeState(currentNode, DeviceNodeQueryStopped);
                    }

                    doProcessAgain = TRUE;
                }
                break;
            case DeviceNodeQueryStopped:
                // we're here after sending IRP_MN_QUERY_STOP_DEVICE
                status = currentNode->CompletionStatus;
                if (NT_SUCCESS(status))
                {
                    PiIrpStopDevice(currentNode);
                    PiSetDevNodeState(currentNode, DeviceNodeStopped);
                }
                else
                {
                    /* Vetoed: it keeps its resources, and is not asked again */
                    PiIrpCancelStopDevice(currentNode);
                    currentNode->Flags &= ~(DNF_RESOURCE_REQUIREMENTS_CHANGED |
                                            DNF_NON_STOPPED_REBALANCE |
                                            DNF_LOCKED_FOR_REBALANCE);
                    PiSetDevNodeState(currentNode, DeviceNodeStarted);
                }
                doProcessAgain = TRUE;
                break;
            case DeviceNodeStopped:
                // TODO: do resource rebalance (not implemented)
                PiFakeResourceRebalance(currentNode);

                PiSetDevNodeState(currentNode, DeviceNodeDriversAdded);
                doProcessAgain = TRUE;
                break;
            case DeviceNodeRestartCompletion:
                break;
            case DeviceNodeEnumeratePending: // skipped on XP/2003
                break;
            case DeviceNodeEnumerateCompletion:
                DPRINT("DeviceNodeEnumerateCompletion %wZ\n", &currentNode->InstancePath);
                status = PiEnumerateDevice(currentNode);
                doProcessAgain = TRUE;
                break;
            case DeviceNodeAwaitingQueuedDeletion:
                break;
            case DeviceNodeAwaitingQueuedRemoval:
                DPRINT("DeviceNodeAwaitingQueuedRemoval %wZ\n", &currentNode->InstancePath);
                status = IopRemoveDevice(currentNode);
                break;
            case DeviceNodeQueryRemoved:
                break;
            case DeviceNodeRemovePendingCloses:
                // a surprise-removed device, see IopRemoveDevice
                if (!PiDeviceRemovalBlocked(currentNode))
                {
                    DPRINT("DeviceNodeRemovePendingCloses %wZ\n", &currentNode->InstancePath);
                    IopSendRemoveDevice(currentNode->PhysicalDeviceObject);
                    IopQueueTargetDeviceEvent(&GUID_DEVICE_SAFE_REMOVAL, &currentNode->InstancePath);
                }
                break;
            case DeviceNodeRemoved:
                break;
            case DeviceNodeDeletePendingCloses:
                break;
            case DeviceNodeDeleted:
                break;
            default:
                break;
        }

skipEnum:
        if (!doProcessAgain)
        {
            KIRQL OldIrql;
            KeAcquireSpinLock(&IopDeviceTreeLock, &OldIrql);
            /* If we have a child, simply go down the tree */
            if (currentNode->State != DeviceNodeRemoved && currentNode->Child != NULL)
            {
                ASSERT(currentNode->Child->Parent == currentNode);
                currentNode = currentNode->Child;
            }
            else
            {
                while (currentNode != RootNode)
                {
                    /* All children processed -- go sideways */
                    if (currentNode->Sibling != NULL)
                    {
                        ASSERT(currentNode->Sibling->Parent == currentNode->Parent);
                        currentNode = currentNode->Sibling;
                        break;
                    }
                    else
                    {
                        /* We're the last sibling -- go back up */
                        ASSERT(currentNode->Parent->LastChild == currentNode);
                        currentNode = currentNode->Parent;
                    }
                    /* We already visited the parent and all its children, so keep looking */
                }
            }
            KeReleaseSpinLock(&IopDeviceTreeLock, OldIrql);
        }
        ObDereferenceObject(referencedObject);

        // devices that waited for others to get resources are tried once more
        if (!doProcessAgain && currentNode == RootNode && IopTakeAssignmentRetry())
            doProcessAgain = TRUE;
    } while (doProcessAgain || currentNode != RootNode);
}

#ifdef DBG
static
PCSTR
ActionToStr(
    _In_ DEVICE_ACTION Action)
{
    switch (Action)
    {
        case PiActionEnumDeviceTree:
            return "PiActionEnumDeviceTree";
        case PiActionEnumRootDevices:
            return "PiActionEnumRootDevices";
        case PiActionResetDevice:
            return "PiActionResetDevice";
        case PiActionAddBootDevices:
            return "PiActionAddBootDevices";
        case PiActionStartDevice:
            return "PiActionStartDevice";
        case PiActionQueryState:
            return "PiActionQueryState";
        case PiActionQueryRemoveDevice:
            return "PiActionQueryRemoveDevice";
        case PiActionDisableDevice:
            return "PiActionDisableDevice";
        case PiActionRemovePendingCloses:
            return "PiActionRemovePendingCloses";
        case PiActionClearProblem:
            return "PiActionClearProblem";
        case PiActionAssignResources:
            return "PiActionAssignResources";
        case PiActionEjectDevice:
            return "PiActionEjectDevice";
        default:
            return "(request unknown)";
    }
}
#endif

static
VOID
NTAPI
PipDeviceActionWorker(
    _In_opt_ PVOID Context)
{
    PLIST_ENTRY ListEntry;
    PDEVICE_ACTION_REQUEST Request;
    KIRQL OldIrql;
    PDEVICE_NODE deviceNode;
    NTSTATUS status;

    KeAcquireSpinLock(&IopDeviceActionLock, &OldIrql);
    PipDeviceActionThread = KeGetCurrentThread();
    while (!IsListEmpty(&IopDeviceActionRequestList))
    {
        ListEntry = RemoveHeadList(&IopDeviceActionRequestList);
        KeReleaseSpinLock(&IopDeviceActionLock, OldIrql);
        Request = CONTAINING_RECORD(ListEntry, DEVICE_ACTION_REQUEST, RequestListEntry);

        /*
         * Windows sends PnP IRPs with the PnP engine lock held, so with
         * normal kernel APCs disabled. Drivers rely on it: Wintun, for one,
         * acquires an ERESOURCE in its IRP_MJ_PNP dispatch routine without
         * entering a critical region of its own.
         */
        KeEnterCriticalRegion();

        ASSERT(Request->DeviceObject);

        deviceNode = IopGetDeviceNode(Request->DeviceObject);
        ASSERT(deviceNode);

        status = STATUS_SUCCESS;

        DPRINT("Processing PnP request %p: DeviceObject - %p, Action - %s\n",
               Request, Request->DeviceObject, ActionToStr(Request->Action));

        switch (Request->Action)
        {
            case PiActionAddBootDevices:
            {
                if (deviceNode->State == DeviceNodeInitialized &&
                    !(deviceNode->Flags & DNF_HAS_PROBLEM))
                {
                    status = PiCallDriverAddDevice(deviceNode, PnPBootDriversInitialized);
                }
                break;
            }
            case PiActionEnumRootDevices:
            case PiActionEnumDeviceTree:
                deviceNode->Flags |= DNF_REENUMERATE;
                PiDevNodeStateMachine(deviceNode);
                break;

            case PiActionResetDevice:
                // The operation is a no-op for everything except removed nodes: the
                // next enumeration starts them again. They keep their instance path
                if (deviceNode->State == DeviceNodeRemoved)
                {
                    if (deviceNode->Flags & DNF_DEVICE_GONE)
                        status = STATUS_NO_SUCH_DEVICE;
                    else if (deviceNode->Flags & DNF_HAS_PROBLEM)
                        status = STATUS_INVALID_DEVICE_STATE;
                    else
                        PiRestartDevNode(deviceNode);
                }
                break;

            case PiActionStartDevice:
                // This action is triggered from usermode, when a driver is installed
                // for a non-critical PDO
                if (deviceNode->State == DeviceNodeInitialized &&
                    !(deviceNode->Flags & DNF_HAS_PROBLEM))
                {
                    PiDevNodeStateMachine(deviceNode);
                }
                else if (deviceNode->State == DeviceNodeRemoved &&
                         !(deviceNode->Flags & (DNF_HAS_PROBLEM | DNF_DEVICE_GONE)))
                {
                    /* Removed by user mode while its bus still reports it: start it anew */
                    PiRestartDevNode(deviceNode);
                    PiDevNodeStateMachine(deviceNode);
                }
                else if (deviceNode->State == DeviceNodeStarted &&
                         !(deviceNode->Flags & DNF_HAS_PROBLEM))
                {
                    /*
                     * The device may already have been started by kernel-mode
                     * enumeration before user-mode setup installs or finalizes
                     * the matching driver package. Treat that as success: the
                     * requested post-install state has already been reached.
                     */
                    status = STATUS_SUCCESS;
                }
                else
                {
                    DPRINT1("NOTE: attempt to start an already started/uninitialized device %wZ\n",
                            &deviceNode->InstancePath);
                    status = STATUS_UNSUCCESSFUL;
                }
                break;

            case PiActionAssignResources:
                // resources were freed, so the devices that failed to get some try again
                IopClearResourceConflictProblems();
                PiDevNodeStateMachine(deviceNode);
                break;

            case PiActionQueryState:
                // This action is only valid for started devices. If the device is not yet
                // started, the PnP manager issues IRP_MN_QUERY_PNP_DEVICE_STATE by itself.
                if (deviceNode->State == DeviceNodeStarted)
                {
                    // Issue a IRP_MN_QUERY_PNP_DEVICE_STATE request: it will update node's flags
                    // and then do enumeration if something has changed
                    status = PiUpdateDeviceState(deviceNode);
                    if (NT_SUCCESS(status))
                    {
                        PiDevNodeStateMachine(deviceNode);
                    }
                }
                // TODO: Windows may return STATUS_DELETE_PENDING here
                status = STATUS_SUCCESS;
                break;

            case PiActionQueryRemoveDevice:
                status = PiQueryRemoveDevice(deviceNode, FALSE);
                break;

            case PiActionDisableDevice:
                status = PiQueryRemoveDevice(deviceNode, TRUE);
                break;

            case PiActionRemovePendingCloses:
                // The last handle to a surprise-removed device has been closed
                if (deviceNode->State == DeviceNodeRemovePendingCloses)
                {
                    PiDevNodeStateMachine(deviceNode);
                }
                status = STATUS_SUCCESS;
                break;

            case PiActionClearProblem:
                status = PiClearDevNodeProblemOnRequest(deviceNode);
                break;

            case PiActionEjectDevice:
                status = PiEjectDevice(deviceNode);
                break;

            default:
                DPRINT1("Unimplemented device action %u\n", Request->Action);
                status = STATUS_NOT_IMPLEMENTED;
                break;
        }

        if (Request->CompletionStatus)
        {
            *Request->CompletionStatus = status;
        }

        if (Request->CompletionEvent)
        {
            KeSetEvent(Request->CompletionEvent, IO_NO_INCREMENT, FALSE);
        }

        DPRINT("Finished processing PnP request %p\n", Request);
        ObDereferenceObject(Request->DeviceObject);
        ExFreePoolWithTag(Request, TAG_IO);
        KeLeaveCriticalRegion();
        KeAcquireSpinLock(&IopDeviceActionLock, &OldIrql);
    }
    PipDeviceActionThread = NULL;
    IopDeviceActionInProgress = FALSE;
    KeSetEvent(&PiEnumerationFinished, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&IopDeviceActionLock, OldIrql);
}

/**
 * @brief      Queue a device operation to a worker thread.
 *
 * @param[in]  DeviceObject      The device object
 * @param[in]  Action            The action
 * @param[in]  CompletionEvent   The completion event object (optional)
 * @param[out] CompletionStatus  Status returned be the action will be written here
 *
 * Once the system shuts down, the action is not performed: it completes at
 * once with STATUS_SYSTEM_SHUTDOWN.
 */

VOID
PiQueueDeviceAction(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ DEVICE_ACTION Action,
    _In_opt_ PKEVENT CompletionEvent,
    _Out_opt_ NTSTATUS *CompletionStatus)
{
    PDEVICE_ACTION_REQUEST Request;
    KIRQL OldIrql;

    Request = ExAllocatePoolWithTag(NonPagedPoolMustSucceed, sizeof(*Request), TAG_IO);

    DPRINT("PiQueueDeviceAction: DeviceObject - %p, Request - %p, Action - %s\n",
        DeviceObject, Request, ActionToStr(Action));

    ObReferenceObject(DeviceObject);

    Request->DeviceObject = DeviceObject;
    Request->Action = Action;
    Request->CompletionEvent = CompletionEvent;
    Request->CompletionStatus = CompletionStatus;

    KeAcquireSpinLock(&IopDeviceActionLock, &OldIrql);
    if (PipDeviceActionsShutDown)
    {
        KeReleaseSpinLock(&IopDeviceActionLock, OldIrql);

        DPRINT("Shutting down, ignoring PnP request %s for %p\n", ActionToStr(Action), DeviceObject);
        if (CompletionStatus)
            *CompletionStatus = STATUS_SYSTEM_SHUTDOWN;
        if (CompletionEvent)
            KeSetEvent(CompletionEvent, IO_NO_INCREMENT, FALSE);
        ObDereferenceObject(DeviceObject);
        ExFreePoolWithTag(Request, TAG_IO);
        return;
    }
    InsertTailList(&IopDeviceActionRequestList, &Request->RequestListEntry);

    if (Action == PiActionEnumRootDevices || Action == PiActionAddBootDevices)
    {
        ASSERT(!IopDeviceActionInProgress);

        IopDeviceActionInProgress = TRUE;
        KeClearEvent(&PiEnumerationFinished);
        KeReleaseSpinLock(&IopDeviceActionLock, OldIrql);

        PipDeviceActionWorker(NULL);
        return;
    }

    if (IopDeviceActionInProgress || !PnPBootDriversLoaded)
    {
        KeReleaseSpinLock(&IopDeviceActionLock, OldIrql);
        return;
    }
    IopDeviceActionInProgress = TRUE;
    KeClearEvent(&PiEnumerationFinished);
    KeReleaseSpinLock(&IopDeviceActionLock, OldIrql);

    ExInitializeWorkItem(&IopDeviceActionWorkItem, PipDeviceActionWorker, NULL);
    ExQueueWorkItem(&IopDeviceActionWorkItem, DelayedWorkQueue);
}

/**
 * @brief      Perfom a device operation synchronously via PiQueueDeviceAction
 *
 * @param[in]  DeviceObject  The device object
 * @param[in]  Action        The action
 *
 * @return     Status of the operation
 */

NTSTATUS
PiPerformSyncDeviceAction(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ DEVICE_ACTION Action)
{
    KEVENT opFinished;
    NTSTATUS status;

    KeInitializeEvent(&opFinished, SynchronizationEvent, FALSE);
    PiQueueDeviceAction(DeviceObject, Action, &opFinished, &status);
    KeWaitForSingleObject(&opFinished, Executive, KernelMode, FALSE, NULL);

    return status;
}

/**
 * @brief      Finishes the device actions before the system shuts down
 *
 * The actions queued so far are performed, new ones are refused. No device is
 * enumerated, started or removed any more when the drivers are told about the
 * shutdown and get their power IRPs.
 *
 * An action that does not finish (a driver that never completes its start)
 * is fatal, as on Windows: the device stacks are in no state to get power IRPs.
 */

VOID
PiShutdownDeviceActions(VOID)
{
    LARGE_INTEGER Timeout;
    PKTHREAD Thread;
    KIRQL OldIrql;

    KeAcquireSpinLock(&IopDeviceActionLock, &OldIrql);
    PipDeviceActionsShutDown = TRUE;
    Thread = PipDeviceActionThread;
    KeReleaseSpinLock(&IopDeviceActionLock, OldIrql);

    /* A driver that shuts the system down from its PnP dispatch routine must not wait for itself */
    if (Thread == KeGetCurrentThread())
        return;

    Timeout.QuadPart = Int32x32To64(PIP_SHUTDOWN_TIMEOUT_SECONDS, -10000000);
    if (KeWaitForSingleObject(&PiEnumerationFinished, Executive, KernelMode, FALSE, &Timeout) == STATUS_TIMEOUT)
    {
        /* Timed out waiting to synchronize with the PnP manager */
        KeBugCheckEx(DRIVER_POWER_STATE_FAILURE,
                     4,
                     PIP_SHUTDOWN_TIMEOUT_SECONDS,
                     (ULONG_PTR)PipDeviceActionThread,
                     0);
    }
}
