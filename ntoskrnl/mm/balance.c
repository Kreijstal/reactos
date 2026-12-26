/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS kernel
 * PURPOSE:     kernel memory management functions
 * PROGRAMMERS: David Welch <welch@cwcom.net>
 *              Cameron Gutman <cameron.gutman@reactos.org>
 */

/* INCLUDES *****************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "ARM3/miarm.h"


/* TYPES ********************************************************************/
typedef struct _MM_ALLOCATION_REQUEST
{
    PFN_NUMBER Page;
    LIST_ENTRY ListEntry;
    KEVENT Event;
}
MM_ALLOCATION_REQUEST, *PMM_ALLOCATION_REQUEST;
/* GLOBALS ******************************************************************/

/* How many consecutive trim passes may free nothing at all before the balancer
 * concludes that the system really has no reclaimable page left. Each barren
 * pass is followed by a 10ms pause, so this is roughly a third of a second of
 * grace for in-flight page write-outs to complete. */
#define MI_BALANCER_BARREN_PASSES 32

MM_MEMORY_CONSUMER MiMemoryConsumers[MC_MAXIMUM];
static ULONG MiMinimumAvailablePages;

/* The reserve of available pages the pager keeps. See MmInitializeBalancer. */
PFN_NUMBER MmPagerReserve;

/* The floor below which only the pager may allocate. See MmThrottleForPager. */
PFN_NUMBER MmPagerHardReserve;
static ULONG MiMinimumPagesPerRun;
static CLIENT_ID MiBalancerThreadId;
static HANDLE MiBalancerThreadHandle = NULL;
static KEVENT MiBalancerEvent;
static KEVENT MiBalancerDoneEvent;
static KTIMER MiBalancerTimer;

static LONG PageOutThreadActive;

/* Passes the balancer has completed, and the pages they freed. A thread waiting
 * for the pager sees from these whether waiting is of any use. */
static volatile ULONG MiBalancerPasses;
static volatile ULONG MiBalancerFreedPages;

/* Did the last pass get pages out of the consumers? See MmWorkingSetManager. */
BOOLEAN MmPagerFreesConsumers = TRUE;

/* Set once the balancer is running, so that a page request failing inside the
 * balancer's own page-out path can tell that it must not wait for itself. */
static PKTHREAD MiBalancerThreadObject;

/* FUNCTIONS ****************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MmInitializeBalancer(ULONG NrAvailablePages, ULONG NrSystemPages)
{
    memset(MiMemoryConsumers, 0, sizeof(MiMemoryConsumers));

    /* Set up targets. */
    MiMinimumAvailablePages = 256;
    MiMinimumPagesPerRun = 256;
    MiMemoryConsumers[MC_USER].PagesTarget = NrAvailablePages / 2;

    /*
     * How many available pages the pager works towards, and the level at which
     * a page allocation wakes it.
     *
     * This used to be MmMinimumFreePages -- 81 pages, a third of a megabyte.
     * Between the pager only being woken there and the balancer's own two
     * second timer, nothing reclaimed anything until the machine was already
     * out of memory: a process can dirty hundreds of megabytes inside one
     * timer period. The reserve has to be big enough to cover that, so scale
     * it with RAM and clamp it at both ends.
     */
    MmPagerReserve = MmNumberOfPhysicalPages / MI_PAGER_RESERVE_RATIO;
    if (MmPagerReserve < MI_PAGER_RESERVE_MIN_PAGES)
        MmPagerReserve = MI_PAGER_RESERVE_MIN_PAGES;
    if (MmPagerReserve > MI_PAGER_RESERVE_MAX_PAGES)
        MmPagerReserve = MI_PAGER_RESERVE_MAX_PAGES;
    if (MmPagerReserve < MmPlentyFreePages)
        MmPagerReserve = MmPlentyFreePages;

    /*
     * And the floor the pager keeps to itself: enough for the file system,
     * the cache manager and the storage stack to resolve the faults that
     * writing a page out takes, and no more, because every page here is one
     * the rest of the system may not have.
     */
    MmPagerHardReserve = MmNumberOfPhysicalPages / MI_PAGER_HARD_RESERVE_RATIO;
    if (MmPagerHardReserve < MI_PAGER_HARD_RESERVE_MIN_PAGES)
        MmPagerHardReserve = MI_PAGER_HARD_RESERVE_MIN_PAGES;
    if (MmPagerHardReserve > MI_PAGER_HARD_RESERVE_MAX_PAGES)
        MmPagerHardReserve = MI_PAGER_HARD_RESERVE_MAX_PAGES;

    /* It only makes sense below the level the pager works towards */
    if (MmPagerHardReserve > MmPagerReserve / 2)
        MmPagerHardReserve = MmPagerReserve / 2;

    /* Initialize the dispatcher objects now: MmRebalanceMemoryConsumers can
     * signal MiBalancerEvent as soon as a page request fails, which may be
     * long before MiInitBalancerThread runs. KeSetEvent on a zero-initialized
     * event walks a garbage wait list head and crashes. */
    KeInitializeEvent(&MiBalancerEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&MiBalancerDoneEvent, SynchronizationEvent, FALSE);
    KeInitializeTimerEx(&MiBalancerTimer, SynchronizationTimer);
}

