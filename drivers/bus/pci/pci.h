#ifndef _PCI_PCH_
#define _PCI_PCH_

#include <ntifs.h>
#include <cmreslist.h>
#include <ntstrsafe.h>
#include <reactos/drivers/acpi/pci_routing.h>
#include <reactos/hal/acpi_pci.h>
#include <ndk/rtltypes.h>
#include <arbiter.h>

#define TAG_PCI '0ICP'

/* Bridge control register (PCI-to-PCI Bridge Architecture 1.2, 3.2.5.18) */
#ifndef PCI_ENABLE_BRIDGE_ISA
#define PCI_ENABLE_BRIDGE_ISA 0x0004
#endif

typedef struct _PCI_DEVICE
{
    // Entry on device list
    LIST_ENTRY ListEntry;
    // Physical Device Object of device
    PDEVICE_OBJECT Pdo;
    // PCI bus number
    ULONG BusNumber;
    // PCI slot number
    PCI_SLOT_NUMBER SlotNumber;
    // PCI configuration data
    PCI_COMMON_CONFIG PciConfig;
    // Enable memory space
    BOOLEAN EnableMemorySpace;
    // Enable I/O space
    BOOLEAN EnableIoSpace;
    // Enable bus master
    BOOLEAN EnableBusMaster;
    // Whether the device is owned by the KD
    BOOLEAN IsDebuggingDevice;
    // Found by the last scan of the bus; a device that is gone is not
    // reported any more, and its PDO is deleted when it gets removed
    BOOLEAN Present;
} PCI_DEVICE, *PPCI_DEVICE;


typedef enum
{
    dsStopped,
    dsStarted,
    dsPaused,
    dsRemoved,
    dsSurpriseRemoved
} PCI_DEVICE_STATE;


typedef struct _COMMON_DEVICE_EXTENSION
{
    // Pointer to device object, this device extension is associated with
    PDEVICE_OBJECT DeviceObject;
    // Wether this device extension is for an FDO or PDO
    BOOLEAN IsFDO;
    // Wether the device is removed
    BOOLEAN Removed;
    // Current device power state for the device
    DEVICE_POWER_STATE DevicePowerState;
} COMMON_DEVICE_EXTENSION, *PCOMMON_DEVICE_EXTENSION;

/* Physical Device Object device extension for a child device */
typedef struct _PDO_DEVICE_EXTENSION
{
    // Common device data
    COMMON_DEVICE_EXTENSION Common;
    // Functional device object
    PDEVICE_OBJECT Fdo;
    // Pointer to PCI Device informations
    PPCI_DEVICE PciDevice;
    // Device ID
    UNICODE_STRING DeviceID;
    // Instance ID
    UNICODE_STRING InstanceID;
    // Hardware IDs
    UNICODE_STRING HardwareIDs;
    // Compatible IDs
    UNICODE_STRING CompatibleIDs;
    // Textual description of device
    UNICODE_STRING DeviceDescription;
    // Textual description of device location
    UNICODE_STRING DeviceLocation;
    // Number of interfaces references
    LONG References;
    // Started and not stopped or removed since: it decodes the resources
    // it was started with
    BOOLEAN Started;
    // The messages it signals instead of its interrupt line, or NULL
    struct _INTERRUPT_CONNECTION_DATA *Messages;
} PDO_DEVICE_EXTENSION, *PPDO_DEVICE_EXTENSION;

/* An address range a bus forwards to its children (a _CRS producer window
 * of an ACPI host bridge, or a window of a PCI-to-PCI bridge) */
typedef struct _PCI_BUS_WINDOW
{
    // CmResourceTypePort or CmResourceTypeMemory
    UCHAR Type;
    // The prefetchable memory window of a bridge, for prefetchable BARs only
    BOOLEAN Prefetchable;
    // First and last bus address of the window
    ULONGLONG Start;
    ULONGLONG End;
} PCI_BUS_WINDOW, *PPCI_BUS_WINDOW;

#define PCI_MAX_BUS_WINDOWS 16

/* The I/O or memory arbiter of the secondary bus of a PCI-to-PCI bridge */
typedef struct _PCI_BUS_ARBITER
{
    ARBITER_INSTANCE Instance;
    BOOLEAN Initialized;
    LONG References;
} PCI_BUS_ARBITER, *PPCI_BUS_ARBITER;

