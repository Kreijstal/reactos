/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Kernel-Mode Test Suite HAL PCI configuration offsets from 256 on
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The extended configuration space can only be reached through memory (MCFG).
 * With such a window the HAL transfers what is there. Without one it transfers
 * no bytes, and it must not show or change the first 256 bytes instead. That
 * is also true for functions which ignore the upper bits of the offset, so that
 * their first 256 bytes are all over the window.
 */

#include <kmt_test.h>
#include <ndk/exfuncs.h>

#define EXTENDED_OFFSET 0x100

#define FIRMWARE_PROVIDER_ACPI 0x41435049 /* 'ACPI' */
#define FIRMWARE_TABLE_MCFG    0x4746434D /* 'MCFG' */
#define MCFG_ENTRIES_OFFSET    44
#define AER_CAPABILITY         1
#define AER_CORRECTABLE_MASK   0x14

#include <pshpack1.h>
typedef struct
{
    ULONGLONG Base;
    USHORT Segment;
    UCHAR StartBus;
    UCHAR EndBus;
    ULONG Reserved;
} MCFG_ENTRY;
#include <poppack.h>

/* The address of the configuration space of bus 0, 0 if it is not in memory */
static ULONGLONG GetBus0Window(VOID)
{
    PSYSTEM_FIRMWARE_TABLE_INFORMATION Info;
    ULONG Size = PAGE_SIZE, Offset, Length;
    MCFG_ENTRY *Entry;
    ULONGLONG Base = 0;

    Info = ExAllocatePoolWithTag(PagedPool, Size, 'CPmK');
    if (!Info)
        return 0;
    RtlZeroMemory(Info, Size);
    Info->ProviderSignature = FIRMWARE_PROVIDER_ACPI;
    Info->Action = SystemFirmwareTable_Get;
    Info->TableID = FIRMWARE_TABLE_MCFG;
    Info->TableBufferLength = Size - FIELD_OFFSET(SYSTEM_FIRMWARE_TABLE_INFORMATION, TableBuffer);
    if (NT_SUCCESS(ZwQuerySystemInformation(SystemFirmwareTableInformation, Info, Size, &Size)))
    {
        Length = min(((PULONG)Info->TableBuffer)[1], Info->TableBufferLength);
        for (Offset = MCFG_ENTRIES_OFFSET; Offset + sizeof(*Entry) <= Length; Offset += sizeof(*Entry))
        {
            Entry = (MCFG_ENTRY *)(Info->TableBuffer + Offset);
            if (Entry->Segment == 0 && Entry->StartBus == 0)
                Base = Entry->Base;
        }
    }
    ExFreePoolWithTag(Info, 'CPmK');
    return Base;
}

static BOOLEAN IsAliased(PUCHAR View, ULONG Id)
{
    ULONG Offset;

    for (Offset = EXTENDED_OFFSET; Offset < PAGE_SIZE; Offset += EXTENDED_OFFSET)
    {
        if (READ_REGISTER_ULONG((PULONG)(View + Offset)) != Id)
            return FALSE;
    }
    return TRUE;
}

/* There is no extended space, whatever the window shows */
static VOID TestAliased(ULONG SlotNumber)
{
    PCI_COMMON_HEADER Header;
    ULONG Offset, Read, Value;
    UCHAR Line, Changed, Back;

    HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Header, 0, PCI_COMMON_HDR_LENGTH);
    Line = Header.u.type0.InterruptLine;

    for (Offset = EXTENDED_OFFSET; Offset < PAGE_SIZE; Offset += EXTENDED_OFFSET)
    {
        Value = 0x55555555;
        Read = HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Value, Offset, sizeof(Value));
        ok_eq_ulong(Read, 0UL);
        ok_eq_hex(Value, 0xFFFFFFFF);

        if ((Header.HeaderType & ~PCI_MULTIFUNCTION) != PCI_DEVICE_TYPE)
            continue;

        Changed = Line ^ 0x5A;
        Read = HalSetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Changed,
                                     Offset + FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.InterruptLine),
                                     sizeof(Changed));
        ok_eq_ulong(Read, 0UL);
        HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Back,
                              FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.InterruptLine), sizeof(Back));
        ok(Back == Line, "Slot 0x%lx: a write to 0x%lx changed the interrupt line from 0x%x to 0x%x\n",
           SlotNumber, Offset + FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.InterruptLine), Line, Back);
        if (Back != Line)
        {
            HalSetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Line,
                                  FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.InterruptLine), sizeof(Line));
        }
    }
}

