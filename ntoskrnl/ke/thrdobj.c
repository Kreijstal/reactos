/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/ke/thrdobj.c
 * PURPOSE:         Implements routines to manage the Kernel Thread Object
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

extern EX_WORK_QUEUE ExWorkerQueue[MaximumWorkQueue];
extern LIST_ENTRY PspReaperListHead;

/* FUNCTIONS *****************************************************************/

UCHAR
NTAPI
KeFindNextRightSetAffinity(IN UCHAR Number,
                           IN KAFFINITY Set)
{
    KAFFINITY Bit;
    ULONG Result;
    ASSERT(Set != 0);

    /* Calculate the mask */
    Bit = (AFFINITY_MASK(Number) - 1) & Set;

    /* If it's 0, use the one we got */
    if (!Bit) Bit = Set;

    /* Now find the right set and return it */
    BitScanReverseAffinity(&Result, Bit);
    return (UCHAR)Result;
}

BOOLEAN
NTAPI
KeReadStateThread(IN PKTHREAD Thread)
{
    ASSERT_THREAD(Thread);

    /* Return signal state */
    return (BOOLEAN)Thread->Header.SignalState;
}

KPRIORITY
NTAPI
KeQueryBasePriorityThread(IN PKTHREAD Thread)
{
    LONG BaseIncrement;
    KIRQL OldIrql;
    PKPROCESS Process;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Raise IRQL to synch level */
    OldIrql = KeRaiseIrqlToSynchLevel();

    /* Lock the thread */
    KiAcquireThreadLock(Thread);

    /* Get the Process via the OriginalApcEnvironment pointer. */
#if (NTDDI_VERSION >= NTDDI_WIN10)
    /* Win10 KTHREAD: when attached, SavedApcState carries the parent process;
     * otherwise ApcState is the only environment. */
    Process = (Thread->ApcStateIndex == AttachedApcEnvironment) ?
              Thread->SavedApcState.Process : Thread->ApcState.Process;
#else
    Process = Thread->ApcStatePointer[OriginalApcEnvironment]->Process;
#endif

    /* Calculate the base increment */
    BaseIncrement = Thread->BasePriority - Process->BasePriority;

    /* If saturation occured, return the saturation increment instead */
    if (Thread->Saturation) BaseIncrement = (HIGH_PRIORITY + 1) / 2 *
                                            Thread->Saturation;

    /* Release thread lock */
    KiReleaseThreadLock(Thread);

    /* Lower IRQl and return Increment */
    KeLowerIrql(OldIrql);
    return BaseIncrement;
}

BOOLEAN
NTAPI
KeSetDisableBoostThread(IN OUT PKTHREAD Thread,
                        IN BOOLEAN Disable)
{
    ASSERT_THREAD(Thread);

    /* Check if we're enabling or disabling */
    if (Disable)
    {
        /* Set the bit */
        return InterlockedBitTestAndSet(&Thread->ThreadFlags, 1);
    }
    else
    {
        /* Remove the bit */
        return InterlockedBitTestAndReset(&Thread->ThreadFlags, 1);
    }
}

VOID
NTAPI
KeReadyThread(IN PKTHREAD Thread)
{
    KIRQL OldIrql;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the Dispatcher Database */
    OldIrql = KiAcquireDispatcherLock();

    /* Make the thread ready */
    KiReadyThread(Thread);

    /* Unlock dispatcher database */
    KiReleaseDispatcherLock(OldIrql);
}

ULONG
NTAPI
KeAlertResumeThread(IN PKTHREAD Thread)
{
    ULONG PreviousCount;
    KLOCK_QUEUE_HANDLE ApcLock;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the Dispatcher Database and the APC Queue */
    KiAcquireApcLockRaiseToSynch(Thread, &ApcLock);
    KiAcquireDispatcherLockAtSynchLevel();

    /* Return if Thread is already alerted. */
    if (!Thread->Alerted[KernelMode])
    {
        /* If it's Blocked, unblock if it we should */
        if ((Thread->State == Waiting) && (Thread->Alertable))
        {
            /* Abort the wait */
            KiUnwaitThread(Thread, STATUS_ALERTED, THREAD_ALERT_INCREMENT);
        }
        else
        {
            /* If not, simply Alert it */
            Thread->Alerted[KernelMode] = TRUE;
        }
    }

    /* Save the old Suspend Count */
    PreviousCount = Thread->SuspendCount;

    /* If the thread is suspended, decrease one of the suspend counts */
    if (PreviousCount)
    {
        /* Decrease count. If we are now zero, unwait it completely */
        Thread->SuspendCount--;
        if (!(Thread->SuspendCount) && !(Thread->FreezeCount))
        {
            /* Signal and satisfy. Win8 reworked the suspend mechanism:
             * the counted KSEMAPHORE was replaced with a binary
             * NotificationEvent (a single satisfied wait test releases
             * all waiters regardless of suspend depth), and KAPC
             * SuspendApc was folded into the multi-purpose SchedulerApc
             * slot. We poke the dispatcher header directly because the
             * dispatcher lock is already held - KeSetEvent would
             * re-acquire and deadlock. */
#if (NTDDI_VERSION < NTDDI_WIN8)
            Thread->SuspendSemaphore.Header.SignalState++;
            KiWaitTest(&Thread->SuspendSemaphore.Header, IO_NO_INCREMENT);
#else
            Thread->SuspendEvent.Header.SignalState = 1;
            KiWaitTest(&Thread->SuspendEvent.Header, IO_NO_INCREMENT);
#endif
        }
    }

    /* Release Locks and return the Old State */
    KiReleaseDispatcherLockFromSynchLevel();
    KiReleaseApcLockFromSynchLevel(&ApcLock);
    KiExitDispatcher(ApcLock.OldIrql);
    return PreviousCount;
}

BOOLEAN
NTAPI
KeAlertThread(IN PKTHREAD Thread,
              IN KPROCESSOR_MODE AlertMode)
{
    BOOLEAN PreviousState;
    KLOCK_QUEUE_HANDLE ApcLock;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the Dispatcher Database and the APC Queue */
    KiAcquireApcLockRaiseToSynch(Thread, &ApcLock);
    KiAcquireDispatcherLockAtSynchLevel();

    /* Save the Previous State */
    PreviousState = Thread->Alerted[AlertMode];

    /* Check if it's already alerted */
    if (!PreviousState)
    {
        /* Check if the thread is alertable, and blocked in the given mode */
        if ((Thread->State == Waiting) &&
            (Thread->Alertable) &&
            (AlertMode <= Thread->WaitMode))
        {
            /* Abort the wait to alert the thread */
            KiUnwaitThread(Thread, STATUS_ALERTED, THREAD_ALERT_INCREMENT);
        }
        else
        {
            /* Otherwise, merely set the alerted state */
            Thread->Alerted[AlertMode] = TRUE;
        }
    }

    /* Release the Dispatcher Lock */
    KiReleaseDispatcherLockFromSynchLevel();
    KiReleaseApcLockFromSynchLevel(&ApcLock);
    KiExitDispatcher(ApcLock.OldIrql);

    /* Return the old state */
    return PreviousState;
}

