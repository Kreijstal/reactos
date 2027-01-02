/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/ke/thrdschd.c
 * PURPOSE:         Kernel Thread Scheduler (Affinity, Priority, Scheduling)
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#ifdef _WIN64
# define InterlockedOrSetMember(Destination, SetMember) \
    InterlockedOr64((PLONG64)Destination, SetMember);
# define InterlockedClearSetMember(Destination, SetMember) \
    InterlockedAnd64((PLONG64)Destination, ~(LONG64)(SetMember));
#else
# define InterlockedOrSetMember(Destination, SetMember) \
    InterlockedOr((PLONG)Destination, SetMember);
# define InterlockedClearSetMember(Destination, SetMember) \
    InterlockedAnd((PLONG)Destination, ~(LONG)(SetMember));
#endif

/* GLOBALS *******************************************************************/

KAFFINITY KiIdleSummary;
KAFFINITY KiIdleSMTSummary;

/* FUNCTIONS *****************************************************************/

PKTHREAD
FASTCALL
KiIdleSchedule(IN PKPRCB Prcb)
{
    /* FIXME: TODO */
    ASSERTMSG("SMP: Not yet implemented\n", FALSE);
    return NULL;
}

VOID
FASTCALL
KiProcessDeferredReadyList(IN PKPRCB Prcb)
{
    PSINGLE_LIST_ENTRY ListEntry;
    PKTHREAD Thread;

    /* Make sure there is something on the ready list */
    ASSERT(Prcb->DeferredReadyListHead.Next != NULL);

    /* Get the first entry and clear the list */
    ListEntry = Prcb->DeferredReadyListHead.Next;
    Prcb->DeferredReadyListHead.Next = NULL;

    /* Start processing loop */
    do
    {
        /* Get the thread and advance to the next entry */
        Thread = CONTAINING_RECORD(ListEntry, KTHREAD, SwapListEntry);
        ListEntry = ListEntry->Next;

        /* Make the thread ready */
        KiDeferredReadyThread(Thread);
    } while (ListEntry != NULL);

    /* Make sure the ready list is still empty */
    ASSERT(Prcb->DeferredReadyListHead.Next == NULL);
}

VOID
FASTCALL
KiQueueReadyThread(IN PKTHREAD Thread,
                   IN PKPRCB Prcb)
{
    /* Call the macro. We keep the API for compatibility with ASM code */
    KxQueueReadyThread(Thread, Prcb);
}

#ifdef CONFIG_SMP
ULONG
NTAPI
KiFindIdealProcessor(
    _In_ KAFFINITY ProcessorSet,
    _In_ UCHAR OriginalIdealProcessor)
{
    PKPRCB OriginalIdealPrcb;
    KAFFINITY NodeMask;
    ULONG Processor;

    /* Check if we can use the original ideal processor */
    if (ProcessorSet & AFFINITY_MASK(OriginalIdealProcessor))
    {
        /* We can, so use it */
        return OriginalIdealProcessor;
    }

    /* Only use active processors */
    ProcessorSet &= KeActiveProcessors;

    /* Get the original ideal PRCB */
    OriginalIdealPrcb = KiProcessorBlock[OriginalIdealProcessor];

    /* Check if we can use the original node */
    NodeMask = OriginalIdealPrcb->ParentNode->ProcessorMask & ProcessorSet;
    if (NodeMask)
    {
        /* Use the node set instead */
        ProcessorSet = NodeMask;
    }

    /* Calculate the ideal CPU from the affinity set */
    BitScanReverseAffinity(&Processor, ProcessorSet);
    return Processor;
}

static
ULONG
KiSelectNextProcessor(
    _In_ PKTHREAD Thread)
{
    KAFFINITY PreferredSet, IdleSet;
    ULONG Processor;

    /* Start with the affinity */
#if (NTDDI_VERSION >= NTDDI_WIN7)
    PreferredSet = Thread->Affinity.Mask;
#else
    PreferredSet = Thread->Affinity;
#endif

    /* If we have matching idle processors, use them */
    IdleSet = PreferredSet & KiIdleSummary;
    if (IdleSet != 0)
    {
        PreferredSet = IdleSet;
    }

    /* Check if we can use the ideal processor */
    if (PreferredSet & AFFINITY_MASK(Thread->IdealProcessor))
    {
        return Thread->IdealProcessor;
    }

    /* Return the first set bit */
    NT_VERIFY(BitScanForwardAffinity(&Processor, PreferredSet) != FALSE);
    ASSERT(Processor < KeNumberProcessors);

    return Processor;
}

/*
 * Prcb, the current processor, has nothing of its own to run: take the highest
 * priority thread that may run here from the ready list of another processor.
 * A thread is queued on a processor that is busy when it is readied while no
 * processor is idle, or when it is preempted there. Nothing else moves it
 * when another processor goes idle later, and it then waits for that busy
 * processor however long its current thread runs. Windows searches the other
 * processors this way when one is about to go idle (KiSwapThread, idle
 * scheduling).
 *
 * Called with the lock of Prcb held. The lock of the other processor is only
 * tried for, since that processor may be waiting for ours.
 *
 * A thread that is still being switched out on its processor (swap busy) is
 * left alone. The processor that takes a thread waits in KiSwapContext for
 * its context to be saved, and does so before it saves the context of its
 * own thread: two processors each taking the other's outgoing thread would
 * wait for each other forever. Only the idle loop, whose outgoing thread
 * (the idle thread) no one takes, looks again for such a thread
 * (KiStealPending).
 */
static UCHAR KiStealSkippedBusy[MAXIMUM_PROCESSORS];

static
BOOLEAN
KiIsThreadSwapBusy(
    _In_ PKTHREAD Thread)
{
#if (NTDDI_VERSION < NTDDI_WIN7)
    return Thread->SwapBusy != FALSE;
#else
    /* See KiSetThreadSwapBusy */
    return *(volatile UCHAR *)&Thread->Running != FALSE;
#endif
}