CODE_SEG("INIT")
VOID
NTAPI
MmInitializeMemoryConsumer(
    ULONG Consumer,
    NTSTATUS (*Trim)(ULONG Target, ULONG Priority, PULONG NrFreed))
{
    MiMemoryConsumers[Consumer].Trim = Trim;
}

VOID
NTAPI
MiZeroPhysicalPage(
    IN PFN_NUMBER PageFrameIndex
);

NTSTATUS
NTAPI
MmReleasePageMemoryConsumer(ULONG Consumer, PFN_NUMBER Page)
{
    KIRQL OldIrql;

    if (Page == 0)
    {
        DPRINT1("Tried to release page zero.\n");
        KeBugCheck(MEMORY_MANAGEMENT);
    }

    (void)InterlockedDecrementUL(&MiMemoryConsumers[Consumer].PagesUsed);

    OldIrql = MiAcquirePfnLock();

    MmDereferencePage(Page);

    MiReleasePfnLock(OldIrql);

    return(STATUS_SUCCESS);
}

/*
 * How many available pages the pager can work towards.
 *
 * Private pages can only go to a paging file. Once these are full, or if there
 * is none, all that is left to take are clean pages of images and files, which
 * the running code needs: evicting them for a reserve that stays out of reach
 * makes every process read its code from the disk again, over and over. So aim
 * no higher than the paging files allow, but stay clear of the level at which
 * faults are throttled.
 *
 * And once fewer pages of images and files are left than the hard reserve has,
 * that is the code which is running. The pager can take it, thousands of pages
 * a second, but it comes straight back, so there is never more memory than
 * before, and whoever waits for that waits for nothing. Leave these pages alone
 * then until the hard reserve itself is needed.
 */
PFN_NUMBER
NTAPI
MmPagerGoal(VOID)
{
    if ((MiFreeSwapPages == 0) &&
        (MiMemoryConsumers[MC_USER].PagesUsed < MmPagerHardReserve))
    {
        return MmPagerHardReserve;
    }

    return min(MmPagerReserve, 3 * MmPagerHardReserve + (PFN_NUMBER)MiFreeSwapPages);
}

