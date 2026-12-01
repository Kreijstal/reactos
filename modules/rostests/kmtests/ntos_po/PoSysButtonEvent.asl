/*
 * QEMU test SSDT for the system button tests (kmtests PoSysButtonEvent,
 * PoSleepButtonDevice and PoLidDisplayState), e.g.
 *   iasl PoSysButtonEvent.asl && qemu-system-x86_64 -acpitable file=PoSysButtonEvent.aml ...
 *
 * A lid device, open until the test evaluates TCLS (closes it) and TOPN
 * (opens it), with a method TNFY that makes the lid notify a change
 * (Notify 0x80) without changing its state. A control-method sleep button
 * whose TNFY method makes it notify a press. QEMU's FADT says there is no
 * fixed sleep button. TSTD, which does nothing, tells the test devices apart.
 */
DefinitionBlock ("PoSysButtonEvent.aml", "SSDT", 2, "ROSTST", "BTNTEST", 2)
{
    Scope (\_SB)
    {
        Device (TLID)
        {
            Name (_HID, EisaId ("PNP0C0D"))
            Name (LIDS, One)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Method (_LID, 0, NotSerialized) { Return (LIDS) }
            Method (TSTD, 0, NotSerialized) { }
            Method (TNFY, 0, NotSerialized) { Notify (TLID, 0x80) }
            Method (TCLS, 0, NotSerialized)
            {
                Store (Zero, LIDS)
                Notify (TLID, 0x80)
            }
            Method (TOPN, 0, NotSerialized)
            {
                Store (One, LIDS)
                Notify (TLID, 0x80)
            }
        }

        Device (TSLP)
        {
            Name (_HID, EisaId ("PNP0C0E"))
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Method (TSTD, 0, NotSerialized) { }
            Method (TNFY, 0, NotSerialized) { Notify (TSLP, 0x80) }
        }
    }
}