/*
 * Take the thread that is on standby on another processor, with the locks of
 * both held. It normally runs there at once. But when that processor stays at
 * DISPATCH_LEVEL or above (in a long DPC, or a driver that holds a spin lock or
 * stalls), the thread would wait for all of that time with other processors
 * idle. Leave it alone within the clock tick it was readied in, for the usual
 * case.
 */
static
PKTHREAD
KiStealStandbyThread(
    _In_ PKPRCB Prcb,
    _In_ PKPRCB Other)
{
    PKTHREAD Thread = Other->NextThread;
    PKTHREAD Current = Other->CurrentThread;
    PKTHREAD Replacement = NULL;
    KPRIORITY MinimumPriority;

    if ((Thread == NULL) || (Thread == Other->IdleThread))
        return NULL;
    ASSERT(Thread->State == Standby);
    ASSERT(Thread->NextProcessor == Other->Number);

    if (Thread->WaitTime == KeTickCount.LowPart)
        return NULL;

#if (NTDDI_VERSION >= NTDDI_WIN7)
    if (!(Thread->Affinity.Mask & Prcb->SetMember))
#else
    if (!(Thread->Affinity & Prcb->SetMember))
#endif
        return NULL;

    /* A thread that may no longer run on its processor needs a next thread to
     * leave it for (KiUpdateEffectiveAffinityThread) */
#if (NTDDI_VERSION >= NTDDI_WIN7)
    if ((Current != Other->IdleThread) && !(Current->Affinity.Mask & Other->SetMember))
#else
    if ((Current != Other->IdleThread) && !(Current->Affinity & Other->SetMember))
#endif
        return NULL;

    if (KiIsThreadSwapBusy(Thread))
    {
        KiStealSkippedBusy[Prcb->Number] = TRUE;
        return NULL;
    }

    /* The thread may have displaced another one that also is to preempt the
     * current thread */
    MinimumPriority = (Current == Other->IdleThread) ? 0 : Current->Priority + 1;
    if (MinimumPriority <= HIGH_PRIORITY)
        Replacement = KiSelectReadyThread(MinimumPriority, Other);

    Other->NextThread = Replacement;
    if (Replacement != NULL)
    {
        Replacement->State = Standby;
    }
    else if (Current == Other->IdleThread)
    {
        /* It stays idle */
        InterlockedOrSetMember(&KiIdleSummary, Other->SetMember);
    }
    else
    {
        Current->Preempted = FALSE;
    }

    Thread->NextProcessor = Prcb->Number;
    return Thread;
}

static
PKTHREAD
KiStealReadyThread(
    _In_ PKPRCB Prcb)
{
    ULONG Index, Summary;
    LONG Priority;
    PKPRCB Other;
    PLIST_ENTRY ListHead, ListEntry;
    PKTHREAD Thread;

    for (Index = 0; Index < (ULONG)KeNumberProcessors; Index++)
    {
        Other = KiProcessorBlock[Index];
        if ((Other == NULL) || (Other == Prcb) ||
            ((Other->ReadySummary == 0) && (Other->NextThread == NULL)))
        {
            continue;
        }

        if (!KiTryToAcquirePrcbLock(Other))
            continue;

        Summary = Other->ReadySummary;
        while (Summary != 0)
        {
            BitScanReverse((PULONG)&Priority, Summary);
            Summary &= ~PRIORITY_MASK(Priority);

            ListHead = &Other->DispatcherReadyListHead[Priority];
            for (ListEntry = ListHead->Flink;
                 ListEntry != ListHead;
                 ListEntry = ListEntry->Flink)
            {
                Thread = CONTAINING_RECORD(ListEntry, KTHREAD, WaitListEntry);
                ASSERT(Thread->State == Ready);
                ASSERT(Thread->NextProcessor == Other->Number);
#if (NTDDI_VERSION >= NTDDI_WIN7)
                if (!(Thread->Affinity.Mask & Prcb->SetMember))
#else
                if (!(Thread->Affinity & Prcb->SetMember))
#endif
                    continue;

                if (KiIsThreadSwapBusy(Thread))
                {
                    KiStealSkippedBusy[Prcb->Number] = TRUE;
                    continue;
                }

                /* It runs here now. Whoever looks for it on the other
                 * processor (under that lock) finds it moved. */
                if (RemoveEntryList(&Thread->WaitListEntry))
                    Other->ReadySummary ^= PRIORITY_MASK(Priority);
                Thread->NextProcessor = Prcb->Number;

                KiReleasePrcbLock(Other);
                return Thread;
            }
        }

        Thread = KiStealStandbyThread(Prcb, Other);
        KiReleasePrcbLock(Other);
        if (Thread != NULL)
            return Thread;
    }

    return NULL;
}

/*
 * Whether the last look of the current processor at the ready lists of the
 * others passed over a thread only because it was still being switched out:
 * the idle loop then looks again rather than halting.
 */
BOOLEAN
FASTCALL
KiStealPending(
    _In_ PKPRCB Prcb)
{
    BOOLEAN Pending = KiStealSkippedBusy[Prcb->Number];

    KiStealSkippedBusy[Prcb->Number] = FALSE;
    return Pending;
}

/*
 * Whether a processor that is idle should look at the ready lists of the
 * others (KiIdleTakeNextThread). Read without locks: it is a hint.
 */
BOOLEAN
FASTCALL
KiIsThreadReadyElsewhere(
    _In_ PKPRCB Prcb)
{
    ULONG Index;
    PKPRCB Other;

    for (Index = 0; Index < (ULONG)KeNumberProcessors; Index++)
    {
        Other = KiProcessorBlock[Index];
        if ((Other != NULL) && (Other != Prcb) &&
            ((Other->ReadySummary != 0) ||
             ((Other->NextThread != NULL) && (Other->NextThread != Other->IdleThread))))
        {
            return TRUE;
        }
    }

    return FALSE;
}
#else
#define KiSelectNextProcessor(Thread) 0
#endif

