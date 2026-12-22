#include "precomp.h"
#include "msi.h"

#define NDEBUG
#include <debug.h>

/*
 * A GPE vector connection handed out by AcpiInterfaceConnectVector.  The
 * pointer to this record is the "ObjectContext" the client passes back to
 * the enable/disable/clear/disconnect entrypoints, mirroring the NT
 * ACPI_INTERFACE_STANDARD contract.
 */
typedef struct _ACPI_GPE_CONNECTION
{
    ULONG GpeNumber;
    PGPE_SERVICE_ROUTINE ServiceRoutine;
    PVOID ServiceContext;
} ACPI_GPE_CONNECTION, *PACPI_GPE_CONNECTION;

#define ACPI_GPE_CONNECTION_TAG 'GpcA'

VOID
NTAPI
AcpiInterfaceReference(PVOID Context)
{
  /* acpi.sys is never unloaded; interface lifetime tracking is a no-op */
  UNREFERENCED_PARAMETER(Context);
}

VOID
NTAPI
AcpiInterfaceDereference(PVOID Context)
{
  UNREFERENCED_PARAMETER(Context);
}

/*
 * ACPICA-side trampoline for a connected GPE vector; runs from the
 * deferred SCI dispatcher at DISPATCH_LEVEL like the NT GPE service
 * routines do.
 */
static
UINT32
AcpiInterfaceGpeTrampoline(ACPI_HANDLE GpeDevice,
                           UINT32 GpeNumber,
                           void *Context)
{
    PACPI_GPE_CONNECTION Connection = Context;

    UNREFERENCED_PARAMETER(GpeDevice);
    UNREFERENCED_PARAMETER(GpeNumber);

    /* NT GPE service routines take (ObjectContext, ServiceContext) */
    Connection->ServiceRoutine(Connection, Connection->ServiceContext);

    return ACPI_INTERRUPT_HANDLED | ACPI_REENABLE_GPE;
}

