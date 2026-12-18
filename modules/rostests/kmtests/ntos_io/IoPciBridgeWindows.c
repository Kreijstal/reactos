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
 *
 * The second part is about the windows themselves. IoPciBridgeReserved
 * checks that the bridge holds its windows as resources, so that nothing
 * else on its bus can be placed in them. The user-mode part then disables
 * the bridge, IoPciBridgeClose closes its windows as firmware that did not
 * program the bridge would leave them, sets its ISA enable bit and clears the
 * BARs of the devices behind it; the bridge is enabled again and
 * IoPciBridgeReopened checks that pci.sys opened windows big enough for
 * them, and placed their I/O BARs only where an ISA-enabled bridge forwards
 * them (the first 256 ports of each 1K).
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

#define MAX_PCI_DEVICES 128

/* Bridge control register (PCI-to-PCI Bridge Architecture 1.2, 3.2.5.18) */
#define PCI_ENABLE_BRIDGE_ISA 0x0004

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

/* The e1000 network adapter behind a bridge; with Disabled, without a driver */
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
            Devices[i].Config.VendorID != 0x8086 ||
            Devices[i].Config.DeviceID != 0x100E)
        {
            continue;
        }
        if (Disabled && Devices[i].Pdo->AttachedDevice != NULL)
            continue;
        Found = &Devices[i];
        Count++;
    }

    ok(Count == 1, "%lu e1000 adapters behind a bridge%s, need one\n",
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

/* PART 2: THE WINDOWS OF THE BRIDGE ****************************************/

/* The bridge to the secondary bus of the e1000 behind a bridge */
static
PPCI_TEST_DEVICE
FindBridge(VOID)
{
    PPCI_TEST_DEVICE Adapter;
    ULONG i;

    Adapter = FindAdapterBehindBridge(FALSE);
    if (!Adapter)
        return NULL;

    for (i = 0; i < DeviceCount; i++)
    {
        if (PCI_CONFIGURATION_TYPE(&Devices[i].Config) == PCI_BRIDGE_TYPE &&
            Devices[i].Config.u.type1.SecondaryBus == Adapter->Bus)
        {
            return &Devices[i];
        }
    }

    ok(FALSE, "No bridge to bus %lu\n", Adapter->Bus);
    return NULL;
}

/* The single bridge the test runs with; no driver needed for its devices */
static
PPCI_TEST_DEVICE
FindOnlyBridge(VOID)
{
    PPCI_TEST_DEVICE Found = NULL;
    ULONG i, Count = 0;

    for (i = 0; i < DeviceCount; i++)
    {
        if (PCI_CONFIGURATION_TYPE(&Devices[i].Config) == PCI_BRIDGE_TYPE &&
            Devices[i].Config.BaseClass == PCI_CLASS_BRIDGE_DEV &&
            Devices[i].Config.SubClass == PCI_SUBCLASS_BR_PCI_TO_PCI)
        {
            Found = &Devices[i];
            Count++;
        }
    }

    ok(Count == 1, "%lu PCI-to-PCI bridges, need one\n", Count);
    return (Count == 1) ? Found : NULL;
}

static
PCM_RESOURCE_LIST
QueryResources(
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
    IoStack->MinorFunction = IRP_MN_QUERY_RESOURCES;

    Status = IoCallDriver(Pdo, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    ok_eq_hex(Status, STATUS_SUCCESS);
    return NT_SUCCESS(Status) ? (PCM_RESOURCE_LIST)IoStatus.Information : NULL;
}

/* Whether a function on Bus has a BAR overlapping Start..End of memory */
static
BOOLEAN
BarOverlaps(
    _In_ ULONG Bus,
    _In_ ULONGLONG Start,
    _In_ ULONGLONG End)
{
    PCI_COMMON_CONFIG Config;
    PCI_SLOT_NUMBER Slot;
    ULONG Device, Bar;
    ULONGLONG Address;

    Slot.u.AsULONG = 0;
    for (Device = 0; Device < PCI_MAX_DEVICES; Device++)
    {
        Slot.u.bits.DeviceNumber = Device;
        if (HalGetBusData(PCIConfiguration, Bus, Slot.u.AsULONG, &Config,
                          PCI_COMMON_HDR_LENGTH) != PCI_COMMON_HDR_LENGTH ||
            Config.VendorID == PCI_INVALID_VENDORID || Config.VendorID == 0 ||
            PCI_CONFIGURATION_TYPE(&Config) != PCI_DEVICE_TYPE)
        {
            continue;
        }
        for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES; Bar++)
        {
            if (Config.u.type0.BaseAddresses[Bar] & PCI_ADDRESS_IO_SPACE)
                continue;
            Address = Config.u.type0.BaseAddresses[Bar] & PCI_ADDRESS_MEMORY_ADDRESS_MASK;
            /* Every BAR is smaller than 1 MB here */
            if (Address != 0 && Address <= End && Address + 0x100000 > Start)
                return TRUE;
        }
    }
    return FALSE;
}

START_TEST(IoPciBridgeReserved)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    PCM_RESOURCE_LIST Resources;
    PPCI_TEST_DEVICE Bridge;
    BRIDGE_WINDOWS Windows;
    CM_RESOURCE_LIST Claim;
    BOOLEAN IoFound = FALSE, MemoryFound = FALSE, Conflict;
    ULONGLONG Page;
    NTSTATUS Status;
    ULONG i;

    CollectPciDevices();
    Bridge = FindBridge();
    if (!Bridge)
        return;
    if (!GetBridgeWindows(Bridge->Config.u.type1.SecondaryBus, &Windows))
        return;

    /* The bridge's boot configuration holds its windows, as window decodes */
    Resources = QueryResources(Bridge->Pdo);
    ok(Resources != NULL, "The bridge reports no resources\n");
    if (Resources)
    {
        for (i = 0; i < Resources->List[0].PartialResourceList.Count; i++)
        {
            Descriptor = &Resources->List[0].PartialResourceList.PartialDescriptors[i];
            if (Descriptor->Type == CmResourceTypePort &&
                (Descriptor->Flags & CM_RESOURCE_PORT_WINDOW_DECODE))
            {
                ok_eq_ulonglong((ULONGLONG)Descriptor->u.Port.Start.QuadPart, Windows.IoStart);
                ok_eq_ulonglong(Descriptor->u.Port.Length, Windows.IoEnd - Windows.IoStart + 1);
                IoFound = TRUE;
            }
            else if (Descriptor->Type == CmResourceTypeMemory &&
                     (Descriptor->Flags & CM_RESOURCE_MEMORY_WINDOW_DECODE) &&
                     !(Descriptor->Flags & CM_RESOURCE_MEMORY_PREFETCHABLE))
            {
                ok_eq_ulonglong((ULONGLONG)Descriptor->u.Memory.Start.QuadPart, Windows.MemoryStart);
                ok_eq_ulonglong(Descriptor->u.Memory.Length, Windows.MemoryEnd - Windows.MemoryStart + 1);
                MemoryFound = TRUE;
            }
        }
        ExFreePool(Resources);
    }
    ok(IoFound, "The I/O window 0x%I64x-0x%I64x is no resource of the bridge\n",
       Windows.IoStart, Windows.IoEnd);
    ok(MemoryFound, "The memory window 0x%I64x-0x%I64x is no resource of the bridge\n",
       Windows.MemoryStart, Windows.MemoryEnd);

    /* Nothing on the bridge's own bus may take a page of the window, even
     * one no device behind the bridge uses */
    for (Page = (Windows.MemoryEnd & ~0xFFFULL); Page >= Windows.MemoryStart; Page -= 0x1000)
    {
        if (!BarOverlaps(Bridge->Config.u.type1.SecondaryBus, Page, Page + 0xFFF))
            break;
    }
    ok(Page >= Windows.MemoryStart, "No free page in the memory window\n");
    if (Page < Windows.MemoryStart)
        return;

    RtlZeroMemory(&Claim, sizeof(Claim));
    Claim.Count = 1;
    Claim.List[0].InterfaceType = PCIBus;
    Claim.List[0].BusNumber = Bridge->Bus;
    Claim.List[0].PartialResourceList.Version = 1;
    Claim.List[0].PartialResourceList.Revision = 1;
    Claim.List[0].PartialResourceList.Count = 1;
    Descriptor = &Claim.List[0].PartialResourceList.PartialDescriptors[0];
    Descriptor->Type = CmResourceTypeMemory;
    Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
    Descriptor->Flags = CM_RESOURCE_MEMORY_READ_WRITE;
    Descriptor->u.Memory.Start.QuadPart = Page;
    Descriptor->u.Memory.Length = 0x1000;

    Conflict = FALSE;
    Status = IoReportResourceForDetection(KmtDriverObject, &Claim, sizeof(Claim),
                                          NULL, NULL, 0, &Conflict);
    ok(Conflict, "Memory 0x%I64x in the bridge's window was free for another device (0x%lx)\n",
       Page, Status);
    ok_eq_hex(Status, STATUS_CONFLICTING_ADDRESSES);
    if (NT_SUCCESS(Status))
    {
        Status = IoReportResourceForDetection(KmtDriverObject, NULL, 0, NULL, NULL, 0, &Conflict);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }
}