VOID
FASTCALL
KiDeferredReadyThread(IN PKTHREAD Thread)
{
    PKPRCB Prcb;
    BOOLEAN Preempted;
    ULONG Processor;
    KPRIORITY OldPriority;
    PKTHREAD NextThread;

    /* Sanity checks */
    ASSERT(Thread->State == DeferredReady);
    ASSERT((Thread->Priority >= 0) && (Thread->Priority <= HIGH_PRIORITY));

    /* Lock the thread until it is on a processor's ready list or about to
     * run there: the processor is chosen from its affinity, which
     * KiSetAffinityThread changes under the thread lock. Otherwise the thread
     * can be queued to a processor its new affinity excludes. The thread
     * lock ranks above the PRCB lock. */
    KiAcquireThreadLock(Thread);

    /* Check if we have any adjusts to do */
    if (Thread->AdjustReason == AdjustBoost)
    {
        /* Check if the priority is low enough to qualify for boosting */
        if ((Thread->Priority <= Thread->AdjustIncrement) &&
            (Thread->Priority < (LOW_REALTIME_PRIORITY - 3)) &&
            !(Thread->DisableBoost))
        {
            /* Calculate the new priority based on the adjust increment */
            OldPriority = min(Thread->AdjustIncrement + 1,
                              LOW_REALTIME_PRIORITY - 3);

            /* Make sure we're not decreasing outside of the priority range */
            ASSERT((Thread->PriorityDecrement >= 0) &&
                   (Thread->PriorityDecrement <= Thread->Priority));

            /* Calculate the new priority decrement based on the boost */
            Thread->PriorityDecrement += ((SCHAR)OldPriority - Thread->Priority);

            /* Again verify that this decrement is valid */
            ASSERT((Thread->PriorityDecrement >= 0) &&
                   (Thread->PriorityDecrement <= OldPriority));

            /* Set the new priority */
            Thread->Priority = (SCHAR)OldPriority;
        }

        /* We need 4 quanta, make sure we have them, then decrease by one */
        if (Thread->Quantum < 4) Thread->Quantum = 4;
        Thread->Quantum--;

        /* Make sure the priority is still valid */
        ASSERT((Thread->Priority >= 0) && (Thread->Priority <= HIGH_PRIORITY));

        /* Clear the adjust reason */
        Thread->AdjustReason = AdjustNone;
    }
    else if (Thread->AdjustReason == AdjustUnwait)
    {
        /* Check if this is a real-time thread */
        if (Thread->Priority < LOW_REALTIME_PRIORITY)
        {
            /* It's not real time, but is it time critical? */
            if (Thread->BasePriority >= (LOW_REALTIME_PRIORITY - 2))
            {
                /* It is, so simply reset its quantum */
                Thread->Quantum = Thread->QuantumReset;
            }
            else
            {
                /* Has the priority been adjusted previously? */
                if (!(Thread->PriorityDecrement) && (Thread->AdjustIncrement))
                {
                    /* Yes, reset its quantum */
                    Thread->Quantum = Thread->QuantumReset;
                }

                /* Wait code already handles quantum adjustment during APCs */
                if (Thread->WaitStatus != STATUS_KERNEL_APC)
                {
                    /* Decrease the quantum by one and check if we're out */
                    if (--Thread->Quantum <= 0)
                    {
                        /* We are, reset the quantum and get a new priority */
                        Thread->Quantum = Thread->QuantumReset;
                        Thread->Priority = KiComputeNewPriority(Thread, 1);
                    }
                }
            }

            /* Now check if we have no decrement and boosts are enabled */
            if (!(Thread->PriorityDecrement) && !(Thread->DisableBoost))
            {
                /* Make sure we have an increment */
                ASSERT(Thread->AdjustIncrement >= 0);

                /* Calculate the new priority after the increment */
                OldPriority = Thread->BasePriority + Thread->AdjustIncrement;

                /* Check if this is a foreground process */
                if (CONTAINING_RECORD(Thread->ApcState.Process, EPROCESS, Pcb)->
                    Vm.Flags.MemoryPriority == MEMORY_PRIORITY_FOREGROUND)
                {
                    /* Apply the foreground boost */
                    OldPriority += PsPrioritySeparation;
                }

                /* Check if this new priority is higher */
                if (OldPriority > Thread->Priority)
                {
                    /* Make sure we don't go into the real time range */
                    if (OldPriority >= LOW_REALTIME_PRIORITY)
                    {
                        /* Normalize it back down one notch */
                        OldPriority = LOW_REALTIME_PRIORITY - 1;
                    }

                    /* Check if the priority is higher then the boosted base */
                    if (OldPriority > (Thread->BasePriority +
                                       Thread->AdjustIncrement))
                    {
                        /* Setup a priority decrement to nullify the boost  */
                        Thread->PriorityDecrement = ((SCHAR)OldPriority -
                                                    Thread->BasePriority -
                                                    Thread->AdjustIncrement);
                    }

                    /* Make sure that the priority decrement is valid */
                    ASSERT((Thread->PriorityDecrement >= 0) &&
                           (Thread->PriorityDecrement <= OldPriority));

                    /* Set this new priority */
                    Thread->Priority = (SCHAR)OldPriority;
                }
            }
        }
        else
        {
            /* It's a real-time thread, so just reset its quantum */
            Thread->Quantum = Thread->QuantumReset;
        }

        /* Make sure the priority makes sense */
        ASSERT((Thread->Priority >= 0) && (Thread->Priority <= HIGH_PRIORITY));

        /* Reset the adjust reason */
        Thread->AdjustReason = AdjustNone;
    }

    /* Clear thread preemption status and save current values */
    Preempted = Thread->Preempted;
    OldPriority = Thread->Priority;
    Thread->Preempted = FALSE;

    /* Select a processor to run on */
    Processor = KiSelectNextProcessor(Thread);
    Thread->NextProcessor = Processor;

    /* Get the PRCB and lock it */
    Prcb = KiProcessorBlock[Processor];
    KiAcquirePrcbLock(Prcb);

#ifndef CONFIG_SMP
    /* Check if we have an idle summary */
    if (KiIdleSummary)
    {
        /* Clear it and set this thread as the next one */
        KiIdleSummary = 0;
        Thread->State = Standby;
        Prcb->NextThread = Thread;

        /* Unlock the PRCB and the thread and return */
        KiReleasePrcbLock(Prcb);
        KiReleaseThreadLock(Thread);
        return;
    }
#endif // !CONFIG_SMP

    /* Get the next scheduled thread. It can be the processor's current
     * thread: one readied while it was still switching out and selected to
     * run again (see the self-swap in KiSwapContext). Leave it alone then: it
     * is on standby and the switch in progress consumes it. */
    NextThread = Prcb->NextThread;
    if (NextThread == Prcb->IdleThread)
    {
        /*
         * KiSelectNextThread found nothing ready to replace a thread that
         * leaves this processor or its standby slot, and made the idle thread
         * the next one. That stands for "nothing to run": the idle thread is
         * never put on a ready list, and this thread takes its place whatever
         * its priority and whichever processor readies it. The processor can
         * be idle already, its next thread then being its current one, and
         * readies threads from the DPCs it runs there (the timer DPC waking a
         * sleeper, for one).
         */
        ASSERT(NextThread->State == Standby);
        NextThread->State = Running;

#ifdef CONFIG_SMP
        /* The processor does not go idle now */
        InterlockedClearSetMember(&KiIdleSummary, Prcb->SetMember);
#endif

        /* Set the thread on standby and as the next thread */
        Thread->State = Standby;
        Thread->WaitTime = KeTickCount.LowPart;
        Prcb->NextThread = Thread;

        /* Release the locks */
        KiReleasePrcbLock(Prcb);
        KiReleaseThreadLock(Thread);

        /* Check if we're running on another CPU */
        if (KeGetCurrentProcessorNumber() != Processor)
        {
            /* We are, send an IPI */
            KiIpiSend(AFFINITY_MASK(Processor), IPI_DPC);
        }
        return;
    }
    else if (NextThread)
    {
        /* Sanity check */
        ASSERT(NextThread->State == Standby);

        /* Check if priority changed */
        if ((OldPriority > NextThread->Priority) &&
            (KeGetCurrentProcessorNumber() == Processor))
        {
            /* This processor is not switching out its current thread: that
             * happens at DISPATCH_LEVEL or above, where it runs no DPC (and
             * the idle thread, which runs them while current, was handled
             * above) */
            ASSERT(NextThread != Prcb->CurrentThread);

            /* Preempt the thread */
            NextThread->Preempted = TRUE;

            /* Put this one as the next one */
            Thread->State = Standby;
            Thread->WaitTime = KeTickCount.LowPart;
            Prcb->NextThread = Thread;

            /* Put the displaced standby thread back on this PRCB's ready list. */
            NextThread->State = Ready;
            NextThread->WaitTime = KeTickCount.LowPart;
            InsertHeadList(&Prcb->DispatcherReadyListHead[NextThread->Priority],
                           &NextThread->WaitListEntry);
            Prcb->ReadySummary |= PRIORITY_MASK(NextThread->Priority);

            KiReleasePrcbLock(Prcb);
            KiReleaseThreadLock(Thread);
            return;
        }
    }
    else
    {
        /* Set the next thread as the current thread */
        NextThread = Prcb->CurrentThread;
        if (OldPriority > NextThread->Priority)
        {
#ifdef CONFIG_SMP
            /*
             * An idle processor that gets a thread is no longer idle. The
             * bit was set when it went idle (KiSwapThread, KiSelectNextThread)
             * and nothing cleared it: every processor soon looked idle to
             * KiSelectNextProcessor, which then always took the ideal
             * processor, also when that one was busy and others were idle.
             */
            if (NextThread == Prcb->IdleThread)
                InterlockedClearSetMember(&KiIdleSummary, Prcb->SetMember);
#endif

            /* Preempt it if it's already running */
            if (NextThread->State == Running) NextThread->Preempted = TRUE;

            /* Set the thread on standby and as the next thread */
            Thread->State = Standby;
            Thread->WaitTime = KeTickCount.LowPart;
            Prcb->NextThread = Thread;

            /* Release the locks */
            KiReleasePrcbLock(Prcb);
            KiReleaseThreadLock(Thread);

            /* Check if we're running on another CPU */
            if (KeGetCurrentProcessorNumber() != Processor)
            {
                /* We are, send an IPI */
                KiIpiSend(AFFINITY_MASK(Processor), IPI_DPC);
            }
            return;
        }
    }

    /* Sanity check */
    ASSERT((OldPriority >= 0) && (OldPriority <= HIGH_PRIORITY));

    /* Set this thread as ready */
    Thread->State = Ready;
    Thread->WaitTime = KeTickCount.LowPart;

    /* Insert this thread in the appropriate order */
    Preempted ? InsertHeadList(&Prcb->DispatcherReadyListHead[OldPriority],
                               &Thread->WaitListEntry) :
                InsertTailList(&Prcb->DispatcherReadyListHead[OldPriority],
                               &Thread->WaitListEntry);

    /* Update the ready summary */
    Prcb->ReadySummary |= PRIORITY_MASK(OldPriority);

    /* Sanity check */
    ASSERT(OldPriority == Thread->Priority);

    /* Release the locks */
    KiReleasePrcbLock(Prcb);
    KiReleaseThreadLock(Thread);
}