VOID
NTAPI
KeBoostPriorityThread(IN PKTHREAD Thread,
                      IN KPRIORITY Increment)
{
    KIRQL OldIrql;
    KPRIORITY Priority;
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the thread, then the dispatcher database */
    OldIrql = KeRaiseIrqlToSynchLevel();
    KiAcquireThreadLock(Thread);
    KiAcquireDispatcherLockAtSynchLevel();

    /* Only threads in the dynamic range get boosts, and only one boost */
    if ((Thread->Priority < LOW_REALTIME_PRIORITY) &&
        !(Thread->PriorityDecrement))
    {
        /* Compute the new priority and see if it's higher */
        Priority = Thread->BasePriority + Increment;
        if (Priority > Thread->Priority)
        {
            if (Priority >= LOW_REALTIME_PRIORITY)
            {
                Priority = LOW_REALTIME_PRIORITY - 1;
            }

            /* Reset the quantum */
            Thread->Quantum = Thread->QuantumReset;

            /* Set the new Priority */
            KiSetPriorityThread(Thread, Priority);
        }
    }

    /* Release the dispatcher and thread locks */
    KiReleaseDispatcherLockFromSynchLevel();
    KiReleaseThreadLock(Thread);
    KiExitDispatcher(OldIrql);
}

ULONG
NTAPI
KeForceResumeThread(IN PKTHREAD Thread)
{
    KLOCK_QUEUE_HANDLE ApcLock;
    ULONG PreviousCount;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the APC Queue */
    KiAcquireApcLockRaiseToSynch(Thread, &ApcLock);

    /* Save the old Suspend Count */
    PreviousCount = Thread->SuspendCount + Thread->FreezeCount;

    /* If the thread is suspended, wake it up!!! */
    if (PreviousCount)
    {
        /* Unwait it completely */
        Thread->SuspendCount = 0;
#if (NTDDI_VERSION < NTDDI_WIN8)
        Thread->FreezeCount = 0;
#else
        InterlockedBitTestAndReset(&Thread->ThreadFlags, KTHREAD_FLAG_FREEZE_COUNT_BIT);
#endif

        /* Lock the dispatcher */
        KiAcquireDispatcherLockAtSynchLevel();

        /* Signal and satisfy. Same Win8 mechanism note as KeAlertResumeThread. */
#if (NTDDI_VERSION < NTDDI_WIN8)
        Thread->SuspendSemaphore.Header.SignalState++;
        KiWaitTest(&Thread->SuspendSemaphore.Header, IO_NO_INCREMENT);
#else
        Thread->SuspendEvent.Header.SignalState = 1;
        KiWaitTest(&Thread->SuspendEvent.Header, IO_NO_INCREMENT);
#endif

        /* Release the dispatcher */
        KiReleaseDispatcherLockFromSynchLevel();
    }

    /* Release Lock and return the Old State */
    KiReleaseApcLockFromSynchLevel(&ApcLock);
    KiExitDispatcher(ApcLock.OldIrql);
    return PreviousCount;
}

VOID
NTAPI
KeFreezeAllThreads(VOID)
{
    KLOCK_QUEUE_HANDLE LockHandle, ApcLock;
    PKTHREAD Current, CurrentThread = KeGetCurrentThread();
    PKPROCESS Process = CurrentThread->ApcState.Process;
    PLIST_ENTRY ListHead, NextEntry;
    LONG OldCount;
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the process */
    KiAcquireProcessLockRaiseToSynch(Process, &LockHandle);

    /* If someone is already trying to free us, try again */
    while (CurrentThread->FreezeCount)
    {
        /* Release and re-acquire the process lock so the APC will go through */
        KiReleaseProcessLock(&LockHandle);
        KiAcquireProcessLockRaiseToSynch(Process, &LockHandle);
    }

    /* Enter a critical region */
    KeEnterCriticalRegion();

#if (NTDDI_VERSION >= NTDDI_WIN8)
    /* The FreezeCount of a thread is a single bit here. Several threads can
     * freeze the process at once, so they are counted in the process. */
    InterlockedExchangeAdd(&Process->ProcessFlags, KPROCESS_FREEZE_COUNT_ONE);
#endif

    /* Loop the Process's Threads */
    ListHead = &Process->ThreadListHead;
    NextEntry = ListHead->Flink;
    do
    {
        /* Get the current thread */
        Current = CONTAINING_RECORD(NextEntry, KTHREAD, ThreadListEntry);

        /* Lock it */
        KiAcquireApcLockAtSynchLevel(Current, &ApcLock);

        /* Make sure it's not ours, and check if APCs are enabled */
        if ((Current != CurrentThread) && (Current->ApcQueueable))
        {
#if (NTDDI_VERSION < NTDDI_WIN8)
            /* Sanity check */
            OldCount = Current->FreezeCount;
            ASSERT(OldCount != MAXIMUM_SUSPEND_COUNT);

            /* Increase the freeze count */
            Current->FreezeCount++;
#else
            /* Mark it as frozen */
            OldCount = InterlockedBitTestAndSet(&Current->ThreadFlags,
                                                KTHREAD_FLAG_FREEZE_COUNT_BIT);
#endif

            /* Make sure it wasn't already frozen or suspended */
            if (!(OldCount) && !(Current->SuspendCount))
            {
                /* Did we already insert it? Win8 multiplexed
                 * SuspendApc into SchedulerApc - same KAPC slot, same
                 * Inserted flag semantics. */
#if (NTDDI_VERSION < NTDDI_WIN8)
                if (!Current->SuspendApc.Inserted)
                {
                    /* Insert the APC */
                    Current->SuspendApc.Inserted = TRUE;
                    KiInsertQueueApc(&Current->SuspendApc, IO_NO_INCREMENT);
                }
                else
                {
                    /* Lock the dispatcher */
                    KiAcquireDispatcherLockAtSynchLevel();

                    /* Unsignal the semaphore, the APC was already inserted */
                    Current->SuspendSemaphore.Header.SignalState--;

                    /* Release the dispatcher */
                    KiReleaseDispatcherLockFromSynchLevel();
                }
#else
                if (!Current->SchedulerApc.Inserted)
                {
                    /* Same stale-signal hazard as KeSuspendThread: the
                     * NotificationEvent survives the previous cycle
                     * signaled, so clear it before queueing the park
                     * APC. */
                    KiAcquireDispatcherLockAtSynchLevel();
                    Current->SuspendEvent.Header.SignalState = 0;
                    KiReleaseDispatcherLockFromSynchLevel();

                    Current->SchedulerApc.Inserted = TRUE;
                    KiInsertQueueApc(&Current->SchedulerApc, IO_NO_INCREMENT);
                }
                else
                {
                    /* The APC already pending: clear the suspend event
                     * so the resume below has to re-signal it. With a
                     * NotificationEvent there's no per-call counter to
                     * decrement; the binary state plus SuspendCount
                     * carries the depth. */
                    KiAcquireDispatcherLockAtSynchLevel();
                    Current->SuspendEvent.Header.SignalState = 0;
                    KiReleaseDispatcherLockFromSynchLevel();
                }
#endif
            }
        }

        /* Release the APC lock */
        KiReleaseApcLockFromSynchLevel(&ApcLock);

        /* Move to the next thread */
        NextEntry = NextEntry->Flink;
    } while (NextEntry != ListHead);

    /* Release the process lock and exit the dispatcher */
    KiReleaseProcessLockFromSynchLevel(&LockHandle);
    KiExitDispatcher(LockHandle.OldIrql);
}

