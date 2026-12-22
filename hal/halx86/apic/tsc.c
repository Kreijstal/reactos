/*
 * PROJECT:         ReactOS HAL
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            hal/halx86/apic/tsc.c
 * PURPOSE:         HAL Routines for TSC handling
 * PROGRAMMERS:     Timo Kreuzer (timo.kreuzer@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include <hal.h>
#include "tsc.h"
#include "apicp.h"
#define NDEBUG
#include <debug.h>

LARGE_INTEGER HalpCpuClockFrequency = {{INITIAL_STALL_COUNT * 1000000}};
static BOOLEAN HalpTscCalibrated = FALSE;

/* PRIVATE FUNCTIONS *********************************************************/

/* PIT channel 2, gated through the system control port B (0x61) */
#define SYSTEM_CONTROL_PORT_B   0x61
#define PORTB_TIMER2_GATE       0x01
#define PORTB_SPEAKER_DATA      0x02
#define PORTB_TIMER2_OUTPUT     0x20

/* About 50 ms of PIT counts: long enough for an exact TSC rate */
#define TSC_CALIBRATION_MS      50
#define TSC_CALIBRATION_COUNT   (PIT_FREQUENCY * TSC_CALIBRATION_MS / 1000)
C_ASSERT(TSC_CALIBRATION_COUNT <= 0xFFFF);
#define TSC_CALIBRATION_RUNS    3

/*
 * Measure the TSC rate against PIT channel 2, by polling it with interrupts
 * disabled. Counting the TSC between a few RTC periodic interrupts instead
 * depends on when those interrupts are delivered: in a virtual machine the
 * ticks raised while interrupts were off arrive bunched up (or late), and the
 * performance counter ran at less than half or nearly twice the real rate.
 */
static
ULONG64
HalpMeasureTscWithPit(VOID)
{
    UCHAR PortB;
    ULONG64 Start, End;

    /* Enable the gate of timer 2, with the speaker off */
    PortB = __inbyte(SYSTEM_CONTROL_PORT_B);
    __outbyte(SYSTEM_CONTROL_PORT_B, (PortB & ~PORTB_SPEAKER_DATA) | PORTB_TIMER2_GATE);

    /* Timer 2, low then high byte, mode 0: the output goes high at terminal count */
    __outbyte(TIMER_CONTROL_PORT, 0xB0);
    __outbyte(TIMER_CHANNEL2_DATA_PORT, TSC_CALIBRATION_COUNT & 0xFF);
    Start = __rdtsc();
    __outbyte(TIMER_CHANNEL2_DATA_PORT, TSC_CALIBRATION_COUNT >> 8);

    /* Wait for the count to run out */
    while (!(__inbyte(SYSTEM_CONTROL_PORT_B) & PORTB_TIMER2_OUTPUT))
        NOTHING;
    End = __rdtsc();

    /* Restore port B */
    __outbyte(SYSTEM_CONTROL_PORT_B, PortB);

    return End - Start;
}

VOID
NTAPI
HalpInitializeTsc(VOID)
{
    ULONG_PTR Flags;
    ULONG64 Ticks, MinTicks = ~0ULL;
    ULONG i;

    /* Check if the CPU supports RDTSC */
    if (!(KeGetCurrentPrcb()->FeatureBits & KF_RDTSC))
    {
        KeBugCheck(HAL_INITIALIZATION_FAILED);
    }

    /* Save flags and disable interrupts */
    Flags = __readeflags();
    _disable();

    /* A measurement can only come out too long (the end of the count is
     * noticed late, e.g. when a virtual CPU is held up), so keep the
     * shortest of a few */
    for (i = 0; i < TSC_CALIBRATION_RUNS; i++)
    {
        Ticks = HalpMeasureTscWithPit();
        MinTicks = min(MinTicks, Ticks);
    }

    HalpCpuClockFrequency.QuadPart = MinTicks * PIT_FREQUENCY / TSC_CALIBRATION_COUNT;
    ASSERT(HalpCpuClockFrequency.QuadPart != 0);
    HalpTscCalibrated = TRUE;

    /* Restore flags */
    __writeeflags(Flags);
}

/*
 * Whether the TSC counts at a constant rate in every P-, C- and T-state
 * (CPUID 80000007h EDX bit 8, the same on Intel and AMD).
 */
BOOLEAN
NTAPI
HalpIsTscInvariant(VOID)
{
    INT CpuInfo[4];

    __cpuid(CpuInfo, 0x80000000);
    if ((ULONG)CpuInfo[0] < 0x80000007)
        return FALSE;

    __cpuid(CpuInfo, 0x80000007);
    return (CpuInfo[3] & (1 << 8)) ? TRUE : FALSE;
}

