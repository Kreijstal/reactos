/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Kernel-Mode Test Suite HAL PCI configuration offsets from 256 on
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The extended configuration space can only be reached through memory (MCFG).
 * A HAL that does not do that transfers no bytes there, and one that does
 * must not show or change the first 256 bytes instead.
 */

#include <kmt_test.h>

#define EXTENDED_OFFSET 0x100

static VOID TestFunction(ULONG SlotNumber)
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

            TestFunction(Slot.u.AsULONG);
            Found++;
        }
    }
    ok(Found != 0, "No PCI function on bus 0\n");
}