ULONG
NTAPI
KeResumeThread(IN PKTHREAD Thread)
{
    KLOCK_QUEUE_HANDLE ApcLock;
    ULONG PreviousCount;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the APC Queue */
    KiAcquireApcLockRaiseToSynch(Thread, &ApcLock);

    /* Save the Old Count */
    PreviousCount = Thread->SuspendCount;

    /* Check if it existed */
    if (PreviousCount)
    {
        /* Decrease the suspend count */
        Thread->SuspendCount--;

        /* Check if the thrad is still suspended or not */
        if ((!Thread->SuspendCount) && (!Thread->FreezeCount))
        {
            /* Acquire the dispatcher lock */
            KiAcquireDispatcherLockAtSynchLevel();

            /* Signal and satisfy. Win8 mechanism note as above. */
#if (NTDDI_VERSION < NTDDI_WIN8)
            Thread->SuspendSemaphore.Header.SignalState++;
            KiWaitTest(&Thread->SuspendSemaphore.Header, IO_NO_INCREMENT);
#else
            Thread->SuspendEvent.Header.SignalState = 1;
            KiWaitTest(&Thread->SuspendEvent.Header, IO_NO_INCREMENT);
#endif

            /* Release the dispatcher lock */
            KiReleaseDispatcherLockFromSynchLevel();
        }
    }

    /* Release APC Queue lock and return the Old State */
    KiReleaseApcLockFromSynchLevel(&ApcLock);
    KiExitDispatcher(ApcLock.OldIrql);
    return PreviousCount;
}

VOID
NTAPI
KeRundownThread(VOID)
{
    KIRQL OldIrql;
    PKTHREAD Thread = KeGetCurrentThread();
    PLIST_ENTRY NextEntry, ListHead;
    PKMUTANT Mutant;
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Optimized path if nothing is on the list at the moment */
    if (IsListEmpty(&Thread->MutantListHead)) return;

    /* Lock the Dispatcher Database */
    OldIrql = KiAcquireDispatcherLock();

    /* Get the List Pointers */
    ListHead = &Thread->MutantListHead;
    NextEntry = ListHead->Flink;
    while (NextEntry != ListHead)
    {
        /* Get the Mutant */
        Mutant = CONTAINING_RECORD(NextEntry, KMUTANT, MutantListEntry);
        ASSERT_MUTANT(Mutant);

        /* Make sure it's not terminating with APCs off */
        if (Mutant->ApcDisable)
        {
            /* Bugcheck the system */
            KeBugCheckEx(THREAD_TERMINATE_HELD_MUTEX,
                         (ULONG_PTR)Thread,
                         (ULONG_PTR)Mutant,
                         0,
                         0);
        }

        /* Now we can remove it */
        RemoveEntryList(&Mutant->MutantListEntry);

        /* Unconditionally abandon it */
        Mutant->Header.SignalState = 1;
        Mutant->Abandoned = TRUE;
        Mutant->OwnerThread = NULL;

        /* Check if the Wait List isn't empty */
        if (!IsListEmpty(&Mutant->Header.WaitListHead))
        {
            /* Wake the Mutant */
            KiWaitTest(&Mutant->Header, MUTANT_INCREMENT);
        }

        /* Move on */
        NextEntry = Thread->MutantListHead.Flink;
    }

    /* Release the Lock */
    KiReleaseDispatcherLock(OldIrql);
}

VOID
NTAPI
KeStartThread(IN OUT PKTHREAD Thread)
{
    KLOCK_QUEUE_HANDLE LockHandle;
#ifdef CONFIG_SMP
    PKNODE Node;
    PKPRCB NodePrcb;
    KAFFINITY Set, Mask;
#endif
    UCHAR IdealProcessor = 0;
    PKPROCESS Process = Thread->ApcState.Process;

    /* Setup static fields from parent */
    Thread->DisableBoost = Process->DisableBoost;
#if defined(_M_IX86) && (NTDDI_VERSION < NTDDI_LONGHORN)
    Thread->Iopl = Process->Iopl;
#endif
    Thread->SystemAffinityActive = FALSE;

    /* Lock the process */
    KiAcquireProcessLockRaiseToSynch(Process, &LockHandle);

    /* Inherit the process scheduling parameters */
    Thread->Quantum = Process->QuantumReset;
    Thread->QuantumReset = Process->QuantumReset;
    Thread->Priority = Process->BasePriority;
    Thread->BasePriority = Process->BasePriority;
#if (NTDDI_VERSION >= NTDDI_WIN7)
    /* At Win7+, Affinity/UserAffinity are GROUP_AFFINITY structs */
    Thread->Affinity.Mask = Process->Affinity;
    Thread->UserAffinity.Mask = Process->Affinity;
#else
    Thread->Affinity = Process->Affinity;
    Thread->UserAffinity = Process->Affinity;
#endif

#ifdef CONFIG_SMP
    /* Get the KNODE and its PRCB */
    Node = KeNodeBlock[Process->IdealNode];
    NodePrcb = KiProcessorBlock[Process->ThreadSeed];

    /* Calculate affinity mask */
#ifdef _M_ARM
    DbgBreakPoint();
    Set = 0;
#else
    Set = ~NodePrcb->MultiThreadProcessorSet;
#endif
    Mask = Node->ProcessorMask & Process->Affinity;
    Set &= Mask;
    if (Set) Mask = Set;

    /* Get the new thread seed */
    IdealProcessor = KeFindNextRightSetAffinity(Process->ThreadSeed, Mask);
    Process->ThreadSeed = IdealProcessor;

    /* Sanity check */
#if (NTDDI_VERSION >= NTDDI_WIN7)
    ASSERT((Thread->UserAffinity.Mask & AFFINITY_MASK(IdealProcessor)));
#else
    ASSERT((Thread->UserAffinity & AFFINITY_MASK(IdealProcessor)));
#endif
#endif

    /* Set the Ideal Processor */
    Thread->IdealProcessor = IdealProcessor;
    Thread->UserIdealProcessor = IdealProcessor;

    /* Lock the Dispatcher Database */
    KiAcquireDispatcherLockAtSynchLevel();

    /* Insert the thread into the process list */
    InsertTailList(&Process->ThreadListHead, &Thread->ThreadListEntry);

    /* Increase the stack count */
    ASSERT(Process->StackCount != MAXULONG_PTR);
    Process->StackCount++;

    /* Release locks and return */
    KiReleaseDispatcherLockFromSynchLevel();
    KiReleaseProcessLock(&LockHandle);
}

VOID
NTAPI
KiSuspendRundown(IN PKAPC Apc)
{
    /* Does nothing */
    UNREFERENCED_PARAMETER(Apc);
}

VOID
NTAPI
KiSuspendNop(IN PKAPC Apc,
             IN PKNORMAL_ROUTINE *NormalRoutine,
             IN PVOID *NormalContext,
             IN PVOID *SystemArgument1,
             IN PVOID *SystemArgument2)
{
    /* Does nothing */
    UNREFERENCED_PARAMETER(Apc);
    UNREFERENCED_PARAMETER(NormalRoutine);
    UNREFERENCED_PARAMETER(NormalContext);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);
}

VOID
NTAPI
KiSuspendThread(IN PVOID NormalContext,
                IN PVOID SystemArgument1,
                IN PVOID SystemArgument2)
{
    /* Non-alertable kernel-mode suspended wait. Win8 swapped the
     * counted KSEMAPHORE for a KEVENT NotificationEvent - semantically
     * the wait still blocks until the resume path satisfies the object,
     * but the satisfy uses the binary event interface. */
#if (NTDDI_VERSION < NTDDI_WIN8)
    KeWaitForSingleObject(&KeGetCurrentThread()->SuspendSemaphore,
                          Suspended,
                          KernelMode,
                          FALSE,
                          NULL);
#else
    KeWaitForSingleObject(&KeGetCurrentThread()->SuspendEvent,
                          Suspended,
                          KernelMode,
                          FALSE,
                          NULL);
#endif
}