PKTHREAD
FASTCALL
KiSelectNextThread(IN PKPRCB Prcb)
{
    PKTHREAD Thread;

    /* Select a ready thread */
    Thread = KiSelectReadyThread(0, Prcb);
    if (!Thread)
    {
        /* Didn't find any, get the current idle thread */
        Thread = Prcb->IdleThread;

        /* Enable idle scheduling */
        InterlockedOrSetMember(&KiIdleSummary, Prcb->SetMember);
        Prcb->IdleSchedule = TRUE;

        /* FIXME: SMT support */
        //ASSERTMSG("SMP: Not yet implemented\n", FALSE);
    }

    /* Sanity checks and return the thread */
    ASSERT(Thread != NULL);
    //ASSERT((Thread->BasePriority == 0) || (Thread->Priority != 0));
    return Thread;
}

/*
 * The idle loop of Prcb, the current processor, takes the thread to switch to,
 * with the PRCB lock held. Returns NULL to stay idle.
 */
PKTHREAD
FASTCALL
KiIdleTakeNextThread(
    _In_ PKPRCB Prcb)
{
    PKTHREAD Thread;

    ASSERT(Prcb == KeGetCurrentPrcb());
    ASSERT(Prcb->CurrentThread == Prcb->IdleThread);

    Thread = Prcb->NextThread;
    if (Thread == Prcb->IdleThread)
    {
        /* KiSelectNextThread made the idle thread the next one while it
         * already was the current one: idle to idle, nothing to swap */
        Prcb->NextThread = NULL;
        Thread->State = Running;
        Thread = NULL;
    }
    else if (Thread != NULL)
    {
        Prcb->NextThread = NULL;
    }

    if (Thread == NULL)
    {
        /* Run what is ready here. KiSelectNextThread can make the idle thread
         * the next one of a processor whose current thread may go on running
         * there (the standby thread that was to preempt it leaves), and that
         * thread is put on this processor's ready list when it switches to
         * the idle thread: nobody else takes it from there. */
        Thread = KiSelectReadyThread(0, Prcb);
#ifdef CONFIG_SMP
        if (Thread == NULL)
            Thread = KiStealReadyThread(Prcb);
#endif
        if (Thread == NULL)
            return NULL;

#ifdef CONFIG_SMP
        /* The processor is no longer idle */
        InterlockedClearSetMember(&KiIdleSummary, Prcb->SetMember);
#endif
    }

    /* The thread runs here now */
    Prcb->IdleSchedule = FALSE;
    Prcb->CurrentThread = Thread;
    Thread->State = Running;
    return Thread;
}

