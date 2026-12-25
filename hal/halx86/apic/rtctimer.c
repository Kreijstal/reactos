/*
 * PROJECT:         ReactOS HAL
 * LICENSE:         GNU GPL - See COPYING in the top level directory
 * FILE:            hal/halx86/apic/rtctimer.c
 * PURPOSE:         HAL APIC Management and Control Code
 * PROGRAMMERS:     Timo Kreuzer (timo.kreuzer@reactos.org)
 * REFERENCES:      https://wiki.osdev.org/RTC
 *                  https://forum.osdev.org/viewtopic.php?f=13&t=20825&start=0
 *                  https://web.archive.org/web/20240119203005/http://www.bioscentral.com/misc/cmosmap.htm
 */

/* INCLUDES *******************************************************************/

#include <hal.h>
#include "apicp.h"
#include "tsc.h"
#include <smp.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS ********************************************************************/

static const UCHAR RtcMinimumClockRate = 6;  /* Minimum rate  6: 1024 Hz / 0.97 ms */
static const UCHAR RtcMaximumClockRate = 10; /* Maximum rate 10: 64 Hz / 15.6 ms */
static UCHAR HalpCurrentClockRate = 10;  /* Initial rate  10: 64 Hz / 15.6 ms */
static ULONG HalpCurrentPreciseIncrement;
static ULONG HalpMinimumTimeIncrement;
static ULONG HalpMaximumTimeIncrement;
static ULONG HalpRunningFraction;
static BOOLEAN HalpSetClockRate;
static UCHAR HalpNextClockRate;

/*
 * The clock interrupt is the RTC periodic interrupt, an edge on IRQ 8 that the
 * RTC raises again only after register C was read. While the boot processor
 * keeps interrupts off or runs at or above CLOCK_LEVEL for longer than a
 * period, the periods in between raise no interrupt of their own: debug
 * output drawn on a large framebuffer, a debugger break-in or a long
 * interrupt-disabled stall all ate clock ticks, and with them interrupt time,
 * tick count and every timeout (a boot with screen debug output stamped 24 s
 * after 24 minutes). Each clock interrupt therefore accounts for all the
 * periods that ended since the previous one, measured on the invariant TSC.
 */
static BOOLEAN HalpClockTscInvariant;
static ULONG64 HalpClockTscPerPeriod;   /* 0 when the TSC cannot be trusted */
static ULONG64 HalpClockLastTsc;
static BOOLEAN HalpClockRateChanged;
static BOOLEAN HalpClockUsesApicTimer;
#define HALP_CLOCK_MAX_CATCHUP_100NS (60ULL * 10000000ULL)

/* Boot-time check of the clock rate, see HalpCheckClockRate */
#define HALP_CLOCK_SAMPLES 17
static ULONG64 HalpClockSampleTsc[HALP_CLOCK_SAMPLES];
static ULONG HalpClockSampleCount;
static ULONG HalpClockSamplePrecise;
static ULONG HalpClockInterrupts;
static ULONG64 HalpClockCaughtUpPeriods;

/*!
    \brief Converts the CMOS RTC rate into the time increment in 0.1ns intervals.

    Rate Frequency Interval (ms) Precise increment (0.1ns)
    ------------------------------------------------------
     0   disabled
     1   32768      0.03052            305,175
     2   16384      0.06103            610,351
     3    8192      0.12207          1,220,703
     4    4096      0.24414          2,441,406
     5    2048      0.48828          4,882,812
     6    1024      0.97656          9,765,625 <- minimum
     7     512      1.95313         19,531,250
     8     256      3.90625         39,062,500
     9     128      7.8125          78,125,000
    10      64     15.6250         156,250,000 <- maximum / default
    11      32     31.25           312,500,000
    12      16     62.5            625,000,000
    13       8    125            1,250,000,000
    14       4    250            2,500,000,000
    15       2    500            5,000,000,000

*/
FORCEINLINE
ULONG
RtcClockRateToPreciseIncrement(UCHAR Rate)
{
    /* Calculate frequency */
    ULONG Frequency = 32768 >> (Rate - 1);

    /* Calculate interval in 0.1ns interval: Interval = (1 / Frequency) * 10,000,000,000 */
    return 10000000000ULL / Frequency;
}