ULONG
NTAPI
MiTrimMemoryConsumer(ULONG Consumer, ULONG InitialTarget)
{
    ULONG Target = InitialTarget;
    ULONG Shortage = 0;
    ULONG Owed;
    ULONG NrFreedPages = 0;
    PFN_NUMBER Goal = MmPagerGoal();
    PFN_NUMBER Available = MmAvailablePages;
    NTSTATUS Status;

    /* Make sure we can trim this consumer */
    if (!MiMemoryConsumers[Consumer].Trim)
    {
        /* Return the unmodified initial target */
        return InitialTarget;
    }

    /* The shortage is measured against the reserve the pager keeps, the same
     * level that wakes it and that the working set trimmer works towards.
     * Measured against MiMinimumAvailablePages (one megabyte), the pages that
     * are the cheapest to reclaim -- clean section and image pages, which only
     * have to be dropped -- were left alone long after MmThrottleForPager had
     * started refusing faults below MmPagerHardReserve: with no paging file, a
     * live session failed the faults of csrss with forty megabytes of image
     * pages still resident. */
    if (Available < Goal)
    {
        /* Global page limit exceeded */
        Shortage = (ULONG)(Goal - Available);
        Target = max(Target, Shortage);
    }
    else if (MiMemoryConsumers[Consumer].PagesUsed > MiMemoryConsumers[Consumer].PagesTarget)
    {
        /* Consumer page limit exceeded */
        Target = max(Target, MiMemoryConsumers[Consumer].PagesUsed - MiMemoryConsumers[Consumer].PagesTarget);
    }

    /* Paging out a dirty page of a mapped file can take a page before it gives
     * one back: NTFS writes it into the cache of its volume stream. While a
     * view maps that cache page, only CcRosTrimCache can free it, and its turn
     * comes after this. So do not go for all of a large shortage at once, or
     * the pager eats up the reserve that is there for it (MmThrottleForPager).
     * What is left is owed, and the balancer comes back for it. */
    /* The same goes for a consumer that is above its own target. Nobody waits
     * for these pages, and the pages of the file cache cannot even go while
     * a view maps them: after a large copy the pager looked at each of some
     * hundred thousand such pages, every two seconds, at a priority that keeps
     * nearly everybody else off the processor. A part at a time is enough: the
     * pages that stay go to the end of the list, so the next pass continues
     * with others. */
    Target = min(Target, (ULONG)(MmPagerHardReserve / 4));

    if (Target)
    {
        /* Now swap the pages out */
        /* Once half the reserve is gone, take pages without waiting for them
         * to age, as the working set trimmer does. */
        Status = MiMemoryConsumers[Consumer].Trim(Target, MmAvailablePages < Goal / 2, &NrFreedPages);
        MiBalancerFreedPages += NrFreedPages;

        DPRINT("Trimming consumer %lu: Freed %lu pages with a target of %lu pages\n", Consumer, NrFreedPages, Target);

        if (!NT_SUCCESS(Status))
        {
            KeBugCheck(MEMORY_MANAGEMENT);
        }
    }

    /* Report what the balancer still owes. A page shortage is owed: the
     * balancer has to keep at it until the shortage is gone, and since a
     * shortage found through the global limit raises Target above
     * InitialTarget, it has to be reported in full, not just against the
     * caller's initial target, or the balancer -- which starts at 0 -- never
     * sees it.
     *
     * A consumer above its own target is not owed. That target is only where
     * trimming aims, and falling short of it leaves as many pages free as
     * before: the pages may be in use (only their accessed bit was cleared
     * this time), or dirty with their file system refusing the write for now,
     * which the modified page writer never waits for. Counting that as owed
     * made the balancer loop on it, and then declare NO_PAGES_AVAILABLE over
     * a single refused page with 800 MB free. */
    Owed = max(InitialTarget, Shortage);
    return (Owed > NrFreedPages) ? (Owed - NrFreedPages) : 0;
}

/*
 * MmGetLRUFirstUserPage and MmGetLRUNextUserPage hand out the page with a
 * reference, which MmGetLRUNextUserPage drops again when it moves on. Starting
 * over at the head of the list after a page went out must drop it too: kept,
 * it is the last reference of a page that has just left every address space,
 * which then belongs to nobody and is never freed. Every page the balancer
 * paged out was lost that way.
 */
static
VOID
MiDropLRUReference(PFN_NUMBER Page)
{
    KIRQL OldIrql = MiAcquirePfnLock();
    MmDereferencePage(Page);
    MiReleasePfnLock(OldIrql);
}

