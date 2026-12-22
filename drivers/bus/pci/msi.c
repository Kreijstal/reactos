/*
 * PROJECT:     ReactOS PCI Bus Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Message signaled interrupts (MSI and MSI-X)
 * COPYRIGHT:   Copyright 2026 ReactOS Project
 */

/*
 * A function that can signal messages asks for them next to its interrupt line,
 * if its driver opted in (MSISupported) or if it has no line. The interrupt
 * translator of the ACPI bus gives the messages their vectors. When the function
 * starts, its capability is programmed with them, and the vectors are published
 * as the interrupt connection data of the device, which IoConnectInterruptEx
 * connects from.
 */

#include "pci.h"

#include <devpropdef.h>
#include <ndk/haltypes.h>
#include <ndk/halfuncs.h>

#define NDEBUG
#include <debug.h>

#define PCI_CAP_MSI                 0x05
#define PCI_CAP_MSIX                0x11

#define MSI_CONTROL                 0x02
#define MSI_CONTROL_ENABLE          0x0001
#define MSI_CONTROL_CAPABLE(c)      (((c) >> 1) & 7)
#define MSI_CONTROL_COUNT_MASK      0x0070
#define MSI_CONTROL_COUNT_SHIFT     4
#define MSI_CONTROL_64BIT           0x0080
#define MSI_CONTROL_MASKING         0x0100
#define MSI_ADDRESS                 0x04

#define MSIX_CONTROL_SIZE_MASK      0x07FF
#define MSIX_CONTROL_MASK_ALL       0x4000
#define MSIX_CONTROL_ENABLE         0x8000
#define MSIX_TABLE                  0x04
#define MSIX_BAR_MASK               0x00000007
#define MSIX_ENTRY_MASKED           0x00000001

/* The HAL hands out runs of up to this many vectors */
#define PCI_MAX_MSI_MESSAGES        16
/* Every message takes a vector, so a large MSI-X table is not filled */
#define PCI_MAX_MSIX_MESSAGES       16

typedef struct _MSIX_ENTRY
{
    ULONG AddressLow;
    ULONG AddressHigh;
    ULONG Data;
    ULONG Control;
} MSIX_ENTRY, *PMSIX_ENTRY;

/* The same property acpi.sys publishes the interrupts of a device under on Windows */
static const DEVPROPKEY InterruptConnectionDataKey =
{
    { 0xF0E20F09, 0xD97A, 0x49A9, { 0x80, 0x46, 0xBB, 0x6E, 0x22, 0xE6, 0xBB, 0x2E } },
    2
};

static
VOID
MsiRead(
    _In_ PPCI_DEVICE Device,
    _In_ ULONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length)
{
    RtlFillMemory(Buffer, Length, 0xFF);
    HalGetBusDataByOffset(PCIConfiguration, Device->BusNumber,
                          Device->SlotNumber.u.AsULONG, Buffer, Offset, Length);
}

static
VOID
MsiWrite(
    _In_ PPCI_DEVICE Device,
    _In_ ULONG Offset,
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length)
{
    HalSetBusDataByOffset(PCIConfiguration, Device->BusNumber,
                          Device->SlotNumber.u.AsULONG, Buffer, Offset, Length);
}

static
UCHAR
MsiFindCapability(
    _In_ PPCI_DEVICE Device,
    _In_ UCHAR Id)
{
    USHORT Status, Header;
    UCHAR Offset;
    ULONG Steps;

    if (PCI_CONFIGURATION_TYPE(&Device->PciConfig) != PCI_DEVICE_TYPE)
        return 0;

    MsiRead(Device, FIELD_OFFSET(PCI_COMMON_CONFIG, Status), &Status, sizeof(Status));
    if (Status == 0xFFFF || !(Status & PCI_STATUS_CAPABILITIES_LIST))
        return 0;

    MsiRead(Device, FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.CapabilitiesPtr), &Offset, sizeof(Offset));

    /* The list of a broken function may loop */
    for (Steps = 0; Steps < 48; Steps++)
    {
        Offset &= ~3;
        if (Offset < PCI_COMMON_HDR_LENGTH)
            break;

        MsiRead(Device, Offset, &Header, sizeof(Header));
        if (Header == 0xFFFF)
            break;
        if ((UCHAR)Header == Id)
            return Offset;

        Offset = (UCHAR)(Header >> 8);
    }

    return 0;
}