VOID
RtcSetClockRate(UCHAR ClockRate)
{
    UCHAR RegisterA;
    ULONG PreciseIncrement;

    /* Update the global values */
    HalpCurrentClockRate = ClockRate;
    PreciseIncrement = RtcClockRateToPreciseIncrement(ClockRate);
    HalpCurrentPreciseIncrement = PreciseIncrement;
    HalpClockTscPerPeriod = HalpClockTscInvariant ?
        (ULONG64)HalpCpuClockFrequency.QuadPart * PreciseIncrement / 10000000000ULL : 0;

    /* The clock may come from the local APIC timer instead */
    if (HalpClockUsesApicTimer)
    {
        HalpSetApicTimerClockPeriod(PreciseIncrement);
        return;
    }

    /* Acquire CMOS lock */
    HalpAcquireCmosSpinLock();

    // TODO: disable NMI

    /* Read value of register A */
    RegisterA = HalpReadCmos(RTC_REGISTER_A);

    /* Change lower 4 bits to new rate */
    RegisterA &= 0xF0;
    RegisterA |= ClockRate;

    /* Write the new value */
    HalpWriteCmos(RTC_REGISTER_A, RegisterA);

    /* Release CMOS lock */
    HalpReleaseCmosSpinLock();
}

CODE_SEG("INIT")
VOID
NTAPI
HalpInitializeClock(VOID)
{
    ULONG_PTR EFlags;
    UCHAR RegisterB;

    /* Save EFlags and disable interrupts */
    EFlags = __readeflags();
    _disable();

    // TODO: disable NMI

    /* Acquire CMOS lock */
    HalpAcquireCmosSpinLock();

    /* Enable the periodic interrupt in the CMOS */
    RegisterB = HalpReadCmos(RTC_REGISTER_B);
    HalpWriteCmos(RTC_REGISTER_B, RegisterB | RTC_REG_B_PI);

    /* Don't leave already pending */
    HalpReadCmos(RTC_REGISTER_C);
    HalpReadCmos(RTC_REGISTER_D);

    /* Release CMOS lock */
    HalpReleaseCmosSpinLock();

    /* Late clock interrupts can be made up for only on a TSC that keeps
     * counting at the same rate in every power state */
    HalpClockTscInvariant = HalpIsTscInvariant();
    HalpClockLastTsc = __rdtsc();

    /* Set initial rate */
    RtcSetClockRate(HalpCurrentClockRate);

    /* Restore interrupt state */
    __writeeflags(EFlags);

    /* Calculate minumum and maximum increment */
    HalpMinimumTimeIncrement = RtcClockRateToPreciseIncrement(RtcMinimumClockRate) / 1000;
    HalpMaximumTimeIncrement = RtcClockRateToPreciseIncrement(RtcMaximumClockRate) / 1000;

    /* Notify the kernel about the maximum and minimum increment */
    KeSetTimeIncrement(HalpMaximumTimeIncrement, HalpMinimumTimeIncrement);

    /* Enable the timer interrupt */
    HalEnableSystemInterrupt(APIC_CLOCK_VECTOR, CLOCK_LEVEL, Latched);

    /* The RTC may have asserted IRQ8 before its edge-triggered IOAPIC route
     * was unmasked. Acknowledge that pending status after enabling the route
     * so the next periodic interrupt produces a new edge. */
    EFlags = __readeflags();
    _disable();
    HalpAcquireCmosSpinLock();
    HalpReadCmos(RTC_REGISTER_C);
    HalpReleaseCmosSpinLock();
    __writeeflags(EFlags);

    DPRINT1("Clock initialized\n");
}

/*
 * The interrupt line stays active until register C has been read, and the
 * I/O APIC input is edge triggered: if that read gets lost, there is never
 * another clock interrupt. The firmware can select another register between
 * our two port accesses, from an SMI. So check that this was register C, and
 * that it is clear at the end.
 */
static
VOID
HalpAcknowledgeRtcInterrupt(VOID)
{
    BOOLEAN Acknowledged = FALSE;
    ULONG i;

    for (i = 0; i < 10; i++)
    {
        if (HalpReadCmos(RTC_REGISTER_C) & RTC_REG_C_IRQ)
            Acknowledged = TRUE;
        else if (Acknowledged || (i >= 2))
            break;
    }
}