LONG_PTR
FASTCALL
KiSwapThread(IN PKTHREAD CurrentThread,
             IN PKPRCB Prcb)
{
    BOOLEAN ApcState = FALSE;
    KIRQL WaitIrql;
    LONG_PTR WaitStatus;
    PKTHREAD NextThread;
    ASSERT(KeGetCurrentIrql() >= DISPATCH_LEVEL);

    /* Acquire the PRCB lock */
    KiAcquirePrcbLock(Prcb);

    /* Get the next thread */
    NextThread = Prcb->NextThread;
    if (NextThread)
    {
        /* Already got a thread */
        Prcb->NextThread = NULL;
    }
    else
    {
        /* Try to find a ready thread, here or on a busy processor */
        NextThread = KiSelectReadyThread(0, Prcb);
#ifdef CONFIG_SMP
        if (!NextThread)
            NextThread = KiStealReadyThread(Prcb);
#endif
        if (!NextThread)
        {
            /* Set the idle summary */
            InterlockedOrSetMember(&KiIdleSummary, Prcb->SetMember);

            /* Schedule the idle thread */
            NextThread = Prcb->IdleThread;
        }
    }

#ifdef CONFIG_SMP
    /*
     * KiSwapContext waits until another processor has saved the context of the
     * next thread, and does so before it saves the context of the current
     * thread. The paths that preempt a thread take the next thread first and
     * ready the current one after that, so their waits can not form a circle.
     * Here the current thread can have been woken already, before a next
     * thread was taken, and be the thread the other processor switches to:
     * both would wait forever. Switch to the idle thread instead, which saves
     * the context of the current thread. No processor waits for the idle
     * thread, so the idle loop can wait for the next thread.
     */
    if ((NextThread != CurrentThread) && KiIsThreadSwapBusy(NextThread))
    {
        /* The idle loop takes it (KiIdleTakeNextThread) */
        NextThread->State = Standby;
        Prcb->NextThread = NextThread;
        NextThread = Prcb->IdleThread;
    }
#endif

    /* Switch to it */
    Prcb->CurrentThread = NextThread;
    NextThread->State = Running;

    /* Sanity check and release the PRCB */
    ASSERT(CurrentThread != Prcb->IdleThread);
    KiReleasePrcbLock(Prcb);

    /* Save the wait IRQL */
    WaitIrql = CurrentThread->WaitIrql;

    /* Swap contexts */
    ApcState = KiSwapContext(WaitIrql, CurrentThread);

    /* Get the wait status */
    WaitStatus = CurrentThread->WaitStatus;

    /* Check if we need to deliver APCs */
    if (ApcState)
    {
        /* Lower to APC_LEVEL */
        KeLowerIrql(APC_LEVEL);

        /* Deliver APCs */
        KiDeliverApc(KernelMode, NULL, NULL);
        ASSERT(WaitIrql == 0);
    }

    /* Lower IRQL back to what it was and return the wait status */
    KeLowerIrql(WaitIrql);
    return WaitStatus;
}

VOID
NTAPI
KiReadyThread(IN PKTHREAD Thread)
{
    IN PKPROCESS Process = Thread->ApcState.Process;

    /* Check if the process is paged out */
    if (Process->State != ProcessInMemory)
    {
        /* We don't page out processes in ROS */
        ASSERT(FALSE);
    }
    else if (!Thread->KernelStackResident)
    {
        /* Increase the stack count */
        ASSERT(Process->StackCount != MAXULONG_PTR);
        Process->StackCount++;

        /* Set the thread to transition */
        ASSERT(Thread->State != Transition);
        Thread->State = Transition;

        /* The stack is always resident in ROS */
        ASSERT(FALSE);
    }
    else
    {
        /* Insert the thread on the deferred ready list */
        KiInsertDeferredReadyList(Thread);
    }
}