/* Reads a value of the interrupt policy the INF of the driver sets */
static
BOOLEAN
MsiReadPolicy(
    _In_ PDEVICE_OBJECT Pdo,
    _In_ PCWSTR ValueName,
    _Out_ PULONG Value)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(
        L"Interrupt Management\\MessageSignaledInterruptProperties");
    UCHAR Buffer[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION Information = (PVOID)Buffer;
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE DeviceKey, PolicyKey;
    NTSTATUS Status;
    ULONG Length;

    Status = IoOpenDeviceRegistryKey(Pdo, PLUGPLAY_REGKEY_DEVICE, KEY_READ, &DeviceKey);
    if (!NT_SUCCESS(Status))
        return FALSE;

    InitializeObjectAttributes(&ObjectAttributes, &Name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, DeviceKey, NULL);
    Status = ZwOpenKey(&PolicyKey, KEY_READ, &ObjectAttributes);
    ZwClose(DeviceKey);
    if (!NT_SUCCESS(Status))
        return FALSE;

    RtlInitUnicodeString(&Name, ValueName);
    Status = ZwQueryValueKey(PolicyKey, &Name, KeyValuePartialInformation,
                             Information, sizeof(Buffer), &Length);
    ZwClose(PolicyKey);
    if (!NT_SUCCESS(Status) || Information->Type != REG_DWORD ||
        Information->DataLength != sizeof(ULONG))
    {
        return FALSE;
    }

    RtlCopyMemory(Value, Information->Data, sizeof(ULONG));
    return TRUE;
}

/* Returns how many messages to ask for, 0 if the function only uses its line */
static
ULONG
MsiMessageCount(
    _In_ PDEVICE_OBJECT Pdo,
    _In_ BOOLEAN HasLine,
    _Out_ PBOOLEAN IsMsiX)
{
    PPDO_DEVICE_EXTENSION DeviceExtension = Pdo->DeviceExtension;
    PPCI_DEVICE Device = DeviceExtension->PciDevice;
    ULONG Count, Value;
    USHORT Control;
    UCHAR Offset;

    *IsMsiX = FALSE;

    Offset = MsiFindCapability(Device, PCI_CAP_MSIX);
    if (Offset != 0)
    {
        *IsMsiX = TRUE;
        MsiRead(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));
        Count = min((Control & MSIX_CONTROL_SIZE_MASK) + 1, PCI_MAX_MSIX_MESSAGES);
    }
    else
    {
        Offset = MsiFindCapability(Device, PCI_CAP_MSI);
        if (Offset == 0)
            return 0;

        MsiRead(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));
        Count = min(1UL << MSI_CONTROL_CAPABLE(Control), PCI_MAX_MSI_MESSAGES);
    }

    /* A driver that gets a line without messages has to opt in to them */
    if (HasLine && (!MsiReadPolicy(Pdo, L"MSISupported", &Value) || Value == 0))
        return 0;

    if (MsiReadPolicy(Pdo, L"MessageNumberLimit", &Value))
        Count = min(Count, Value);

    return Count;
}

static
VOID
MsiFillRequirement(
    _Out_ PIO_RESOURCE_DESCRIPTOR Descriptor,
    _In_ ULONG Count)
{
    RtlZeroMemory(Descriptor, sizeof(*Descriptor));
    Descriptor->Type = CmResourceTypeInterrupt;
    Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
    Descriptor->Flags = CM_RESOURCE_INTERRUPT_LATCHED | CM_RESOURCE_INTERRUPT_MESSAGE;
    Descriptor->u.Interrupt.MinimumVector = CM_RESOURCE_INTERRUPT_MESSAGE_TOKEN - Count + 1;
    Descriptor->u.Interrupt.MaximumVector = CM_RESOURCE_INTERRUPT_MESSAGE_TOKEN;
}

/**
 * @brief
 * Asks for the messages of a function in its requirements list.
 *
 * @param[in,out] RequirementsList
 * The single configuration of the function. A configuration with its messages is
 * put before it: a descriptor for each message of MSI-X, or one for the run of
 * MSI. The one with the interrupt line stays as the fallback, or a single message
 * if the function has no line. They are not alternatives in one configuration,
 * since an arbiter tries the ranges of its allocation order first.
 */