ULONG
NTAPI
KeSuspendThread(PKTHREAD Thread)
{
    KLOCK_QUEUE_HANDLE ApcLock;
    ULONG PreviousCount;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the APC Queue */
    KiAcquireApcLockRaiseToSynch(Thread, &ApcLock);

    /* Save the Old Count */
    PreviousCount = Thread->SuspendCount;

    /* Handle the maximum */
    if (PreviousCount == MAXIMUM_SUSPEND_COUNT)
    {
        /* Raise an exception */
        KiReleaseApcLock(&ApcLock);
        RtlRaiseStatus(STATUS_SUSPEND_COUNT_EXCEEDED);
    }

    /* Should we bother to queue at all? */
    if (Thread->ApcQueueable)
    {
        /* Increment the suspend count */
        Thread->SuspendCount++;

        /* Check if we should suspend it */
        if (!(PreviousCount) && !(Thread->FreezeCount))
        {
            /* Is the APC already inserted? Win8: the suspend hook lives
             * in the multi-purpose SchedulerApc; the resume path is a
             * single-shot KEVENT::SetEvent. */
#if (NTDDI_VERSION < NTDDI_WIN8)
            if (!Thread->SuspendApc.Inserted)
            {
                /* Not inserted, insert it */
                Thread->SuspendApc.Inserted = TRUE;
                KiInsertQueueApc(&Thread->SuspendApc, IO_NO_INCREMENT);
            }
            else
            {
                /* Lock the dispatcher */
                KiAcquireDispatcherLockAtSynchLevel();

                /* Unsignal the semaphore, the APC was already inserted */
                Thread->SuspendSemaphore.Header.SignalState--;

                /* Release the dispatcher */
                KiReleaseDispatcherLockFromSynchLevel();
            }
#else
            if (!Thread->SchedulerApc.Inserted)
            {
                /* A previous suspend/resume cycle leaves the
                 * NotificationEvent signaled - a satisfied wait does not
                 * consume the signal the way the old semaphore count
                 * decrement did. Clear it before queueing the park APC,
                 * or the fresh suspend wait is satisfied instantly by
                 * the stale signal and the thread keeps running while
                 * its caller believes it is suspended. */
                KiAcquireDispatcherLockAtSynchLevel();
                Thread->SuspendEvent.Header.SignalState = 0;
                KiReleaseDispatcherLockFromSynchLevel();

                Thread->SchedulerApc.Inserted = TRUE;
                KiInsertQueueApc(&Thread->SchedulerApc, IO_NO_INCREMENT);
            }
            else
            {
                /* Already pending: clear the event so the future
                 * resume has to set it again. Binary state, not a
                 * counter - SuspendCount carries the actual depth. */
                KiAcquireDispatcherLockAtSynchLevel();
                Thread->SuspendEvent.Header.SignalState = 0;
                KiReleaseDispatcherLockFromSynchLevel();
            }
#endif
        }
    }

    /* Release Lock and return the Old State */
    KiReleaseApcLockFromSynchLevel(&ApcLock);
    KiExitDispatcher(ApcLock.OldIrql);
    return PreviousCount;
}

VOID
NTAPI
KeThawAllThreads(VOID)
{
    KLOCK_QUEUE_HANDLE LockHandle, ApcLock;
    PKTHREAD Current, CurrentThread = KeGetCurrentThread();
    PKPROCESS Process = CurrentThread->ApcState.Process;
    PLIST_ENTRY ListHead, NextEntry;
    LONG OldCount;
    BOOLEAN LastFreeze = TRUE;
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the process */
    KiAcquireProcessLockRaiseToSynch(Process, &LockHandle);

#if (NTDDI_VERSION >= NTDDI_WIN8)
    /* The threads stay frozen while another thread needs that */
    ASSERT(Process->FreezeCount > 0);
    InterlockedExchangeAdd(&Process->ProcessFlags, -KPROCESS_FREEZE_COUNT_ONE);
    LastFreeze = (Process->FreezeCount == 0);
#endif

    /* Loop the Process's Threads */
    ListHead = &Process->ThreadListHead;
    NextEntry = ListHead->Flink;
    do
    {
        /* Get the current thread */
        Current = CONTAINING_RECORD(NextEntry, KTHREAD, ThreadListEntry);

        /* Lock it */
        KiAcquireApcLockAtSynchLevel(Current, &ApcLock);

        /* Make sure we are frozen */
        OldCount = Current->FreezeCount;
        if ((OldCount) && (LastFreeze))
        {
            /* Decrease the freeze count */
#if (NTDDI_VERSION < NTDDI_WIN8)
            Current->FreezeCount--;
#else
            InterlockedBitTestAndReset(&Current->ThreadFlags,
                                       KTHREAD_FLAG_FREEZE_COUNT_BIT);
#endif

            /* Check if both counts are zero now */
            if (!(Current->SuspendCount) && (!Current->FreezeCount))
            {
                /* Lock the dispatcher */
                KiAcquireDispatcherLockAtSynchLevel();

                /* Signal and satisfy. Win8 mechanism note as above. */
#if (NTDDI_VERSION < NTDDI_WIN8)
                Current->SuspendSemaphore.Header.SignalState++;
                KiWaitTest(&Current->SuspendSemaphore, 0);
#else
                Current->SuspendEvent.Header.SignalState = 1;
                KiWaitTest(&Current->SuspendEvent, 0);
#endif

                /* Unlock the dispatcher */
                KiReleaseDispatcherLockFromSynchLevel();
            }
        }

        /* Release the APC lock */
        KiReleaseApcLockFromSynchLevel(&ApcLock);

        /* Go to the next one */
        NextEntry = NextEntry->Flink;
    } while (NextEntry != ListHead);

    /* Release the process lock and exit the dispatcher */
    KiReleaseProcessLockFromSynchLevel(&LockHandle);
    KiExitDispatcher(LockHandle.OldIrql);

    /* Leave the critical region */
    KeLeaveCriticalRegion();
}

BOOLEAN
NTAPI
KeTestAlertThread(IN KPROCESSOR_MODE AlertMode)
{
    PKTHREAD Thread = KeGetCurrentThread();
    BOOLEAN OldState;
    KLOCK_QUEUE_HANDLE ApcLock;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the Dispatcher Database and the APC Queue */
    KiAcquireApcLockRaiseToSynch(Thread, &ApcLock);

    /* Save the old State */
    OldState = Thread->Alerted[AlertMode];

    /* Check the Thread is alerted */
    if (OldState)
    {
        /* Disable alert for this mode */
        Thread->Alerted[AlertMode] = FALSE;
    }
    else if ((AlertMode != KernelMode) &&
             (!IsListEmpty(&Thread->ApcState.ApcListHead[UserMode])))
    {
        /* If the mode is User and the Queue isn't empty, set Pending */
        Thread->ApcState.UserApcPending = TRUE;
    }

    /* Release Locks and return the Old State */
    KiReleaseApcLock(&ApcLock);
    return OldState;
}