NTSTATUS
MmTrimUserMemory(ULONG Target, ULONG Priority, PULONG NrFreedPages)
{
    PFN_NUMBER FirstPage, CurrentPage, AvailableAtStart = MmAvailablePages;
    NTSTATUS Status;

    (*NrFreedPages) = 0;

    DPRINT("MM BALANCER: %s\n", Priority ? "Paging out!" : "Removing access bit!");

    FirstPage = MmGetLRUFirstUserPage();
    CurrentPage = FirstPage;
    while (CurrentPage != 0 && Target > 0)
    {
        /* A write can take cache pages and still not free its page: writing a
         * page far behind the valid data of a file zeroes up to 1 MB before it.
         * Stop before that uses up the memory: only CcRosTrimCache, after this
         * pass, gives those pages back. This goes for aging pages as well,
         * which writes the old ones and can start with much memory free. */
        if (MmAvailablePages + MmPagerHardReserve / 4 < AvailableAtStart)
            break;

        if (Priority)
        {
            Status = MmPageOutPhysicalAddress(CurrentPage);
            if (NT_SUCCESS(Status))
            {
                DPRINT("Succeeded\n");
                Target--;
                (*NrFreedPages)++;
                if (CurrentPage == FirstPage)
                {
                    FirstPage = 0;
                }
                MiDropLRUReference(CurrentPage);
                CurrentPage = MmGetLRUFirstUserPage();
                if (FirstPage == 0)
                {
                    FirstPage = CurrentPage;
                }
                continue;
            }
        }
        else
        {
            /* When not paging-out agressively, just reset the accessed bit */
            PEPROCESS Process = NULL;
            PVOID Address = NULL;
            BOOLEAN Accessed = FALSE;

            /*
             * We have a lock-ordering problem here. We cant lock the PFN DB before the Process address space.
             * So we must use circonvoluted loops.
             * Well...
             */
            while (TRUE)
            {
                KAPC_STATE ApcState;
                KIRQL OldIrql = MiAcquirePfnLock();
                PMM_RMAP_ENTRY Entry = MmGetRmapListHeadPage(CurrentPage);
                while (Entry)
                {
                    if (RMAP_IS_SEGMENT(Entry->Address))
                    {
                        Entry = Entry->Next;
                        continue;
                    }

                    /* Check that we didn't treat this entry before */
                    if (Entry->Address < Address)
                    {
                        Entry = Entry->Next;
                        continue;
                    }

                    if ((Entry->Address == Address) && (Entry->Process <= Process))
                    {
                        Entry = Entry->Next;
                        continue;
                    }

                    break;
                }

                if (!Entry)
                {
                    MiReleasePfnLock(OldIrql);
                    break;
                }

                Process = Entry->Process;
                Address = Entry->Address;

                ObReferenceObject(Process);

                if (!ExAcquireRundownProtection(&Process->RundownProtect))
                {
                    ObDereferenceObject(Process);
                    MiReleasePfnLock(OldIrql);
                    continue;
                }

                MiReleasePfnLock(OldIrql);

                KeStackAttachProcess(&Process->Pcb, &ApcState);
                MiLockProcessWorkingSet(Process, PsGetCurrentThread());

                /* Be sure this is still valid. */
                if (MmIsAddressValid(Address))
                {
                    PMMPTE Pte = MiAddressToPte(Address);
                    MMPTE OldPte, NewPte;

                    /* Clear the accessed bit with a compare-exchange: a plain
                     * read-modify-write of the whole PTE races the hardware's
                     * atomic Dirty-bit set from another processor and can
                     * erase it -- MmPageOutPhysicalAddress then discards a
                     * dirty page as clean and the next touch faults in zeros. */
                    do
                    {
                        OldPte.u.Long = Pte->u.Long;
                        NewPte = OldPte;
                        NewPte.u.Hard.Accessed = 0;
                    } while (OldPte.u.Hard.Valid &&
                             InterlockedCompareExchangePte(Pte, NewPte.u.Long, OldPte.u.Long) != (LONG_PTR)OldPte.u.Long);

                    if (OldPte.u.Hard.Valid)
                    {
                        Accessed = Accessed || OldPte.u.Hard.Accessed;

                        if (OldPte.u.Hard.Accessed)
                        {
                            /* Other processors may keep a TLB entry for this VA;
                             * they never re-walk through it, so they would never
                             * re-set the accessed bit and an actively used page
                             * ages as cold.  Drop the entry everywhere. */
                            MiInvalidateTlbEntryAllProcessors(Address);
                        }
                    }
                }

                MiUnlockProcessWorkingSet(Process, PsGetCurrentThread());

                KeUnstackDetachProcess(&ApcState);
                ExReleaseRundownProtection(&Process->RundownProtect);
                ObDereferenceObject(Process);
            }

            if (!Accessed)
            {
                /* Nobody accessed this page since the last time we check. Time to clean up */

                Status = MmPageOutPhysicalAddress(CurrentPage);
                if (NT_SUCCESS(Status))
                {
                    Target--;
                    (*NrFreedPages)++;
                    if (CurrentPage == FirstPage)
                    {
                        FirstPage = 0;
                    }
                    MiDropLRUReference(CurrentPage);
                    CurrentPage = MmGetLRUFirstUserPage();
                    if (FirstPage == 0)
                    {
                        FirstPage = CurrentPage;
                    }
                    continue;
                }
                // DPRINT1("Paged-out one page: %s\n", NT_SUCCESS(Status) ? "Yes" : "No");
            }

            /* Done for this page. */
            Target--;
        }

        CurrentPage = MmGetLRUNextUserPage(CurrentPage, TRUE);
        if (FirstPage == 0)
        {
            FirstPage = CurrentPage;
        }
        else if (CurrentPage == FirstPage)
        {
            return STATUS_SUCCESS;
        }
    }

    if (CurrentPage)
    {
        KIRQL OldIrql = MiAcquirePfnLock();
        MmDereferencePage(CurrentPage);
        MiReleasePfnLock(OldIrql);
    }

    return STATUS_SUCCESS;
}