NTSTATUS
NTAPI
AcpiInterfaceConnectVector(PDEVICE_OBJECT Context,
                           ULONG GpeNumber,
                           KINTERRUPT_MODE Mode,
                           BOOLEAN Shareable,
                           PGPE_SERVICE_ROUTINE ServiceRoutine,
                           PVOID ServiceContext,
                           PVOID ObjectContext)
{
    PVOID *OutConnection = (PVOID *)ObjectContext;
    PACPI_GPE_CONNECTION Connection;
    ACPI_STATUS AcpiStatus;

    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Shareable);

    if (ServiceRoutine == NULL || OutConnection == NULL)
        return STATUS_INVALID_PARAMETER;

    Connection = ExAllocatePoolWithTag(NonPagedPool,
                                       sizeof(ACPI_GPE_CONNECTION),
                                       ACPI_GPE_CONNECTION_TAG);
    if (Connection == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Connection->GpeNumber = GpeNumber;
    Connection->ServiceRoutine = ServiceRoutine;
    Connection->ServiceContext = ServiceContext;

    AcpiStatus = AcpiInstallGpeHandler(NULL,
                                       GpeNumber,
                                       (Mode == Latched) ? ACPI_GPE_EDGE_TRIGGERED
                                                         : ACPI_GPE_LEVEL_TRIGGERED,
                                       AcpiInterfaceGpeTrampoline,
                                       Connection);
    if (ACPI_FAILURE(AcpiStatus))
    {
        DPRINT1("AcpiInstallGpeHandler(0x%lx) failed: 0x%x\n", GpeNumber, AcpiStatus);
        ExFreePoolWithTag(Connection, ACPI_GPE_CONNECTION_TAG);
        return (AcpiStatus == AE_ALREADY_EXISTS) ? STATUS_SHARING_VIOLATION
                                                 : STATUS_UNSUCCESSFUL;
    }

    AcpiStatus = AcpiEnableGpe(NULL, GpeNumber);
    if (ACPI_FAILURE(AcpiStatus))
    {
        DPRINT1("AcpiEnableGpe(0x%lx) failed: 0x%x\n", GpeNumber, AcpiStatus);
        AcpiRemoveGpeHandler(NULL, GpeNumber, AcpiInterfaceGpeTrampoline);
        ExFreePoolWithTag(Connection, ACPI_GPE_CONNECTION_TAG);
        return STATUS_UNSUCCESSFUL;
    }

    *OutConnection = Connection;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
AcpiInterfaceDisconnectVector(PVOID ObjectContext)
{
    PACPI_GPE_CONNECTION Connection = ObjectContext;
    ACPI_STATUS AcpiStatus;

    if (Connection == NULL)
        return STATUS_INVALID_PARAMETER;

    AcpiDisableGpe(NULL, Connection->GpeNumber);

    AcpiStatus = AcpiRemoveGpeHandler(NULL,
                                      Connection->GpeNumber,
                                      AcpiInterfaceGpeTrampoline);
    if (ACPI_FAILURE(AcpiStatus))
    {
        DPRINT1("AcpiRemoveGpeHandler(0x%lx) failed: 0x%x\n",
                Connection->GpeNumber, AcpiStatus);
        return STATUS_UNSUCCESSFUL;
    }

    ExFreePoolWithTag(Connection, ACPI_GPE_CONNECTION_TAG);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
AcpiInterfaceEnableEvent(PDEVICE_OBJECT Context,
                         PVOID ObjectContext)
{
    PACPI_GPE_CONNECTION Connection = ObjectContext;
    ACPI_STATUS AcpiStatus;

    UNREFERENCED_PARAMETER(Context);

    if (Connection == NULL)
        return STATUS_INVALID_PARAMETER;

    AcpiStatus = AcpiEnableGpe(NULL, Connection->GpeNumber);
    return ACPI_SUCCESS(AcpiStatus) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

NTSTATUS
NTAPI
AcpiInterfaceDisableEvent(PDEVICE_OBJECT Context,
                          PVOID ObjectContext)
{
    PACPI_GPE_CONNECTION Connection = ObjectContext;
    ACPI_STATUS AcpiStatus;

    UNREFERENCED_PARAMETER(Context);

    if (Connection == NULL)
        return STATUS_INVALID_PARAMETER;

    AcpiStatus = AcpiDisableGpe(NULL, Connection->GpeNumber);
    return ACPI_SUCCESS(AcpiStatus) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

NTSTATUS
NTAPI
AcpiInterfaceClearStatus(PDEVICE_OBJECT Context,
                         PVOID ObjectContext)
{
    PACPI_GPE_CONNECTION Connection = ObjectContext;
    ACPI_STATUS AcpiStatus;

    UNREFERENCED_PARAMETER(Context);

    if (Connection == NULL)
        return STATUS_INVALID_PARAMETER;

    AcpiStatus = AcpiClearGpe(NULL, Connection->GpeNumber);
    return ACPI_SUCCESS(AcpiStatus) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

/*
 * ACPICA-side trampoline for device notifications (Notify(dev, 0x80+));
 * ACPICA defers these to PASSIVE_LEVEL via AcpiOsExecute.
 */
static
void
AcpiInterfaceNotifyTrampoline(ACPI_HANDLE Device,
                              UINT32 Value,
                              void *Context)
{
    PPDO_DEVICE_DATA DeviceData = Context;
    PDEVICE_NOTIFY_CALLBACK Handler;

    UNREFERENCED_PARAMETER(Device);

    Handler = DeviceData->NotifyHandler;
    if (Handler != NULL)
        Handler(DeviceData->NotifyContext, Value);
}

NTSTATUS
NTAPI
AcpiInterfaceNotificationsRegister(PDEVICE_OBJECT Context,
                                   PDEVICE_NOTIFY_CALLBACK NotificationHandler,
                                   PVOID NotificationContext)
{
    PPDO_DEVICE_DATA DeviceData = (PPDO_DEVICE_DATA)Context;
    ACPI_STATUS AcpiStatus;

    if (DeviceData == NULL || NotificationHandler == NULL)
        return STATUS_INVALID_PARAMETER;

    /* Fixed-feature devices have no namespace node to get notified on */
    if (DeviceData->AcpiHandle == NULL)
        return STATUS_NO_SUCH_DEVICE;

    if (DeviceData->NotifyHandler != NULL)
    {
        DPRINT1("Device notification handler already registered\n");
        return STATUS_UNSUCCESSFUL;
    }

    DeviceData->NotifyHandler = NotificationHandler;
    DeviceData->NotifyContext = NotificationContext;

    AcpiStatus = AcpiInstallNotifyHandler(DeviceData->AcpiHandle,
                                          ACPI_DEVICE_NOTIFY,
                                          AcpiInterfaceNotifyTrampoline,
                                          DeviceData);
    if (ACPI_FAILURE(AcpiStatus))
    {
        DPRINT1("AcpiInstallNotifyHandler failed: 0x%x\n", AcpiStatus);
        DeviceData->NotifyHandler = NULL;
        DeviceData->NotifyContext = NULL;
        return STATUS_UNSUCCESSFUL;
    }

    DPRINT("Registered device notification handler on [%p]\n",
           DeviceData->AcpiHandle);
    return STATUS_SUCCESS;
}

VOID
NTAPI
AcpiInterfaceNotificationsUnregister(PDEVICE_OBJECT Context,
                                     PDEVICE_NOTIFY_CALLBACK NotificationHandler)
{
    PPDO_DEVICE_DATA DeviceData = (PPDO_DEVICE_DATA)Context;

    UNREFERENCED_PARAMETER(NotificationHandler);

    if (DeviceData == NULL || DeviceData->AcpiHandle == NULL ||
        DeviceData->NotifyHandler == NULL)
    {
        return;
    }

    AcpiRemoveNotifyHandler(DeviceData->AcpiHandle,
                            ACPI_DEVICE_NOTIFY,
                            AcpiInterfaceNotifyTrampoline);
    DeviceData->NotifyHandler = NULL;
    DeviceData->NotifyContext = NULL;
}

/*
 * Lazy load and cache the _PRT (PCI Routing Table) for this bus.
 * AcpiGetIrqRoutingTable returns a buffer of variable
 * length packed ACPI_PCI_ROUTING_TABLE entries terminated by a Length=0
 * sentinel; we keep that buffer verbatim and walk it on every call.
 */
static
NTSTATUS
AcpiPciRoutingEnsureCached(_Inout_ PACPI_PCI_ROUTING_CACHE Routing)
{
    ACPI_BUFFER Buffer;
    ACPI_STATUS AcpiStatus;
    PVOID Table;

    if (Routing->Table != NULL)
        return STATUS_SUCCESS;

    if (Routing->AcpiHandle == NULL)
        return STATUS_NOT_FOUND;

    /* Probe size first. */
    Buffer.Length = 0;
    Buffer.Pointer = NULL;
    AcpiStatus = AcpiGetIrqRoutingTable(Routing->AcpiHandle, &Buffer);
    if (AcpiStatus != AE_BUFFER_OVERFLOW || Buffer.Length == 0)
    {
        DPRINT1("AcpiGetIrqRoutingTable size probe failed (0x%x, len %lu)\n",
                AcpiStatus, (ULONG)Buffer.Length);
        return STATUS_NOT_FOUND;
    }

    Table = ExAllocatePoolWithTag(PagedPool, Buffer.Length, 'PpcA');
    if (Table == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Buffer.Pointer = Table;
    AcpiStatus = AcpiGetIrqRoutingTable(Routing->AcpiHandle, &Buffer);
    if (!ACPI_SUCCESS(AcpiStatus))
    {
        DPRINT1("AcpiGetIrqRoutingTable fetch failed (0x%x)\n", AcpiStatus);
        ExFreePoolWithTag(Table, 'PpcA');
        return STATUS_UNSUCCESSFUL;
    }

    Routing->Table = Table;
    Routing->Size = (ULONG)Buffer.Length;
    return STATUS_SUCCESS;
}

/*
 * Resolve a Source Link Device (LNKx) handle to a system IRQ by walking
 * its current resource settings.  The first IRQ resource produced by
 * _CRS is the IRQ that the link is currently programmed to.
 */
static
NTSTATUS
AcpiPciRoutingResolveLinkIrq(
    _In_ ACPI_HANDLE LinkHandle,
    _Out_ PULONG SystemIrq,
    _Out_ PBOOLEAN IsLevelTriggered,
    _Out_ PBOOLEAN IsActiveLow)
{
    ACPI_BUFFER Buffer;
    ACPI_STATUS AcpiStatus;
    ACPI_RESOURCE *Resource;
    NTSTATUS Status = STATUS_NOT_FOUND;

    Buffer.Length = ACPI_ALLOCATE_BUFFER;
    Buffer.Pointer = NULL;

    AcpiStatus = AcpiGetCurrentResources(LinkHandle, &Buffer);
    if (!ACPI_SUCCESS(AcpiStatus) || Buffer.Pointer == NULL)
    {
        DPRINT1("AcpiGetCurrentResources(LNK) failed: 0x%x\n", AcpiStatus);
        if (Buffer.Pointer)
            AcpiOsFree(Buffer.Pointer);
        return STATUS_UNSUCCESSFUL;
    }

    for (Resource = Buffer.Pointer;
         Resource->Type != ACPI_RESOURCE_TYPE_END_TAG;
         Resource = ACPI_NEXT_RESOURCE(Resource))
    {
        if (Resource->Type == ACPI_RESOURCE_TYPE_IRQ &&
            Resource->Data.Irq.InterruptCount > 0)
        {
            *SystemIrq = Resource->Data.Irq.Interrupts[0];
            *IsLevelTriggered = (Resource->Data.Irq.Triggering == ACPI_LEVEL_SENSITIVE);
            *IsActiveLow = (Resource->Data.Irq.Polarity == ACPI_ACTIVE_LOW);
            Status = STATUS_SUCCESS;
            break;
        }

        if (Resource->Type == ACPI_RESOURCE_TYPE_EXTENDED_IRQ &&
            Resource->Data.ExtendedIrq.InterruptCount > 0 &&
            Resource->Data.ExtendedIrq.ProducerConsumer == ACPI_CONSUMER)
        {
            *SystemIrq = Resource->Data.ExtendedIrq.Interrupts[0];
            *IsLevelTriggered = (Resource->Data.ExtendedIrq.Triggering == ACPI_LEVEL_SENSITIVE);
            *IsActiveLow = (Resource->Data.ExtendedIrq.Polarity == ACPI_ACTIVE_LOW);
            Status = STATUS_SUCCESS;
            break;
        }
    }

    AcpiOsFree(Buffer.Pointer);

#ifdef _M_AMD64
    /* Like the interrupts of the ACPI devices, a link interrupt below 16 is
     * an ISA IRQ, from an IRQ() or an Interrupt() descriptor alike, as the
     * ACPI driver of Windows takes it. The MADT interrupt source override of
     * the IRQ names its global system interrupt, and its polarity and trigger
     * mode there, where they differ from the link's. The link describes how
     * the 8259 sees the line, the override how the I/O APIC does. */
    if (NT_SUCCESS(Status) && (*SystemIrq < 16))
    {
        BOOLEAN PolarityValid, ActiveLow, TriggerValid, LevelTriggered;

        if (!HalpGetIsaInterruptOverride(*SystemIrq,
                                         SystemIrq,
                                         &PolarityValid,
                                         &ActiveLow,
                                         &TriggerValid,
                                         &LevelTriggered))
        {
            return STATUS_CONFLICTING_ADDRESSES;
        }

        if (PolarityValid)
            *IsActiveLow = ActiveLow;
        if (TriggerValid)
            *IsLevelTriggered = LevelTriggered;
    }
#endif

    return Status;
}

static
NTSTATUS
NTAPI
AcpiInterfaceRoutePciInterrupt(
    _In_ PVOID Context,
    _In_ ULONG Bus,
    _In_ ULONG SlotDevice,
    _In_ ULONG SlotFunction,
    _In_ UCHAR Pin,
    _Out_ PULONG SystemIrq,
    _Out_ PBOOLEAN IsLevelTriggered,
    _Out_ PBOOLEAN IsActiveLow)
{
    PACPI_PCI_ROUTING_CACHE Routing = Context;
    NTSTATUS Status;
    ACPI_PCI_ROUTING_TABLE *Entry;
    PUCHAR Cursor;
    PUCHAR End;
    ULONG TargetAddress;

    UNREFERENCED_PARAMETER(Bus);

    if (Pin == 0 || Pin > 4)
        return STATUS_INVALID_PARAMETER;

    /* The _PRT pin index is 0-based (0=INTA), but the PCI config-space
     * value stored in InterruptPin is 1-based (1=INTA).  Normalize. */
    Pin -= 1;

    *SystemIrq = 0;
    *IsLevelTriggered = TRUE;
    *IsActiveLow = TRUE;

    Status = AcpiPciRoutingEnsureCached(Routing);
    if (!NT_SUCCESS(Status))
        return Status;

    /* _PRT Address encodes (Device << 16) | Function, with Function == 0xFFFF
     * meaning "any function on this device". */
    TargetAddress = (SlotDevice << 16) | (SlotFunction & 0xFFFF);

    Cursor = (PUCHAR)Routing->Table;
    End = Cursor + Routing->Size;

    while (Cursor < End)
    {
        Entry = (ACPI_PCI_ROUTING_TABLE *)Cursor;
        if (Entry->Length == 0)
            break;

        if ((ULONG)(Entry->Address >> 16) == SlotDevice &&
            ((Entry->Address & 0xFFFF) == 0xFFFF ||
             (Entry->Address & 0xFFFF) == SlotFunction) &&
            Entry->Pin == Pin)
        {
            if (Entry->Source[0] == 0)
            {
                /* Direct GSI: SourceIndex is the system IRQ. PCI INTx is
                 * level-triggered active-low by spec. */
                *SystemIrq = Entry->SourceIndex;
                *IsLevelTriggered = TRUE;
                *IsActiveLow = TRUE;
                return STATUS_SUCCESS;
            }
            else
            {
                ACPI_HANDLE LinkHandle = NULL;
                ACPI_STATUS AcpiStatus;

                AcpiStatus = AcpiGetHandle(Routing->AcpiHandle,
                                           Entry->Source,
                                           &LinkHandle);
                if (!ACPI_SUCCESS(AcpiStatus) || LinkHandle == NULL)
                {
                    DPRINT1("AcpiGetHandle(%hs) failed: 0x%x\n",
                            Entry->Source, AcpiStatus);
                    return STATUS_NOT_FOUND;
                }

                return AcpiPciRoutingResolveLinkIrq(LinkHandle,
                                                    SystemIrq,
                                                    IsLevelTriggered,
                                                    IsActiveLow);
            }
        }

        Cursor += Entry->Length;
    }

    UNREFERENCED_PARAMETER(TargetAddress);
    return STATUS_NOT_FOUND;
}

NTSTATUS
AcpiQueryPciRoutingInterface(
    _Inout_ PACPI_PCI_ROUTING_CACHE Routing,
    _In_ ACPI_HANDLE Handle,
    _In_ PIO_STACK_LOCATION IrpSp)
{
    PREACTOS_PCI_ROUTING_INTERFACE Interface;

    if (IrpSp->Parameters.QueryInterface.Version != REACTOS_PCI_ROUTING_INTERFACE_VERSION)
        return STATUS_NOT_SUPPORTED;
    if (IrpSp->Parameters.QueryInterface.Size < sizeof(*Interface))
        return STATUS_BUFFER_TOO_SMALL;

    Routing->AcpiHandle = Handle;
    Interface = (PREACTOS_PCI_ROUTING_INTERFACE)IrpSp->Parameters.QueryInterface.Interface;
    Interface->Size = sizeof(*Interface);
    Interface->Version = REACTOS_PCI_ROUTING_INTERFACE_VERSION;
    Interface->Context = Routing;
    Interface->InterfaceReference = AcpiInterfaceReference;
    Interface->InterfaceDereference = AcpiInterfaceDereference;
    Interface->RouteInterrupt = AcpiInterfaceRoutePciInterrupt;
    return STATUS_SUCCESS;
}

/*
 * The interrupt translator of the devices below the ACPI bus. The PnP manager
 * translates the interrupts of a device through the translators of the buses
 * above it, and none of the HAL or the root maps an interrupt to an IDT entry,
 * so the ACPI bus does that for its children and for everything below them,
 * like the ACPI driver of Windows.
 *
 * The raw interrupt is taken the way the bus of the device reports it: on
 * PNPBus for our own children (a level below 16 is an ISA IRQ the MADT
 * interrupt source overrides route), on the legacy bus type of the device
 * otherwise (PCI reports a global system interrupt).
 */
static
NTSTATUS
NTAPI
AcpiTranslateInterrupt(
    _Inout_opt_ PVOID Context,
    _In_ PCM_PARTIAL_RESOURCE_DESCRIPTOR Source,
    _In_ RESOURCE_TRANSLATION_DIRECTION Direction,
    _In_opt_ ULONG AlternativesCount,
    _In_reads_opt_(AlternativesCount) IO_RESOURCE_DESCRIPTOR Alternatives[],
    _In_ PDEVICE_OBJECT PhysicalDeviceObject,
    _Out_ PCM_PARTIAL_RESOURCE_DESCRIPTOR Target)
{
    PDRIVER_OBJECT AcpiDriverObject = Context;
    INTERFACE_TYPE InterfaceType = PNPBus;
    KAFFINITY Affinity;
    ULONG Length;
    ULONG Vector;
    KIRQL Irql;

    PAGED_CODE();

    *Target = *Source;

    if (Source->Type == CmResourceTypeInterrupt && (Source->Flags & CM_RESOURCE_INTERRUPT_MESSAGE))
    {
        NTSTATUS Status;

        if (Direction != TranslateChildToParent)
            return AcpiAssignMessages(AlternativesCount, Alternatives, Target);

        Status = AcpiTranslateMessages(PhysicalDeviceObject, Target);
        return NT_SUCCESS(Status) ? STATUS_TRANSLATION_COMPLETE : Status;
    }

    if (Direction != TranslateChildToParent || Source->Type != CmResourceTypeInterrupt)
        return STATUS_SUCCESS;

    if (PhysicalDeviceObject != NULL && PhysicalDeviceObject->DriverObject != AcpiDriverObject)
    {
        if (!NT_SUCCESS(IoGetDeviceProperty(PhysicalDeviceObject,
                                            DevicePropertyLegacyBusType,
                                            sizeof(InterfaceType),
                                            &InterfaceType,
                                            &Length)))
        {
            InterfaceType = PCIBus;
        }
    }

    Vector = HalGetInterruptVector(InterfaceType,
                                   0,
                                   Source->u.Interrupt.Level,
                                   Source->u.Interrupt.Vector,
                                   &Irql,
                                   &Affinity);
    if (Vector == 0)
    {
        DPRINT1("No vector for interrupt %lu of bus type %d\n",
                (ULONG)Source->u.Interrupt.Vector, InterfaceType);
        return STATUS_UNSUCCESSFUL;
    }

    Target->u.Interrupt.Level = Irql;
    Target->u.Interrupt.Vector = Vector;
    Target->u.Interrupt.Affinity = Affinity;

    return STATUS_TRANSLATION_COMPLETE;
}

/* The arbiters work with the interrupts as the buses report them */
static
NTSTATUS
NTAPI
AcpiTranslateInterruptRequirements(
    _Inout_opt_ PVOID Context,
    _In_ PIO_RESOURCE_DESCRIPTOR Source,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject,
    _Out_ PULONG TargetCount,
    _Out_writes_(*TargetCount) PIO_RESOURCE_DESCRIPTOR *Target)
{
    PIO_RESOURCE_DESCRIPTOR Copy;

    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(PhysicalDeviceObject);

    PAGED_CODE();

    Copy = ExAllocatePoolWithTag(PagedPool, sizeof(*Copy), 'TpcA');
    if (Copy == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    *Copy = *Source;
    if (Source->Type == CmResourceTypeInterrupt && (Source->Flags & CM_RESOURCE_INTERRUPT_MESSAGE))
        AcpiTranslateMessageRequirement(Copy);

    *TargetCount = 1;
    *Target = Copy;

    return STATUS_TRANSLATION_COMPLETE;
}

static
NTSTATUS
Bus_PDO_QueryTranslatorInterface(
    _In_ PPDO_DEVICE_DATA DeviceData,
    _In_ PIO_STACK_LOCATION IrpSp)
{
    PTRANSLATOR_INTERFACE Translator;

    if ((CM_RESOURCE_TYPE)(ULONG_PTR)IrpSp->Parameters.QueryInterface.InterfaceSpecificData !=
        CmResourceTypeInterrupt)
    {
        return STATUS_NOT_SUPPORTED;
    }

    if (IrpSp->Parameters.QueryInterface.Size < sizeof(TRANSLATOR_INTERFACE))
        return STATUS_BUFFER_TOO_SMALL;

    Translator = (PTRANSLATOR_INTERFACE)IrpSp->Parameters.QueryInterface.Interface;
    Translator->Size = sizeof(TRANSLATOR_INTERFACE);
    Translator->Version = 1;
    Translator->Context = DeviceData->Common.Self->DriverObject;
    Translator->InterfaceReference = AcpiInterfaceReference;
    Translator->InterfaceDereference = AcpiInterfaceDereference;
    Translator->TranslateResources = AcpiTranslateInterrupt;
    Translator->TranslateResourceRequirements = AcpiTranslateInterruptRequirements;

    return STATUS_SUCCESS;
}

NTSTATUS
Bus_PDO_QueryInterface(PPDO_DEVICE_DATA DeviceData,
                       PIRP Irp)
{
  PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
  PACPI_INTERFACE_STANDARD AcpiInterface;

  /* The PnP manager asks for translators with version 0 */
  if (IsEqualGUID(IrpSp->Parameters.QueryInterface.InterfaceType,
                  &GUID_TRANSLATOR_INTERFACE_STANDARD))
  {
      return Bus_PDO_QueryTranslatorInterface(DeviceData, IrpSp);
  }

  if (IrpSp->Parameters.QueryInterface.Version != 1)
  {
      DPRINT1("Invalid version number: %d\n",
              IrpSp->Parameters.QueryInterface.Version);
      return STATUS_INVALID_PARAMETER;
  }

  if (RtlCompareMemory(IrpSp->Parameters.QueryInterface.InterfaceType,
                        &GUID_ACPI_INTERFACE_STANDARD, sizeof(GUID)) == sizeof(GUID))
  {
      DPRINT("GUID_ACPI_INTERFACE_STANDARD\n");

      if (IrpSp->Parameters.QueryInterface.Size < sizeof(ACPI_INTERFACE_STANDARD))
      {
          DPRINT1("Buffer too small! (%d)\n", IrpSp->Parameters.QueryInterface.Size);
          return STATUS_BUFFER_TOO_SMALL;
      }

     AcpiInterface = (PACPI_INTERFACE_STANDARD)IrpSp->Parameters.QueryInterface.Interface;

     AcpiInterface->Size = sizeof(ACPI_INTERFACE_STANDARD);
     AcpiInterface->Version = 1;
     AcpiInterface->Context = DeviceData;
     AcpiInterface->InterfaceReference = AcpiInterfaceReference;
     AcpiInterface->InterfaceDereference = AcpiInterfaceDereference;
     AcpiInterface->GpeConnectVector = AcpiInterfaceConnectVector;
     AcpiInterface->GpeDisconnectVector = AcpiInterfaceDisconnectVector;
     AcpiInterface->GpeEnableEvent = AcpiInterfaceEnableEvent;
     AcpiInterface->GpeDisableEvent = AcpiInterfaceDisableEvent;
     AcpiInterface->GpeClearStatus = AcpiInterfaceClearStatus;
     AcpiInterface->RegisterForDeviceNotifications = AcpiInterfaceNotificationsRegister;
     AcpiInterface->UnregisterForDeviceNotifications = AcpiInterfaceNotificationsUnregister;

     return STATUS_SUCCESS;
  }
  else if (RtlCompareMemory(IrpSp->Parameters.QueryInterface.InterfaceType,
                            &GUID_REACTOS_PCI_ROUTING_INTERFACE, sizeof(GUID)) == sizeof(GUID))
  {
      /* Only host bridges expose this interface on an ACPI PDO. */
      if (DeviceData->HardwareIDs == NULL ||
          (wcsstr(DeviceData->HardwareIDs, L"PNP0A03") == NULL &&
           wcsstr(DeviceData->HardwareIDs, L"PNP0A08") == NULL))
      {
          return STATUS_NOT_SUPPORTED;
      }

      return AcpiQueryPciRoutingInterface(&DeviceData->Routing, DeviceData->AcpiHandle, IrpSp);
  }
  else
  {
      DPRINT1("Invalid GUID\n");
      return STATUS_NOT_SUPPORTED;
  }
}