/*
 * Make KeStallExecutionProcessor keep time on the current processor. Called by
 * every processor from HalpInitProcessor, and by the boot processor again in
 * HalInitSystem phase 0. The boot processor measures the TSC on the first
 * call -- polling the PIT needs no interrupts, so this works before the
 * kernel initializes the debugger transport. Every later call, and every
 * other processor, uses that rate: KeQueryPerformanceCounter already treats
 * it as the rate of every processor's TSC. A processor left on
 * INITIAL_STALL_COUNT stalls for a fraction of what was asked, about 1/20 on
 * a 2 GHz TSC.
 */
VOID
NTAPI
HalpCalibrateStallExecution(VOID)
{
    if (!HalpTscCalibrated)
        HalpInitializeTsc();

    KeGetPcr()->StallScaleFactor = (ULONG)(HalpCpuClockFrequency.QuadPart / 1000000);
}

/*
 * QueryPerformanceCounter must never go backwards, whichever processor the
 * calling thread runs on: Windows guarantees it, and programs depend on it
 * (Firefox's garbage collector drops the "GC cycle ended" notification when
 * it sees time run backwards, and the content process then crashes on the
 * next forced GC). KeQueryPerformanceCounter reads the TSC of the current
 * processor, so the TSCs of all processors must agree. Firmware does not
 * always start them together: on an AMD family 15h laptop the application
 * processors' TSCs ran 230-250 ms behind the boot processor's, and a thread
 * moved between processors saw the counter jump back by that much. Like
 * Windows, once every processor runs, measure each application processor's
 * TSC against the boot processor's and move it onto the boot processor's.
 */
#define TSC_SYNC_ROUNDS     64
#define TSC_SYNC_ATTEMPTS   3

typedef struct _HALP_TSC_SYNC_RESULT
{
    LONG64 Offset;      /* Before synchronization */
    LONG64 Residual;    /* After it (equals Offset when nothing was written) */
    ULONG64 RoundTrip;  /* Uncertainty of the last measurement */
} HALP_TSC_SYNC_RESULT, *PHALP_TSC_SYNC_RESULT;

typedef struct _HALP_TSC_SYNC
{
    volatile LONG Turn;         /* Application processor being measured */
    volatile LONG Done;         /* Last application processor that finished */
    volatile LONG Request;      /* Round the application processor asks for */
    volatile LONG Answer;       /* Round the boot processor has answered */
    volatile ULONG64 BootTsc;   /* The boot processor's TSC for that round */
    PHALP_TSC_SYNC_RESULT Results;
} HALP_TSC_SYNC, *PHALP_TSC_SYNC;

static
ULONG64
HalpReadTscOrdered(VOID)
{
#ifdef _M_AMD64
    /* Keep RDTSC from running ahead of the loads before it: MFENCE orders
     * it on AMD processors, LFENCE on Intel ones */
    _mm_mfence();
    _mm_lfence();
#else
    /* The fences are SSE2, which an x86 processor need not have.  CPUID is
     * serializing on every processor that has it, and so does the same. */
    {
        INT CpuInfo[4];
        __cpuid(CpuInfo, 0);
    }
#endif
    return __rdtsc();
}

static
BOOLEAN
HalpHasTscAdjust(VOID)
{
    INT CpuInfo[4];

    __cpuid(CpuInfo, 0);
    if ((ULONG)CpuInfo[0] < 7)
        return FALSE;

    /* CPUID 7.0 EBX bit 1: IA32_TSC_ADJUST */
    __cpuidex(CpuInfo, 7, 0);
    return (CpuInfo[1] & (1 << 1)) ? TRUE : FALSE;
}

/*
 * Measure how far this processor's TSC is ahead of (negative: behind) the
 * boot processor's. The boot processor reads its TSC between our two reads,
 * so the midpoint is accurate to half the round trip; keep the shortest.
 */
static
LONG64
HalpMeasureTscOffset(
    _Inout_ PHALP_TSC_SYNC Sync,
    _Out_ PULONG64 BestRoundTrip)
{
    ULONG64 Before, After, RoundTrip;
    LONG64 Offset = 0;
    LONG Round = Sync->Answer;
    ULONG i;

    *BestRoundTrip = MAXULONG64;
    for (i = 0; i < TSC_SYNC_ROUNDS; i++)
    {
        Round++;
        Before = HalpReadTscOrdered();
        Sync->Request = Round;
        while (Sync->Answer != Round)
            YieldProcessor();
        After = HalpReadTscOrdered();

        RoundTrip = After - Before;
        if (RoundTrip < *BestRoundTrip)
        {
            *BestRoundTrip = RoundTrip;
            Offset = (LONG64)(Before + RoundTrip / 2 - Sync->BootTsc);
        }
    }

    return Offset;
}

