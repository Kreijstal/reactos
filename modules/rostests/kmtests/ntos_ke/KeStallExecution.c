/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     KeStallExecutionProcessor stalls at least as long as asked,
 *              on every processor
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * The HAL scales a stall by a per-processor factor in the PCR. A processor
 * whose factor was never calibrated stalls for a fraction of the request --
 * about 1/20 with a 2 GHz TSC -- and every driver timeout built on stalls
 * (PHY resets, link waits, controller handshakes) silently shrinks with it.
 * Measure each processor's stall with the performance counter, which the HAL
 * keeps on one calibrated rate for all processors.
 */

#include <kmt_test.h>

#define STALL_US            200000  /* 200 ms */
#define MIN_PERCENT             90  /* calibration error allowed */

static
VOID
CheckStallOnProcessor(
    _In_ CCHAR Processor)
{
    LARGE_INTEGER Frequency, CounterStart, CounterEnd;
    ULONGLONG CounterUs, InterruptStart, InterruptEnd, InterruptUs;
    KIRQL OldIrql;

    KeSetSystemAffinityThread(AFFINITY_MASK(Processor));

    /* No preemption, so the stall and the counter run on one processor */
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    ok_eq_ulong(KeGetCurrentProcessorNumber(), (ULONG)Processor);

    InterruptStart = KeQueryInterruptTime();
    CounterStart = KeQueryPerformanceCounter(&Frequency);
    KeStallExecutionProcessor(STALL_US);
    CounterEnd = KeQueryPerformanceCounter(NULL);
    InterruptEnd = KeQueryInterruptTime();

    KeLowerIrql(OldIrql);
    KeRevertToUserAffinityThread();

    CounterUs = (ULONGLONG)(CounterEnd.QuadPart - CounterStart.QuadPart) *
                1000000ULL / (ULONGLONG)Frequency.QuadPart;

    ok(CounterUs >= (ULONGLONG)STALL_US * MIN_PERCENT / 100,
       "Processor %d: a %lu us stall took %I64u us by the performance counter\n",
       Processor, (ULONG)STALL_US, CounterUs);

    /*
     * The clock keeps running while one processor spins at DISPATCH_LEVEL:
     * the clock interrupt goes to another processor (or interrupts this one).
     * Allow one clock tick of granularity at each end.
     */
    InterruptUs = (InterruptEnd - InterruptStart) / 10;
    trace("Processor %d: interrupt time %I64u us, performance counter %I64u us\n",
          Processor, InterruptUs, CounterUs);
    ok(InterruptUs + 2 * 15625 >= CounterUs * MIN_PERCENT / 100,
       "Processor %d: interrupt time advanced %I64u us during a %I64u us stall\n",
       Processor, InterruptUs, CounterUs);
}

START_TEST(KeStallExecution)
{
    KAFFINITY Active = KeQueryActiveProcessors();
    CCHAR Processor;

    ok(Active != 0, "No active processors\n");

    for (Processor = 0; Processor < (CCHAR)(sizeof(KAFFINITY) * 8); Processor++)
    {
        if (Active & AFFINITY_MASK(Processor))
            CheckStallOnProcessor(Processor);
    }
}