/* Runs with the bridge disabled: leaves it as firmware that did not program
 * it would, with its ISA enable set */
START_TEST(IoPciBridgeClose)
{
    PCI_COMMON_CONFIG Config;
    PPCI_TEST_DEVICE Bridge;
    PCI_SLOT_NUMBER Slot;
    ULONG Device, Bar, Zero = 0, Bus;
    USHORT Command;

    CollectPciDevices();
    Bridge = FindOnlyBridge();
    if (!Bridge)
        return;
    Bus = Bridge->Config.u.type1.SecondaryBus;

    /* The devices behind it: decoding off, BARs never programmed */
    Slot.u.AsULONG = 0;
    for (Device = 0; Device < PCI_MAX_DEVICES; Device++)
    {
        Slot.u.bits.DeviceNumber = Device;
        if (HalGetBusData(PCIConfiguration, Bus, Slot.u.AsULONG, &Config,
                          PCI_COMMON_HDR_LENGTH) != PCI_COMMON_HDR_LENGTH ||
            Config.VendorID == PCI_INVALID_VENDORID || Config.VendorID == 0 ||
            PCI_CONFIGURATION_TYPE(&Config) != PCI_DEVICE_TYPE)
        {
            continue;
        }
        Command = Config.Command & ~(PCI_ENABLE_IO_SPACE | PCI_ENABLE_MEMORY_SPACE |
                                     PCI_ENABLE_BUS_MASTER);
        HalSetBusDataByOffset(PCIConfiguration, Bus, Slot.u.AsULONG, &Command,
                              FIELD_OFFSET(PCI_COMMON_CONFIG, Command), sizeof(Command));
        for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES; Bar++)
        {
            HalSetBusDataByOffset(PCIConfiguration, Bus, Slot.u.AsULONG, &Zero,
                                  FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.BaseAddresses[Bar]),
                                  sizeof(Zero));
        }
        trace("Cleared %02lx:%02lx.0 %04x:%04x\n", Bus, Device, Config.VendorID, Config.DeviceID);
    }

    /* The bridge: windows closed (base above limit), ISA enable set */
    Config = Bridge->Config;
    Config.u.type1.IOBase = (Config.u.type1.IOBase & 0x0F) | 0xF0;
    Config.u.type1.IOLimit &= 0x0F;
    Config.u.type1.IOBaseUpper16 = 0;
    Config.u.type1.IOLimitUpper16 = 0;
    Config.u.type1.MemoryBase = 0xFFF0;
    Config.u.type1.MemoryLimit = 0;
    Config.u.type1.PrefetchBase = (Config.u.type1.PrefetchBase & 0x0F) | 0xFFF0;
    Config.u.type1.PrefetchLimit &= 0x0F;
    Config.u.type1.PrefetchBaseUpper32 = 0;
    Config.u.type1.PrefetchLimitUpper32 = 0;
    Config.u.type1.BridgeControl |= PCI_ENABLE_BRIDGE_ISA;
    HalSetBusDataByOffset(PCIConfiguration, Bridge->Bus, Bridge->Slot.u.AsULONG,
                          &Config.u.type1.IOBase,
                          FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.IOBase), 2);
    HalSetBusDataByOffset(PCIConfiguration, Bridge->Bus, Bridge->Slot.u.AsULONG,
                          &Config.u.type1.MemoryBase,
                          FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.MemoryBase),
                          FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.CapabilitiesPtr) -
                          FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.MemoryBase));
    HalSetBusDataByOffset(PCIConfiguration, Bridge->Bus, Bridge->Slot.u.AsULONG,
                          &Config.u.type1.BridgeControl,
                          FIELD_OFFSET(PCI_COMMON_CONFIG, u.type1.BridgeControl),
                          sizeof(USHORT));
}

