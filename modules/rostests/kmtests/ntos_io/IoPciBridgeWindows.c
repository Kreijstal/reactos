/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     BARs behind a PCI-to-PCI bridge, kernel-mode part
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * See IoPciBridgeWindows_user.c. The user-mode part disables the network
 * adapter behind a bridge, IoPciBridgeBarClear takes its BARs away as if it
 * had been hot-added and checks that pci.sys asks for them inside the
 * bridge's windows, the user-mode part enables it again and
 * IoPciBridgeBarCheck checks that the PnP manager placed every BAR inside
 * the bridge's windows, where the bridge forwards it.
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

#define MAX_PCI_DEVICES 128

typedef struct _PCI_TEST_DEVICE
{
    PDEVICE_OBJECT Pdo;
    ULONG Bus;
    PCI_SLOT_NUMBER Slot;
    PCI_COMMON_CONFIG Config;
} PCI_TEST_DEVICE, *PPCI_TEST_DEVICE;

static PCI_TEST_DEVICE Devices[MAX_PCI_DEVICES];
static ULONG DeviceCount;

static
VOID
CollectPciDevices(VOID)
{
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\PCI");
    POBJECT_TYPE *pIoDriverObjectType;
    PDRIVER_OBJECT DriverObject;
    PDEVICE_OBJECT DeviceObject;
    WCHAR NameBuffer[64];
    ULONG Length, Bus, Address;
    NTSTATUS Status;

    DeviceCount = 0;

    pIoDriverObjectType = KmtGetSystemRoutineAddress(L"IoDriverObjectType");
    if (!pIoDriverObjectType)
        return;

    Status = ObReferenceObjectByName(&DriverName, OBJ_CASE_INSENSITIVE, NULL, 0,
                                     *pIoDriverObjectType, KernelMode, NULL,
                                     (PVOID *)&DriverObject);
    if (!NT_SUCCESS(Status))
        return;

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

        Devices[DeviceCount].Pdo = DeviceObject;
        Devices[DeviceCount].Bus = Bus;
        Devices[DeviceCount].Slot.u.AsULONG = 0;
        Devices[DeviceCount].Slot.u.bits.DeviceNumber = Address >> 16;
        Devices[DeviceCount].Slot.u.bits.FunctionNumber = Address & 0xFFFF;
        if (HalGetBusDataByOffset(PCIConfiguration, Bus, Devices[DeviceCount].Slot.u.AsULONG,
                                  &Devices[DeviceCount].Config, 0,
                                  PCI_COMMON_HDR_LENGTH) != PCI_COMMON_HDR_LENGTH)
        {
            continue;
        }
        DeviceCount++;
    }

    ObDereferenceObject(DriverObject);
}

/* The network adapter behind a bridge; with Disabled, the one without a driver */
static
PPCI_TEST_DEVICE
FindAdapterBehindBridge(
    _In_ BOOLEAN Disabled)
{
    PPCI_TEST_DEVICE Found = NULL;
    ULONG i, Count = 0;

    for (i = 0; i < DeviceCount; i++)
    {
        if (Devices[i].Bus == 0 ||
            PCI_CONFIGURATION_TYPE(&Devices[i].Config) != PCI_DEVICE_TYPE ||
            Devices[i].Config.BaseClass != PCI_CLASS_NETWORK_CTLR)
        {
            continue;
        }
        if (Disabled && Devices[i].Pdo->AttachedDevice != NULL)
            continue;
        Found = &Devices[i];
        Count++;
    }

    ok(Count == 1, "%lu network adapters behind a bridge%s, need one\n",
       Count, Disabled ? " without a driver" : "");
    return (Count == 1) ? Found : NULL;
}

typedef struct _BRIDGE_WINDOWS
{
    ULONGLONG IoStart, IoEnd;
    ULONGLONG MemoryStart, MemoryEnd;
    ULONGLONG PrefetchStart, PrefetchEnd;
} BRIDGE_WINDOWS, *PBRIDGE_WINDOWS;

