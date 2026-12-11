/*
 * PROJECT:         ReactOS HAL
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            hal/halx86/apic/apictimer.c
 * PURPOSE:         System Profiling
 * PROGRAMMERS:     Timo Kreuzer (timo.kreuzer@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include <hal.h>
#include "apicp.h"
#define NDEBUG
#include <debug.h>

extern LARGE_INTEGER HalpCpuClockFrequency;

/*
 * The profile interrupt comes from the local APIC timer of each processor, in
 * periodic mode. Its count runs at a rate that the APIC does not report, so
 * each processor measures it against the TSC (already calibrated against the
 * PIT) when it initializes. KeGetPcr()->HalReserved[] keeps, per processor:
 *   HAL_PROFILING_INTERVAL   - the initial count for the current interval
 *   HAL_PROFILING_MULTIPLIER - the timer rate, in counts per second
 *   HAL_PROFILING_ACTIVE     - whether the profile interrupt is running
 */

/* The range of profile intervals, in 100 ns units, as on Windows */
#define HALP_MIN_PROFILE_INTERVAL   1221        /* 8192 Hz */
#define HALP_MAX_PROFILE_INTERVAL   10000000    /* 1 Hz */
#define HALP_DEFAULT_PROFILE_INTERVAL 39063     /* 256 Hz */

/* Measure the timer over 10 ms, three times */
#define APIC_TIMER_CALIBRATION_DIVISOR 100
#define APIC_TIMER_CALIBRATION_RUNS 3

/* The interval for every processor, in 100 ns units */
ULONG HalpProfileInterval = HALP_DEFAULT_PROFILE_INTERVAL;

/* The processor whose timer drives the clock interrupt instead of the RTC,
 * or -1. That processor has no profile interrupt. */
static LONG HalpApicTimerClockProcessor = -1;

static
BOOLEAN
ApicTimerIsClock(VOID)
{
    return HalpApicTimerClockProcessor == (LONG)KeGetCurrentProcessorNumber();
}

/* PRIVATE FUNCTIONS *********************************************************/

static
VOID
ApicMaskProfileTimer(VOID)
{
    LVT_REGISTER LvtEntry;

    LvtEntry.Long = 0;
    LvtEntry.TimerMode = 1;
    LvtEntry.Vector = APIC_PROFILE_VECTOR;
    LvtEntry.Mask = 1;
    ApicWrite(APIC_TMRLVTR, LvtEntry.Long);
}

static
ULONG
ApicTimerCountForInterval(
    _In_ ULONG Interval)
{
    ULONGLONG Count;

    /* Interval is in 100 ns units */
    Count = (ULONGLONG)KeGetPcr()->HalReserved[HAL_PROFILING_MULTIPLIER] * Interval / 10000000;
    if (Count == 0) Count = 1;
    if (Count > MAXULONG) Count = MAXULONG;
    return (ULONG)Count;
}

/*
 * Count the timer of this processor (masked, one shot, divided by 1) over a
 * stretch of TSC ticks. A virtual processor may be held up between reading
 * the TSC and the timer, so keep the median of a few measurements.
 */
static
ULONG
ApicMeasureTimerFrequency(VOID)
{
    ULONGLONG Rate[APIC_TIMER_CALIBRATION_RUNS], Tsc0, Tsc1, Wait, Temp;
    ULONG Count0, Count1, i, j;
    ULONG_PTR Flags;

    Flags = __readeflags();
    _disable();

    ApicMaskProfileTimer();
    ApicWrite(APIC_TDCR, TIMER_DV_DivideBy1);
    Wait = HalpCpuClockFrequency.QuadPart / APIC_TIMER_CALIBRATION_DIVISOR;

    for (i = 0; i < APIC_TIMER_CALIBRATION_RUNS; i++)
    {
        ApicWrite(APIC_TICR, MAXULONG);
        Tsc0 = __rdtsc();
        Count0 = ApicRead(APIC_TCCR);
        while (__rdtsc() - Tsc0 < Wait)
            NOTHING;
        Tsc1 = __rdtsc();
        Count1 = ApicRead(APIC_TCCR);

        Rate[i] = (ULONGLONG)(Count0 - Count1) * HalpCpuClockFrequency.QuadPart / (Tsc1 - Tsc0);
    }

    /* Stop the timer */
    ApicWrite(APIC_TICR, 0);

    __writeeflags(Flags);

    /* Sort for the median */
    for (i = 1; i < APIC_TIMER_CALIBRATION_RUNS; i++)
    {
        for (j = i; (j > 0) && (Rate[j - 1] > Rate[j]); j--)
        {
            Temp = Rate[j];
            Rate[j] = Rate[j - 1];
            Rate[j - 1] = Temp;
        }
    }

    return (ULONG)min(Rate[APIC_TIMER_CALIBRATION_RUNS / 2], MAXULONG);
}

VOID
FASTCALL
HalpProfileInterruptHandler(_In_ PKTRAP_FRAME TrapFrame)
{
    KIRQL Irql;

    /* Enter trap */
    KiEnterInterruptTrap(TrapFrame);

    /* Start the interrupt */
    if (HalBeginSystemInterrupt(APIC_PROFILE_LEVEL, APIC_PROFILE_VECTOR, &Irql))
    {
        /* Let the kernel count the sample */
        KeProfileInterruptWithSource(TrapFrame, ProfileTime);

        /* Finish the interrupt */
        _disable();
        HalEndSystemInterrupt(Irql, TrapFrame);
    }

#ifdef _M_IX86
    /* Exit the interrupt */
    KiEoiHelper(TrapFrame);
#endif
}

/* PUBLIC FUNCTIONS ***********************************************************/

