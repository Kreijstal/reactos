;; The power transition routines are replaced on Windows 10+ by a generic KdPower(),
;; but our kernel uses them in every build
@ stdcall KdD0Transition()
@ stdcall KdD3Transition()
;; Always export this one for easier cross-platform testing.
@ stdcall KdPower(long ptr) ;-version=0xA00+

;; The separate initialization routines are replaced on Windows 10+ by a generic KdInitialize(),
;; but our kernel uses them in every build
@ stdcall KdDebuggerInitialize0(ptr)
@ stdcall KdDebuggerInitialize1(ptr)
;; Always export this one for easier cross-platform testing.
@ stdcall KdInitialize(long ptr ptr) ;-version=0xA00+

@ stdcall KdReceivePacket(long ptr ptr ptr ptr)

;; The port state saving/restoring routines are deprecated on Windows 10+,
;; but our kernel uses them in every build
@ stdcall KdRestore(long)
@ stdcall KdSave(long)

@ stdcall KdSendPacket(long ptr ptr ptr)

;; The KdSetHiberRange() signature changes on Windows 10+
;; Always export it for easier cross-platform testing.
;@ stdcall -version=0x602-0x603 KdSetHiberRange()
@ stdcall KdSetHiberRange(ptr) ;-version=0xA00+
# Adapter sharing (see sdk/include/reactos/kdnetshare.h).  Part of the transport
# contract because the boot loader loads every transport under this one name;
# a serial port has no adapter to share, so kdcom's implementations decline.
@ stdcall KdNetShareRegister(ptr)
@ stdcall KdNetShareDeregister()
@ stdcall KdNetShareQuery(ptr)
@ stdcall KdNetShareTransmit(ptr long)
@ stdcall KdNetSharePoll(long)
@ stdcall KdNetShareRingStats(ptr)