VOID
FASTCALL
HalpClockInterruptHandler(IN PKTRAP_FRAME TrapFrame)
{
    ULONG LastIncrement;
    ULONG64 Now, Periods, Precise;
    KIRQL Irql;

    /* Enter trap */
    KiEnterInterruptTrap(TrapFrame);
#ifdef _M_AMD64
    /* This is for debugging */
    TrapFrame->ErrorCode = 0xc10c4;
#endif

    /* Start the interrupt */
    if (!HalBeginSystemInterrupt(CLOCK_LEVEL, APIC_CLOCK_VECTOR, &Irql))
    {
        /* Spurious, just end the interrupt */
#ifdef _M_IX86
        KiEoiHelper(TrapFrame);
#endif
        return;
    }

    /* Read register C, so that the next interrupt can happen. The CMOS
     * index/data port pair is shared with every other CMOS user, which may
     * be in the middle of an access on another processor: take the CMOS
     * lock like Windows (HalpRtcAcknowledgeInterrupt reads it through the
     * locked CMOS accessor). */
    if (!HalpClockUsesApicTimer)
    {
        HalpAcquireCmosSpinLock();
        HalpAcknowledgeRtcInterrupt();
        HalpReleaseCmosSpinLock();
    }

    /* Account for this period and for any that ended without an interrupt */
    Now = __rdtsc();
    Periods = 1;
    if ((HalpClockTscPerPeriod != 0) && !HalpClockRateChanged)
    {
        /* An interrupt that comes late by a part of a period is still one
         * period; the periods that ended while it could not be delivered
         * come on top */
        Periods = (Now - HalpClockLastTsc) / HalpClockTscPerPeriod;
        if (Periods == 0)
            Periods = 1;

        /* Do not make up for a stop in the debugger */
        Periods = min(Periods, HALP_CLOCK_MAX_CATCHUP_100NS * 1000 / HalpCurrentPreciseIncrement);
        HalpClockCaughtUpPeriods += Periods - 1;
    }
    HalpClockLastTsc = Now;

    /* The first period at a new rate may be cut short or stretched by the
     * change: count it as one, as before */
    HalpClockRateChanged = FALSE;

    /* The increment in 100 ns units, carrying the fraction */
    Precise = (ULONG64)HalpCurrentPreciseIncrement * Periods + HalpRunningFraction;
    LastIncrement = (ULONG)(Precise / 1000);
    HalpRunningFraction = (ULONG)(Precise % 1000);

    /* Sample the first interrupts at the current rate for HalpCheckClockRate */
    HalpClockInterrupts++;
    if (HalpClockSamplePrecise != HalpCurrentPreciseIncrement)
    {
        HalpClockSamplePrecise = HalpCurrentPreciseIncrement;
        HalpClockSampleCount = 0;
    }
    if (HalpClockSampleCount < HALP_CLOCK_SAMPLES)
        HalpClockSampleTsc[HalpClockSampleCount++] = Now;

    /* Check if someone changed the time rate */
    if (HalpSetClockRate)
    {
        /* Set new clock rate */
        RtcSetClockRate(HalpNextClockRate);
        HalpClockRateChanged = TRUE;

        /* We're done */
        HalpSetClockRate = FALSE;
    }

    /* Send the clock IPI to all other CPUs */
    HalpBroadcastClockIpi(CLOCK_IPI_VECTOR);

    /* Update the system time -- on x86 the kernel will exit this trap  */
    KeUpdateSystemTime(TrapFrame, LastIncrement, Irql);

    /* End the interrupt */
    KiEndInterrupt(Irql, TrapFrame);
}

VOID
FASTCALL
HalpClockIpiHandler(IN PKTRAP_FRAME TrapFrame)
{
    KIRQL Irql;

    /* Enter trap */
    KiEnterInterruptTrap(TrapFrame);
#ifdef _M_AMD64
    /* This is for debugging */
    TrapFrame->ErrorCode = 0xc10c4;
#endif

    /* Start the interrupt */
    if (!HalBeginSystemInterrupt(CLOCK_LEVEL, CLOCK_IPI_VECTOR, &Irql))
    {
        /* Spurious, just end the interrupt */
#ifdef _M_IX86
        KiEoiHelper(TrapFrame);
#endif
        return;
    }

    /* Call the kernel to update runtimes */
    KeUpdateRunTime(TrapFrame, Irql);

    /* End the interrupt */
    KiEndInterrupt(Irql, TrapFrame);
}

/* ACPI PM timer */
#define PM_TIMER_FREQUENCY      3579545
#define PM_TIMER_CHECK_COUNTS   (PM_TIMER_FREQUENCY / 10)   /* 100 ms */

static
VOID
HalpReadPmTimerAndTsc(
    _In_ ULONG Port,
    _Out_ PULONG PmTimer,
    _Out_ PULONG64 Tsc)
{
    ULONG_PTR Flags = __readeflags();

    _disable();
    *PmTimer = __indword((USHORT)Port);
    *Tsc = __rdtsc();
    __writeeflags(Flags);
}

/*
 * Measure the TSC against the ACPI PM timer, which has its own crystal
 * frequency and does not depend on the PIT the TSC was calibrated with.
 * Returns the TSC rate in Hz, or 0 if there is no PM timer or it does not count.
 */