VOID
PciMsiAddRequirements(
    _In_ PDEVICE_OBJECT Pdo,
    _Inout_ PIO_RESOURCE_REQUIREMENTS_LIST *RequirementsList)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Old = *RequirementsList, New;
    PIO_RESOURCE_LIST Source = &Old->List[0], List;
    PIO_RESOURCE_DESCRIPTOR Descriptor;
    ULONG Index, Count, Size, Others = 0;
    BOOLEAN IsMsiX, HasLine = FALSE;

    PAGED_CODE();

    for (Index = 0; Index < Source->Count; Index++)
    {
        if (Source->Descriptors[Index].Type == CmResourceTypeInterrupt)
            HasLine = TRUE;
        else
            Others++;
    }

    Count = MsiMessageCount(Pdo, HasLine, &IsMsiX);
    if (Count == 0)
        return;

    Size = FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List[0].Descriptors) +
           (Others + Count) * sizeof(IO_RESOURCE_DESCRIPTOR) +
           FIELD_OFFSET(IO_RESOURCE_LIST, Descriptors) +
           (Source->Count + 1) * sizeof(IO_RESOURCE_DESCRIPTOR);

    /* The device still works with its line */
    New = ExAllocatePoolWithTag(PagedPool, Size, TAG_PCI);
    if (New == NULL)
        return;

    RtlZeroMemory(New, Size);
    RtlCopyMemory(New, Old, FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List));
    New->AlternativeLists = 1;

    /* The messages */
    List = &New->List[0];
    List->Version = 1;
    List->Revision = 1;
    Descriptor = List->Descriptors;
    for (Index = 0; Index < Source->Count; Index++)
    {
        if (Source->Descriptors[Index].Type != CmResourceTypeInterrupt)
            *Descriptor++ = Source->Descriptors[Index];
    }

    if (IsMsiX)
    {
        for (Index = 0; Index < Count; Index++)
            MsiFillRequirement(Descriptor++, 1);
    }
    else
    {
        MsiFillRequirement(Descriptor++, Count);
    }
    List->Count = (ULONG)(Descriptor - List->Descriptors);

    /* The fallback */
    if (HasLine || Count > 1)
    {
        New->AlternativeLists++;
        List = (PIO_RESOURCE_LIST)Descriptor;
        List->Version = 1;
        List->Revision = 1;
        RtlCopyMemory(List->Descriptors, Source->Descriptors,
                      Source->Count * sizeof(IO_RESOURCE_DESCRIPTOR));
        Descriptor = &List->Descriptors[Source->Count];
        if (!HasLine)
            MsiFillRequirement(Descriptor++, 1);
        List->Count = (ULONG)(Descriptor - List->Descriptors);
    }

    New->ListSize = (ULONG)((PUCHAR)Descriptor - (PUCHAR)New);

    ExFreePoolWithTag(Old, TAG_PCI);
    *RequirementsList = New;
}

/* The address of the MSI-X table, from the BAR the function decodes now */
static
BOOLEAN
MsiXTableAddress(
    _In_ PPCI_DEVICE Device,
    _In_ UCHAR Capability,
    _Out_ PPHYSICAL_ADDRESS Address)
{
    ULONG Table, Bar, Low, High = 0;

    MsiRead(Device, Capability + MSIX_TABLE, &Table, sizeof(Table));
    Bar = Table & MSIX_BAR_MASK;
    if (Bar >= PCI_TYPE0_ADDRESSES)
        return FALSE;

    MsiRead(Device, FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.BaseAddresses[Bar]), &Low, sizeof(Low));
    if (Low & PCI_ADDRESS_IO_SPACE)
        return FALSE;

    if ((Low & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT)
    {
        if (Bar + 1 >= PCI_TYPE0_ADDRESSES)
            return FALSE;
        MsiRead(Device, FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.BaseAddresses[Bar + 1]),
                &High, sizeof(High));
    }

    Address->LowPart = Low & PCI_ADDRESS_MEMORY_ADDRESS_MASK;
    Address->HighPart = High;
    if (Address->QuadPart == 0)
        return FALSE;

    Address->QuadPart += Table & ~MSIX_BAR_MASK;
    return TRUE;
}

/* Turns off both capabilities, whoever enabled them */
static
VOID
MsiDisable(
    _In_ PPCI_DEVICE Device)
{
    USHORT Control;
    UCHAR Offset;

    Offset = MsiFindCapability(Device, PCI_CAP_MSIX);
    if (Offset != 0)
    {
        MsiRead(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));
        if (Control & MSIX_CONTROL_ENABLE)
        {
            Control &= ~MSIX_CONTROL_ENABLE;
            MsiWrite(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));
        }
    }

    Offset = MsiFindCapability(Device, PCI_CAP_MSI);
    if (Offset != 0)
    {
        MsiRead(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));
        if (Control & MSI_CONTROL_ENABLE)
        {
            Control &= ~MSI_CONTROL_ENABLE;
            MsiWrite(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));
        }
    }
}

