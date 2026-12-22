/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     The interrupts of the ACPI devices go through the MADT overrides
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * The ACPI driver of Windows reports the interrupts of IRQ() and Interrupt()
 * descriptors as they are, in a resource list on PNPBus, and its interrupt
 * translator takes a level below 16 for an ISA IRQ, routed through the MADT
 * interrupt source overrides, and any other one for a global system interrupt
 * (IrqArbGsivFromIrq of acpi.sys). Ours reported them as Internal ones, which
 * the HAL takes for global system interrupts, so the overrides were skipped:
 * IRQ(){0} got GSI 0 instead of 2 (#1661).
 *
 * The ACPI driver also derived the attributes of a PCI link interrupt as if
 * it were the PCI INTx pin, level-triggered and active low, where the link
 * describes the line at the 8259 and the MADT override the line at the I/O
 * APIC. It thus programmed the input of a PCI device behind a link against
 * the override, or failed to start the device as the SCI had programmed the
 * input first (#1664). Every ISA IRQ has to keep a vector: the HAL refuses
 * one whose override conflicts with what was programmed for its input.
 *
 * A driver connects its interrupt with the mode of its resource descriptor,
 * which keeps the flags of the IRQ() descriptor in Windows too: the
 * translator of acpi.sys (IrqTranslateResources) copies them. The HAL of
 * Windows applies the trigger mode and polarity of the override to the input
 * whatever the interrupt object says (HalpInterruptApplyOverrides). Ours
 * refused to enable an input whose override made it level-triggered for an
 * object connected as Latched, or the reverse (#1670).
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

#define ISA_IRQ_COUNT       16
#define RESOURCE_MAP_KEY    L"\\Registry\\Machine\\HARDWARE\\RESOURCEMAP\\PnP Manager\\PnpManager"
#define RAW_SUFFIX          L".Raw"
#define TRANSLATED_SUFFIX   L".Translated"

typedef VOID (NTAPI *PFN_KE_INITIALIZE_INTERRUPT)(PKINTERRUPT, PKSERVICE_ROUTINE, PVOID,
                                                  PKSPIN_LOCK, ULONG, KIRQL, KIRQL,
                                                  KINTERRUPT_MODE, BOOLEAN, CHAR, BOOLEAN);
typedef BOOLEAN (NTAPI *PFN_KE_CONNECT_INTERRUPT)(PKINTERRUPT);
typedef BOOLEAN (NTAPI *PFN_HALP_GET_ISA_INTERRUPT_OVERRIDE)(ULONG, PULONG, PBOOLEAN, PBOOLEAN,
                                                             PBOOLEAN, PBOOLEAN);
typedef BOOLEAN (NTAPI *PFN_HALP_SET_IO_APIC_INTERRUPT_ATTRIBUTES)(ULONG, BOOLEAN, BOOLEAN,
                                                                   BOOLEAN, BOOLEAN);

static
ULONG
GetVector(
    _In_ INTERFACE_TYPE InterfaceType,
    _In_ ULONG Level)
{
    KIRQL Irql;
    KAFFINITY Affinity;

    return HalGetInterruptVector(InterfaceType, 0, Level, Level, &Irql, &Affinity);
}

static
PKEY_VALUE_PARTIAL_INFORMATION
QueryValue(
    _In_ HANDLE Key,
    _In_ PUNICODE_STRING Name)
{
    PKEY_VALUE_PARTIAL_INFORMATION Info;
    NTSTATUS Status;
    ULONG Length;

    Status = ZwQueryValueKey(Key, Name, KeyValuePartialInformation, NULL, 0, &Length);
    if (Status != STATUS_BUFFER_TOO_SMALL && Status != STATUS_BUFFER_OVERFLOW)
        return NULL;

    Info = ExAllocatePoolWithTag(PagedPool, Length, 'IAtK');
    if (!Info)
        return NULL;

    Status = ZwQueryValueKey(Key, Name, KeyValuePartialInformation, Info, Length, &Length);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Info, 'IAtK');
        return NULL;
    }

    return Info;
}

/* Checks the interrupts of one device of the resource map, returns how many */
static
ULONG
CheckDevice(
    _In_ HANDLE Key,
    _In_ PUNICODE_STRING DeviceName)
{
    PKEY_VALUE_PARTIAL_INFORMATION RawInfo, TranslatedInfo;
    PCM_FULL_RESOURCE_DESCRIPTOR Raw, Translated;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR RawDescriptor, TranslatedDescriptor;
    UNICODE_STRING ValueName;
    WCHAR NameBuffer[128];
    ULONG Interrupts = 0;
    ULONG i;

    RtlInitEmptyUnicodeString(&ValueName, NameBuffer, sizeof(NameBuffer));
    RtlCopyUnicodeString(&ValueName, DeviceName);
    RtlAppendUnicodeToString(&ValueName, RAW_SUFFIX);
    RawInfo = QueryValue(Key, &ValueName);

    RtlCopyUnicodeString(&ValueName, DeviceName);
    RtlAppendUnicodeToString(&ValueName, TRANSLATED_SUFFIX);
    TranslatedInfo = QueryValue(Key, &ValueName);

    /* A device without resources, or not started, is not in the map */
    if (!RawInfo || !TranslatedInfo)
        goto Cleanup;

    /* An ACPI device has one list, or none when it needs no resources */
    if (((PCM_RESOURCE_LIST)RawInfo->Data)->Count == 0)
        goto Cleanup;
    ok_eq_ulong(((PCM_RESOURCE_LIST)RawInfo->Data)->Count, 1UL);
    Raw = ((PCM_RESOURCE_LIST)RawInfo->Data)->List;
    Translated = ((PCM_RESOURCE_LIST)TranslatedInfo->Data)->List;

    for (i = 0; i < Raw->PartialResourceList.Count; i++)
    {
        RawDescriptor = &Raw->PartialResourceList.PartialDescriptors[i];
        TranslatedDescriptor = &Translated->PartialResourceList.PartialDescriptors[i];
        if (RawDescriptor->Type != CmResourceTypeInterrupt)
            continue;

        Interrupts++;
        trace("%wZ: interrupt level %lu, vector 0x%lx\n",
              DeviceName, RawDescriptor->u.Interrupt.Level,
              TranslatedDescriptor->u.Interrupt.Vector);

        ok(Raw->InterfaceType == PNPBus,
           "%wZ: interrupt level %lu on bus type %d, expected PNPBus\n",
           DeviceName, RawDescriptor->u.Interrupt.Level, Raw->InterfaceType);

        /* An ISA IRQ goes through its override, the rest are GSIs */
        ok(TranslatedDescriptor->u.Interrupt.Vector ==
           GetVector((RawDescriptor->u.Interrupt.Level < ISA_IRQ_COUNT) ? Isa : Internal,
                     RawDescriptor->u.Interrupt.Level),
           "%wZ: interrupt level %lu translated to vector 0x%lx\n",
           DeviceName, RawDescriptor->u.Interrupt.Level,
           TranslatedDescriptor->u.Interrupt.Vector);
    }

Cleanup:
    if (RawInfo)
        ExFreePoolWithTag(RawInfo, 'IAtK');
    if (TranslatedInfo)
        ExFreePoolWithTag(TranslatedInfo, 'IAtK');
    return Interrupts;
}

/* Checks the devices the ACPI driver enumerated, through its PDOs: a device
 * object cannot be looked up by name without opening it */
static
VOID
TestAcpiDevices(VOID)
{
    UNICODE_STRING KeyName = RTL_CONSTANT_STRING(RESOURCE_MAP_KEY);
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\ACPI");
    OBJECT_ATTRIBUTES ObjectAttributes;
    POBJECT_TYPE *pIoDriverObjectType;
    PDRIVER_OBJECT DriverObject;
    PDEVICE_OBJECT DeviceObject;
    UNICODE_STRING DeviceName;
    WCHAR NameBuffer[64];
    ULONG Interrupts = 0;
    NTSTATUS Status;
    HANDLE Key;
    ULONG Length;

    pIoDriverObjectType = KmtGetSystemRoutineAddress(L"IoDriverObjectType");
    if (skip(pIoDriverObjectType != NULL, "IoDriverObjectType is not exported\n"))
        return;

    Status = ObReferenceObjectByName(&DriverName, OBJ_CASE_INSENSITIVE, NULL, 0,
                                     *pIoDriverObjectType, KernelMode, NULL,
                                     (PVOID *)&DriverObject);
    if (skip(NT_SUCCESS(Status), "No ACPI driver: 0x%lx\n", Status))
        return;

    InitializeObjectAttributes(&ObjectAttributes, &KeyName,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenKey(&Key, KEY_READ, &ObjectAttributes);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        ObDereferenceObject(DriverObject);
        return;
    }

    /* The ACPI driver creates no devices at run time */
    for (DeviceObject = DriverObject->DeviceObject;
         DeviceObject != NULL;
         DeviceObject = DeviceObject->NextDevice)
    {
        /* Only a PDO has this property, a filter or the FDO does not */
        Status = IoGetDeviceProperty(DeviceObject, DevicePropertyPhysicalDeviceObjectName,
                                     sizeof(NameBuffer), NameBuffer, &Length);
        if (!NT_SUCCESS(Status))
            continue;

        RtlInitUnicodeString(&DeviceName, NameBuffer);
        Interrupts += CheckDevice(Key, &DeviceName);
    }

    /* The PS/2 and serial ports of a virtual machine at least */
    ok(Interrupts != 0, "No ACPI device has an interrupt\n");

    ZwClose(Key);
    ObDereferenceObject(DriverObject);
}

static KSERVICE_ROUTINE NoIsr;

static
BOOLEAN
NTAPI
NoIsr(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID ServiceContext)
{
    UNREFERENCED_PARAMETER(Interrupt);
    UNREFERENCED_PARAMETER(ServiceContext);
    return FALSE;
}

/* Connects an interrupt object to every free ISA IRQ whose override sets the
 * trigger mode, with the other mode, like a driver whose IRQ() descriptor
 * disagrees with the override. The input has to follow the override. */
static
VOID
TestOverrideTriggerMode(VOID)
{
    PFN_KE_INITIALIZE_INTERRUPT pKeInitializeInterrupt;
    PFN_KE_CONNECT_INTERRUPT pKeConnectInterrupt;
    PFN_KE_CONNECT_INTERRUPT pKeDisconnectInterrupt;
    PFN_HALP_GET_ISA_INTERRUPT_OVERRIDE pHalpGetIsaInterruptOverride;
    PFN_HALP_SET_IO_APIC_INTERRUPT_ATTRIBUTES pHalpSetIoApicInterruptAttributes;
    BOOLEAN PolarityValid, ActiveLow, TriggerValid, LevelTriggered;
    KINTERRUPT_MODE OverrideMode;
    PKINTERRUPT Interrupt;
    KSPIN_LOCK SpinLock;
    KAFFINITY Affinity;
    ULONG Irq, Gsi, Vector;
    ULONG Tested = 0;
    KIRQL Irql;

    pKeInitializeInterrupt = (PFN_KE_INITIALIZE_INTERRUPT)KmtGetSystemRoutineAddress(L"KeInitializeInterrupt");
    pKeConnectInterrupt = (PFN_KE_CONNECT_INTERRUPT)KmtGetSystemRoutineAddress(L"KeConnectInterrupt");
    pKeDisconnectInterrupt = (PFN_KE_CONNECT_INTERRUPT)KmtGetSystemRoutineAddress(L"KeDisconnectInterrupt");
    if (skip(pKeInitializeInterrupt && pKeConnectInterrupt && pKeDisconnectInterrupt,
             "Interrupt object routines are not exported\n"))
        return;

    /* ReactOS-private exports of the APIC HAL */
    pHalpGetIsaInterruptOverride = (PFN_HALP_GET_ISA_INTERRUPT_OVERRIDE)
        KmtGetSystemRoutineAddress(L"HalpGetIsaInterruptOverride");
    pHalpSetIoApicInterruptAttributes = (PFN_HALP_SET_IO_APIC_INTERRUPT_ATTRIBUTES)
        KmtGetSystemRoutineAddress(L"HalpSetIoApicInterruptAttributes");
    if (skip(pHalpGetIsaInterruptOverride && pHalpSetIoApicInterruptAttributes,
             "No I/O APIC override routines in the HAL\n"))
        return;

    /* The processor runs the dispatch code inside the interrupt object */
    Interrupt = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Interrupt), 'IAtK');
    if (skip(Interrupt != NULL, "Out of memory\n"))
        return;

    KeInitializeSpinLock(&SpinLock);
    for (Irq = 0; Irq < ISA_IRQ_COUNT; Irq++)
    {
        if (!pHalpGetIsaInterruptOverride(Irq, &Gsi, &PolarityValid, &ActiveLow,
                                          &TriggerValid, &LevelTriggered) ||
            !TriggerValid)
        {
            continue;
        }

        Vector = HalGetInterruptVector(Isa, 0, Irq, Irq, &Irql, &Affinity);
        if (!Vector)
            continue;
        OverrideMode = LevelTriggered ? LevelSensitive : Latched;

        /* Skip an IRQ a driver connected */
        RtlZeroMemory(Interrupt, sizeof(*Interrupt));
        pKeInitializeInterrupt(Interrupt, NoIsr, NULL, &SpinLock, Vector,
                               Irql, Irql, OverrideMode, FALSE, 0, FALSE);
        if (!pKeConnectInterrupt(Interrupt))
        {
            trace("ISA IRQ %lu (GSI %lu) is in use\n", Irq, Gsi);
            continue;
        }
        (VOID)pKeDisconnectInterrupt(Interrupt);

        RtlZeroMemory(Interrupt, sizeof(*Interrupt));
        pKeInitializeInterrupt(Interrupt, NoIsr, NULL, &SpinLock, Vector, Irql, Irql,
                               LevelTriggered ? Latched : LevelSensitive, FALSE, 0, FALSE);
        Tested++;
        ok(pKeConnectInterrupt(Interrupt),
           "ISA IRQ %lu (GSI %lu, %s override): connecting as %s failed\n",
           Irq, Gsi, LevelTriggered ? "level" : "edge",
           LevelTriggered ? "Latched" : "LevelSensitive");
        if (!Interrupt->Connected)
            continue;

        /* The HAL accepts the attributes of the override again only if the
         * enabled input has them */
        ok(pHalpSetIoApicInterruptAttributes(Gsi, PolarityValid, ActiveLow,
                                             TRUE, LevelTriggered),
           "ISA IRQ %lu (GSI %lu): the input is not %s-triggered\n",
           Irq, Gsi, LevelTriggered ? "level" : "edge");
        (VOID)pKeDisconnectInterrupt(Interrupt);
        ok_eq_bool(Interrupt->Connected, FALSE);
    }

    /* QEMU overrides IRQs 5, 9, 10 and 11 as level-triggered, 5 is free */
    ok(Tested != 0, "No free ISA IRQ with a trigger mode override\n");

    ExFreePoolWithTag(Interrupt, 'IAtK');
}

START_TEST(HalAcpiInterrupts)
{
    ULONG Level;
    ULONG GsiVector;

    /* The HAL contract: a PNPBus level below 16 is an ISA IRQ, any other one
     * a GSI. On a virtual machine, IRQ 0 is routed to GSI 2. */
    for (Level = 0; Level < 24; Level++)
    {
        GsiVector = GetVector((Level < ISA_IRQ_COUNT) ? Isa : Internal, Level);
        ok(GetVector(PNPBus, Level) == GsiVector,
           "PNPBus level %lu has vector 0x%lx, expected 0x%lx\n",
           Level, GetVector(PNPBus, Level), GsiVector);
    }

    TestAcpiDevices();

    if (skip(KmtIsVirtualMachine, "Please run this test in a supported virtual machine\n"))
        return;

    /* Every ISA IRQ of a virtual machine has a route. The HAL denies the
     * vector to an IRQ when its override conflicts with what a driver
     * programmed for the input, like a PCI device behind a link (#1664). */
    for (Level = 0; Level < ISA_IRQ_COUNT; Level++)
    {
        ok(GetVector(Isa, Level) != 0, "ISA IRQ %lu has no vector\n", Level);
    }

    TestOverrideTriggerMode();
}