VOID
NTAPI
KiAdjustQuantumThread(IN PKTHREAD Thread)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    PKTHREAD NextThread;

    /* Acquire thread and PRCB lock */
    KiAcquireThreadLock(Thread);
    KiAcquirePrcbLock(Prcb);

    /* Don't adjust for RT threads */
    if ((Thread->Priority < LOW_REALTIME_PRIORITY) &&
        (Thread->BasePriority < (LOW_REALTIME_PRIORITY - 2)))
    {
        /* Decrease Quantum by one and see if we've ran out */
        if (--Thread->Quantum <= 0)
        {
            /* Return quantum */
            Thread->Quantum = Thread->QuantumReset;

            /* Calculate new Priority */
            Thread->Priority = KiComputeNewPriority(Thread, 1);

            /* Check if there's no next thread scheduled */
            if (!Prcb->NextThread)
            {
                /* Select a ready thread and check if we found one */
                NextThread = KiSelectReadyThread(Thread->Priority, Prcb);
                if (NextThread)
                {
                    /* Set it on standby and switch to it */
                    NextThread->State = Standby;
                    Prcb->NextThread = NextThread;
                }
            }
            else
            {
                /* This thread can be preempted again */
                Thread->Preempted = FALSE;
            }
        }
    }

    /* Release locks */
    KiReleasePrcbLock(Prcb);
    KiReleaseThreadLock(Thread);
    KiExitDispatcher(Thread->WaitIrql);
}

VOID
FASTCALL
KiSetPriorityThread(IN PKTHREAD Thread,
                    IN KPRIORITY Priority)
{
    PKPRCB Prcb;
    ULONG Processor;
    BOOLEAN RequestInterrupt = FALSE;
    UCHAR State;
    KPRIORITY OldPriority;
    PKTHREAD NewThread;
    ASSERT((Priority >= 0) && (Priority <= HIGH_PRIORITY));

    /* The caller holds the thread lock */
    KiAssertThreadLockHeld(Thread);

    /* Check if priority changed */
    if (Thread->Priority != Priority)
    {
        /* Loop priority setting in case we need to start over */
        for (;;)
        {
            /*
             * Choose action based on thread's state. Read it only once: until
             * the PRCB is locked, the thread can go from one of the first three
             * states to another, and must not slip past all of them. It would
             * get its new priority on the ready list of the old one.
             */
            State = Thread->State;
            if (State == Ready)
            {
                /* Make sure we're not on the ready queue */
                if (!Thread->ProcessReadyQueue)
                {
                    /* Get the PRCB for the thread and lock it */
                    Processor = Thread->NextProcessor;
                    Prcb = KiProcessorBlock[Processor];
                    KiAcquirePrcbLock(Prcb);

                    /* Make sure the thread is still ready and on this CPU */
                    if ((Thread->State == Ready) &&
                        (Thread->NextProcessor == Prcb->Number))
                    {
                        /* Sanity check */
                        ASSERT((Prcb->ReadySummary &
                                PRIORITY_MASK(Thread->Priority)));

                        /* Remove it from the current queue */
                        if (RemoveEntryList(&Thread->WaitListEntry))
                        {
                            /* Update the ready summary */
                            Prcb->ReadySummary ^= PRIORITY_MASK(Thread->
                                                                Priority);
                        }

                        /* Update priority */
                        Thread->Priority = (SCHAR)Priority;

                        /* Re-insert it at its current priority */
                        KiInsertDeferredReadyList(Thread);

                        /* Release the PRCB Lock */
                        KiReleasePrcbLock(Prcb);
                    }
                    else
                    {
                        /* Release the lock and loop again */
                        KiReleasePrcbLock(Prcb);
                        continue;
                    }
                }
                else
                {
                    /* It's already on the ready queue, just update priority */
                    Thread->Priority = (SCHAR)Priority;
                }
            }
            else if (State == Standby)
            {
                /* Get the PRCB for the thread and lock it */
                Processor = Thread->NextProcessor;
                Prcb = KiProcessorBlock[Processor];
                KiAcquirePrcbLock(Prcb);

                /* Check if we're still the next thread to run */
                if (Thread == Prcb->NextThread)
                {
                    /* Get the old priority and update ours */
                    OldPriority = Thread->Priority;
                    Thread->Priority = (SCHAR)Priority;

                    /* Check if there was a change */
                    if (Priority < OldPriority)
                    {
                        /* Find a new thread */
                        NewThread = KiSelectReadyThread(Priority + 1, Prcb);
                        if (NewThread)
                        {
                            /* Found a new one, set it on standby */
                            NewThread->State = Standby;
                            Prcb->NextThread = NewThread;

                            /* Dispatch our thread */
                            KiInsertDeferredReadyList(Thread);
                        }
                    }

                    /* Release the PRCB lock */
                    KiReleasePrcbLock(Prcb);
                }
                else
                {
                    /* Release the lock and try again */
                    KiReleasePrcbLock(Prcb);
                    continue;
                }
            }
            else if (State == Running)
            {
                /* Get the PRCB for the thread and lock it */
                Processor = Thread->NextProcessor;
                Prcb = KiProcessorBlock[Processor];
                KiAcquirePrcbLock(Prcb);

                /* Check if we're still the current thread running */
                if (Thread == Prcb->CurrentThread)
                {
                    /* Get the old priority and update ours */
                    OldPriority = Thread->Priority;
                    Thread->Priority = (SCHAR)Priority;

                    /* Check if there was a change and there's no new thread */
                    if ((Priority < OldPriority) && !(Prcb->NextThread))
                    {
                        /* Find a new thread */
                        NewThread = KiSelectReadyThread(Priority + 1, Prcb);
                        if (NewThread)
                        {
                            /* Found a new one, set it on standby */
                            NewThread->State = Standby;
                            Prcb->NextThread = NewThread;

                            /* Request an interrupt */
                            RequestInterrupt = TRUE;
                        }
                    }

                    /* Release the lock and check if we need an interrupt */
                    KiReleasePrcbLock(Prcb);
                    if (RequestInterrupt)
                    {
                        /* Check if we're running on another CPU */
                        if (KeGetCurrentProcessorNumber() != Processor)
                        {
                            /* We are, send an IPI */
                            KiIpiSend(AFFINITY_MASK(Processor), IPI_DPC);
                        }
                    }
                }
                else
                {
                    /* Thread changed, release lock and restart */
                    KiReleasePrcbLock(Prcb);
                    continue;
                }
            }
            else if (State == DeferredReady)
            {
                /* The thread is on a per-CPU deferred-ready list waiting
                 * for KiProcessDeferredReadyList to dispatch it. Update
                 * its priority in place; the deferred-ready processor
                 * will queue it on the appropriate ready list at the
                 * new priority when it runs. No list shuffle is needed
                 * because DeferredReady threads aren't on a ready list
                 * yet. */
                Thread->Priority = (SCHAR)Priority;
            }
            else
            {
                /* Any other state, just change priority */
                Thread->Priority = (SCHAR)Priority;
            }

            /* If we got here, then thread state was consistent, so bail out */
            break;
        }
    }
}