static
VOID
MsiSetLineDisable(
    _In_ PPCI_DEVICE Device,
    _In_ BOOLEAN Disable)
{
    USHORT Command, Wanted;

    MsiRead(Device, FIELD_OFFSET(PCI_COMMON_CONFIG, Command), &Command, sizeof(Command));
    Wanted = Disable ? (Command | PCI_DISABLE_LEVEL_INTERRUPT)
                     : (Command & ~PCI_DISABLE_LEVEL_INTERRUPT);
    if (Wanted != Command)
        MsiWrite(Device, FIELD_OFFSET(PCI_COMMON_CONFIG, Command), &Wanted, sizeof(Wanted));
}

/* The one address and data of MSI; the function adds the message number to the data */
static
NTSTATUS
MsiProgram(
    _In_ PPCI_DEVICE Device,
    _In_ UCHAR Offset,
    _In_ PINTERRUPT_CONNECTION_DATA Messages)
{
    PINTERRUPT_VECTOR_DATA First = &Messages->Vectors[0];
    ULONG Shift, Mask, DataOffset = MSI_ADDRESS + sizeof(ULONG);
    USHORT Control, Data = (USHORT)First->XapicMessage.DataPayload;

    MsiRead(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));
    Control &= ~MSI_CONTROL_ENABLE;
    MsiWrite(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));

    /* A power of two of messages is enabled */
    for (Shift = 0; (2UL << Shift) <= Messages->Count; Shift++)
        NOTHING;

    MsiWrite(Device, Offset + MSI_ADDRESS, &First->XapicMessage.Address.LowPart, sizeof(ULONG));
    if (Control & MSI_CONTROL_64BIT)
    {
        MsiWrite(Device, Offset + DataOffset, &First->XapicMessage.Address.HighPart, sizeof(ULONG));
        DataOffset += sizeof(ULONG);
    }
    MsiWrite(Device, Offset + DataOffset, &Data, sizeof(Data));

    if (Control & MSI_CONTROL_MASKING)
    {
        Mask = 0;
        MsiWrite(Device, Offset + DataOffset + sizeof(ULONG), &Mask, sizeof(Mask));
    }

    Control &= ~MSI_CONTROL_COUNT_MASK;
    Control |= (USHORT)(Shift << MSI_CONTROL_COUNT_SHIFT) | MSI_CONTROL_ENABLE;
    MsiWrite(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));
    return STATUS_SUCCESS;
}

/* A table entry for each message; the entries that got none signal the first one */
static
NTSTATUS
MsiXProgram(
    _In_ PPCI_DEVICE Device,
    _In_ UCHAR Offset,
    _In_ PINTERRUPT_CONNECTION_DATA Messages)
{
    PHYSICAL_ADDRESS Address;
    PMSIX_ENTRY Table;
    ULONG Index, Entries, Value;
    USHORT Control;

    if (!MsiXTableAddress(Device, Offset, &Address))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    MsiRead(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));
    Entries = (Control & MSIX_CONTROL_SIZE_MASK) + 1;

    Table = MmMapIoSpace(Address, Entries * sizeof(*Table), MmNonCached);
    if (Table == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Control |= MSIX_CONTROL_MASK_ALL | MSIX_CONTROL_ENABLE;
    MsiWrite(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));

    for (Index = 0; Index < Entries; Index++)
    {
        PINTERRUPT_VECTOR_DATA Message = &Messages->Vectors[(Index < Messages->Count) ? Index : 0];

        WRITE_REGISTER_ULONG(&Table[Index].AddressLow, Message->XapicMessage.Address.LowPart);
        WRITE_REGISTER_ULONG(&Table[Index].AddressHigh, (ULONG)Message->XapicMessage.Address.HighPart);
        WRITE_REGISTER_ULONG(&Table[Index].Data, Message->XapicMessage.DataPayload);
        Value = READ_REGISTER_ULONG(&Table[Index].Control);
        WRITE_REGISTER_ULONG(&Table[Index].Control, Value & ~MSIX_ENTRY_MASKED);
    }

    MmUnmapIoSpace(Table, Entries * sizeof(*Table));

    Control &= ~MSIX_CONTROL_MASK_ALL;
    MsiWrite(Device, Offset + MSI_CONTROL, &Control, sizeof(Control));
    return STATUS_SUCCESS;
}

