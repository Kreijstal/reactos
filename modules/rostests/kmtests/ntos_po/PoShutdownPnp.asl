/*
 * QEMU test SSDT that allows kmtest PoShutdownPnp to restart the machine:
 *   iasl PoShutdownPnp.asl &&
 *   qemu-system-x86_64 -acpitable file=PoShutdownPnp.aml ...
 *
 * CMOS RAM 0x6F is set to 0xA7 by _INI on every boot to show the test that
 * this table is loaded. QEMU keeps CMOS RAM across a system reset, so the test
 * reads its result (0x69) on the boot after the restart.
 */
DefinitionBlock ("PoShutdownPnp.aml", "SSDT", 2, "ROSTST", "SHUTPNP", 1)
{
    OperationRegion (KCMS, SystemIO, 0x70, 0x02)
    Field (KCMS, ByteAcc, NoLock, Preserve)
    {
        KIDX,   8,
        KDAT,   8
    }
    IndexField (KIDX, KDAT, ByteAcc, NoLock, Preserve)
    {
        Offset (0x6F),
        KPRS,   8
    }

    Scope (\_SB)
    {
        Device (SPNP)
        {
            Name (_HID, EisaId ("PNP0C02"))
            Name (_UID, 0x5350)
            Method (_STA, 0, NotSerialized) { Return (0x0B) }
            Method (_INI, 0, NotSerialized) { KPRS = 0xA7 }
        }
    }
}