/* What the HAL transfers is what the window in memory shows */
static VOID TestWindow(ULONG SlotNumber, ULONGLONG Base)
{
    PCI_SLOT_NUMBER Slot;
    PHYSICAL_ADDRESS Address;
    PUCHAR View;
    ULONG Id, Read, Value, Mask, Changed;
    UCHAR Bytes[7];
    ULONG i;

    Slot.u.AsULONG = SlotNumber;
    Address.QuadPart = Base + (Slot.u.bits.DeviceNumber << 15) + (Slot.u.bits.FunctionNumber << 12);
    View = MmMapIoSpace(Address, PAGE_SIZE, MmNonCached);
    ok(View != NULL, "Slot 0x%lx: no mapping\n", SlotNumber);
    if (!View)
        return;

    HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Id, 0, sizeof(Id));
    if (READ_REGISTER_ULONG((PULONG)View) != Id)
    {
        trace("Slot 0x%lx: the chipset does not decode this function\n", SlotNumber);
        MmUnmapIoSpace(View, PAGE_SIZE);
        return;
    }

    if (IsAliased(View, Id))
    {
        trace("Slot 0x%lx ignores the upper bits of the offset\n", SlotNumber);
        MmUnmapIoSpace(View, PAGE_SIZE);
        TestAliased(SlotNumber);
        return;
    }

    for (i = EXTENDED_OFFSET; i < EXTENDED_OFFSET + 64; i += sizeof(ULONG))
    {
        Read = HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Value, i, sizeof(Value));
        ok_eq_ulong(Read, (ULONG)sizeof(Value));
        ok(Value == READ_REGISTER_ULONG((PULONG)(View + i)), "Slot 0x%lx, 0x%lx: 0x%08lx, expected 0x%08lx\n",
           SlotNumber, i, Value, READ_REGISTER_ULONG((PULONG)(View + i)));
    }

    /* Unaligned, and across the border */
    Read = HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, Bytes, EXTENDED_OFFSET - 3, sizeof(Bytes));
    ok_eq_ulong(Read, (ULONG)sizeof(Bytes));
    for (i = 0; i < sizeof(Bytes); i++)
        ok_eq_hex(Bytes[i], READ_REGISTER_UCHAR(View + EXTENDED_OFFSET - 3 + i));

    /* The space ends at 4 KB */
    Read = HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, Bytes, PAGE_SIZE - 2, 4);
    ok_eq_ulong(Read, 2UL);
    ok_eq_hex(Bytes[2], 0xFF);
    ok_eq_hex(Bytes[3], 0xFF);

    /* The mask of correctable errors is a register that can be written */
    Value = READ_REGISTER_ULONG((PULONG)(View + EXTENDED_OFFSET));
    if ((Value & 0xFFFF) == AER_CAPABILITY)
    {
        Mask = READ_REGISTER_ULONG((PULONG)(View + EXTENDED_OFFSET + AER_CORRECTABLE_MASK));
        Changed = Mask ^ 1;
        Read = HalSetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Changed,
                                     EXTENDED_OFFSET + AER_CORRECTABLE_MASK, sizeof(Changed));
        ok_eq_ulong(Read, (ULONG)sizeof(Changed));
        ok_eq_hex(READ_REGISTER_ULONG((PULONG)(View + EXTENDED_OFFSET + AER_CORRECTABLE_MASK)), Changed);
        HalSetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Mask,
                              EXTENDED_OFFSET + AER_CORRECTABLE_MASK, sizeof(Mask));
        ok_eq_hex(READ_REGISTER_ULONG((PULONG)(View + EXTENDED_OFFSET + AER_CORRECTABLE_MASK)), Mask);
        trace("Slot 0x%lx has error reporting\n", SlotNumber);
    }

    MmUnmapIoSpace(View, PAGE_SIZE);
}

