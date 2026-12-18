/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     EHCI controller resume after a power loss in the suspend
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * A controller that lost its power while the root hub was suspended (an S3
 * with the auxiliary power off) comes back with CONFIGFLAG 0: every port is
 * routed to the companion controllers (EHCI 1.0, 2.3.8). The miniport has
 * to see that on resume and fail it, so USBPORT restarts the controller and
 * CONFIGFLAG is set again. usbehci tested the value it had written itself
 * instead of the register, never failed the resume and left the ports with
 * the companions.
 *
 * The test suspends the root hub of the EHCI controller (D2 to its PDO),
 * clears CONFIGFLAG as the power loss does, resumes it (D0) and checks that
 * the controller owns its ports and runs again.
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

#define EHCI_USBCMD         0x00
#define EHCI_USBSTS         0x04
#define EHCI_CONFIGFLAG     0x40

#define EHCI_USBCMD_RUN     0x00000001
#define EHCI_USBSTS_HALTED  0x00001000

typedef struct _EHCI_TEST_CONTROLLER
{
    ULONG Count;
    PHYSICAL_ADDRESS RegisterBase;
} EHCI_TEST_CONTROLLER, *PEHCI_TEST_CONTROLLER;

static
PDRIVER_OBJECT
ReferenceDriver(
    _In_ PCWSTR Name)
{
    POBJECT_TYPE *pIoDriverObjectType;
    UNICODE_STRING DriverName;
    PDRIVER_OBJECT DriverObject;
    NTSTATUS Status;

    pIoDriverObjectType = KmtGetSystemRoutineAddress(L"IoDriverObjectType");
    if (!pIoDriverObjectType)
        return NULL;

    RtlInitUnicodeString(&DriverName, Name);
    Status = ObReferenceObjectByName(&DriverName, OBJ_CASE_INSENSITIVE, NULL, 0,
                                     *pIoDriverObjectType, KernelMode, NULL,
                                     (PVOID *)&DriverObject);
    return NT_SUCCESS(Status) ? DriverObject : NULL;
}

/* Finds the EHCI controllers among the PDOs of the PCI bus driver */
static
VOID
FindEhciControllers(
    _Out_ PEHCI_TEST_CONTROLLER Controller)
{
    PDRIVER_OBJECT DriverObject;
    PDEVICE_OBJECT DeviceObject;
    PCI_SLOT_NUMBER Slot;
    UCHAR ClassCode[3];
    ULONG Bar[2];
    WCHAR NameBuffer[64];
    ULONG Length, Bus, Address;
    NTSTATUS Status;

    RtlZeroMemory(Controller, sizeof(*Controller));

    DriverObject = ReferenceDriver(L"\\Driver\\PCI");
    if (!DriverObject)
        return;

    for (DeviceObject = DriverObject->DeviceObject;
         DeviceObject != NULL;
         DeviceObject = DeviceObject->NextDevice)
    {
        Status = IoGetDeviceProperty(DeviceObject, DevicePropertyPhysicalDeviceObjectName,
                                     sizeof(NameBuffer), NameBuffer, &Length);
        if (!NT_SUCCESS(Status))
            continue;

        Status = IoGetDeviceProperty(DeviceObject, DevicePropertyBusNumber,
                                     sizeof(Bus), &Bus, &Length);
        if (!NT_SUCCESS(Status))
            continue;

        Status = IoGetDeviceProperty(DeviceObject, DevicePropertyAddress,
                                     sizeof(Address), &Address, &Length);
        if (!NT_SUCCESS(Status))
            continue;

        Slot.u.AsULONG = 0;
        Slot.u.bits.DeviceNumber = Address >> 16;
        Slot.u.bits.FunctionNumber = Address & 0xFFFF;
        if (HalGetBusDataByOffset(PCIConfiguration, Bus, Slot.u.AsULONG, ClassCode,
                                  FIELD_OFFSET(PCI_COMMON_CONFIG, ProgIf),
                                  sizeof(ClassCode)) != sizeof(ClassCode))
        {
            continue;
        }

        /* Serial bus controller, USB, EHCI */
        if (ClassCode[2] != 0x0C || ClassCode[1] != 0x03 || ClassCode[0] != 0x20)
            continue;

        if (HalGetBusDataByOffset(PCIConfiguration, Bus, Slot.u.AsULONG, Bar,
                                  FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.BaseAddresses),
                                  sizeof(Bar)) != sizeof(Bar))
        {
            continue;
        }

        Controller->Count++;
        Controller->RegisterBase.QuadPart = Bar[0] & ~0xFULL;
        if ((Bar[0] & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT)
            Controller->RegisterBase.HighPart = Bar[1];
    }

    ObDereferenceObject(DriverObject);
}