/* Functional Device Object device extension for the PCI driver device object */
typedef struct _FDO_DEVICE_EXTENSION
{
    // Common device data
    COMMON_DEVICE_EXTENSION Common;
    // Entry on device list
    LIST_ENTRY ListEntry;
    // PCI bus number serviced by this FDO
    ULONG BusNumber;
    // Current state of the driver
    PCI_DEVICE_STATE State;
    // Namespace device list
    LIST_ENTRY DeviceListHead;
    // Number of (not removed) devices in device list
    ULONG DeviceListCount;
    // Lock for namespace device list
    KSPIN_LOCK DeviceListLock;
    // Lower device object
    PDEVICE_OBJECT Ldo;
    // Physical device object of the bus: ACPI's for a root bus, ours for
    // the secondary bus of a PCI-to-PCI bridge
    PDEVICE_OBJECT Pdo;
    // ACPI _PRT routing service exported by the parent ACPI host bridge PDO,
    // queried lazily and cached.  Valid only when RoutingValid is TRUE.
    REACTOS_PCI_ROUTING_INTERFACE Routing;
    BOOLEAN RoutingValid;
    BOOLEAN RoutingQueried;
    // Windows the bus forwards; no window known (WindowCount 0) leaves the
    // children's ranges bounded only by their BAR type
    ULONG WindowCount;
    PCI_BUS_WINDOW Windows[PCI_MAX_BUS_WINDOWS];
    // The bridge to this bus forwards only the first 256 ports of each 1K
    // (ISA enable of its bridge control register)
    BOOLEAN IsaBit;
    // Arbiters of the ranges the bridge to this bus forwards; a root bus
    // has none, its children are arbitrated by the parents of the host bridge
    PCI_BUS_ARBITER PortArbiter;
    PCI_BUS_ARBITER MemoryArbiter;
    // Started once: the device list and the bus list entry stay across a
    // stop, when the bus is started again with other windows
    BOOLEAN Initialized;
} FDO_DEVICE_EXTENSION, *PFDO_DEVICE_EXTENSION;


/* Driver extension associated with PCI driver */
typedef struct _PCI_DRIVER_EXTENSION
{
    //
    LIST_ENTRY BusListHead;
    // Lock for namespace bus list
    KSPIN_LOCK BusListLock;
} PCI_DRIVER_EXTENSION, *PPCI_DRIVER_EXTENSION;

typedef union _PCI_TYPE1_CFG_CYCLE_BITS
{
    struct
    {
        ULONG InUse:2;
        ULONG RegisterNumber:6;
        ULONG FunctionNumber:3;
        ULONG DeviceNumber:5;
        ULONG BusNumber:8;
        ULONG Reserved2:8;
    };
    ULONG AsULONG;
} PCI_TYPE1_CFG_CYCLE_BITS, *PPCI_TYPE1_CFG_CYCLE_BITS;

/* We need a global variable to get the driver extension,
 * because at least InterfacePciDevicePresent has no
 * other way to get it... */
extern PPCI_DRIVER_EXTENSION DriverExtension;

extern BOOLEAN HasDebuggingDevice;
extern PCI_TYPE1_CFG_CYCLE_BITS PciDebuggingDevice[2];

BOOLEAN
PciGetDebuggingBarMask(
    _In_ ULONG Bus,
    _In_ ULONG Slot,
    _In_ ULONG Offset,
    _Out_ PULONG Mask);

BOOLEAN
PciIsBridgeOnDebugPath(
    _In_ PPCI_COMMON_CONFIG Config);

/* fdo.c */

NTSTATUS
FdoPnpControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp);

NTSTATUS
FdoPowerControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp);

/* arbiter.c */

NTSTATUS
PciInitializeBusArbiters(
    _Inout_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PCM_RESOURCE_LIST StartResources);

VOID
PciDeleteBusArbiters(
    _Inout_ PFDO_DEVICE_EXTENSION FdoExtension);

NTSTATUS
PciQueryArbiterInterface(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PIO_STACK_LOCATION IrpSp);

/* pci.c */

NTSTATUS
PciCreateDeviceIDString(
    PUNICODE_STRING DeviceID,
    PPCI_DEVICE Device);

NTSTATUS
PciCreateInstanceIDString(
    PUNICODE_STRING InstanceID,
    PPCI_DEVICE Device);

NTSTATUS
PciCreateHardwareIDsString(
    PUNICODE_STRING HardwareIDs,
    PPCI_DEVICE Device);

NTSTATUS
PciCreateCompatibleIDsString(
    PUNICODE_STRING HardwareIDs,
    PPCI_DEVICE Device);

NTSTATUS
PciCreateDeviceDescriptionString(
    PUNICODE_STRING DeviceDescription,
    PPCI_DEVICE Device);

NTSTATUS
PciCreateDeviceLocationString(
    PUNICODE_STRING DeviceLocation,
    PPCI_DEVICE Device);

NTSTATUS
PciDuplicateUnicodeString(
    IN ULONG Flags,
    IN PCUNICODE_STRING SourceString,
    OUT PUNICODE_STRING DestinationString);

/* msi.c */

VOID
PciMsiAddRequirements(
    _In_ PDEVICE_OBJECT Pdo,
    _Inout_ PIO_RESOURCE_REQUIREMENTS_LIST *RequirementsList);

NTSTATUS
PciMsiStart(
    _In_ PDEVICE_OBJECT Pdo,
    _In_ PCM_RESOURCE_LIST Raw,
    _In_opt_ PCM_RESOURCE_LIST Translated);

VOID
PciMsiStop(
    _In_ PDEVICE_OBJECT Pdo);

VOID
PciMsiPowerUp(
    _In_ PDEVICE_OBJECT Pdo);

/* pdo.c */

NTSTATUS
PdoPnpControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp);

NTSTATUS
PdoPowerControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp);

NTSTATUS
PciFdoAcquireRoutingInterface(
    PFDO_DEVICE_EXTENSION FdoExtension);


CODE_SEG("INIT")
NTSTATUS
NTAPI
DriverEntry(
    IN PDRIVER_OBJECT DriverObject,
    IN PUNICODE_STRING RegistryPath);

#endif /* _PCI_PCH_ */