static VOID TestFunction(ULONG SlotNumber, ULONGLONG Base)
{
    ULONG Standard[PCI_COMMON_HDR_LENGTH / sizeof(ULONG)];
    ULONG Extended[PCI_COMMON_HDR_LENGTH / sizeof(ULONG)];
    ULONG Tail[2];
    ULONG Read;
    UCHAR Line, Changed, Back;

    Read = HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, Standard, 0, sizeof(Standard));
    ok_eq_ulong(Read, (ULONG)sizeof(Standard));

    RtlFillMemory(Extended, sizeof(Extended), 0x55);
    Read = HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, Extended, EXTENDED_OFFSET, sizeof(Extended));
    ok(Read == 0 || Read == sizeof(Extended), "Slot 0x%lx: %lu bytes read\n", SlotNumber, Read);
    ok(RtlCompareMemory(Standard, Extended, sizeof(Standard)) != sizeof(Standard),
       "Slot 0x%lx: the header shows up at offset 0x100\n", SlotNumber);
    if (Read == 0)
        ok_eq_hex(Extended[0], 0xFFFFFFFF);
    if (Base == 0)
        ok_eq_ulong(Read, 0UL);

    /* Half of it is inside */
    Tail[0] = Tail[1] = 0x55555555;
    Read = HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, Tail,
                                 EXTENDED_OFFSET - sizeof(ULONG), sizeof(Tail));
    ok(Read == sizeof(ULONG) || Read == sizeof(Tail), "Slot 0x%lx: %lu bytes read\n", SlotNumber, Read);
    ok(Tail[1] != Standard[0], "Slot 0x%lx: the ID 0x%08lx shows up at offset 0x100\n", SlotNumber, Tail[1]);

    /* The interrupt line is a scratch register. Leave a real extended register alone */
    if (Read == sizeof(Tail) && Tail[1] != Standard[0])
        return;
    if ((((PPCI_COMMON_HEADER)Standard)->HeaderType & ~PCI_MULTIFUNCTION) != PCI_DEVICE_TYPE)
        return;

    Line = ((PPCI_COMMON_HEADER)Standard)->u.type0.InterruptLine;
    Changed = Line ^ 0x5A;
    HalSetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Changed,
                          EXTENDED_OFFSET + FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.InterruptLine), sizeof(Changed));
    Back = Changed;
    Read = HalGetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Back,
                                 FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.InterruptLine), sizeof(Back));
    ok_eq_ulong(Read, (ULONG)sizeof(Back));
    ok(Back == Line, "Slot 0x%lx: a write to 0x13C changed the interrupt line from 0x%x to 0x%x\n",
       SlotNumber, Line, Back);
    if (Back != Line)
    {
        HalSetBusDataByOffset(PCIConfiguration, 0, SlotNumber, &Line,
                              FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.InterruptLine), sizeof(Line));
    }
}

START_TEST(HalPciExtendedConfig)
{
    PCI_SLOT_NUMBER Slot;
    ULONG Device, Function, Id, Found = 0;
    ULONGLONG Base;

    Base = GetBus0Window();
    trace("Configuration space of bus 0 at 0x%I64x\n", Base);

    for (Device = 0; Device < PCI_MAX_DEVICES; Device++)
    {
        for (Function = 0; Function < PCI_MAX_FUNCTION; Function++)
        {
            Slot.u.AsULONG = 0;
            Slot.u.bits.DeviceNumber = Device;
            Slot.u.bits.FunctionNumber = Function;

            if (HalGetBusDataByOffset(PCIConfiguration, 0, Slot.u.AsULONG, &Id, 0, sizeof(Id)) != sizeof(Id) ||
                (Id & 0xFFFF) == PCI_INVALID_VENDORID)
            {
                continue;
            }

            TestFunction(Slot.u.AsULONG, Base);
            if (Base != 0)
                TestWindow(Slot.u.AsULONG, Base);
            Found++;
        }
    }
    ok(Found != 0, "No PCI function on bus 0\n");
}