NTSTATUS
NTAPI
KeInitThread(IN OUT PKTHREAD Thread,
             IN PVOID KernelStack,
             IN PKSYSTEM_ROUTINE SystemRoutine,
             IN PKSTART_ROUTINE StartRoutine,
             IN PVOID StartContext,
             IN PCONTEXT Context,
             IN PVOID Teb,
             IN PKPROCESS Process)
{
    BOOLEAN AllocatedStack = FALSE;
    ULONG i;
    PKWAIT_BLOCK TimerWaitBlock;
    PKTIMER Timer;
    NTSTATUS Status;

    /* Initialize the Dispatcher Header */
    Thread->Header.Type = ThreadObject;
    Thread->Header.ThreadControlFlags = 0;
    Thread->Header.DebugActive = FALSE;
    Thread->Header.SignalState = 0;
    InitializeListHead(&(Thread->Header.WaitListHead));

    /* Initialize the Mutant List */
    InitializeListHead(&Thread->MutantListHead);

    /* Initialize the wait blocks */
    for (i = 0; i< (THREAD_WAIT_OBJECTS + 1); i++)
    {
        /* Put our pointer */
        Thread->WaitBlock[i].Thread = Thread;
    }

    /* Set swap settings */
    Thread->EnableStackSwap = TRUE;
    Thread->IdealProcessor = 1;
#if (NTDDI_VERSION < NTDDI_WIN7)
    Thread->SwapBusy = FALSE;
#else
    /* Win7+ reuses Running as the swap-busy handshake flag (see
     * KiSetThreadSwapBusy); start it cleared so the first switch-to spin
     * doesn't block on a stale value. */
    Thread->Running = FALSE;
#endif
    Thread->KernelStackResident = TRUE;
    Thread->AdjustReason = AdjustNone;

    /* Initialize the lock */
    KeInitializeSpinLock(&Thread->ThreadLock);

    /* Setup the Service Descriptor Table for Native Calls.
     * The per-thread KTHREAD ServiceTable exists on all i386 targets and on
     * pre-Vista amd64 (NT 5.2); Vista+ amd64 dropped it in favour of the
     * GuiThread flag, so only assign it where the field is present. */
#if !defined(_WIN64) || (NTDDI_VERSION < NTDDI_LONGHORN)
    Thread->ServiceTable = KeServiceDescriptorTable;
#endif

    /* Setup APC Fields */
    InitializeListHead(&Thread->ApcState.ApcListHead[KernelMode]);
    InitializeListHead(&Thread->ApcState.ApcListHead[UserMode]);
    Thread->ApcState.Process = Process;
#if (NTDDI_VERSION < NTDDI_WIN10)
    Thread->ApcStatePointer[OriginalApcEnvironment] = &Thread->ApcState;
    Thread->ApcStatePointer[AttachedApcEnvironment] = &Thread->SavedApcState;
#endif
    Thread->ApcStateIndex = OriginalApcEnvironment;
    Thread->ApcQueueable = TRUE;
#if (NTDDI_VERSION < NTDDI_WIN8)
    /* Pre-Win8: separate per-thread APC queue lock; Win8+ folded onto
     * KTHREAD::ThreadLock which the dispatcher already initialises. */
    KeInitializeSpinLock(&Thread->ApcQueueLock);
#endif

    /* Initialize the Suspend APC. Win8 reorganised the KTHREAD: the
     * dedicated SuspendApc/SuspendSemaphore pair was replaced with a
     * multi-purpose SchedulerApc + a binary SuspendEvent
     * (NotificationEvent). The semantics shift accordingly - the
     * counted KSEMAPHORE became a single notification - but the
     * caller-visible KeSuspendThread/KeResumeThread contract is
     * preserved by tracking depth in SuspendCount and using
     * SetEvent-on-final-resume to release all waiters. */
#if (NTDDI_VERSION < NTDDI_WIN8)
    KeInitializeApc(&Thread->SuspendApc,
                    Thread,
                    OriginalApcEnvironment,
                    KiSuspendNop,
                    KiSuspendRundown,
                    KiSuspendThread,
                    KernelMode,
                    NULL);

    /* Initialize the Suspend Semaphore */
    KeInitializeSemaphore(&Thread->SuspendSemaphore, 0, 2);
#else
    KeInitializeApc(&Thread->SchedulerApc,
                    Thread,
                    OriginalApcEnvironment,
                    KiSuspendNop,
                    KiSuspendRundown,
                    KiSuspendThread,
                    KernelMode,
                    NULL);

    /* Initialize the Suspend Event as a NotificationEvent - a single
     * SetEvent on full resume releases all waiters atomically. */
    KeInitializeEvent(&Thread->SuspendEvent, NotificationEvent, FALSE);
#endif

    /* Setup the timer */
    Timer = &Thread->Timer;
    KeInitializeTimer(Timer);
    TimerWaitBlock = &Thread->WaitBlock[TIMER_WAIT_BLOCK];
    TimerWaitBlock->Object = Timer;
    TimerWaitBlock->WaitKey = STATUS_TIMEOUT;
    TimerWaitBlock->WaitType = WaitAny;
    KiSetNextWaitBlock(TimerWaitBlock, NULL);

    /* Link the two wait lists together */
    TimerWaitBlock->WaitListEntry.Flink = &Timer->Header.WaitListHead;
    TimerWaitBlock->WaitListEntry.Blink = &Timer->Header.WaitListHead;

    /* Set the TEB and process */
    Thread->Teb = Teb;
    Thread->Process = Process;

    /* Check if we have a kernel stack */
    if (!KernelStack)
    {
        /* We don't, allocate one */
        KernelStack = MmCreateKernelStack(FALSE, 0);
        if (!KernelStack) return STATUS_INSUFFICIENT_RESOURCES;

        /* Remember for later */
        AllocatedStack = TRUE;
    }

    /* Set the Thread Stacks */
    Thread->InitialStack = KernelStack;
    Thread->StackBase = KernelStack;
#if (NTDDI_VERSION >= NTDDI_WIN8)
    Thread->StackLimit = (volatile PVOID)((ULONG_PTR)KernelStack - KERNEL_STACK_SIZE);
#else
    Thread->StackLimit = (ULONG_PTR)KernelStack - KERNEL_STACK_SIZE;
#endif
    Thread->KernelStackResident = TRUE;

    /* Enter SEH to avoid crashes due to user mode */
    Status = STATUS_SUCCESS;
    _SEH2_TRY
    {
        /* Initialize the Thread Context */
        KiInitializeContextThread(Thread,
                                  SystemRoutine,
                                  StartRoutine,
                                  StartContext,
                                  Context);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        /* Set failure status */
        Status = STATUS_UNSUCCESSFUL;

        /* Check if a stack was allocated */
        if (AllocatedStack)
        {
            /* Delete the stack */
            MmDeleteKernelStack((PVOID)Thread->StackBase, FALSE);
            Thread->InitialStack = NULL;
        }
    }
    _SEH2_END;

    /* Set the Thread to initialized */
    Thread->State = Initialized;
    return Status;
}

VOID
NTAPI
KeInitializeThread(IN PKPROCESS Process,
                   IN OUT PKTHREAD Thread,
                   IN PKSYSTEM_ROUTINE SystemRoutine,
                   IN PKSTART_ROUTINE StartRoutine,
                   IN PVOID StartContext,
                   IN PCONTEXT Context,
                   IN PVOID Teb,
                   IN PVOID KernelStack)
{
    /* Initialize and start the thread on success */
    if (NT_SUCCESS(KeInitThread(Thread,
                                KernelStack,
                                SystemRoutine,
                                StartRoutine,
                                StartContext,
                                Context,
                                Teb,
                                Process)))
    {
        /* Start it */
        KeStartThread(Thread);
    }
}

VOID
NTAPI
KeUninitThread(IN PKTHREAD Thread)
{
    /* Delete the stack */
    MmDeleteKernelStack((PVOID)Thread->StackBase, FALSE);
    Thread->InitialStack = NULL;
}

/* PUBLIC FUNCTIONS **********************************************************/

/*
 * @unimplemented
 */
VOID
NTAPI
KeCapturePersistentThreadState(IN PVOID CurrentThread,
                               IN ULONG Setting1,
                               IN ULONG Setting2,
                               IN ULONG Setting3,
                               IN ULONG Setting4,
                               IN ULONG Setting5,
                               IN PVOID ThreadState)
{
    UNIMPLEMENTED;
}

/*
 * @implemented
 */