VOID
NTAPI
MmRebalanceMemoryConsumers(VOID)
{
    if (InterlockedCompareExchange(&PageOutThreadActive, 1, 0) == 0)
    {
        KeSetEvent(&MiBalancerEvent, IO_NO_INCREMENT, FALSE);
    }
}

VOID
NTAPI
MmRebalanceMemoryConsumersAndWait(VOID)
{
#if (NTDDI_VERSION < NTDDI_LONGHORN)
    ASSERT(PsGetCurrentProcess()->AddressCreationLock.Owner != KeGetCurrentThread());
#endif
    ASSERT(!MM_ANY_WS_LOCK_HELD(PsGetCurrentThread()));
    ASSERT(KeGetCurrentIrql() < DISPATCH_LEVEL);

    /* The balancer must never wait for itself. Writing a trimmed page out runs
     * the file system on this very thread, and any allocation it makes can come
     * back here -- at which point resetting the done event and waiting would
     * block the only thread that will ever set it.
     *
     * Returning immediately is not right either: every caller of this function
     * is looping "retry until memory appears", so an instant return turns that
     * loop into a spin which never yields and never lets the writes already in
     * flight complete. That was observed as a hard livelock -- one CPU pegged
     * in MmNotPresentFault, the other idle, and not a single page written.
     * Pause instead, so the I/O this thread is here to issue can land. */
    if (KeGetCurrentThread() == MiBalancerThreadObject)
    {
        LARGE_INTEGER Delay;

        Delay.QuadPart = -10 * 1000 * 10; /* 10ms */
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
        return;
    }

    KeResetEvent(&MiBalancerDoneEvent);
    MmRebalanceMemoryConsumers();
    KeWaitForSingleObject(&MiBalancerDoneEvent, Executive, KernelMode, FALSE, NULL);
}