static
ULONG64
HalpMeasureTscWithPmTimer(VOID)
{
    ULONG Port, Mask, Pm0, Pm1, Elapsed;
    ULONG64 Tsc0, Tsc1, Limit;
    BOOLEAN ValExt;

    Port = HalpGetPmTimerPort(&ValExt);
    if (Port == 0)
        return 0;
    Mask = ValExt ? 0xFFFFFFFF : 0xFFFFFF;

    HalpReadPmTimerAndTsc(Port, &Pm0, &Tsc0);

    /* Give up after about a second by the TSC if the PM timer is stuck */
    Limit = (ULONG64)HalpCpuClockFrequency.QuadPart;
    do
    {
        HalpReadPmTimerAndTsc(Port, &Pm1, &Tsc1);
        Elapsed = (Pm1 - Pm0) & Mask;
        if ((Tsc1 - Tsc0) > Limit)
            return 0;
    } while (Elapsed < PM_TIMER_CHECK_COUNTS);

    return (Tsc1 - Tsc0) * PM_TIMER_FREQUENCY / Elapsed;
}

/* Deviation of Measured from Expected, in tenths of a percent */
static
LONG
HalpRateDeviation(
    _In_ ULONG64 Measured,
    _In_ ULONG64 Expected)
{
    LONG64 Difference = (LONG64)Measured - (LONG64)Expected;
    return (LONG)(Difference * 1000 / (LONG64)Expected);
}

#define DEVIATION_ARGS(d) ((d) < 0 ? '-' : '+'), (ULONG)(((d) < 0 ? -(d) : (d)) / 10), (ULONG)(((d) < 0 ? -(d) : (d)) % 10)

/*
 * Boot-time sanity check of the timekeeping. Compares, with interrupts on:
 *  - the rate of the clock interrupt (the median spacing of the next few
 *    clock interrupts, by the TSC) with the rate the RTC was programmed for.
 *    Late or lost interrupts no longer cost interrupt time on an invariant
 *    TSC, but a clock interrupt that comes too rarely still makes every wait
 *    and the scheduler coarse.
 *  - the TSC (calibrated against PIT channel 2; it times stalls, the
 *    performance counter and the catch-up above) with the ACPI PM timer.
 * Prints the result, and a warning if either is off by more than 10%.
 */
/*
 * Collect the TSC stamps of the next clock interrupts (from now on: the clock
 * interrupts of the boot so far were held up by everything that ran with
 * interrupts off, e.g. debug output). Waits up to 2 s by the TSC; returns how
 * many came in.
 */
static
ULONG
HalpSampleClockInterrupts(VOID)
{
    ULONG_PTR Flags;
    ULONG64 Start;

    Flags = __readeflags();
    _disable();
    HalpClockSampleCount = 0;
    HalpClockSamplePrecise = HalpCurrentPreciseIncrement;
    __writeeflags(Flags);

    Start = __rdtsc();
    while ((HalpClockSampleCount < HALP_CLOCK_SAMPLES) &&
           ((__rdtsc() - Start) < 2 * (ULONG64)HalpCpuClockFrequency.QuadPart))
    {
        KeStallExecutionProcessor(1000);
    }
    return HalpClockSampleCount;
}

/*
 * Drive the clock interrupt from the local APIC timer of this processor
 * instead of the RTC, whose interrupt does not come.
 */
static
BOOLEAN
HalpSwitchClockToApicTimer(VOID)
{
    ULONG_PTR Flags;
    INT CpuInfo[4];
    BOOLEAN Started;

    /* Keep a late RTC interrupt from being counted as well */
    HalDisableSystemInterrupt(APIC_CLOCK_VECTOR, CLOCK_LEVEL);

    Flags = __readeflags();
    _disable();
    Started = HalpStartApicTimerClock(HalpCurrentPreciseIncrement);
    if (Started)
    {
        HalpClockUsesApicTimer = TRUE;
        HalpClockRateChanged = TRUE;
    }
    __writeeflags(Flags);

    if (!Started)
        return FALSE;

    /* Without ARAT (CPUID 6 EAX bit 2) the timer may stop in deep C-states */
    __cpuid(CpuInfo, 0);
    if ((ULONG)CpuInfo[0] >= 6)
        __cpuid(CpuInfo, 6);
    else
        CpuInfo[0] = 0;

    DbgPrint("HAL: the clock interrupt now comes from the local APIC timer of processor %lu%s\n",
             (ULONG)KeGetCurrentPrcb()->Number,
             (CpuInfo[0] & 4) ? "" : " (no ARAT: it may stop while the processor idles)");
    return TRUE;
}