#undef KeGetCurrentThread
PKTHREAD
NTAPI
KeGetCurrentThread(VOID)
{
    /* Return the current thread on this PCR */
    return _KeGetCurrentThread();
}

/*
 * @implemented
 */
#undef KeGetPreviousMode
UCHAR
NTAPI
KeGetPreviousMode(VOID)
{
    /* Return the previous mode of this thread */
    return _KeGetPreviousMode();
}

/*
 * @implemented
 */
ULONG
NTAPI
KeQueryRuntimeThread(IN PKTHREAD Thread,
                     OUT PULONG UserTime)
{
    ASSERT_THREAD(Thread);

    /* Return the User Time */
    *UserTime = Thread->UserTime;

    /* Return the Kernel Time */
    return Thread->KernelTime;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
KeSetKernelStackSwapEnable(IN BOOLEAN Enable)
{
    BOOLEAN PreviousState;
    PKTHREAD Thread = KeGetCurrentThread();

    /* Save Old State */
    PreviousState = Thread->EnableStackSwap;

    /* Set New State */
#if (NTDDI_VERSION < NTDDI_WIN8)
    Thread->EnableStackSwap = Enable;
#else
    if (Enable)
        InterlockedBitTestAndSet(&Thread->ThreadFlags, KTHREAD_FLAG_ENABLE_STACK_SWAP_BIT);
    else
        InterlockedBitTestAndReset(&Thread->ThreadFlags, KTHREAD_FLAG_ENABLE_STACK_SWAP_BIT);
#endif

    /* Return Old State */
    return PreviousState;
}

/*
 * @implemented
 */
KPRIORITY
NTAPI
KeQueryPriorityThread(IN PKTHREAD Thread)
{
    ASSERT_THREAD(Thread);

    /* Return the current priority */
    return Thread->Priority;
}

/*
 * @implemented
 */
VOID
NTAPI
KeRevertToUserAffinityThread(VOID)
{
    KIRQL OldIrql;
    PKPRCB Prcb;
    PKTHREAD NextThread, CurrentThread = KeGetCurrentThread();
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);
    ASSERT(CurrentThread->SystemAffinityActive != FALSE);

    /* Lock the thread (the affinity is guarded by it, see
     * KiSetAffinityThread), then the dispatcher database */
    OldIrql = KeRaiseIrqlToSynchLevel();
    KiAcquireThreadLock(CurrentThread);
    KiAcquireDispatcherLockAtSynchLevel();

    /* Set the user affinity and processor and disable system affinity.
     * On Win7+, Affinity/UserAffinity are GROUP_AFFINITY (16 bytes) whose
     * trailing Reserved[] bytes overlap separate KTHREAD fields per union
     * (Affinity hides ApcStateIndex/WaitBlockCount/IdealProcessor;
     * UserAffinity hides PreviousMode/BasePriority/...). A whole-struct
     * assignment would clobber ApcStateIndex with PreviousMode and later
     * crash KiInsertQueueApc when an APC with a matching state index gets
     * queued. Copy only the affinity bits. */
#if (NTDDI_VERSION >= NTDDI_WIN7)
    CurrentThread->Affinity.Mask = CurrentThread->UserAffinity.Mask;
    CurrentThread->Affinity.Group = CurrentThread->UserAffinity.Group;
#else
    CurrentThread->Affinity = CurrentThread->UserAffinity;
#endif
    CurrentThread->IdealProcessor = CurrentThread->UserIdealProcessor;
    CurrentThread->SystemAffinityActive = FALSE;

    /* Get the current PRCB and check if it doesn't match this affinity */
    Prcb = KeGetCurrentPrcb();
#if (NTDDI_VERSION >= NTDDI_WIN7)
    if (!(Prcb->SetMember & CurrentThread->Affinity.Mask))
#else
    if (!(Prcb->SetMember & CurrentThread->Affinity))
#endif
    {
        /* Lock the PRCB */
        KiAcquirePrcbLock(Prcb);

        /* Check if there's no next thread scheduled */
        if (!Prcb->NextThread)
        {
            /* Select a new thread and set it on standby */
            NextThread = KiSelectNextThread(Prcb);
            NextThread->State = Standby;
            Prcb->NextThread = NextThread;
        }

        /* Release the PRCB lock */
        KiReleasePrcbLock(Prcb);
    }

    /* Unlock the dispatcher database and the thread */
    KiReleaseDispatcherLockFromSynchLevel();
    KiReleaseThreadLock(CurrentThread);
    KiExitDispatcher(OldIrql);
}

/*
 * @implemented
 */
VOID
NTAPI
KeSetSystemGroupAffinityThread(
    _In_ PGROUP_AFFINITY Affinity,
    _Out_opt_ PGROUP_AFFINITY PreviousAffinity)
{
    PKTHREAD CurrentThread = KeGetCurrentThread();

    /* ReactOS only supports processor group 0 */
    ASSERT(Affinity->Group == 0);

    if (PreviousAffinity)
    {
        RtlZeroMemory(PreviousAffinity, sizeof(*PreviousAffinity));

        /* A zero mask tells KeRevertToUserGroupAffinityThread to restore
         * the user affinity; otherwise it restores this system affinity */
        if (CurrentThread->SystemAffinityActive)
        {
#if (NTDDI_VERSION >= NTDDI_WIN7)
            PreviousAffinity->Mask = CurrentThread->Affinity.Mask;
#else
            PreviousAffinity->Mask = CurrentThread->Affinity;
#endif
        }
    }

    KeSetSystemAffinityThread(Affinity->Mask);
}

/*
 * @implemented
 */
VOID
NTAPI
KeRevertToUserGroupAffinityThread(
    _In_ PGROUP_AFFINITY PreviousAffinity)
{
    ASSERT(PreviousAffinity->Group == 0);

    if (PreviousAffinity->Mask == 0)
    {
        /* KeRevertToUserAffinityThread asserts this, but reverting a thread
         * that never had a system affinity is a valid no-op here */
        if (KeGetCurrentThread()->SystemAffinityActive)
            KeRevertToUserAffinityThread();
    }
    else
    {
        KeSetSystemAffinityThread(PreviousAffinity->Mask);
    }
}

/*
 * @implemented
 *
 * Returns the system affinity the thread had before, or zero when it was
 * running on its user affinity; KeRevertToUserAffinityThreadEx takes that
 * value back.
 */
KAFFINITY
NTAPI
KeSetSystemAffinityThreadEx(
    _In_ KAFFINITY Affinity)
{
    PKTHREAD CurrentThread = KeGetCurrentThread();
    KAFFINITY PreviousAffinity = 0;

    if (CurrentThread->SystemAffinityActive)
    {
#if (NTDDI_VERSION >= NTDDI_WIN7)
        PreviousAffinity = CurrentThread->Affinity.Mask;
#else
        PreviousAffinity = CurrentThread->Affinity;
#endif
    }

    KeSetSystemAffinityThread(Affinity);
    return PreviousAffinity;
}

/*
 * @implemented
 */
VOID
NTAPI
KeRevertToUserAffinityThreadEx(
    _In_ KAFFINITY Affinity)
{
    if (Affinity == 0)
    {
        /* Back to the user affinity; a no-op for a thread that never had a
         * system affinity, like KeRevertToUserGroupAffinityThread */
        if (KeGetCurrentThread()->SystemAffinityActive)
            KeRevertToUserAffinityThread();
    }
    else
    {
        KeSetSystemAffinityThread(Affinity);
    }
}

/*
 * @implemented
 */