VOID
NTAPI
MmThrottleForPager(_In_ BOOLEAN DirtiesFile)
{
    ULONG Rounds, Passes, FreedPages;
    PFN_NUMBER Floor = MmPagerHardReserve;
    ULONGLONG Start;
    PEPROCESS Process;

    /*
     * Keeps a floor of free pages that only the pager may go below.
     *
     * Paging a private page out is not a pure operation: the write goes
     * through the file system and the cache manager, and those fault. If the
     * free list is already empty by the time the pager runs, its own fault
     * cannot be resolved, and since it is the only thread that could have
     * freed a page, nothing ever will be -- the machine stops with both
     * processors idle and a page file that is barely touched.
     *
     * The way out is not to let it get that far. A thread that is about to
     * consume yet another page waits here while the free list is below the
     * floor, so what is left stays available to the pager. This is the
     * throttle that Windows applies in MiEnsureAvailablePageOrWait, and it is
     * why an out-of-memory Windows box crawls rather than stops.
     */
    if (MmAvailablePages >= 2 * Floor)
        return;

    /* A process that already holds much of the memory waits earlier. It
     * is most likely the one that is using it up, and what is left between the
     * two levels lets the others go on.
     *
     * The working set alone does not tell that: the pager takes pages out of
     * it, and the more of the memory others hold, the smaller it stays. So
     * count what the process has committed as well. The pages of a file view
     * are not in that, and they stay in memory until they are written: whoever
     * makes such pages waits earlier in any case, as CcCanIWrite makes a cached
     * write wait for the dirty pages of everybody.
     *
     * But a thread that keeps APCs out holds a resource, of the file system
     * most likely, and the pager may need that to write a page: a read of a
     * file record faults in the cache with the resource of the MFT held, and
     * the pager updates a file record. Both would wait until this gives up. So
     * such a thread may use half of the reserve. Those who fill the memory do
     * not get here that way, cached writes wait in CcCanIWrite before. */
    Process = PsGetCurrentProcess();
    if (KeAreApcsDisabled())
    {
        Floor /= 2;
    }
    else if ((DirtiesFile ||
              max(Process->Vm.WorkingSetSize / PAGE_SIZE, Process->CommitCharge) >
                  MmNumberOfPhysicalPages / MI_THROTTLE_LARGE_RATIO) &&
             (MmPagerGoal() > MmPagerHardReserve))
    {
        /* Only while the pager works towards more than the floor */
        Floor *= 2;
    }

    if (MmAvailablePages >= Floor)
        return;

    /* The pager itself is exempt -- it is the thread the reserve is for.
     * So is anyone who cannot block. */
    if (KeGetCurrentThread() == MiBalancerThreadObject)
        return;
    if (KeGetCurrentIrql() >= DISPATCH_LEVEL)
        return;

    /* Like the pager, the lazy writer makes memory free: until it has written
     * a dirty page of the cache, nobody can have that page. While it waited
     * here, the pager could not write the same file either (CcRosTrimCache). */
    if (PsGetCurrentThread()->MemoryMaker)
        return;

    /* A page is read in at APC_LEVEL. A fault on the way, in the file system
     * or the cache it reads from, is part of the one that has been here
     * already, and the file system holds the resources of the file. The pager
     * needs those to write pages of that file: waiting for it here is a
     * deadlock. The same goes for whoever holds a fast mutex. */
    if (KeGetCurrentIrql() == APC_LEVEL)
        return;

    /* Nor may we wait while holding something the pager will ask for. The
     * fault on a page table address arrives here with the working set lock
     * already held. */
    if (MM_ANY_WS_LOCK_HELD(PsGetCurrentThread()))
        return;

    Passes = MiBalancerPasses;
    FreedPages = MiBalancerFreedPages;
    Start = KeQueryInterruptTime();

    for (Rounds = 0; Rounds < MI_THROTTLE_MAX_ROUNDS; Rounds++)
    {
        LARGE_INTEGER Delay;

        if (MmAvailablePages >= Floor)
            return;

        /* A large process waits at the raised level only while that is of any
         * use. If the pager has gone through everything since we came and found
         * nothing, let it have the pages above the floor. The pass that was
         * running when we came does not count. Nor will the pager work towards
         * the raised level any more once only running code is left.
         *
         * Never go below the floor for this. That the pager frees nothing can
         * just mean that its writes are not through yet: a page of a mapped
         * file goes out through the cache of the file system, which takes
         * pages before it gives any back. Without the floor those writes fail,
         * and then nothing is ever freed again. */
        if ((MmAvailablePages >= MmPagerHardReserve) &&
            (((MiBalancerPasses - Passes >= 2) && (MiBalancerFreedPages == FreedPages)) ||
             (MmPagerGoal() <= MmPagerHardReserve)))
        {
            return;
        }

        MmRebalanceMemoryConsumers();

        Delay.QuadPart = -10 * 1000 * 10; /* 10ms */
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }

    /* Waited long enough. Either the pager cannot free anything at all -- in
     * which case blocking here forever only hides the real failure -- or this
     * thread is itself in the way of it. Let the allocation try and fail on
     * its own terms. */
    DPRINT1("Throttle gave up: available=%Iu reserve=%Iu waited=%lu ms by %.16s\n",
            (ULONG_PTR)MmAvailablePages, (ULONG_PTR)Floor,
            (ULONG)((KeQueryInterruptTime() - Start) / 10000),
            Process->ImageFileName);

    /* Say who has the memory, and what the pager did meanwhile */
    DPRINT1("pager: %lu passes freed %lu pages, state %u wait reason %u; "
            "file pages=%lu dirty cache=%lu modified=%Iu commit=%Iu/%Iu "
            "paged pool=%Iu nonpaged pool=%Iu swap free=%lu\n",
            MiBalancerPasses - Passes,
            MiBalancerFreedPages - FreedPages,
            MiBalancerThreadObject ? MiBalancerThreadObject->State : 0,
            MiBalancerThreadObject ? MiBalancerThreadObject->WaitReason : 0,
            MiMemoryConsumers[MC_USER].PagesUsed,
            CcTotalDirtyPages,
            (ULONG_PTR)MmModifiedPageListHead.Total,
            MmTotalCommittedPages,
            MmTotalCommitLimit,
            MmPagedPoolCommit,
            (ULONG_PTR)(MmSizeOfNonPagedPoolInBytes >> PAGE_SHIFT),
            MiFreeSwapPages);
}