static
NTSTATUS
MsiProgramMessages(
    _In_ PPCI_DEVICE Device,
    _In_ PINTERRUPT_CONNECTION_DATA Messages)
{
    NTSTATUS Status;
    UCHAR Offset;

    MsiDisable(Device);

    /* The same choice as MsiMessageCount */
    Offset = MsiFindCapability(Device, PCI_CAP_MSIX);
    if (Offset != 0)
    {
        Status = MsiXProgram(Device, Offset, Messages);
    }
    else
    {
        Offset = MsiFindCapability(Device, PCI_CAP_MSI);
        Status = (Offset != 0) ? MsiProgram(Device, Offset, Messages) : STATUS_NOT_SUPPORTED;
    }

    if (NT_SUCCESS(Status))
        MsiSetLineDisable(Device, TRUE);

    return Status;
}

/* Has the HAL build the address and the data that raise a vector on some processors */
static
NTSTATUS
MsiRouteMessage(
    _In_ ULONG Vector,
    _In_ KAFFINITY Processors,
    _Out_ PINTERRUPT_VECTOR_DATA Message)
{
#if defined(_M_IX86) || defined(_M_AMD64)
    HAL_MESSAGE_SIGNAL_TARGET_REQUEST Request;
    INTERRUPT_CONNECTION_DATA Routed;
    NTSTATUS Status;

    RtlZeroMemory(&Request, sizeof(Request));
    Request.InterruptTargetType = TargetApic;
    Request.ApicTarget.InterruptVector = Vector;
#if (NTDDI_VERSION >= NTDDI_WIN7)
    Request.ApicTarget.TargetProcessors.Mask = Processors;
#else
    Request.ApicTarget.TargetProcessors = Processors;
#endif
    Request.ApicTarget.ApicDestinationMode = (Processors & (Processors - 1)) ?
                                             ApicDestinationModeLogicalFlat :
                                             ApicDestinationModePhysical;

    RtlZeroMemory(&Routed, sizeof(Routed));
    Status = HalGetMessageRoutingInfo(&Request, &Routed);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Routed.Vectors[0].Type != InterruptTypeXapicMessage)
        return STATUS_NOT_SUPPORTED;

    *Message = Routed.Vectors[0];
    return STATUS_SUCCESS;
#else
    return STATUS_NOT_SUPPORTED;
#endif
}

/**
 * @brief
 * Programs the interrupt a function was started with. Called once its BARs
 * decode, since the MSI-X table is in one of them.
 *
 * @return
 * STATUS_SUCCESS if the function can raise its interrupt.
 */
NTSTATUS
PciMsiStart(
    _In_ PDEVICE_OBJECT Pdo,
    _In_ PCM_RESOURCE_LIST Raw,
    _In_opt_ PCM_RESOURCE_LIST Translated)
{
    PPDO_DEVICE_EXTENSION DeviceExtension = Pdo->DeviceExtension;
    PCM_PARTIAL_RESOURCE_LIST RawList = &Raw->List[0].PartialResourceList;
    PCM_PARTIAL_RESOURCE_LIST TranslatedList;
    PINTERRUPT_CONNECTION_DATA Messages;
    ULONG Index, Message, Run, Count = 0, Size;
    BOOLEAN HasLine = FALSE;
    NTSTATUS Status;

    PAGED_CODE();

    PciMsiStop(Pdo);

    for (Index = 0; Index < RawList->Count; Index++)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor = &RawList->PartialDescriptors[Index];

        if (Descriptor->Type != CmResourceTypeInterrupt)
            continue;

        /* The upper half of the level is the message count (u.MessageInterrupt.Raw) */
        if (Descriptor->Flags & CM_RESOURCE_INTERRUPT_MESSAGE)
            Count += Descriptor->u.Interrupt.Level >> 16;
        else
            HasLine = TRUE;
    }

    if (Count == 0)
    {
        if (HasLine)
            MsiSetLineDisable(DeviceExtension->PciDevice, FALSE);
        return STATUS_SUCCESS;
    }

    if (Translated == NULL)
        return STATUS_INVALID_PARAMETER;
    TranslatedList = &Translated->List[0].PartialResourceList;
    if (TranslatedList->Count != RawList->Count)
        return STATUS_INVALID_PARAMETER;

    /* Nonpaged, to program the function again when it is powered up */
    Size = FIELD_OFFSET(INTERRUPT_CONNECTION_DATA, Vectors) + Count * sizeof(INTERRUPT_VECTOR_DATA);
    Messages = ExAllocatePoolWithTag(NonPagedPool, Size, TAG_PCI);
    if (Messages == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Messages, Size);

    for (Index = 0; Index < RawList->Count; Index++)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor = &TranslatedList->PartialDescriptors[Index];

        if (RawList->PartialDescriptors[Index].Type != CmResourceTypeInterrupt ||
            !(RawList->PartialDescriptors[Index].Flags & CM_RESOURCE_INTERRUPT_MESSAGE))
        {
            continue;
        }

        Run = RawList->PartialDescriptors[Index].u.Interrupt.Level >> 16;
        for (Message = 0; Message < Run; Message++)
        {
            Status = MsiRouteMessage(Descriptor->u.Interrupt.Vector + Message,
                                     Descriptor->u.Interrupt.Affinity,
                                     &Messages->Vectors[Messages->Count]);
            if (!NT_SUCCESS(Status))
                goto Failure;
            Messages->Count++;
        }
    }

    Status = IoSetDevicePropertyData(Pdo, &InterruptConnectionDataKey, 0, 0,
                                     DEVPROP_TYPE_BINARY, Size, Messages);
    if (!NT_SUCCESS(Status))
        goto Failure;

    Status = MsiProgramMessages(DeviceExtension->PciDevice, Messages);
    if (!NT_SUCCESS(Status))
        goto Failure;

    DPRINT1("PCI: %02lx:%02lx.%lx signals %lu message(s) from vector 0x%lx\n",
            DeviceExtension->PciDevice->BusNumber,
            DeviceExtension->PciDevice->SlotNumber.u.bits.DeviceNumber,
            DeviceExtension->PciDevice->SlotNumber.u.bits.FunctionNumber,
            Messages->Count, Messages->Vectors[0].Vector);

    DeviceExtension->Messages = Messages;
    return STATUS_SUCCESS;