START_TEST(IoPciBridgeReopened)
{
    PCI_COMMON_CONFIG Config;
    PPCI_TEST_DEVICE Bridge;
    BRIDGE_WINDOWS Windows;
    PCI_SLOT_NUMBER Slot;
    ULONG Device, Bar, Bus, Mask, Length, Checked = 0, Ports = 0;
    ULONGLONG Address;
    BOOLEAN Inside;

    CollectPciDevices();
    Bridge = FindOnlyBridge();
    if (!Bridge)
        return;
    Bus = Bridge->Config.u.type1.SecondaryBus;
    ok(Bridge->Config.u.type1.BridgeControl & PCI_ENABLE_BRIDGE_ISA,
       "The ISA enable of the bridge was lost, bridge control 0x%x\n",
       Bridge->Config.u.type1.BridgeControl);
    if (!GetBridgeWindows(Bus, &Windows))
        return;
    ok(Windows.IoStart <= Windows.IoEnd, "The I/O window is closed\n");
    ok(Windows.MemoryStart <= Windows.MemoryEnd, "The memory window is closed\n");
    ok(Bridge->Config.Command & PCI_ENABLE_MEMORY_SPACE, "The bridge forwards no memory, command 0x%x\n",
       Bridge->Config.Command);
    ok(Bridge->Config.Command & PCI_ENABLE_IO_SPACE, "The bridge forwards no I/O, command 0x%x\n",
       Bridge->Config.Command);

    Slot.u.AsULONG = 0;
    for (Device = 0; Device < PCI_MAX_DEVICES; Device++)
    {
        Slot.u.bits.DeviceNumber = Device;
        if (HalGetBusData(PCIConfiguration, Bus, Slot.u.AsULONG, &Config,
                          PCI_COMMON_HDR_LENGTH) != PCI_COMMON_HDR_LENGTH ||
            Config.VendorID == PCI_INVALID_VENDORID || Config.VendorID == 0 ||
            PCI_CONFIGURATION_TYPE(&Config) != PCI_DEVICE_TYPE)
        {
            continue;
        }

        for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES; Bar++)
        {
            ULONG Original = Config.u.type0.BaseAddresses[Bar], AllOnes = MAXULONG;
            ULONG Offset = FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.BaseAddresses[Bar]);

            if (Original == 0)
                continue;

            /* The size of the BAR */
            HalSetBusDataByOffset(PCIConfiguration, Bus, Slot.u.AsULONG, &AllOnes, Offset, sizeof(ULONG));
            HalGetBusDataByOffset(PCIConfiguration, Bus, Slot.u.AsULONG, &Mask, Offset, sizeof(ULONG));
            HalSetBusDataByOffset(PCIConfiguration, Bus, Slot.u.AsULONG, &Original, Offset, sizeof(ULONG));

            if (Original & PCI_ADDRESS_IO_SPACE)
            {
                Mask &= PCI_ADDRESS_IO_ADDRESS_MASK & 0xFFFF;
                Length = Mask & ~(Mask - 1);
                Address = Original & PCI_ADDRESS_IO_ADDRESS_MASK;
                Inside = InWindow(Address, Windows.IoStart, Windows.IoEnd) &&
                         InWindow(Address + Length - 1, Windows.IoStart, Windows.IoEnd);
                ok((Address & 0x300) == 0 && ((Address + Length - 1) & 0x300) == 0,
                   "I/O BAR %lu of %02lx:%02lx.0 at 0x%I64x (0x%lx) is where an ISA bridge does not forward\n",
                   Bar, Bus, Device, Address, Length);
                Ports++;
            }
            else
            {
                Mask &= PCI_ADDRESS_MEMORY_ADDRESS_MASK;
                Length = Mask & ~(Mask - 1);
                Address = Original & PCI_ADDRESS_MEMORY_ADDRESS_MASK;
                if ((Original & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT)
                {
                    Bar++;
                    Address |= (ULONGLONG)Config.u.type0.BaseAddresses[Bar] << 32;
                }
                Inside = InWindow(Address, Windows.MemoryStart, Windows.MemoryEnd) ||
                         ((Original & PCI_ADDRESS_MEMORY_PREFETCHABLE) &&
                          InWindow(Address, Windows.PrefetchStart, Windows.PrefetchEnd));
            }

            trace("%02lx:%02lx.0 BAR %lu at 0x%I64x (0x%lx)\n", Bus, Device, Bar, Address, Length);
            ok(Inside, "BAR %lu of %02lx:%02lx.0 at 0x%I64x is outside the windows of its bridge\n",
               Bar, Bus, Device, Address);
            Checked++;
        }
        ok(Config.Command & (PCI_ENABLE_IO_SPACE | PCI_ENABLE_MEMORY_SPACE),
           "%02lx:%02lx.0 decodes nothing, command 0x%x\n", Bus, Device, Config.Command);
    }

    ok(Checked != 0, "No BAR assigned behind the bridge\n");
    ok(Ports >= 2, "%lu I/O BARs behind the bridge, the test needs two\n", Ports);
}
