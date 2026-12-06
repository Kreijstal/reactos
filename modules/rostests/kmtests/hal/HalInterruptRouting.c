/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     A device interrupt reaches every processor that connected it
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * Like Windows, the HAL has to route an I/O APIC input to all the processors
 * that connected an interrupt object to it, and keep routing it to the ones
 * left when one of them disconnects. The APIC HAL used to send the input to
 * the first processor that connected it and to mask it as soon as any one
 * disconnected, so every device interrupt ended up on processor 0 (#1653).
 *
 * The interrupt source is PIT channel 0, which the APIC HAL leaves unused (it
 * takes its clock from the RTC): mode 0 raises IRQ 0 once when the count runs
 * out. A PC routes ISA IRQ 0 to global system interrupt 2 through an interrupt
 * source override of the MADT. The test asks for the vector of ISA IRQ 0,
 * which the HAL has to translate through that override like Windows does,
 * where it used to take the IRQ for a GSI (#1660). This only holds for the
 * virtual machines the tests run in, so the test is skipped elsewhere.
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

#define PIT_CHANNEL0_DATA   0x40
#define PIT_CONTROL         0x43
/* Channel 0, low then high byte, mode 0 (interrupt on terminal count) */
#define PIT_CH0_MODE0       0x30
/* Channel 0, low then high byte, mode 3 (square wave), as firmware leaves it */
#define PIT_CH0_MODE3       0x36
#define PIT_ONE_MS          1193
#define PIT_ISA_IRQ         0
#define PIT_GSI             2

/* How long to wait for the interrupt, in milliseconds */
#define WAIT_MS             500

typedef VOID (NTAPI *PFN_KE_INITIALIZE_INTERRUPT)(PKINTERRUPT, PKSERVICE_ROUTINE, PVOID,
                                                  PKSPIN_LOCK, ULONG, KIRQL, KIRQL,
                                                  KINTERRUPT_MODE, BOOLEAN, CHAR, BOOLEAN);
typedef BOOLEAN (NTAPI *PFN_KE_CONNECT_INTERRUPT)(PKINTERRUPT);
static PFN_KE_INITIALIZE_INTERRUPT pKeInitializeInterrupt;
static PFN_KE_CONNECT_INTERRUPT pKeConnectInterrupt;
static PFN_KE_CONNECT_INTERRUPT pKeDisconnectInterrupt;

static volatile LONG InterruptCount;
static volatile LONG InterruptProcessors;

static KSERVICE_ROUTINE PitIsr;

static
BOOLEAN
NTAPI
PitIsr(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID ServiceContext)
{
    UNREFERENCED_PARAMETER(Interrupt);
    UNREFERENCED_PARAMETER(ServiceContext);

    InterlockedOr(&InterruptProcessors, 1L << KeGetCurrentProcessorNumber());
    InterlockedIncrement(&InterruptCount);
    return TRUE;
}

/* Stops channel 0 with its output low, so that it raises no interrupt */
static
VOID
PitStop(VOID)
{
    WRITE_PORT_UCHAR((PUCHAR)PIT_CONTROL, PIT_CH0_MODE0);
}

/* Raises IRQ 0 once, a millisecond from now, and returns the processors that
 * took it within WAIT_MS */
static
LONG
PitFire(
    _Out_ PLONG Count)
{
    ULONG Waited;

    InterruptCount = 0;
    InterruptProcessors = 0;

    PitStop();
    WRITE_PORT_UCHAR((PUCHAR)PIT_CHANNEL0_DATA, PIT_ONE_MS & 0xFF);
    WRITE_PORT_UCHAR((PUCHAR)PIT_CHANNEL0_DATA, PIT_ONE_MS >> 8);

    for (Waited = 0; (Waited < WAIT_MS) && (InterruptCount == 0); Waited++)
        KeStallExecutionProcessor(1000);

    /* Catch a second delivery too */
    KeStallExecutionProcessor(10 * 1000);

    *Count = InterruptCount;
    return InterruptProcessors;
}

static
VOID
Connect(
    _In_ PKINTERRUPT Interrupt)
{
    ok(pKeConnectInterrupt(Interrupt),
       "Connecting on processor %u failed\n", Interrupt->Number);
}

static
VOID
Disconnect(
    _In_ PKINTERRUPT Interrupt)
{
    (VOID)pKeDisconnectInterrupt(Interrupt);
    ok_eq_bool(Interrupt->Connected, FALSE);
}

/* One interrupt, taken once, by one of the processors expected */
static
VOID
ExpectOn(
    _In_ LONG Expected,
    _In_ PCSTR What)
{
    LONG Processors, Count;

    Processors = PitFire(&Count);
    trace("%s: taken by processors 0x%lx\n", What, Processors);
    ok(Count == 1, "%s: %ld interrupts, expected 1\n", What, Count);
    ok((Processors != 0) && ((Processors & ~Expected) == 0),
       "%s: taken by processors 0x%lx, expected one of 0x%lx\n",
       What, Processors, Expected);
}

START_TEST(HalInterruptRouting)
{
    PKINTERRUPT Interrupts;
    KSPIN_LOCK SpinLock;
    KAFFINITY Affinity;
    LONG Processors, Count;
    KIRQL Irql, GsiIrql;
    ULONG Vector, GsiVector;
    ULONG i;

    pKeInitializeInterrupt = (PFN_KE_INITIALIZE_INTERRUPT)KmtGetSystemRoutineAddress(L"KeInitializeInterrupt");
    pKeConnectInterrupt = (PFN_KE_CONNECT_INTERRUPT)KmtGetSystemRoutineAddress(L"KeConnectInterrupt");
    pKeDisconnectInterrupt = (PFN_KE_CONNECT_INTERRUPT)KmtGetSystemRoutineAddress(L"KeDisconnectInterrupt");
    if (skip(pKeInitializeInterrupt && pKeConnectInterrupt && pKeDisconnectInterrupt,
             "Interrupt object routines are not exported\n"))
        return;

    if (skip(KmtIsVirtualMachine, "Please run this test in a supported virtual machine\n"))
        return;

    if (skip(KeNumberProcessors >= 2, "Needs two processors, have %u\n", KeNumberProcessors))
        return;

    /* An Internal bus level is a global system interrupt */
    GsiVector = HalGetInterruptVector(Internal, 0, PIT_GSI, PIT_GSI, &GsiIrql, &Affinity);
    if (skip(GsiVector != 0, "No vector for GSI %u (PIC HAL?)\n", PIT_GSI))
        return;

    /* An ISA bus level is an IRQ, which reaches the same input */
    Vector = HalGetInterruptVector(Isa, 0, PIT_ISA_IRQ, PIT_ISA_IRQ, &Irql, &Affinity);
    ok(Vector == GsiVector, "ISA IRQ %u has vector 0x%lx, GSI %u has 0x%lx\n",
       PIT_ISA_IRQ, Vector, PIT_GSI, GsiVector);
    ok_eq_uint(Irql, GsiIrql);
    if (skip(Vector != 0, "No vector for ISA IRQ %u\n", PIT_ISA_IRQ))
        return;
    ok((Affinity & 3) == 3, "Affinity 0x%Ix lacks processor 0 or 1\n", Affinity);

    /* The same through the EISA bus */
    ok_eq_ulong(HalGetInterruptVector(Eisa, 0, PIT_ISA_IRQ, PIT_ISA_IRQ, &GsiIrql, &Affinity),
                GsiVector);

    PitStop();

    /* The processor runs the dispatch code inside the interrupt objects */
    Interrupts = ExAllocatePoolWithTag(NonPagedPool, 2 * sizeof(KINTERRUPT), 'RItK');
    if (skip(Interrupts != NULL, "Out of memory\n"))
        return;

    KeInitializeSpinLock(&SpinLock);
    for (i = 0; i < 2; i++)
    {
        RtlZeroMemory(&Interrupts[i], sizeof(Interrupts[i]));
        pKeInitializeInterrupt(&Interrupts[i], PitIsr, NULL, &SpinLock, Vector,
                               Irql, Irql, Latched, FALSE, (CHAR)i, FALSE);
    }

    /* Connected on processor 1 alone */
    Connect(&Interrupts[1]);
    ExpectOn(2, "Processor 1 alone");
    Disconnect(&Interrupts[1]);

    /* Connected on both: either may take it, but only one of them */
    Connect(&Interrupts[0]);
    Connect(&Interrupts[1]);
    for (i = 0; i < 8; i++)
        ExpectOn(3, "Both processors");

    /* Processor 1 keeps the input when processor 0 disconnects */
    Disconnect(&Interrupts[0]);
    ExpectOn(2, "Processor 0 disconnected");

    /* And the other way round */
    Connect(&Interrupts[0]);
    Disconnect(&Interrupts[1]);
    ExpectOn(1, "Processor 1 disconnected");

    /* Nobody gets it once the last one is gone */
    Disconnect(&Interrupts[0]);
    Processors = PitFire(&Count);
    ok(Count == 0, "Disconnected: %ld interrupts on processors 0x%lx\n", Count, Processors);

    /* Leave channel 0 as firmware programmed it */
    WRITE_PORT_UCHAR((PUCHAR)PIT_CONTROL, PIT_CH0_MODE3);
    WRITE_PORT_UCHAR((PUCHAR)PIT_CHANNEL0_DATA, 0);
    WRITE_PORT_UCHAR((PUCHAR)PIT_CHANNEL0_DATA, 0);

    ExFreePoolWithTag(Interrupts, 'RItK');
}
