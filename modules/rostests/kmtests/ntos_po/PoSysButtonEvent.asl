/*
 * QEMU test SSDT for the system button events (kmtest PoSysButtonEvent), e.g.
 *   iasl PoSysButtonEvent.asl && qemu-system-x86_64 -acpitable file=PoSysButtonEvent.aml ...
 *
 * A lid device that is always open, with a method TNFY the test evaluates
 * to make the lid notify a state change (Notify 0x80).
 */
DefinitionBlock ("PoSysButtonEvent.aml", "SSDT", 2, "ROSTST", "BTNTEST", 1)
{
    Scope (\_SB)
    {
        Device (TLID)
        {
            Name (_HID, EisaId ("PNP0C0D"))
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Method (_LID, 0, NotSerialized) { Return (One) }
            Method (TNFY, 0, NotSerialized) { Notify (TLID, 0x80) }
        }
    }
}