#ifdef CONFIG_SMP
static
VOID
KiUpdateEffectiveAffinityThread(
    _In_ PKTHREAD Thread)
{
    PKPRCB Prcb;
    BOOLEAN RequestInterrupt = FALSE;
    UCHAR State;

    /* The caller holds the thread lock, then the dispatcher lock */
    KiAssertThreadLockHeld(Thread);

    /* A Running, Standby or Ready thread is owned by the PRCB of its next
     * processor, which switches it in and out and queues it under that PRCB's
     * lock. Neither the thread lock nor the dispatcher lock keeps the thread
     * on that PRCB, so lock the PRCB the thread points at, make sure the thread
     * is still in that state there, and start over if it moved, as
     * KiSetPriorityThread does. Acting on a PRCB the thread is not on unlinks
     * it from another processor's ready list without that processor's lock,
     * or readies a thread that is another processor's next thread, and the
     * thread then runs on two processors. The affinity is changed under that
     * PRCB lock too, or the processor can select the thread from its ready
     * list after its new affinity excludes it. In any other state the thread
     * can not get onto a PRCB while the caller holds its thread lock and the
     * dispatcher lock (KiDeferredReadyThread takes the thread lock), and it
     * picks up the affinity when it is readied. */
    for (;;)
    {
        Prcb = KiProcessorBlock[Thread->NextProcessor];
        KiAcquirePrcbLock(Prcb);

        /* Another processor that takes the thread changes its next processor
         * with this lock held, but its state only later (KiStealReadyThread) */
        State = Thread->State;
        if (((State == Running) && (Prcb->CurrentThread != Thread)) ||
            ((State == Standby) && (Prcb->NextThread != Thread)) ||
            (((State == Running) || (State == Standby) || (State == Ready)) &&
             (Thread->NextProcessor != Prcb->Number)))
        {
            /* It moved, retry */
            KiReleasePrcbLock(Prcb);
            continue;
        }

        /* Set the thread's affinity and ideal processor.
         * NB: On Win7+, Affinity/UserAffinity are GROUP_AFFINITY (16 bytes).
         * The trailing Reserved[] bytes overlap distinct KTHREAD fields in
         * each union (Affinity hides ApcStateIndex/WaitBlockCount/IdealProcessor;
         * UserAffinity hides PreviousMode/BasePriority/PriorityDecrement/...).
         * A whole-struct copy would clobber ApcStateIndex with PreviousMode and
         * crash KiInsertQueueApc the next time the thread receives an APC with
         * a matching ApcStateIndex. Copy only the affinity bits. */
#if (NTDDI_VERSION >= NTDDI_WIN7)
        Thread->Affinity.Mask = Thread->UserAffinity.Mask;
        Thread->Affinity.Group = Thread->UserAffinity.Group;
#else
        Thread->Affinity = Thread->UserAffinity;
#endif
        Thread->IdealProcessor = Thread->UserIdealProcessor;

        /* Nothing to do if the thread may stay on that processor */
#if (NTDDI_VERSION >= NTDDI_WIN7)
        if ((Prcb->SetMember & Thread->Affinity.Mask) != 0)
#else
        if ((Prcb->SetMember & Thread->Affinity) != 0)
#endif
            break;

        if (State == Running)
        {
            /* Check if there is the next thread is selected already */
            if (Prcb->NextThread == NULL)
            {
                /* It is not, select a new thread and set it on standby */
                Prcb->NextThread = KiSelectNextThread(Prcb);
                Prcb->NextThread->State = Standby;
            }

            /* Check if the thread is running on a different processor */
            if (Prcb != KeGetCurrentPrcb())
            {
                /* It is, send an IPI */
                KiIpiSend(AFFINITY_MASK(Prcb->Number), IPI_DPC);
            }
            else
            {
                /* Force the current thread off a now-disallowed processor. */
                RequestInterrupt = TRUE;
            }
        }
        else if (State == Standby)
        {
            /* Select a new thread and set it on standby */
            Prcb->NextThread = KiSelectNextThread(Prcb);
            Prcb->NextThread->State = Standby;

            /* Insert the thread back into the ready list */
            KiInsertDeferredReadyList(Thread);
        }
        else if (State == Ready)
        {
            /* Remove it from the list */
            ASSERT(Prcb->ReadySummary & PRIORITY_MASK(Thread->Priority));
            if (RemoveEntryList(&Thread->WaitListEntry))
            {
                /* The list is empty now, reset the ready summary */
                Prcb->ReadySummary &= ~PRIORITY_MASK(Thread->Priority);
            }

            /* Insert the thread back into the ready list */
            KiInsertDeferredReadyList(Thread);
        }

        break;
    }

    KiReleasePrcbLock(Prcb);

    if (RequestInterrupt)
        HalRequestSoftwareInterrupt(DISPATCH_LEVEL);
}
#endif // CONFIG_SMP