/* What the bridge to Bus forwards (PCI-to-PCI Bridge Architecture 1.2, 3.2.5) */
static
BOOLEAN
GetBridgeWindows(
    _In_ ULONG Bus,
    _Out_ PBRIDGE_WINDOWS Windows)
{
    PPCI_COMMON_CONFIG Config;
    ULONG i;

    for (i = 0; i < DeviceCount; i++)
    {
        Config = &Devices[i].Config;
        if (PCI_CONFIGURATION_TYPE(Config) != PCI_BRIDGE_TYPE ||
            Config->u.type1.SecondaryBus != Bus)
        {
            continue;
        }

        Windows->IoStart = (Config->u.type1.IOBase & 0xF0) << 8;
        Windows->IoEnd = ((Config->u.type1.IOLimit & 0xF0) << 8) | 0xFFF;
        if ((Config->u.type1.IOBase & 0x0F) == 1)
        {
            Windows->IoStart |= (ULONGLONG)Config->u.type1.IOBaseUpper16 << 16;
            Windows->IoEnd |= (ULONGLONG)Config->u.type1.IOLimitUpper16 << 16;
        }
        Windows->MemoryStart = (ULONGLONG)(Config->u.type1.MemoryBase & 0xFFF0) << 16;
        Windows->MemoryEnd = ((ULONGLONG)(Config->u.type1.MemoryLimit & 0xFFF0) << 16) | 0xFFFFF;
        Windows->PrefetchStart = (ULONGLONG)(Config->u.type1.PrefetchBase & 0xFFF0) << 16;
        Windows->PrefetchEnd = ((ULONGLONG)(Config->u.type1.PrefetchLimit & 0xFFF0) << 16) | 0xFFFFF;
        if ((Config->u.type1.PrefetchBase & 0x0F) == 1)
        {
            Windows->PrefetchStart |= (ULONGLONG)Config->u.type1.PrefetchBaseUpper32 << 32;
            Windows->PrefetchEnd |= (ULONGLONG)Config->u.type1.PrefetchLimitUpper32 << 32;
        }
        trace("Bridge to bus %lu: I/O 0x%I64x-0x%I64x, memory 0x%I64x-0x%I64x, "
              "prefetchable 0x%I64x-0x%I64x\n", Bus,
              Windows->IoStart, Windows->IoEnd, Windows->MemoryStart, Windows->MemoryEnd,
              Windows->PrefetchStart, Windows->PrefetchEnd);
        return TRUE;
    }

    return FALSE;
}

static
BOOLEAN
InWindow(
    _In_ ULONGLONG Address,
    _In_ ULONGLONG Start,
    _In_ ULONGLONG End)
{
    return Start <= End && Address >= Start && Address <= End;
}

/* What pci.sys asks the PnP manager for, for the BARs of Pdo */
static
PIO_RESOURCE_REQUIREMENTS_LIST
QueryRequirements(
    _In_ PDEVICE_OBJECT Pdo)
{
    IO_STATUS_BLOCK IoStatus;
    PIO_STACK_LOCATION IoStack;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, Pdo, NULL, 0, NULL, &Event, &IoStatus);
    if (!Irp)
        return NULL;
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    IoStack = IoGetNextIrpStackLocation(Irp);
    IoStack->MinorFunction = IRP_MN_QUERY_RESOURCE_REQUIREMENTS;

    Status = IoCallDriver(Pdo, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    ok_eq_hex(Status, STATUS_SUCCESS);
    return NT_SUCCESS(Status) ? (PIO_RESOURCE_REQUIREMENTS_LIST)IoStatus.Information : NULL;
}