NTSTATUS
NTAPI
MmRequestPageMemoryConsumer(ULONG Consumer, BOOLEAN CanWait,
                            PPFN_NUMBER AllocatedPage)
{
    PFN_NUMBER Page;

    /*
     * No waiting here. This used to put every hundredth request to sleep until
     * the next clock tick, to give the balancer time when a file copy filled
     * the cache faster than it was trimmed (CORE-17624) -- whether memory was
     * short or not, and with whatever locks the caller held. Every page
     * brought in for an image or a mapped file comes through here, so loading
     * a large program slept once per 400 KB: Firefox reading its 180 MB
     * xul.dll in spent seconds asleep with the processor idle.
     *
     * Windows makes a page consumer wait only while free pages are short
     * (MiEnsureAvailablePageOrWait), and so does ReactOS now: the fault paths
     * call MmThrottleForPager before they take any lock.
     */

    /*
     * Actually allocate the page.
     */
    Page = MmAllocPage(Consumer);
    if (Page == 0)
    {
        *AllocatedPage = 0;
        return STATUS_NO_MEMORY;
    }
    *AllocatedPage = Page;

    /* Update the target */
    InterlockedIncrementUL(&MiMemoryConsumers[Consumer].PagesUsed);

    return(STATUS_SUCCESS);
}

VOID
CcRosTrimCache(
    _In_ ULONG Target,
    _Out_ PULONG NrFreed);