/* The root hub PDO is the PDO among the devices of the miniport's driver object */
static
PDEVICE_OBJECT
ReferenceRootHubPdo(VOID)
{
    PDRIVER_OBJECT DriverObject;
    PDEVICE_OBJECT DeviceObject, RootHubPdo = NULL;
    WCHAR NameBuffer[64];
    ULONG Length;
    NTSTATUS Status;

    DriverObject = ReferenceDriver(L"\\Driver\\usbehci");
    if (!DriverObject)
        return NULL;

    for (DeviceObject = DriverObject->DeviceObject;
         DeviceObject != NULL;
         DeviceObject = DeviceObject->NextDevice)
    {
        Status = IoGetDeviceProperty(DeviceObject, DevicePropertyPhysicalDeviceObjectName,
                                     sizeof(NameBuffer), NameBuffer, &Length);
        if (NT_SUCCESS(Status))
        {
            RootHubPdo = DeviceObject;
            ObReferenceObject(RootHubPdo);
            break;
        }
    }

    ObDereferenceObject(DriverObject);
    return RootHubPdo;
}

static
NTSTATUS
NTAPI
PowerIrpCompletion(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_opt_ PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);

    KeSetEvent(Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static
NTSTATUS
SetDevicePowerState(
    _In_ PDEVICE_OBJECT Pdo,
    _In_ DEVICE_POWER_STATE State)
{
    PIO_STACK_LOCATION IoStack;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    Irp = IoAllocateIrp(Pdo->StackSize, FALSE);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    IoStack = IoGetNextIrpStackLocation(Irp);
    IoStack->MajorFunction = IRP_MJ_POWER;
    IoStack->MinorFunction = IRP_MN_SET_POWER;
    IoStack->Parameters.Power.Type = DevicePowerState;
    IoStack->Parameters.Power.State.DeviceState = State;
    IoStack->Parameters.Power.ShutdownType = PowerActionNone;
    IoSetCompletionRoutine(Irp, PowerIrpCompletion, &Event, TRUE, TRUE, TRUE);

    PoCallDriver(Pdo, Irp);
    KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);

    Status = Irp->IoStatus.Status;
    IoFreeIrp(Irp);
    return Status;
}

START_TEST(UsbEhciResume)
{
    EHCI_TEST_CONTROLLER Controller;
    PDEVICE_OBJECT RootHubPdo;
    PUCHAR Registers, OperationalRegs;
    LARGE_INTEGER Delay;
    ULONG ConfigFlag, Command, UsbStatus;
    NTSTATUS Status;

    FindEhciControllers(&Controller);
    if (skip(Controller.Count == 1, "%lu EHCI controllers, need exactly one\n", Controller.Count))
        return;

    RootHubPdo = ReferenceRootHubPdo();
    if (skip(RootHubPdo != NULL, "No root hub PDO of usbehci\n"))
        return;

    Registers = MmMapIoSpace(Controller.RegisterBase, PAGE_SIZE, MmNonCached);
    ok(Registers != NULL, "Cannot map the registers at 0x%I64x\n", Controller.RegisterBase.QuadPart);
    if (!Registers)
    {
        ObDereferenceObject(RootHubPdo);
        return;
    }

    /* CAPLENGTH */
    OperationalRegs = Registers + READ_REGISTER_UCHAR(Registers);

    ConfigFlag = READ_REGISTER_ULONG((PULONG)(OperationalRegs + EHCI_CONFIGFLAG));
    ok_eq_ulong(ConfigFlag, 1UL);

    Status = SetDevicePowerState(RootHubPdo, PowerDeviceD2);
    ok_eq_hex(Status, STATUS_SUCCESS);

    UsbStatus = READ_REGISTER_ULONG((PULONG)(OperationalRegs + EHCI_USBSTS));
    ok(UsbStatus & EHCI_USBSTS_HALTED, "Suspended controller not halted, USBSTS 0x%lx\n", UsbStatus);

    /* The power loss: the ports go back to the companion controllers */
    WRITE_REGISTER_ULONG((PULONG)(OperationalRegs + EHCI_CONFIGFLAG), 0);

    Status = SetDevicePowerState(RootHubPdo, PowerDeviceD0);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Delay.QuadPart = -100 * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);

    ConfigFlag = READ_REGISTER_ULONG((PULONG)(OperationalRegs + EHCI_CONFIGFLAG));
    ok(ConfigFlag == 1, "CONFIGFLAG %lu after the resume, the ports stay with the companions\n",
       ConfigFlag);

    Command = READ_REGISTER_ULONG((PULONG)(OperationalRegs + EHCI_USBCMD));
    UsbStatus = READ_REGISTER_ULONG((PULONG)(OperationalRegs + EHCI_USBSTS));
    ok(Command & EHCI_USBCMD_RUN, "Controller not running after the resume, USBCMD 0x%lx\n", Command);
    ok(!(UsbStatus & EHCI_USBSTS_HALTED), "Controller halted after the resume, USBSTS 0x%lx\n",
       UsbStatus);

    MmUnmapIoSpace(Registers, PAGE_SIZE);
    ObDereferenceObject(RootHubPdo);
}
