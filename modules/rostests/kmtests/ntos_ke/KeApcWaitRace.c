/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a thread that goes to wait gets the special kernel APCs another processor queues at that moment
 * COPYRIGHT:   Copyright 2026 Kreijstal (rainb@tfwno.gf)
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

/*
 * One processor queues a few special kernel APCs to a thread that runs for a
 * moment on another processor and then waits, without a timeout, for the event
 * the last of the APCs sets. An APC interrupt can find all APCs delivered
 * already, by an earlier one. An APC queued right then must still be
 * delivered, whether the thread runs on or waits.
 */

#define TEST_SECONDS    20
#define LOST_SECONDS    3
#define APCS_PER_ROUND  4

typedef struct _TARGET
{
    PKTHREAD Thread;
    KAPC Apcs[APCS_PER_ROUND];
    KEVENT Start;
    KEVENT Done;
    volatile LONG Delivered;
    volatile LONG Finished;
    volatile LONG Stop;
    ULONG Spin;
} TARGET, *PTARGET;

static
ULONG
NextRand(
    _Inout_ PULONG Seed)
{
    ULONG x = *Seed;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *Seed = x;
    return x;
}

static
VOID
Spin(
    _In_ ULONG Count)
{
    while (Count--)
        YieldProcessor();
}

static
VOID
NTAPI
ApcKernelRoutine(
    _In_ PKAPC Apc,
    _Inout_ PKNORMAL_ROUTINE *NormalRoutine,
    _Inout_ PVOID *NormalContext,
    _Inout_ PVOID *SystemArgument1,
    _Inout_ PVOID *SystemArgument2)
{
    PTARGET Target = *SystemArgument1;

    UNREFERENCED_PARAMETER(Apc);
    UNREFERENCED_PARAMETER(NormalRoutine);
    UNREFERENCED_PARAMETER(NormalContext);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (InterlockedIncrement(&Target->Delivered) == APCS_PER_ROUND)
        KeSetEvent(&Target->Done, IO_NO_INCREMENT, FALSE);
}

static
VOID
NTAPI
TargetThread(
    _In_ PVOID Context)
{
    PTARGET Target = Context;

    KeSetSystemAffinityThread(AFFINITY_MASK(1));

    for (;;)
    {
        KeWaitForSingleObject(&Target->Start, Executive, KernelMode, FALSE, NULL);
        if (Target->Stop)
            break;

        /* The APCs arrive now */
        Spin(Target->Spin);
        KeWaitForSingleObject(&Target->Done, Executive, KernelMode, FALSE, NULL);
        InterlockedIncrement(&Target->Finished);
    }

    KeRevertToUserAffinityThread();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
BOOLEAN
WaitForValue(
    _In_ volatile LONG *Address,
    _In_ LONG Value)
{
    ULONGLONG End = KeQueryInterruptTime() + LOST_SECONDS * 10000000ULL;

    while (*Address != Value)
    {
        if (KeQueryInterruptTime() >= End)
            return *Address == Value;
        YieldProcessor();
    }

    return TRUE;
}

START_TEST(KeApcWaitRace)
{
    PTARGET Target;
    ULONGLONG End;
    ULONG Seed = 0x9E3779B9, Rounds = 0, Lost = 0, i;
    LONG Delivered;
    KAPC Flush;

    if (skip(KeNumberProcessors >= 2, "Needs at least two processors\n"))
        return;

    Target = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Target), 'RAmK');
    if (skip(Target != NULL, "No memory\n"))
        return;

    RtlZeroMemory(Target, sizeof(*Target));
    KeInitializeEvent(&Target->Start, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Target->Done, SynchronizationEvent, FALSE);

    Target->Thread = KmtStartThread(TargetThread, Target);
    if (skip(Target->Thread != NULL, "No thread\n"))
    {
        ExFreePoolWithTag(Target, 'RAmK');
        return;
    }

    KeSetSystemAffinityThread(AFFINITY_MASK(0));

    End = KeQueryInterruptTime() + TEST_SECONDS * 10000000ULL;
    while (KeQueryInterruptTime() < End && Lost == 0)
    {
        Rounds++;
        Target->Delivered = 0;
        Target->Spin = NextRand(&Seed) % 400;
        KeSetEvent(&Target->Start, IO_NO_INCREMENT, FALSE);

        for (i = 0; i < APCS_PER_ROUND; i++)
        {
            Spin(NextRand(&Seed) % 100);
            KeInitializeApc(&Target->Apcs[i],
                            Target->Thread,
                            OriginalApcEnvironment,
                            ApcKernelRoutine,
                            NULL,
                            NULL,
                            KernelMode,
                            NULL);
            if (!KeInsertQueueApc(&Target->Apcs[i], Target, NULL, IO_NO_INCREMENT))
            {
                ok(FALSE, "Round %lu: APC %lu was not queued\n", Rounds, i);
                InterlockedIncrement(&Target->Delivered);
            }
        }

        if (!WaitForValue(&Target->Delivered, APCS_PER_ROUND))
        {
            Lost++;
            Delivered = Target->Delivered;
            ok(FALSE, "Round %lu: only %ld of %d APCs were delivered\n",
               Rounds, Delivered, APCS_PER_ROUND);

            /* The next APC wakes the thread, and brings the lost one along */
            Target->Delivered = Delivered - 1;
            KeInitializeApc(&Flush,
                            Target->Thread,
                            OriginalApcEnvironment,
                            ApcKernelRoutine,
                            NULL,
                            NULL,
                            KernelMode,
                            NULL);
            KeInsertQueueApc(&Flush, Target, NULL, IO_NO_INCREMENT);
            ok(WaitForValue(&Target->Delivered, APCS_PER_ROUND),
               "The thread takes no APCs any more\n");
        }

        /*
         * All APCs can be delivered before the thread waits for Done. Let it
         * finish the round, or this Done and the next one become the same.
         */
        if (!WaitForValue(&Target->Finished, Rounds))
        {
            Lost++;
            ok(FALSE, "Round %lu: the thread did not wake up\n", Rounds);
        }
    }

    KeRevertToUserAffinityThread();

    trace("%lu rounds of %d APCs\n", Rounds, APCS_PER_ROUND);
    ok(Lost == 0, "An APC was lost\n");

    /* Stop is set last, once the thread cannot miss the event */
    Target->Stop = TRUE;
    KmtFinishThread(Target->Thread, &Target->Start);
    ExFreePoolWithTag(Target, 'RAmK');
}