UCHAR
NTAPI
KeSetIdealProcessorThread(IN PKTHREAD Thread,
                          IN UCHAR Processor)
{
    CCHAR OldIdealProcessor;
    KIRQL OldIrql;
    ASSERT(Processor <= MAXIMUM_PROCESSORS);

    /* Lock the Dispatcher Database */
    OldIrql = KiAcquireDispatcherLock();

    /* Save Old Ideal Processor */
    OldIdealProcessor = Thread->UserIdealProcessor;

    /* Make sure a valid CPU was given */
    if (Processor < KeNumberProcessors)
    {
        /* Check if the user ideal CPU is in the affinity */
#if (NTDDI_VERSION >= NTDDI_WIN7)
        if (Thread->Affinity.Mask & AFFINITY_MASK(Processor))
#else
        if (Thread->Affinity & AFFINITY_MASK(Processor))
#endif
        {
            /* Set the ideal processor */
            Thread->IdealProcessor = Processor;

            /* Check if system affinity is used */
            if (!Thread->SystemAffinityActive)
            {
                /* It's not, so update the user CPU too */
                Thread->UserIdealProcessor = Processor;
            }
        }
    }

    /* Release dispatcher lock and return the old ideal CPU */
    KiReleaseDispatcherLock(OldIrql);
    return OldIdealProcessor;
}

/*
 * @implemented
 */
VOID
NTAPI
KeSetSystemAffinityThread(IN KAFFINITY Affinity)
{
    KIRQL OldIrql;
    PKPRCB Prcb;
    PKTHREAD NextThread, CurrentThread = KeGetCurrentThread();
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);
    ASSERT((Affinity & KeActiveProcessors) != 0);

    /* Lock the thread (the affinity is guarded by it, see
     * KiSetAffinityThread), then the dispatcher database */
    OldIrql = KeRaiseIrqlToSynchLevel();
    KiAcquireThreadLock(CurrentThread);
    KiAcquireDispatcherLockAtSynchLevel();

    /* Restore the affinity and enable system affinity */
#if (NTDDI_VERSION >= NTDDI_WIN7)
    CurrentThread->Affinity.Mask = Affinity;
#else
    CurrentThread->Affinity = Affinity;
#endif
    CurrentThread->SystemAffinityActive = TRUE;

#ifdef CONFIG_SMP
    /* Calculate the ideal processor from the affinity set */
    CurrentThread->IdealProcessor =
        KiFindIdealProcessor(Affinity, CurrentThread->IdealProcessor);
#endif

    /* Get the current PRCB and check if it doesn't match this affinity */
    Prcb = KeGetCurrentPrcb();
#if (NTDDI_VERSION >= NTDDI_WIN7)
    if (!(Prcb->SetMember & CurrentThread->Affinity.Mask))
#else
    if (!(Prcb->SetMember & CurrentThread->Affinity))
#endif
    {
        /* Lock the PRCB */
        KiAcquirePrcbLock(Prcb);

        /* Check if there's no next thread scheduled */
        if (!Prcb->NextThread)
        {
            /* Select a new thread and set it on standby */
            NextThread = KiSelectNextThread(Prcb);
            NextThread->State = Standby;
            Prcb->NextThread = NextThread;
        }

        /* Release the PRCB lock */
        KiReleasePrcbLock(Prcb);
    }

    /* Unlock the dispatcher database and the thread */
    KiReleaseDispatcherLockFromSynchLevel();
    KiReleaseThreadLock(CurrentThread);
    KiExitDispatcher(OldIrql);
}

/*
 * @implemented
 */
LONG
NTAPI
KeSetBasePriorityThread(IN PKTHREAD Thread,
                        IN LONG Increment)
{
    KIRQL OldIrql;
    KPRIORITY OldBasePriority, Priority, BasePriority;
    LONG OldIncrement;
    PKPROCESS Process;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Get the process */
    Process = Thread->ApcState.Process;

    /* Lock the thread, then the dispatcher database */
    OldIrql = KeRaiseIrqlToSynchLevel();
    KiAcquireThreadLock(Thread);
    KiAcquireDispatcherLockAtSynchLevel();

    /* Save the old base priority and increment */
    OldBasePriority = Thread->BasePriority;
    OldIncrement = OldBasePriority - Process->BasePriority;

    /* If priority saturation happened, use the saturated increment */
    if (Thread->Saturation) OldIncrement = (HIGH_PRIORITY + 1) / 2 *
                                            Thread->Saturation;

    /* Reset the saturation value */
    Thread->Saturation = 0;

    /* Now check if saturation is being used for the new value */
    if (abs(Increment) >= ((HIGH_PRIORITY + 1) / 2))
    {
        /* Check if we need positive or negative saturation */
        Thread->Saturation = (Increment > 0) ? 1 : -1;
    }

    /* Normalize the Base Priority */
    BasePriority = Process->BasePriority + Increment;
    if (Process->BasePriority >= LOW_REALTIME_PRIORITY)
    {
        /* Check if it's too low */
        if (BasePriority < LOW_REALTIME_PRIORITY)
        {
            /* Set it to the lowest real time level */
            BasePriority = LOW_REALTIME_PRIORITY;
        }

        /* Check if it's too high */
        if (BasePriority > HIGH_PRIORITY) BasePriority = HIGH_PRIORITY;

        /* We are at real time, so use the raw base priority */
        Priority = BasePriority;
    }
    else
    {
        /* Check if it's entering the real time range */
        if (BasePriority >= LOW_REALTIME_PRIORITY)
        {
            /* Set it to the highest dynamic level */
            BasePriority = LOW_REALTIME_PRIORITY - 1;
        }

        /* Check if it's too low and normalize it */
        if (BasePriority <= LOW_PRIORITY) BasePriority = 1;

        /* Check if Saturation is used */
        if (Thread->Saturation)
        {
            /* Use the raw base priority */
            Priority = BasePriority;
        }
        else
        {
            /* Otherwise, calculate the new priority */
            Priority = KiComputeNewPriority(Thread, 0);
            Priority += (BasePriority - OldBasePriority);

            /* Check if it entered the real-time range */
            if (Priority >= LOW_REALTIME_PRIORITY)
            {
                /* Normalize it down to the highest dynamic priority */
                Priority = LOW_REALTIME_PRIORITY - 1;
            }
            else if (Priority <= LOW_PRIORITY)
            {
                /* It went too low, normalize it */
                Priority = 1;
            }
        }
    }

    /* Finally set the new base priority */
    Thread->BasePriority = (SCHAR)BasePriority;

    /* Reset the decrements */
    Thread->PriorityDecrement = 0;

    /* Check if we're changing priority after all */
    if (Priority != Thread->Priority)
    {
        /* Reset the quantum and do the actual priority modification */
        Thread->Quantum = Thread->QuantumReset;
        KiSetPriorityThread(Thread, Priority);
    }

    /* Release the dispatcher database and the thread lock */
    KiReleaseDispatcherLockFromSynchLevel();
    KiReleaseThreadLock(Thread);
    KiExitDispatcher(OldIrql);
    return OldIncrement;
}

/*
 * @implemented
 */
KAFFINITY
NTAPI
KeSetAffinityThread(IN PKTHREAD Thread,
                    IN KAFFINITY Affinity)
{
    KIRQL OldIrql;
    KAFFINITY OldAffinity;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the thread, then the dispatcher database */
    OldIrql = KeRaiseIrqlToSynchLevel();
    KiAcquireThreadLock(Thread);
    KiAcquireDispatcherLockAtSynchLevel();

    /* Call the internal function */
    OldAffinity = KiSetAffinityThread(Thread, Affinity);

    /* Release the locks and return old affinity */
    KiReleaseDispatcherLockFromSynchLevel();
    KiReleaseThreadLock(Thread);
    KiExitDispatcher(OldIrql);
    return OldAffinity;
}