Failure:
    DPRINT1("PCI: %02lx:%02lx.%lx cannot use its messages (0x%lx)\n",
            DeviceExtension->PciDevice->BusNumber,
            DeviceExtension->PciDevice->SlotNumber.u.bits.DeviceNumber,
            DeviceExtension->PciDevice->SlotNumber.u.bits.FunctionNumber,
            Status);
    IoSetDevicePropertyData(Pdo, &InterruptConnectionDataKey, 0, 0, DEVPROP_TYPE_EMPTY, 0, NULL);
    ExFreePoolWithTag(Messages, TAG_PCI);
    return Status;
}

/* Takes the messages away again, or those the firmware left enabled */
VOID
PciMsiStop(
    _In_ PDEVICE_OBJECT Pdo)
{
    PPDO_DEVICE_EXTENSION DeviceExtension = Pdo->DeviceExtension;

    PAGED_CODE();

    if (DeviceExtension->PciDevice != NULL)
        MsiDisable(DeviceExtension->PciDevice);

    if (DeviceExtension->Messages != NULL)
    {
        IoSetDevicePropertyData(Pdo, &InterruptConnectionDataKey, 0, 0, DEVPROP_TYPE_EMPTY, 0, NULL);
        ExFreePoolWithTag(DeviceExtension->Messages, TAG_PCI);
        DeviceExtension->Messages = NULL;
    }
}

/* A function can lose its messages while it is powered down */
VOID
PciMsiPowerUp(
    _In_ PDEVICE_OBJECT Pdo)
{
    PPDO_DEVICE_EXTENSION DeviceExtension = Pdo->DeviceExtension;
    USHORT Control;
    UCHAR Offset;

    if (DeviceExtension->Messages == NULL || DeviceExtension->PciDevice == NULL)
        return;

    /* Not while the function still signals them */
    Offset = MsiFindCapability(DeviceExtension->PciDevice, PCI_CAP_MSIX);
    if (Offset != 0)
    {
        MsiRead(DeviceExtension->PciDevice, Offset + MSI_CONTROL, &Control, sizeof(Control));
        if (Control & MSIX_CONTROL_ENABLE)
            return;
    }
    else
    {
        Offset = MsiFindCapability(DeviceExtension->PciDevice, PCI_CAP_MSI);
        MsiRead(DeviceExtension->PciDevice, Offset + MSI_CONTROL, &Control, sizeof(Control));
        if (Offset == 0 || (Control & MSI_CONTROL_ENABLE))
            return;
    }

    MsiProgramMessages(DeviceExtension->PciDevice, DeviceExtension->Messages);
}
