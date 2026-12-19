/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Kernel-Mode Test Suite HAL PCI configuration access for the debugger
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The HAL hands the kernel debugger transports (KDNET extensibility modules,
 * the USB debug transports) PCI configuration accessors through its private
 * dispatch table. A transport calls them again long after boot, when it
 * reinitializes its controller after a power transition, so they must stay
 * resident: on Windows they are not discardable, and here they read the same
 * configuration space HalGetBusDataByOffset does.
 */

#include <kmt_test.h>
#include <ndk/halfuncs.h>

START_TEST(HalKdPciData)
{
    PCI_SLOT_NUMBER Slot;
    ULONG Device, Function, Found = 0;
    ULONG Kd, Hal, Read;
    USHORT Command, Back;

    if (skip(KdGetPciDataByOffset != NULL && KdSetPciDataByOffset != NULL,
             "The HAL registers no debugger PCI accessors\n"))
    {
        return;
    }

    /* Bus 0 is enough: every PC has its host bridge there */
    for (Device = 0; Device < PCI_MAX_DEVICES; Device++)
    {
        for (Function = 0; Function < PCI_MAX_FUNCTION; Function++)
        {
            Slot.u.AsULONG = 0;
            Slot.u.bits.DeviceNumber = Device;
            Slot.u.bits.FunctionNumber = Function;

            Hal = 0xFFFFFFFF;
            if (HalGetBusDataByOffset(PCIConfiguration, 0, Slot.u.AsULONG, &Hal, 0, sizeof(Hal)) != sizeof(Hal) ||
                (Hal & 0xFFFF) == PCI_INVALID_VENDORID)
            {
                continue;
            }

            Kd = 0xFFFFFFFF;
            Read = KdGetPciDataByOffset(0, Slot.u.AsULONG, &Kd, 0, sizeof(Kd));
            ok_eq_ulong(Read, (ULONG)sizeof(Kd));
            ok(Kd == Hal, "00:%02lx.%lx: the debugger reads ID 0x%08lx, the HAL 0x%08lx\n",
               Device, Function, Kd, Hal);
            Found++;
        }
    }
    ok(Found != 0, "No PCI function on bus 0\n");

    /* A write of the command register as it is, through the debugger accessor */
    Slot.u.AsULONG = 0;
    Read = KdGetPciDataByOffset(0, Slot.u.AsULONG, &Command,
                                FIELD_OFFSET(PCI_COMMON_HEADER, Command), sizeof(Command));
    ok_eq_ulong(Read, (ULONG)sizeof(Command));
    Read = KdSetPciDataByOffset(0, Slot.u.AsULONG, &Command,
                                FIELD_OFFSET(PCI_COMMON_HEADER, Command), sizeof(Command));
    ok_eq_ulong(Read, (ULONG)sizeof(Command));
    Back = 0xFFFF;
    HalGetBusDataByOffset(PCIConfiguration, 0, Slot.u.AsULONG, &Back,
                          FIELD_OFFSET(PCI_COMMON_HEADER, Command), sizeof(Back));
    ok_eq_hex(Back, Command);
}