/*
 * @implemented
 */
KPRIORITY
NTAPI
KeSetPriorityThread(IN PKTHREAD Thread,
                    IN KPRIORITY Priority)
{
    KIRQL OldIrql;
    KPRIORITY OldPriority;
    ASSERT_THREAD(Thread);
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);
    ASSERT((Priority <= HIGH_PRIORITY) && (Priority >= LOW_PRIORITY));
    ASSERT(KeIsExecutingDpc() == FALSE);

    /* Lock the thread, then the dispatcher database */
    OldIrql = KeRaiseIrqlToSynchLevel();
    KiAcquireThreadLock(Thread);
    KiAcquireDispatcherLockAtSynchLevel();

    /* Save the old Priority and reset decrement */
    OldPriority = Thread->Priority;
    Thread->PriorityDecrement = 0;

    /* Make sure that an actual change is being done */
    if (Priority != Thread->Priority)
    {
        /* Reset the quantum */
        Thread->Quantum = Thread->QuantumReset;

        /* Check if priority is being set too low and normalize if so */
        if ((Thread->BasePriority != 0) && !(Priority)) Priority = 1;

        /* Set the new Priority */
        KiSetPriorityThread(Thread, Priority);
    }

    /* Release the dispatcher database and the thread lock */
    KiReleaseDispatcherLockFromSynchLevel();
    KiReleaseThreadLock(Thread);
    KiExitDispatcher(OldIrql);

    /* Return Old Priority */
    return OldPriority;
}

/*
 * @implemented
 */
VOID
NTAPI
KeTerminateThread(IN KPRIORITY Increment)
{
    PLIST_ENTRY *ListHead;
    PETHREAD Entry, SavedEntry;
    PETHREAD *ThreadAddr;
    KLOCK_QUEUE_HANDLE LockHandle;
    PKTHREAD Thread = KeGetCurrentThread();
    PKPROCESS Process = Thread->ApcState.Process;
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Lock the process */
    KiAcquireProcessLockRaiseToSynch(Process, &LockHandle);

    /* Make sure we won't get Swapped */
    KiSetThreadSwapBusy(Thread);

    /* Save the Kernel and User Times */
    Process->KernelTime += Thread->KernelTime;
    Process->UserTime += Thread->UserTime;

    /* Get the current entry and our Port */
    Entry = (PETHREAD)PspReaperListHead.Flink;
    ThreadAddr = &((PETHREAD)Thread)->ReaperLink;

    /* Add it to the reaper's list */
    do
    {
        /* Get the list head */
        ListHead = &PspReaperListHead.Flink;

        /* Link ourselves */
        *ThreadAddr = Entry;
        SavedEntry = Entry;

        /* Now try to do the exchange */
        Entry = InterlockedCompareExchangePointer((PVOID*)ListHead,
                                                  ThreadAddr,
                                                  Entry);

        /* Break out if the change was succesful */
    } while (Entry != SavedEntry);

    /* Acquire the dispatcher lock */
    KiAcquireDispatcherLockAtSynchLevel();

    /* Check if the reaper wasn't active */
    if (!Entry)
    {
        /* Activate it as a work item, directly through its Queue */
        KiInsertQueue(&ExWorkerQueue[HyperCriticalWorkQueue].WorkerQueue,
                      &PspReaperWorkItem.List,
                      FALSE);
    }

    /* Check the thread has an associated queue */
    if (Thread->Queue)
    {
        /* Remove it from the list, and handle the queue */
        RemoveEntryList(&Thread->QueueListEntry);
        KiActivateWaiterQueue(Thread->Queue);
    }

    /* Signal the thread */
    Thread->Header.SignalState = TRUE;
    if (!IsListEmpty(&Thread->Header.WaitListHead))
    {
        /* Unwait the threads */
        KxUnwaitThread(&Thread->Header, Increment);
    }

    /* Remove the thread from the list */
    RemoveEntryList(&Thread->ThreadListEntry);

    /* Release the process lock */
    KiReleaseProcessLockFromSynchLevel(&LockHandle);

    /* Set us as terminated, decrease the Process's stack count */
    Thread->State = Terminated;

    /* Decrease stack count */
    ASSERT(Process->StackCount != 0);
    ASSERT(Process->State == ProcessInMemory);
    Process->StackCount--;
    if (!(Process->StackCount) && !(IsListEmpty(&Process->ThreadListHead)))
    {
        /* FIXME: Swap stacks */
    }

    /* Rundown arch-specific parts */
    KiRundownThread(Thread);

    /* Swap to a new thread */
    KiReleaseDispatcherLockFromSynchLevel();
    KiCheckDeferredReadyList(KeGetCurrentPrcb());
    KiSwapThread(Thread, KeGetCurrentPrcb());
}

#ifdef CONFIG_SMP
/* Runs on every processor: charge the thread with the cycles it has used
 * since it was switched in, if it is running here */
static
ULONG_PTR
NTAPI
KiChargeRunningCycleTimeThread(
    _In_ ULONG_PTR Context)
{
    PKPRCB Prcb = KeGetCurrentPrcb();

    if (Prcb->CurrentThread == (PKTHREAD)Context)
    {
        KiChargeCurrentThreadCycleTime(Prcb);
    }

    return 0;
}
#endif

_IRQL_requires_max_(APC_LEVEL)
_IRQL_requires_min_(PASSIVE_LEVEL)
_IRQL_requires_same_
ULONG64
NTAPI
KeQueryTotalCycleTimeThread(
    _Inout_ PKTHREAD Thread,
    _Out_ PULONG64 CycleTimeStamp)
{
    PKPRCB Prcb;
    ULONG64 CurrentCycleTime, StartCycles, ThreadCycles, ElapsedCycles, TotalCycleTime;

    /* Check if the current thread's cycle time was requested */
    if (Thread == KeGetCurrentThread())
    {
        /* Disable interrupts to prevent preemption */
        NT_VERIFY(KeDisableInterrupts());

        /* Get the current cycle counter value */
        CurrentCycleTime = KxQueryProcessorCycleTime();

        /* Get the cycle counter value at the last preemption */
        Prcb = KeGetCurrentPrcb();
        StartCycles = Prcb->StartCycles;

        /* Get the thread's cycle time from the last preemption.
           We don't need synchronization here, since only the thread itself updates its cycle time. */
        ThreadCycles = ((PETHREAD)Thread)->CycleTime;

        /* Enable interrupts */
        KeRestoreInterrupts(TRUE);

        /* Calculate the elapsed cycles since the thread was scheduled */
        ElapsedCycles = CurrentCycleTime - StartCycles;

        /* Calculate the total cycle time */
        TotalCycleTime = ThreadCycles + ElapsedCycles;
    }
    else
    {
#ifdef CONFIG_SMP
        /* A thread running on another processor is charged its cycles only
         * when it is switched out. Interrupt that processor, as Windows does,
         * to charge the cycles it has used since it was switched in. */
        if (Thread->State == Running)
        {
            KeIpiGenericCall(KiChargeRunningCycleTimeThread, (ULONG_PTR)Thread);
        }
#endif

        /* Get the current cycle counter value */
        CurrentCycleTime = KxQueryProcessorCycleTime();

        /* Get the thread's cycle time from the last update (switch or IPI) */
        TotalCycleTime = KiReadThreadCycleTime(Thread);
    }

    /* Return the current cycle counter value as the time stamp */
    if (CycleTimeStamp)
    {
        *CycleTimeStamp = CurrentCycleTime;
    }

    /* Return the total cycle time */
    return TotalCycleTime;
}