/*
 * Called on each processor once the TSC rate is known: on the boot processor
 * in phase 0, on the others when they initialize.
 */
VOID
NTAPI
HalInitializeProfiling(VOID)
{
    PKPCR Pcr = KeGetPcr();

    Pcr->HalReserved[HAL_PROFILING_ACTIVE] = FALSE;
    Pcr->HalReserved[HAL_PROFILING_MULTIPLIER] = ApicMeasureTimerFrequency();
    Pcr->HalReserved[HAL_PROFILING_INTERVAL] = ApicTimerCountForInterval(HalpProfileInterval);

    DPRINT("CPU %u: local APIC timer runs at %lu Hz\n",
           KeGetCurrentPrcb()->Number, Pcr->HalReserved[HAL_PROFILING_MULTIPLIER]);
}

BOOLEAN
NTAPI
HalpQueryProfileInterval(
    _In_ KPROFILE_SOURCE ProfileSource,
    _Out_ PULONG Interval)
{
    if (ProfileSource != ProfileTime)
        return FALSE;

    *Interval = HalpProfileInterval;
    return TRUE;
}

/*
 * The kernel calls the following on every processor that profiles.
 */
VOID
NTAPI
HalStartProfileInterrupt(IN KPROFILE_SOURCE ProfileSource)
{
    PKPCR Pcr = KeGetPcr();
    LVT_REGISTER LvtEntry;

    /* Only handle ProfileTime, and not on the timer that is the clock */
    if ((ProfileSource != ProfileTime) || ApicTimerIsClock())
        return;

    Pcr->HalReserved[HAL_PROFILING_ACTIVE] = TRUE;

    /* Periodic, divided by 1 */
    LvtEntry.Long = 0;
    LvtEntry.TimerMode = 1;
    LvtEntry.Vector = APIC_PROFILE_VECTOR;
    LvtEntry.Mask = 0;
    ApicWrite(APIC_TDCR, TIMER_DV_DivideBy1);
    ApicWrite(APIC_TMRLVTR, LvtEntry.Long);

    /* Writing the initial count starts the timer */
    ApicWrite(APIC_TICR, Pcr->HalReserved[HAL_PROFILING_INTERVAL]);
}

VOID
NTAPI
HalStopProfileInterrupt(IN KPROFILE_SOURCE ProfileSource)
{
    /* Only handle ProfileTime, and not on the timer that is the clock */
    if ((ProfileSource != ProfileTime) || ApicTimerIsClock())
        return;

    KeGetPcr()->HalReserved[HAL_PROFILING_ACTIVE] = FALSE;

    /* Mask the interrupt and stop the count */
    ApicMaskProfileTimer();
    ApicWrite(APIC_TICR, 0);
}

ULONG_PTR
NTAPI
HalSetProfileInterval(IN ULONG_PTR Interval)
{
    PKPCR Pcr = KeGetPcr();

    /* Check bounds */
    if (Interval < HALP_MIN_PROFILE_INTERVAL)
        Interval = HALP_MIN_PROFILE_INTERVAL;
    else if (Interval > HALP_MAX_PROFILE_INTERVAL)
        Interval = HALP_MAX_PROFILE_INTERVAL;

    /* Remember the interval, and the count for this processor */
    HalpProfileInterval = (ULONG)Interval;
    Pcr->HalReserved[HAL_PROFILING_INTERVAL] = ApicTimerCountForInterval((ULONG)Interval);

    /* A new initial count restarts a running timer */
    if (Pcr->HalReserved[HAL_PROFILING_ACTIVE] && !ApicTimerIsClock())
        ApicWrite(APIC_TICR, Pcr->HalReserved[HAL_PROFILING_INTERVAL]);

    /* Return the interval we use */
    return Interval;
}

/*
 * Make the local APIC timer of the current processor raise the clock
 * interrupt, every PreciseIncrement (in 0.1 ns units), in place of the RTC.
 * The fallback for a machine whose RTC interrupt does not arrive.
 */
BOOLEAN
NTAPI
HalpStartApicTimerClock(
    _In_ ULONG PreciseIncrement)
{
    PKPCR Pcr = KeGetPcr();
    LVT_REGISTER LvtEntry;

    /* The timer rate is measured when the processor initializes */
    if (Pcr->HalReserved[HAL_PROFILING_MULTIPLIER] == 0)
        return FALSE;

    /* Take the timer from profiling */
    HalStopProfileInterrupt(ProfileTime);
    HalpApicTimerClockProcessor = KeGetCurrentProcessorNumber();

    /* Periodic, divided by 1, on the clock vector */
    LvtEntry.Long = 0;
    LvtEntry.TimerMode = 1;
    LvtEntry.Vector = APIC_CLOCK_VECTOR;
    LvtEntry.Mask = 0;
    ApicWrite(APIC_TDCR, TIMER_DV_DivideBy1);
    ApicWrite(APIC_TMRLVTR, LvtEntry.Long);
    HalpSetApicTimerClockPeriod(PreciseIncrement);
    return TRUE;
}

/* Called on the clock processor, also from the clock interrupt */
VOID
NTAPI
HalpSetApicTimerClockPeriod(
    _In_ ULONG PreciseIncrement)
{
    ULONGLONG Count;

    Count = (ULONGLONG)KeGetPcr()->HalReserved[HAL_PROFILING_MULTIPLIER] * PreciseIncrement / 10000000000ULL;
    if (Count == 0) Count = 1;
    if (Count > MAXULONG) Count = MAXULONG;

    /* Writing the initial count restarts the period */
    ApicWrite(APIC_TICR, (ULONG)Count);
}