START_TEST(IoPciBridgeBarClear)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Requirements;
    PIO_RESOURCE_DESCRIPTOR Descriptor;
    PIO_RESOURCE_LIST List;
    PPCI_TEST_DEVICE Adapter;
    BRIDGE_WINDOWS Windows;
    USHORT Command;
    ULONG Bar, Zero = 0, i, j, Checked = 0;
    ULONGLONG Minimum, Maximum;
    BOOLEAN Inside;

    CollectPciDevices();
    Adapter = FindAdapterBehindBridge(TRUE);
    if (!Adapter)
        return;

    /* Stop decoding first: a BAR of 0 must not cover RAM */
    Command = Adapter->Config.Command & ~(PCI_ENABLE_IO_SPACE | PCI_ENABLE_MEMORY_SPACE |
                                          PCI_ENABLE_BUS_MASTER);
    HalSetBusDataByOffset(PCIConfiguration, Adapter->Bus, Adapter->Slot.u.AsULONG,
                          &Command, FIELD_OFFSET(PCI_COMMON_CONFIG, Command), sizeof(Command));

    for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES; Bar++)
    {
        HalSetBusDataByOffset(PCIConfiguration, Adapter->Bus, Adapter->Slot.u.AsULONG,
                              &Zero,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.BaseAddresses[Bar]),
                              sizeof(Zero));
    }

    /* Unprogrammed BARs may go anywhere the bridge forwards, and only there */
    ok(GetBridgeWindows(Adapter->Bus, &Windows), "No bridge to bus %lu\n", Adapter->Bus);
    if (!GetBridgeWindows(Adapter->Bus, &Windows))
        return;
    Requirements = QueryRequirements(Adapter->Pdo);
    if (!Requirements)
        return;

    List = &Requirements->List[0];
    for (i = 0; i < Requirements->AlternativeLists; i++)
    {
        for (j = 0; j < List->Count; j++)
        {
            Descriptor = &List->Descriptors[j];
            if (Descriptor->Type != CmResourceTypePort && Descriptor->Type != CmResourceTypeMemory)
                continue;

            Minimum = Descriptor->u.Generic.MinimumAddress.QuadPart;
            Maximum = Descriptor->u.Generic.MaximumAddress.QuadPart;
            if (Descriptor->Type == CmResourceTypePort)
            {
                Inside = InWindow(Minimum, Windows.IoStart, Windows.IoEnd) &&
                         InWindow(Maximum, Windows.IoStart, Windows.IoEnd);
            }
            else
            {
                Inside = (InWindow(Minimum, Windows.MemoryStart, Windows.MemoryEnd) &&
                          InWindow(Maximum, Windows.MemoryStart, Windows.MemoryEnd)) ||
                         ((Descriptor->Flags & CM_RESOURCE_MEMORY_PREFETCHABLE) &&
                          InWindow(Minimum, Windows.PrefetchStart, Windows.PrefetchEnd) &&
                          InWindow(Maximum, Windows.PrefetchStart, Windows.PrefetchEnd));
            }
            ok(Inside, "%s requirement 0x%I64x-0x%I64x (length 0x%lx) is outside the windows of the bridge\n",
               Descriptor->Type == CmResourceTypePort ? "I/O" : "Memory",
               Minimum, Maximum, Descriptor->u.Generic.Length);
            Checked++;
        }
        List = (PIO_RESOURCE_LIST)&List->Descriptors[List->Count];
    }
    ok(Checked != 0, "No I/O or memory requirement\n");
    ExFreePool(Requirements);
}

START_TEST(IoPciBridgeBarCheck)
{
    PPCI_TEST_DEVICE Adapter;
    BRIDGE_WINDOWS Windows;
    PULONG Bars;
    ULONGLONG Address;
    ULONG Bar, Checked = 0;
    BOOLEAN Inside;

    CollectPciDevices();
    Adapter = FindAdapterBehindBridge(FALSE);
    if (!Adapter)
        return;

    ok(GetBridgeWindows(Adapter->Bus, &Windows), "No bridge to bus %lu\n", Adapter->Bus);
    if (!GetBridgeWindows(Adapter->Bus, &Windows))
        return;

    Bars = Adapter->Config.u.type0.BaseAddresses;
    for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES; Bar++)
    {
        if (Bars[Bar] == 0)
            continue;

        if (Bars[Bar] & PCI_ADDRESS_IO_SPACE)
        {
            Address = Bars[Bar] & PCI_ADDRESS_IO_ADDRESS_MASK;
            Inside = InWindow(Address, Windows.IoStart, Windows.IoEnd);
        }
        else
        {
            Address = Bars[Bar] & PCI_ADDRESS_MEMORY_ADDRESS_MASK;
            if ((Bars[Bar] & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT &&
                Bar + 1 < PCI_TYPE0_ADDRESSES)
            {
                Address |= (ULONGLONG)Bars[Bar + 1] << 32;
            }
            Inside = InWindow(Address, Windows.MemoryStart, Windows.MemoryEnd) ||
                     ((Bars[Bar] & PCI_ADDRESS_MEMORY_PREFETCHABLE) &&
                      InWindow(Address, Windows.PrefetchStart, Windows.PrefetchEnd));
        }

        trace("BAR %lu at 0x%I64x\n", Bar, Address);
        ok(Inside, "BAR %lu of %02lx:%02x.%x at 0x%I64x is outside the windows of its bridge\n",
           Bar, Adapter->Bus, Adapter->Slot.u.bits.DeviceNumber,
           Adapter->Slot.u.bits.FunctionNumber, Address);
        Checked++;

        if (!(Bars[Bar] & PCI_ADDRESS_IO_SPACE) &&
            (Bars[Bar] & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT)
        {
            Bar++;
        }
    }

    ok(Checked != 0, "The adapter has no BAR assigned\n");
    ok(Adapter->Config.Command & (PCI_ENABLE_IO_SPACE | PCI_ENABLE_MEMORY_SPACE),
       "The adapter decodes nothing, command 0x%x\n", Adapter->Config.Command);
}