static
ULONG_PTR
NTAPI
HalpSynchronizeTscWorker(
    _In_ ULONG_PTR Argument)
{
    PHALP_TSC_SYNC Sync = (PHALP_TSC_SYNC)Argument;
    PHALP_TSC_SYNC_RESULT Result;
    LONG Processor = (LONG)KeGetCurrentPrcb()->Number;
    LONG Count = (LONG)KeNumberProcessors;
    LONG Request, i;
    LONG64 Offset;
    ULONG64 RoundTrip;
    ULONG Attempt;
    BOOLEAN UseTscAdjust;

    if (Processor == 0)
    {
        /* Answer the application processors, one after the other */
        for (i = 1; i < Count; i++)
        {
            Sync->Turn = i;
            while (Sync->Done != i)
            {
                Request = Sync->Request;
                if (Request != Sync->Answer)
                {
                    Sync->BootTsc = HalpReadTscOrdered();
                    KeMemoryBarrierWithoutFence();
                    Sync->Answer = Request;
                }
                YieldProcessor();
            }
        }
        return 0;
    }

    while (Sync->Turn != Processor)
        YieldProcessor();

    Result = &Sync->Results[Processor];
    Offset = HalpMeasureTscOffset(Sync, &RoundTrip);
    Result->Offset = Offset;

    /* Leave a TSC alone that agrees to within what can be measured */
    UseTscAdjust = HalpHasTscAdjust();
    for (Attempt = 0;
         Attempt < TSC_SYNC_ATTEMPTS && (ULONG64)(Offset < 0 ? -Offset : Offset) > RoundTrip;
         Attempt++)
    {
        if (UseTscAdjust)
            __writemsr(MSR_TSC_ADJUST, __readmsr(MSR_TSC_ADJUST) - Offset);
        else
            __writemsr(MSR_RDTSC, __rdtsc() - Offset);

        Offset = HalpMeasureTscOffset(Sync, &RoundTrip);
    }

    Result->Residual = Offset;
    Result->RoundTrip = RoundTrip;

    KeMemoryBarrierWithoutFence();
    Sync->Done = Processor;
    return 0;
}

VOID
NTAPI
HalpSynchronizeTsc(VOID)
{
    HALP_TSC_SYNC Sync;
    HALP_TSC_SYNC_RESULT Results[MAXIMUM_PROCESSORS];
    LONG Count = (LONG)KeNumberProcessors;
    LONG i;

    if (Count <= 1)
        return;

    RtlZeroMemory(&Sync, sizeof(Sync));
    RtlZeroMemory(Results, sizeof(Results));
    Sync.Results = Results;

    /* Every processor runs the worker at the same time, at IPI level */
    KeIpiGenericCall(HalpSynchronizeTscWorker, (ULONG_PTR)&Sync);

    for (i = 1; i < Count; i++)
    {
        if (Results[i].Offset != Results[i].Residual)
        {
            DPRINT1("Processor %ld: TSC was %I64d cycles off the boot processor's, now %I64d (+/- %I64u)\n",
                    i, Results[i].Offset, Results[i].Residual, Results[i].RoundTrip / 2);
        }
    }
}

/* PUBLIC FUNCTIONS ***********************************************************/

LARGE_INTEGER
NTAPI
KeQueryPerformanceCounter(
    OUT PLARGE_INTEGER PerformanceFrequency OPTIONAL)
{
    LARGE_INTEGER Result;

    /* Make sure it's calibrated */
    ASSERT(HalpCpuClockFrequency.QuadPart != 0);

    /* Does the caller want the frequency? */
    if (PerformanceFrequency)
    {
        /* Return tsc frequency */
        *PerformanceFrequency = HalpCpuClockFrequency;
    }

    /* Return the current value */
    Result.QuadPart = __rdtsc();
    return Result;
}

VOID
NTAPI
KeStallExecutionProcessor(ULONG MicroSeconds)
{
    ULONG64 StartTime, EndTime;

    /* Get the initial time */
    StartTime = __rdtsc();

    /* Calculate the ending time */
    EndTime = StartTime + KeGetPcr()->StallScaleFactor * MicroSeconds;

    /* Loop until time is elapsed */
    while (__rdtsc() < EndTime);
}

VOID
NTAPI
HalCalibratePerformanceCounter(
    IN volatile PLONG Count,
    IN ULONGLONG NewCount)
{
    ULONG_PTR Flags;

    /*
     * Every processor calls this at the same time (from an IPI), *Count being
     * the number of processors. Meet the others, then all set the counter
     * (the TSC) to the same value.
     */
    Flags = __readeflags();
    _disable();

    _InterlockedDecrement(Count);
    while (*Count != 0)
        YieldProcessor();

    __writemsr(MSR_RDTSC, NewCount);

    __writeeflags(Flags);
}