VOID
NTAPI
MiBalancerThread(PVOID Unused)
{
    PVOID WaitObjects[2];
    NTSTATUS Status;

    MiBalancerThreadObject = KeGetCurrentThread();

    WaitObjects[0] = &MiBalancerEvent;
    WaitObjects[1] = &MiBalancerTimer;

    while (TRUE)
    {
        KeSetEvent(&MiBalancerDoneEvent, IO_NO_INCREMENT, FALSE);
        Status = KeWaitForMultipleObjects(_countof(WaitObjects),
                                          WaitObjects,
                                          WaitAny,
                                          Executive,
                                          KernelMode,
                                          FALSE,
                                          NULL,
                                          NULL);

        if (Status == STATUS_WAIT_0 || Status == STATUS_WAIT_1)
        {

            ULONG InitialTarget = 0;
            ULONG Target;
            ULONG NrFreedPages;
            ULONG BarrenPasses = 0;

            do
            {
                ULONG OldTarget = InitialTarget;
                PFN_NUMBER AvailableAtStart = MmAvailablePages;
                ULONGLONG PassStart = KeQueryInterruptTime();

                /* When it is urgent, start with the processes that hold the
                 * most private memory. What the consumers have are mostly the
                 * code pages of everybody, which come straight back. */
                if (MmAvailablePages < MmPagerGoal() / 2)
                {
                    NrFreedPages = MmWorkingSetManager();
                    MiBalancerFreedPages += NrFreedPages;
                    InitialTarget -= min(NrFreedPages, InitialTarget);
                }

                /* Trim each consumer */
                NrFreedPages = MiBalancerFreedPages;
                for (ULONG i = 0; i < MC_MAXIMUM; i++)
                {
                    InitialTarget = MiTrimMemoryConsumer(i, InitialTarget);
                }
                MmPagerFreesConsumers = (MiBalancerFreedPages != NrFreedPages);

                /* Trim ARM3 working sets. The consumers above only ever see
                 * legacy section-view pages; every private page -- which is
                 * to say every process heap -- is reachable only from here. */
                NrFreedPages = MmWorkingSetManager();
                MiBalancerFreedPages += NrFreedPages;
                InitialTarget -= min(NrFreedPages, InitialTarget);

                /* Trim cache only when available pages are short or a caller asked */
                Target = InitialTarget;
                {
                    PFN_NUMBER Goal = MmPagerGoal();
                    PFN_NUMBER Available = MmAvailablePages;

                    if (Available < Goal)
                        Target = max(Target, (ULONG)(Goal - Available));
                }
                if (Target)
                {
                    CcRosTrimCache(Target, &NrFreedPages);
                    MiBalancerFreedPages += NrFreedPages;
                    InitialTarget -= min(NrFreedPages, InitialTarget);
                }
                MiBalancerPasses++;

                /* The shortage is over: nothing is owed any more */
                if (MmAvailablePages >= MmPagerGoal())
                    break;

                /* What a pass has freed can be in use again already, and then
                 * the next one achieves no more. This thread runs before nearly
                 * all others, so without a pause none of them could end that:
                 * a shutdown waited forever for a worker thread of the same
                 * processor. While it is not urgent, leave them as much time
                 * as the pass took, but look every 10 ms whether it has become
                 * urgent: a pass that waits for a slow disk takes seconds, and
                 * a copy uses up what is left in less. Twice the hard reserve
                 * is where MmThrottleForPager stops the first ones. */
                if (MmAvailablePages <= AvailableAtStart)
                {
                    ULONGLONG PassTime = KeQueryInterruptTime() - PassStart;
                    ULONGLONG PauseStart = KeQueryInterruptTime();

                    while (MmAvailablePages >= MmPagerHardReserve)
                    {
                        LARGE_INTEGER Delay;

                        Delay.QuadPart = -10 * 1000 * 10; /* 10ms */
                        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
                        if ((MmAvailablePages < 2 * MmPagerHardReserve) ||
                            (KeQueryInterruptTime() - PauseStart >= PassTime))
                        {
                            break;
                        }
                    }
                }

                /* No pages left to swap! */
                if (InitialTarget != 0 &&
                    InitialTarget == OldTarget)
                {
                    /* Only a page shortage is ever owed, and someone else
                     * may have ended it meanwhile. Then nothing is owed. */
                    if (MmAvailablePages >= MiMinimumAvailablePages)
                        break;

                    /* A single barren pass does not mean the system is out of
                     * pages: every candidate may just have been locked, or had
                     * its write-out still in flight, at the instant we looked.
                     * Let that drain and look again before giving the verdict. */
                    if (++BarrenPasses < MI_BALANCER_BARREN_PASSES)
                    {
                        LARGE_INTEGER Delay;

                        Delay.QuadPart = -10 * 1000 * 10; /* 10ms */
                        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
                        continue;
                    }

                    /* Game over. Say why: the three ways to get here are very
                     * different bugs, and the bugcheck alone cannot tell them
                     * apart. No free swap slot means the system committed more
                     * than RAM plus pagefile could ever hold, i.e. something
                     * allocated pages without charging them. Free slots with a
                     * still-outstanding target means the page-out path itself
                     * refused every candidate. */
                    DPRINT1("NO_PAGES_AVAILABLE: outstanding=%lu available=%Iu "
                            "swap free=%lu used=%lu commit=%Iu/%Iu shared=%Iu "
                            "MC_USER used=%lu target=%lu MC_SYSTEM used=%lu\n",
                            InitialTarget,
                            (ULONG_PTR)MmAvailablePages,
                            MiFreeSwapPages,
                            MiUsedSwapPages,
                            MmTotalCommittedPages,
                            MmTotalCommitLimit,
                            MmSharedCommit,
                            MiMemoryConsumers[MC_USER].PagesUsed,
                            MiMemoryConsumers[MC_USER].PagesTarget,
                            MiMemoryConsumers[MC_SYSTEM].PagesUsed);

                    KeBugCheck(NO_PAGES_AVAILABLE);
                }

                BarrenPasses = 0;
            }
            while (InitialTarget != 0);

            if (Status == STATUS_WAIT_0)
            {
                LONG Active = InterlockedExchange(&PageOutThreadActive, 0);
                ASSERT(Active == 1);
                DBG_UNREFERENCED_LOCAL_VARIABLE(Active);
            }
        }
        else
        {
            DPRINT1("KeWaitForMultipleObjects failed, status = %x\n", Status);
            KeBugCheck(MEMORY_MANAGEMENT);
        }
    }
}

CODE_SEG("INIT")
VOID
NTAPI
MiInitBalancerThread(VOID)
{
    KPRIORITY Priority;
    NTSTATUS Status;
    LARGE_INTEGER Timeout;

    /* MiBalancerEvent, MiBalancerDoneEvent and MiBalancerTimer are
     * initialized in MmInitializeBalancer */
    Timeout.QuadPart = -20000000; /* 2 sec */
    KeSetTimerEx(&MiBalancerTimer,
                 Timeout,
                 2000,         /* 2 sec */
                 NULL);

    Status = PsCreateSystemThread(&MiBalancerThreadHandle,
                                  THREAD_ALL_ACCESS,
                                  NULL,
                                  NULL,
                                  &MiBalancerThreadId,
                                  MiBalancerThread,
                                  NULL);
    if (!NT_SUCCESS(Status))
    {
        KeBugCheck(MEMORY_MANAGEMENT);
    }

    Priority = LOW_REALTIME_PRIORITY + 1;
    NtSetInformationThread(MiBalancerThreadHandle,
                           ThreadPriority,
                           &Priority,
                           sizeof(Priority));

}


/* EOF */