//
// Called with the thread lock and then the dispatcher lock held. The thread
// lock is the APC lock on the NT 6.2+ KTHREAD (KiApcLockOf()), which
// KeInsertQueueApc holds while it takes the dispatcher lock, so it can not be
// taken in here under the dispatcher lock.
//
KAFFINITY
FASTCALL
KiSetAffinityThread(IN PKTHREAD Thread,
                    IN KAFFINITY Affinity)
{
    KAFFINITY OldAffinity;

    KiAssertThreadLockHeld(Thread);

    /* Get the current affinity */
#if (NTDDI_VERSION >= NTDDI_WIN7)
    OldAffinity = Thread->UserAffinity.Mask;
#else
    OldAffinity = Thread->UserAffinity;
#endif

    /* Make sure that the affinity is valid */
    if (((Affinity & Thread->ApcState.Process->Affinity) != (Affinity)) ||
        (!Affinity))
    {
        /* Bugcheck the system */
        KeBugCheck(INVALID_AFFINITY_SET);
    }

    /* Update the new affinity */
#if (NTDDI_VERSION >= NTDDI_WIN7)
    Thread->UserAffinity.Mask = Affinity;
#else
    Thread->UserAffinity = Affinity;
#endif

#ifdef CONFIG_SMP
    /* Check if system affinity is not active */
    if (!Thread->SystemAffinityActive)
    {
        /* Calculate the new ideal processor from the affinity set */
        Thread->UserIdealProcessor =
            KiFindIdealProcessor(Affinity, Thread->UserIdealProcessor);

        /* Update the effective affinity */
        KiUpdateEffectiveAffinityThread(Thread);
    }
#endif

    /* Return the old affinity */
    return OldAffinity;
}

//
// This macro exists because NtYieldExecution locklessly attempts to read from
// the KPRCB's ready summary, and the usual way of going through KeGetCurrentPrcb
// would require getting fs:1C first (or gs), and then doing another dereference.
// In an attempt to minimize the amount of instructions and potential race/tear
// that could happen, Windows seems to define this as a macro that directly acceses
// the ready summary through a single fs: read by going through the KPCR's PrcbData.
//
// See http://research.microsoft.com/en-us/collaboration/global/asia-pacific/programs/trk_case4_process-thread_management.pdf (DEAD_LINK)
//
// We need this per-arch because sometimes it's Prcb and sometimes PrcbData, and
// because on x86 it's FS, and on x64 it's GS (not sure what it is on ARM/PPC).
//
#ifdef _M_IX86
#define KiGetCurrentReadySummary() __readfsdword(FIELD_OFFSET(KIPCR, PrcbData.ReadySummary))
#elif _M_AMD64
#define KiGetCurrentReadySummary() __readgsdword(FIELD_OFFSET(KIPCR, Prcb.ReadySummary))
#else
#define KiGetCurrentReadySummary() KeGetCurrentPrcb()->ReadySummary
#endif

/*
 * @implemented
 */
NTSTATUS
NTAPI
NtYieldExecution(VOID)
{
    NTSTATUS Status;
    KIRQL OldIrql;
    PKPRCB Prcb;
    PKTHREAD Thread, NextThread;

    /* NB: No instructions (other than entry code) should preceed this line */

    /* Fail if there's no ready summary */
    if (!KiGetCurrentReadySummary()) return STATUS_NO_YIELD_PERFORMED;

    /* Now get the current thread, set the status... */
    Status = STATUS_NO_YIELD_PERFORMED;
    Thread = KeGetCurrentThread();

    /* Raise IRQL to synch and get the KPRCB now */
    OldIrql = KeRaiseIrqlToSynchLevel();
    Prcb = KeGetCurrentPrcb();

    /* Now check if there's still a ready summary */
    if (Prcb->ReadySummary)
    {
        /* Acquire thread and PRCB lock */
        KiAcquireThreadLock(Thread);
        KiAcquirePrcbLock(Prcb);

        /* Find a new thread to run if none was selected */
        if (!Prcb->NextThread)
        {
            NextThread = KiSelectReadyThread(1, Prcb);
            if (NextThread)
            {
                NextThread->State = Standby;
                Prcb->NextThread = NextThread;
            }
        }

        /* Make sure we still have a next thread to schedule */
        NextThread = Prcb->NextThread;
        if (NextThread)
        {
            /* Reset quantum and recalculate priority */
            Thread->Quantum = Thread->QuantumReset;
            Thread->Priority = KiComputeNewPriority(Thread, 1);

            /* Release the thread lock */
            KiReleaseThreadLock(Thread);

            /* Set context swap busy */
            KiSetThreadSwapBusy(Thread);

            /* Set the new thread as running */
            Prcb->NextThread = NULL;
            Prcb->CurrentThread = NextThread;
            NextThread->State = Running;

            /* Setup a yield wait and queue the thread */
            Thread->WaitReason = WrYieldExecution;
            KxQueueReadyThread(Thread, Prcb);

            /* Make it wait at APC_LEVEL */
            Thread->WaitIrql = APC_LEVEL;

            /* Sanity check */
            ASSERT(OldIrql <= DISPATCH_LEVEL);

            /* Swap to new thread */
            KiSwapContext(APC_LEVEL, Thread);
            Status = STATUS_SUCCESS;
        }
        else
        {
            /* Release the PRCB and thread lock */
            KiReleasePrcbLock(Prcb);
            KiReleaseThreadLock(Thread);
        }
    }

    /* Lower IRQL and return */
    KeLowerIrql(OldIrql);
    return Status;
}
