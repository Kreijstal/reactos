/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     The PCI_DEVICE_PRESENT_INTERFACE of the PCI bus driver
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * IsDevicePresentEx with PCI_USE_LOCAL_DEVICE searches the functions of the
 * caller's own device: the same device number on the same bus. USBPORT asks
 * it from an OHCI/UHCI controller whether an EHCI controller sits on another
 * function of the same device, which makes the controller a companion that
 * waits for the EHCI one before it enumerates its ports. Ours only compared
 * the caller with itself, so no controller was ever a companion: OHCI took
 * the high-speed webcam of the ASUS X550DP as a full-speed device, and lost
 * it again when EHCI started and took its port (#311).
 */

#include <kmt_test.h>
#include <wdmguid.h>

#define NDEBUG
#include <debug.h>

#define MAX_PCI_DEVICES 128

typedef struct _PCI_TEST_DEVICE
{
    PDEVICE_OBJECT Pdo;
    ULONG Bus;
    ULONG Device;
    ULONG Function;
    UCHAR BaseClass;
    UCHAR SubClass;
    UCHAR ProgIf;
} PCI_TEST_DEVICE, *PPCI_TEST_DEVICE;

static PCI_TEST_DEVICE Devices[MAX_PCI_DEVICES];
static ULONG DeviceCount;

static
NTSTATUS
QueryDevicePresentInterface(
    _In_ PDEVICE_OBJECT Pdo,
    _Out_ PPCI_DEVICE_PRESENT_INTERFACE Interface)
{
    PDEVICE_OBJECT TopDevice;
    IO_STATUS_BLOCK IoStatus;
    PIO_STACK_LOCATION IoStack;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    RtlZeroMemory(Interface, sizeof(*Interface));
    KeInitializeEvent(&Event, NotificationEvent, FALSE);

    TopDevice = IoGetAttachedDeviceReference(Pdo);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, TopDevice, NULL, 0, NULL, &Event, &IoStatus);
    if (!Irp)
    {
        ObDereferenceObject(TopDevice);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    IoStack = IoGetNextIrpStackLocation(Irp);
    IoStack->MinorFunction = IRP_MN_QUERY_INTERFACE;
    IoStack->Parameters.QueryInterface.InterfaceType = &GUID_PCI_DEVICE_PRESENT_INTERFACE;
    IoStack->Parameters.QueryInterface.Size = sizeof(*Interface);
    IoStack->Parameters.QueryInterface.Version = 1;
    IoStack->Parameters.QueryInterface.Interface = (PINTERFACE)Interface;
    IoStack->Parameters.QueryInterface.InterfaceSpecificData = NULL;

    Status = IoCallDriver(TopDevice, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    ObDereferenceObject(TopDevice);
    return Status;
}

/* Collects the PDOs of the PCI bus driver with their location and class */
static
VOID
CollectPciDevices(
    _In_ PDRIVER_OBJECT DriverObject)
{
    PDEVICE_OBJECT DeviceObject;
    PCI_SLOT_NUMBER Slot;
    UCHAR ClassCode[3];
    WCHAR NameBuffer[64];
    ULONG Length, Bus, Address;
    NTSTATUS Status;

    DeviceCount = 0;
    for (DeviceObject = DriverObject->DeviceObject;
         DeviceObject != NULL && DeviceCount < MAX_PCI_DEVICES;
         DeviceObject = DeviceObject->NextDevice)
    {
        /* Only a PDO has this property, the FDO of a bus does not */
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

        Devices[DeviceCount].Pdo = DeviceObject;
        Devices[DeviceCount].Bus = Bus;
        Devices[DeviceCount].Device = Slot.u.bits.DeviceNumber;
        Devices[DeviceCount].Function = Slot.u.bits.FunctionNumber;
        Devices[DeviceCount].ProgIf = ClassCode[0];
        Devices[DeviceCount].SubClass = ClassCode[1];
        Devices[DeviceCount].BaseClass = ClassCode[2];
        DeviceCount++;
    }
}

/* Whether some function of the device of Caller has the class of Target */
static
BOOLEAN
ExpectedOnLocalDevice(
    _In_ PPCI_TEST_DEVICE Caller,
    _In_ PPCI_TEST_DEVICE Target)
{
    ULONG i;

    for (i = 0; i < DeviceCount; i++)
    {
        if (Devices[i].Bus == Caller->Bus &&
            Devices[i].Device == Caller->Device &&
            Devices[i].BaseClass == Target->BaseClass &&
            Devices[i].SubClass == Target->SubClass &&
            Devices[i].ProgIf == Target->ProgIf)
        {
            return TRUE;
        }
    }

    return FALSE;
}

static
VOID
TestLocalDevice(VOID)
{
    PCI_DEVICE_PRESENT_INTERFACE Interface;
    PCI_DEVICE_PRESENCE_PARAMETERS Parameters;
    PPCI_TEST_DEVICE Caller, Target;
    ULONG Queried = 0, Siblings = 0;
    BOOLEAN Expected, Present;
    NTSTATUS Status;
    ULONG c, t;

    for (c = 0; c < DeviceCount; c++)
    {
        Caller = &Devices[c];

        Status = QueryDevicePresentInterface(Caller->Pdo, &Interface);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            continue;

        ok(Interface.Size >= sizeof(Interface), "Size %u\n", Interface.Size);
        ok(Interface.IsDevicePresentEx != NULL, "No IsDevicePresentEx\n");
        if (Interface.Size < sizeof(Interface) || !Interface.IsDevicePresentEx)
        {
            Interface.InterfaceDereference(Interface.Context);
            continue;
        }
        Queried++;

        for (t = 0; t < DeviceCount; t++)
        {
            Target = &Devices[t];

            RtlZeroMemory(&Parameters, sizeof(Parameters));
            Parameters.Size = sizeof(Parameters);
            Parameters.BaseClass = Target->BaseClass;
            Parameters.SubClass = Target->SubClass;
            Parameters.ProgIf = Target->ProgIf;

            /* What USBPORT asks to find the EHCI controller of a companion */
            Parameters.Flags = PCI_USE_LOCAL_BUS | PCI_USE_LOCAL_DEVICE |
                               PCI_USE_CLASS_SUBCLASS | PCI_USE_PROGIF;
            Expected = ExpectedOnLocalDevice(Caller, Target);
            Present = Interface.IsDevicePresentEx(Interface.Context, &Parameters);
            ok(Present == Expected,
               "%02lx:%02lx.%lx (%02x%02x%02x) looking for %02x%02x%02x on its device: "
               "got %u, expected %u\n",
               Caller->Bus, Caller->Device, Caller->Function,
               Caller->BaseClass, Caller->SubClass, Caller->ProgIf,
               Target->BaseClass, Target->SubClass, Target->ProgIf,
               Present, Expected);

            /* PCI_USE_LOCAL_DEVICE implies PCI_USE_LOCAL_BUS */
            Parameters.Flags = PCI_USE_LOCAL_DEVICE | PCI_USE_CLASS_SUBCLASS | PCI_USE_PROGIF;
            Present = Interface.IsDevicePresentEx(Interface.Context, &Parameters);
            ok(Present == Expected,
               "%02lx:%02lx.%lx looking for %02x%02x%02x without PCI_USE_LOCAL_BUS: "
               "got %u, expected %u\n",
               Caller->Bus, Caller->Device, Caller->Function,
               Target->BaseClass, Target->SubClass, Target->ProgIf,
               Present, Expected);

            if (Target != Caller &&
                Target->Bus == Caller->Bus &&
                Target->Device == Caller->Device)
            {
                Siblings++;
            }
        }

        Interface.InterfaceDereference(Interface.Context);
    }

    ok(Queried != 0, "No PCI device answered the interface query\n");

    /* QEMU's PIIX3 and every chipset with USB companions are multi-function */
    ok(Siblings != 0, "No multi-function PCI device, nothing was tested\n");
}

START_TEST(IoPciDevicePresent)
{
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\PCI");
    POBJECT_TYPE *pIoDriverObjectType;
    PDRIVER_OBJECT DriverObject;
    NTSTATUS Status;

    pIoDriverObjectType = KmtGetSystemRoutineAddress(L"IoDriverObjectType");
    if (skip(pIoDriverObjectType != NULL, "IoDriverObjectType is not exported\n"))
        return;

    Status = ObReferenceObjectByName(&DriverName, OBJ_CASE_INSENSITIVE, NULL, 0,
                                     *pIoDriverObjectType, KernelMode, NULL,
                                     (PVOID *)&DriverObject);
    if (skip(NT_SUCCESS(Status), "No PCI driver: 0x%lx\n", Status))
        return;

    CollectPciDevices(DriverObject);
    trace("%lu PCI devices\n", DeviceCount);
    ok(DeviceCount != 0, "No PCI device\n");

    TestLocalDevice();

    ObDereferenceObject(DriverObject);
}