VOID
NTAPI
HalpCheckClockRate(VOID)
{
    ULONG64 Interval[HALP_CLOCK_SAMPLES - 1], Temp, Median, Measured, Expected, PmTsc;
    ULONG i, j, Count, Interrupts;
    LONG Deviation;

    /* On the boot processor, which takes the RTC interrupt */
    KeSetSystemAffinityThread(1);

    /* Wait for enough clock interrupts at one rate */
    Interrupts = HalpClockInterrupts;
    Count = HalpSampleClockInterrupts();
    if (Count < 2)
    {
        DbgPrint("HAL: WARNING: %lu clock interrupts from the RTC in 2 seconds, expected %I64u per second\n",
                 HalpClockInterrupts - Interrupts, 10000000000ULL / HalpCurrentPreciseIncrement);

        if (HalpSwitchClockToApicTimer())
        {
            Interrupts = HalpClockInterrupts;
            Count = HalpSampleClockInterrupts();
        }
    }
    Expected = 10000000000ULL / (Count ? HalpClockSamplePrecise : HalpCurrentPreciseIncrement);

    if (Count < 2)
    {
        DbgPrint("HAL: WARNING: %lu clock interrupts in 2 seconds, expected %I64u per second. "
                 "Time and every timeout will crawl!\n",
                 HalpClockInterrupts - Interrupts, Expected);
    }
    else
    {
        /* Median spacing of the samples: a few late or bunched up interrupts
         * do not move it */
        Count--;
        for (i = 0; i < Count; i++)
            Interval[i] = HalpClockSampleTsc[i + 1] - HalpClockSampleTsc[i];
        for (i = 1; i < Count; i++)
        {
            for (j = i; (j > 0) && (Interval[j - 1] > Interval[j]); j--)
            {
                Temp = Interval[j];
                Interval[j] = Interval[j - 1];
                Interval[j - 1] = Temp;
            }
        }
        Median = Interval[Count / 2];

        /* In millihertz */
        Measured = (ULONG64)HalpCpuClockFrequency.QuadPart * 1000 / max(Median, 1);
        Deviation = HalpRateDeviation(Measured, Expected * 1000);

        DbgPrint("HAL: clock interrupt (%s) at %I64u.%03I64u Hz, programmed %I64u Hz (%c%lu.%lu%%), "
                 "%I64u late periods made up%s\n",
                 HalpClockUsesApicTimer ? "local APIC timer" : "RTC",
                 Measured / 1000, Measured % 1000, Expected,
                 DEVIATION_ARGS(Deviation),
                 HalpClockCaughtUpPeriods,
                 HalpClockTscInvariant ? "" : " (TSC not invariant, lost periods are lost)");

        if ((Deviation > 100) || (Deviation < -100))
        {
            DbgPrint("HAL: WARNING: the clock interrupt runs at %I64u.%03I64u Hz instead of %I64u Hz. "
                     "Timeouts and scheduling will be off by that much!\n",
                     Measured / 1000, Measured % 1000, Expected);
        }
    }

    KeRevertToUserAffinityThread();

    /* Cross-check the TSC */
    PmTsc = HalpMeasureTscWithPmTimer();
    if (PmTsc == 0)
    {
        DbgPrint("HAL: TSC at %I64u Hz (no usable ACPI PM timer to check it)\n",
                 HalpCpuClockFrequency.QuadPart);
        return;
    }

    Deviation = HalpRateDeviation(HalpCpuClockFrequency.QuadPart, PmTsc);
    DbgPrint("HAL: TSC at %I64u Hz by PIT, %I64u Hz by ACPI PM timer (%c%lu.%lu%%)\n",
             HalpCpuClockFrequency.QuadPart, PmTsc, DEVIATION_ARGS(Deviation));
    if ((Deviation > 100) || (Deviation < -100))
    {
        DbgPrint("HAL: WARNING: the TSC calibration against the PIT is off by more than 10%%. "
                 "Stalls and the performance counter will be wrong!\n");
    }
}

ULONG
NTAPI
HalSetTimeIncrement(IN ULONG Increment)
{
    UCHAR Rate;
    ULONG NextIncrement;

    /* Lookup largest value below given Increment */
    for (Rate = RtcMinimumClockRate; Rate < RtcMaximumClockRate; Rate++)
    {
        /* Check if this is the largest rate possible */
        NextIncrement = RtcClockRateToPreciseIncrement(Rate + 1) / 1000;
        if (NextIncrement > Increment)
            break;
    }

    /* Set the rate and tell HAL we want to change it */
    HalpNextClockRate = Rate;
    HalpSetClockRate = TRUE;

    /* Return the real increment */
    return RtcClockRateToPreciseIncrement(Rate) / 1000;
}
