/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         BSD-3-Clause (https://spdx.org/licenses/BSD-3-Clause)
 * FILE:            ntoskrnl/mm/ARM3/wslist.cpp
 * PURPOSE:         Working set list management
 * PROGRAMMERS:     Jérôme Gardou
 */

/* INCLUDES *******************************************************************/
#include <ntoskrnl.h>

#define NDEBUG
#include <debug.h>

#define MODULE_INVOLVED_IN_ARM3
#include "miarm.h"

/* GLOBALS ********************************************************************/
PMMWSL MmWorkingSetList;
KEVENT MmWorkingSetManagerEvent;

/* How many pages one visit to a process may take away from it. They go out in
 * MI_PAGEFILE_WRITE_CLUSTER sized writes, so this is a handful of IRPs -- big
 * enough to be worth the visit, small enough that the process is not kept out
 * of its own working set for long. */
#define MI_TRIM_CLUSTER_SIZE 128

/* How many times MmWorkingSetManager may sweep the process list before
 * returning to its caller, so that a pathological allocator cannot keep the
 * pager here indefinitely. */
#define MI_TRIM_MAX_PASSES 64

/* How many working set entries one visit to a process may examine. The whole
 * scan runs under that process' working set lock, and a working set can hold
 * as many entries as the machine has pages. */
#define MI_TRIM_MAX_SCAN 8192

/* Under heavy pressure, only processes with at least this fraction of the
 * largest working set are trimmed. */
#define MI_TRIM_LARGEST_RATIO 4

/* How many visits a page survives untouched before it may be taken. */
#define MI_TRIM_MIN_AGE 3

/* How many available pages the pager works towards */
static PFN_NUMBER MiTrimGoalPages(VOID)
{
    return MmPagerGoal();
}

/* LOCAL FUNCTIONS ************************************************************/

static MMPTE GetPteTemplateForWsList(PMMWSL WsList)
{
    return (WsList == MmSystemCacheWorkingSetList) ? ValidKernelPte : ValidKernelPteLocal;
}

static ULONG GetNextPageColorForWsList(PMMWSL WsList)
{
    return (WsList == MmSystemCacheWorkingSetList) ? MI_GET_NEXT_COLOR() : MI_GET_NEXT_PROCESS_COLOR(PsGetCurrentProcess());
}

/*
 * The free entries of the WSLE array.
 *
 * With 64 bits per entry they are on a list linked both ways, in no order, so
 * that adding and removing one takes the same time however many there are. A
 * link is an index plus one, zero ends the list. A list sorted by index, which
 * has to be walked for every entry freed, made a process with a working set of
 * some gigabytes take minutes to exit, all under the PFN lock.
 *
 * With 32 bits there is no room for two whole links: there the list is sorted,
 * and the links are distances.
 */
#ifdef _WIN64
static void InsertFreeWsle(PMMWSL WsList, ULONG Index)
{
    MMWSLE_FREE_ENTRY& Free = WsList->Wsle[Index].u1.Free;

    Free.MustBeZero = 0;
    Free.PreviousFree = 0;
    Free.NextFree = 0;
    if (WsList->FirstFree != ULONG_MAX)
    {
        Free.NextFree = WsList->FirstFree + 1;
        ASSERT(WsList->Wsle[WsList->FirstFree].u1.Free.PreviousFree == 0);
        WsList->Wsle[WsList->FirstFree].u1.Free.PreviousFree = Index + 1;
    }
    WsList->FirstFree = Index;
}

static void RemoveFreeWsle(PMMWSL WsList, ULONG Index)
{
    MMWSLE_FREE_ENTRY& Free = WsList->Wsle[Index].u1.Free;

    ASSERT(Free.MustBeZero == 0);
    if (Free.PreviousFree != 0)
    {
        ASSERT((ULONG)WsList->Wsle[Free.PreviousFree - 1].u1.Free.NextFree == Index + 1);
        WsList->Wsle[Free.PreviousFree - 1].u1.Free.NextFree = Free.NextFree;
    }
    else
    {
        ASSERT(WsList->FirstFree == Index);
        WsList->FirstFree = (Free.NextFree != 0) ? (ULONG)Free.NextFree - 1 : ULONG_MAX;
    }

    if (Free.NextFree != 0)
        WsList->Wsle[Free.NextFree - 1].u1.Free.PreviousFree = Free.PreviousFree;
}
#endif

/* Releasing the tail of the WSLE array takes the PFN lock. Callers that
 * already hold it (the page-deletion path) must pass CanShrink = FALSE;
 * the array is then simply left at its current size and shrinks on the
 * next unlocked removal. */
static void FreeWsleIndex(PMMWSL WsList, ULONG Index, BOOLEAN CanShrink)
{
    PMMWSLE Wsle = WsList->Wsle;
    ULONG& LastEntry = WsList->LastEntry;
#ifndef _WIN64
    ULONG& FirstFree = WsList->FirstFree;
#endif
    ULONG& LastInitializedWsle = WsList->LastInitializedWsle;

    /* Erase it now */
    Wsle[Index].u1.Long = 0;

    if (Index == (LastEntry - 1))
    {
        /* We're freeing the last index of our list. */
#ifdef _WIN64
        /* The free entries before it are not needed anymore either */
        while (Wsle[--Index].u1.e1.Valid == 0)
            RemoveFreeWsle(WsList, Index);
#else
        while (Wsle[Index].u1.e1.Valid == 0)
            Index--;

        /* Should we bother about the Free entries */
        if (FirstFree < Index)
        {
            /* Try getting the index of the last free entry */
            ASSERT(Wsle[Index + 1].u1.Free.MustBeZero == 0);
            ULONG PreviousFree = Wsle[Index + 1].u1.Free.PreviousFree;
            ASSERT(PreviousFree < LastEntry);
            ULONG LastFree = Index + 1 - PreviousFree;
#ifdef MMWSLE_PREVIOUS_FREE_JUMP
            while (Wsle[LastFree].u1.e1.Valid)
            {
                ASSERT(LastFree > MMWSLE_PREVIOUS_FREE_JUMP);
                LastFree -= MMWSLE_PREVIOUS_FREE_JUMP;
            }
#endif
            /* Update */
            ASSERT(LastFree >= FirstFree);
            Wsle[FirstFree].u1.Free.PreviousFree = (Index + 1 - LastFree) & MMWSLE_PREVIOUS_FREE_MASK;
            Wsle[LastFree].u1.Free.NextFree = 0;
        }
        else
        {
            /* No more free entries in our array */
            FirstFree = ULONG_MAX;
        }
#endif
        /* This is the new size of our array */
        LastEntry = Index + 1;
        /* Should we shrink the alloc? */
        while (CanShrink &&
               ((LastInitializedWsle - LastEntry) > (PAGE_SIZE / sizeof(MMWSLE))))
        {
            PMMPTE PointerPte = MiAddressToPte(Wsle + LastInitializedWsle - 1);
            /* We must not free ourself! */
            ASSERT(MiPteToAddress(PointerPte) != WsList);

            PFN_NUMBER Page = PFN_FROM_PTE(PointerPte);

            {
                ntoskrnl::MiPfnLockGuard PfnLock;

                PMMPFN Pfn = MiGetPfnEntry(Page);
                MI_SET_PFN_DELETED(Pfn);
                MiDecrementShareCount(MiGetPfnEntry(Pfn->u4.PteFrame), Pfn->u4.PteFrame);
                MiDecrementShareCount(Pfn, Page);
            }

#if DBG
            {
                ULONG_PTR _oldpte = PointerPte->u.Long;
                PointerPte->u.Long = 0;
                MmTracePte('W', MiPteToAddress(PointerPte), _oldpte, 0, _ReturnAddress());
            }
#else
            PointerPte->u.Long = 0;
#endif

            /* Any processor may have walked the list: the system one is
             * global, and the threads of a process run everywhere */
            MiInvalidateTlbEntryAllProcessors(Wsle + LastInitializedWsle - 1);
            LastInitializedWsle -= PAGE_SIZE / sizeof(MMWSLE);
        }
        return;
    }

#ifdef _WIN64
    InsertFreeWsle(WsList, Index);
#else
    if (FirstFree == ULONG_MAX)
    {
        /* We're the first one. */
        FirstFree = Index;
        Wsle[FirstFree].u1.Free.PreviousFree = (LastEntry - FirstFree) & MMWSLE_PREVIOUS_FREE_MASK;
        return;
    }

    /* We must find where to place ourself */
    ULONG NextFree = FirstFree;
    ULONG PreviousFree = 0;
    while (NextFree < Index)
    {
        ASSERT(Wsle[NextFree].u1.Free.MustBeZero == 0);
        if (Wsle[NextFree].u1.Free.NextFree == 0)
            break;
        PreviousFree = NextFree;
        NextFree += Wsle[NextFree].u1.Free.NextFree;
    }

    if (NextFree < Index)
    {
        /* This is actually the last free entry */
        Wsle[NextFree].u1.Free.NextFree = Index - NextFree;
        Wsle[Index].u1.Free.PreviousFree = (Index - NextFree) & MMWSLE_PREVIOUS_FREE_MASK;
        Wsle[FirstFree].u1.Free.PreviousFree = (LastEntry - Index) & MMWSLE_PREVIOUS_FREE_MASK;
        return;
    }

    if (PreviousFree == 0)
    {
        /* This is the first free */
        Wsle[Index].u1.Free.NextFree = FirstFree - Index;
        Wsle[Index].u1.Free.PreviousFree = Wsle[FirstFree].u1.Free.PreviousFree;
        Wsle[FirstFree].u1.Free.PreviousFree = (FirstFree - Index) & MMWSLE_PREVIOUS_FREE_MASK;
        FirstFree = Index;
        return;
    }

    /* Insert */
    Wsle[PreviousFree].u1.Free.NextFree = (Index - PreviousFree);
    Wsle[Index].u1.Free.PreviousFree = (Index - PreviousFree) & MMWSLE_PREVIOUS_FREE_MASK;
    Wsle[Index].u1.Free.NextFree = NextFree - Index;
    Wsle[NextFree].u1.Free.PreviousFree = (NextFree - Index) & MMWSLE_PREVIOUS_FREE_MASK;
#endif
}

/*
 * How far the WSLE array may grow.
 *
 * It used to stop at the end of the single hyperspace page table that maps the
 * MMWSL -- around 130 000 entries, half a gigabyte of pages. Every page a
 * process mapped beyond that was left out of its working set and therefore
 * could never be trimmed, which is how a 4 GB machine ran itself out of memory
 * with a 4 GB page file barely touched. Where the array is allowed to span
 * page tables (GrowWslePageTable builds them on demand) the only real limits
 * are hyperspace itself and the fact that a working set cannot hold more pages
 * than the machine has.
 */
static ULONG MaxWsleForWsList(PMMWSL WsList)
{
    ULONG_PTR Start = (ULONG_PTR)(WsList + 1);
    ULONG_PTR End;

#if (_MI_PAGING_LEVELS == 4)
    /* Stay within the page directory that hyperspace already owns: creating a
     * PPE here is a problem we do not need, and one page directory spans a
     * gigabyte of address space -- far more entries than there are pages of
     * RAM to put in them. */
    ULONG_PTR PdRegion = (ULONG_PTR)PTE_PER_PAGE * PTE_PER_PAGE * PAGE_SIZE;

    End = ((ULONG_PTR)WsList & ~(PdRegion - 1)) + PdRegion;

    /* The system working set list lies above hyperspace, in the page
     * directory it shares with KUSER_SHARED_DATA. The kernel address space
     * reserves it for as many entries as there are pages of RAM, which is
     * where the limit below stops it (MiInitSystemMemoryAreas). */
    if ((WsList != MmSystemCacheWorkingSetList) &&
        (End > (ULONG_PTR)HYPER_SPACE_END + 1))
        End = (ULONG_PTR)HYPER_SPACE_END + 1;
#else
    /* Elsewhere the array stays in the page table it started in. */
    End = ((ULONG_PTR)WsList | (PTE_PER_PAGE * PAGE_SIZE - 1)) + 1;
#endif

    SIZE_T Max = (End - Start) / sizeof(MMWSLE);

    /* A working set can never hold more pages than physically exist. */
    if (Max > MmNumberOfPhysicalPages)
        Max = MmNumberOfPhysicalPages;

    return (ULONG)Max;
}

/*
 * Builds the page table for the next chunk of the WSLE array.
 *
 * The array may outgrow the page table that maps the MMWSL, so the next one
 * has to exist before any of its PTEs can even be read: walking through an
 * invalid PDE would fault, and the caller is about to take the PFN lock.
 * Returning FALSE simply leaves the caller's page out of the working set.
 */
static BOOLEAN GrowWslePageTable(PMMWSL WsList, PVOID WsleAddress)
{
    PMMPDE PointerPde = MiAddressToPde(WsleAddress);

    if (PointerPde->u.Hard.Valid == 1)
        return TRUE;

    MMPDE TempPde = (WsList == MmSystemCacheWorkingSetList)
                  ? ValidKernelPde : ValidKernelPdeLocal;

    ntoskrnl::MiPfnLockGuard PfnLock;

    /* Zeroed, so that every PTE in the new table reads invalid. */
    PFN_NUMBER Page = MiRemoveZeroPage(GetNextPageColorForWsList(WsList));
    if (Page == 0)
        return FALSE;

    TempPde.u.Hard.PageFrameNumber = Page;
    MiInitializePfnAndMakePteValid(Page, PointerPde, TempPde);

    return TRUE;
}

/* Returns ULONG_MAX when no entry can be handed out. The caller then simply
 * leaves the page out of the working set: it stays where it is, exactly as
 * every page did before the working set list was populated at all. */
static ULONG GetFreeWsleIndex(PMMWSL WsList)
{
    ULONG Index;
    if (WsList->FirstFree != ULONG_MAX)
    {
        Index = WsList->FirstFree;
        ASSERT(Index < WsList->LastInitializedWsle);
#ifdef _WIN64
        RemoveFreeWsle(WsList, Index);
#else
        MMWSLE_FREE_ENTRY& FreeWsle = WsList->Wsle[Index].u1.Free;
        ASSERT(FreeWsle.MustBeZero == 0);
        if (FreeWsle.NextFree != 0)
        {
            WsList->FirstFree += FreeWsle.NextFree;
            WsList->Wsle[WsList->FirstFree].u1.Free.PreviousFree = FreeWsle.PreviousFree;
        }
        else
        {
            WsList->FirstFree = ULONG_MAX;
        }
#endif
    }
    else
    {
        Index = WsList->LastEntry;
        if (Index >= WsList->LastInitializedWsle)
        {
            /* Grow our array */
            if (Index >= MaxWsleForWsList(WsList))
                return ULONG_MAX;

            PVOID WsleAddress = &WsList->Wsle[WsList->LastInitializedWsle];

            /* The array can cross out of the page table that maps the MMWSL,
             * so make sure the next one exists before reading its PTEs. */
            if (!GrowWslePageTable(WsList, WsleAddress))
                return ULONG_MAX;

            PMMPTE PointerPte = MiAddressToPte(WsleAddress);
            ASSERT(PointerPte->u.Hard.Valid == 0);
            MMPTE TempPte = GetPteTemplateForWsList(WsList);
            {
                ntoskrnl::MiPfnLockGuard PfnLock;

                PFN_NUMBER Page = MiRemoveAnyPage(GetNextPageColorForWsList(WsList));
                if (Page == 0)
                {
                    /* Growing the working set list is not worth failing a
                     * page fault over: we are being asked to remember a page
                     * at the exact moment there is no page to remember it
                     * with. */
                    return ULONG_MAX;
                }

                TempPte.u.Hard.PageFrameNumber = Page;
                MiInitializePfnAndMakePteValid(Page, PointerPte, TempPte);
            }

            WsList->LastInitializedWsle += PAGE_SIZE / sizeof(MMWSLE);
        }
        WsList->LastEntry++;
    }

    WsList->Wsle[Index].u1.Long = 0;
    return Index;
}

static
VOID
RemoveFromWsList(PMMWSL WsList, PVOID Address, BOOLEAN CanShrink)
{
    /* Make sure that we are holding the right locks. */
    ASSERT(MM_ANY_WS_LOCK_HELD_EXCLUSIVE(PsGetCurrentThread()));

    PMMPTE PointerPte = MiAddressToPte(Address);

    /* Make sure we are removing a paged-in address */
    ASSERT(PointerPte->u.Hard.Valid == 1);
    PMMPFN Pfn1 = MiGetPfnEntry(PFN_FROM_PTE(PointerPte));
    ASSERT(Pfn1->u3.e1.PageLocation == ActiveAndValid);

    /* Shared pages not supported yet */
    ASSERT(Pfn1->u3.e1.PrototypePte == 0);

    /* Nor are "ROS PFN" */
    ASSERT(MI_IS_ROS_PFN(Pfn1) == FALSE);

    /* And we should have a valid index here */
    ASSERT(Pfn1->u1.WsIndex != 0);

    FreeWsleIndex(WsList, Pfn1->u1.WsIndex, CanShrink);

    /* u1 is a union: leaving a stale index behind would be read back as an
     * in-page event pointer or a list link once the page leaves the working
     * set. */
    Pfn1->u1.WsIndex = 0;
}

static
ULONG
TrimWsList(PMMWSL WsList, PFN_NUMBER *Victims, ULONG MaxVictims, BOOLEAN Aggressive,
           PULONG ScannedOut)
{
    /* This should be done under WS lock */
    ASSERT(MM_ANY_WS_LOCK_HELD(PsGetCurrentThread()));

    ULONG Ret = 0;
    ULONG FirstDynamic = WsList->FirstDynamic;
    ULONG Scanned;

    /* Resume where the last visit stopped. Restarting at FirstDynamic every
     * time meant re-examining the head of the list over and over while the
     * rest of a large working set was never even looked at. */
    ULONG i = WsList->NextSlot;
    if ((i < FirstDynamic) || (i >= WsList->LastEntry))
        i = FirstDynamic;

    ULONG Limit = (WsList->LastEntry > FirstDynamic)
                ? (WsList->LastEntry - FirstDynamic) : 0;

    /* Cap the work of one visit. Most of a sweep yields no victim at all --
     * clearing accessed bits so that the *next* sweep can tell hot pages from
     * cold ones is the whole point of it -- and all of it runs under the
     * working set lock. NextSlot carries the cursor to the next visit. */
    if (Limit > MI_TRIM_MAX_SCAN)
        Limit = MI_TRIM_MAX_SCAN;

    /* Walk the array, wrapping once around at most */
    for (Scanned = 0; (Scanned < Limit) && (Ret < MaxVictims); Scanned++)
    {
        /* Taking entries away shrinks LastEntry underneath us, so re-check the
         * cursor on every step rather than trusting the bound we started with. */
        if (i >= WsList->LastEntry)
        {
            i = FirstDynamic;
            if (i >= WsList->LastEntry)
                break;
        }

        ULONG Current = i++;

        MMWSLE& Entry = WsList->Wsle[Current];
        if (!Entry.u1.e1.Valid)
            continue;

        /* Only direct entries for now */
        ASSERT(Entry.u1.e1.Direct == 1);

        /* Check the PTE */
        PMMPTE PointerPte = MiAddressToPte(Entry.u1.VirtualAddress);

        /* This must be valid */
        ASSERT(PointerPte->u.Hard.Valid);

        /*
         * If the PTE was accessed since the last visit, clear the bit and
         * leave the page alone.
         *
         * This is not negotiable however short of memory we are. Taking a page
         * that is in use only writes it out so that its owner can fault it
         * straight back in -- and while it is in flight every fault on it
         * blocks in MiResolveTransitionFault. Doing that under pressure was
         * measured at a gigabyte written to the page file for thirty-seven
         * megabytes of it that stayed there, with the machine making no
         * forward progress at all.
         */
        if (PointerPte->u.Hard.Accessed)
        {
            Entry.u1.e1.Age = 0;
            PointerPte->u.Hard.Accessed = 0;
            KeInvalidateTlbEntry(Entry.u1.VirtualAddress);
            continue;
        }

        /* Untouched since the last visit. Normally it has to stay untouched
         * for a few visits running before we believe it, but a real shortage
         * cannot afford to wait for that: one clean sweep is the evidence we
         * get. */
        if (!Aggressive && (Entry.u1.e1.Age < MI_TRIM_MIN_AGE))
        {
            Entry.u1.e1.Age++;
            continue;
        }

        if ((Entry.u1.e1.LockedInMemory) || (Entry.u1.e1.LockedInWs))
        {
            /* This one is locked. Next time, maybe... */
            continue;
        }

        /* FIXME: Invalidating PDEs breaks legacy MMs */
        if (MI_IS_PAGE_TABLE_ADDRESS(Entry.u1.VirtualAddress))
            continue;

        /* Please put yourself aside and make place for the younger ones */
        PFN_NUMBER Page = PFN_FROM_PTE(PointerPte);
        PMMPFN Pfn = MiGetPfnEntry(Page);

        /* Only private, page-file backed pages can be written out by the
         * caller. Shared (prototype) pages and legacy ReactOS PFNs belong to
         * the section/rmap pager, so leave them where they are. */
        if ((Pfn->u3.e1.PrototypePte != 0) || MI_IS_ROS_PFN(Pfn))
            continue;

        /* FIXME: Remove this hack when possible */
        if (Pfn->Wsle.u1.e1.LockedInMemory || (Pfn->Wsle.u1.e1.LockedInWs))
            continue;

        /* Save what we need before the WSLE is erased. The protection comes
         * from the PFN, not from the WSLE: MiProtectVirtualMemory keeps
         * OriginalPte up to date for private pages but has no reason to know
         * about our copy, which would go stale under VirtualProtect. */
        ULONG Protection = Pfn->OriginalPte.u.Soft.Protection;
        PVOID VirtualAddress = PAGE_ALIGN(Entry.u1.VirtualAddress);

        {
            ntoskrnl::MiPfnLockGuard PfnLock;

            /* A page that somebody else holds a reference to -- an in-flight
             * DMA transfer, a probed-and-locked buffer -- must stay where it
             * is. Only the mapping we are about to take away may reference
             * it. This has to be decided under the PFN lock, together with
             * the removal itself. */
            if ((Pfn->u2.ShareCount != 1) || (Pfn->u3.e2.ReferenceCount != 1))
                continue;

            /* Take it out of the working set while the PTE is still valid:
             * the removal path validates the mapping it is handed. It must
             * not give the tail of the WSLE array back here, because that
             * would try to take the PFN lock we are already holding. */
            RemoveFromWsList(WsList, VirtualAddress, FALSE);

            /* Dirtify the page, if needed */
            if (PointerPte->u.Hard.Dirty)
                Pfn->u3.e1.Modified = 1;

            /* Make this a transition PTE */
            MI_MAKE_TRANSITION_PTE(PointerPte, Page, Protection);

            /* Hand the page to the pager rather than to a page list: a
             * private page has no backing store yet, so it must reach the
             * page file before it can be reused. We keep the single
             * reference the mapping held, mark the write as pending and take
             * the page off the address space. A fault on the transition PTE
             * takes the page straight back meanwhile (MiResolveTransitionFault),
             * and MiReleaseTrimmedPage then drops the stale copy. */
            Pfn->u2.ShareCount = 0;
            Pfn->u3.e1.PageLocation = TransitionPage;
            Pfn->u3.e1.Modified = 1;
            Pfn->u3.e1.WriteInProgress = 1;
        }

        /* Other processors may still hold a TLB entry for this address; they
         * never walk the page tables again on their own, so a local
         * invalidation would let them keep writing to a page we are about to
         * write out and free. */
        MiInvalidateTlbEntryAllProcessors(VirtualAddress);

        Victims[Ret++] = Page;
    }

    /* Next visit carries on from here */
    WsList->NextSlot = i;

    *ScannedOut = Scanned;
    return Ret;
}

/*
 * The pages of sections backed by the page file have no working set entries:
 * an entry is found through its page, and these can be in many working sets.
 * They are found through the views instead.
 */
static
BOOLEAN
IsPageFileView(PMMVAD Vad)
{
    return !MI_IS_MEMORY_AREA_VAD(Vad) &&
           !Vad->u.VadFlags.PrivateMemory &&
           (Vad->u.VadFlags.VadType == VadNone) &&
           (Vad->FirstPrototypePte != NULL) &&
           (Vad->ControlArea != NULL) &&
           !Vad->ControlArea->u.Flags.File &&
           !Vad->ControlArea->u.Flags.Image &&
           !Vad->ControlArea->u.Flags.PhysicalMemory;
}

static
PMMADDRESS_NODE
FirstVadNode(PEPROCESS Process)
{
    PMMADDRESS_NODE Node = Process->VadRoot.BalancedRoot.RightChild;

    while ((Node != NULL) && (Node->LeftChild != NULL))
        Node = Node->LeftChild;
    return Node;
}

/*
 * Returns about how many pages of such sections the process has mapped. Every
 * pass of the pager needs this, with the working set lock held that the
 * process needs for its faults, so do not look at every page: a page table
 * has a share for each page it maps. Pages of others in the same page table
 * and private copies count, too. The process must be attached, with its
 * working set lock held.
 */
static
SIZE_T
CountSectionViewPages(PEPROCESS Process)
{
    SIZE_T Ret = 0;

    for (PMMADDRESS_NODE Node = FirstVadNode(Process); Node != NULL; Node = MiGetNextNode(Node))
    {
        PMMVAD Vad = (PMMVAD)Node;

        if (!IsPageFileView(Vad))
            continue;

        ULONG_PTR Last;
        for (ULONG_PTR Vpn = Vad->StartingVpn; Vpn <= Vad->EndingVpn; Vpn = Last + 1)
        {
            PVOID Address = (PVOID)(Vpn << PAGE_SHIFT);

            Last = min(Vpn | (PTE_PER_PAGE - 1), Vad->EndingVpn);
            if (!MiHasPageTable(Address))
                continue;

            PMMPFN Pfn = MiGetPfnEntry(PFN_FROM_PTE(MiAddressToPte(MiAddressToPte(Address))));
            SIZE_T Mapped = Pfn->u2.ShareCount;

            /* One share is that of the page table itself */
            if (Mapped > 1)
                Ret += min(Mapped - 1, Last - Vpn + 1);
        }
    }

    return Ret;
}

/*
 * Takes pages between two page numbers that were not accessed since the last
 * visit out of the process, and returns how many. Stops after examining *Limit
 * pages, and lowers *Limit by those examined; *Next is where to go on.
 *
 * A page nobody maps anymore goes to the modified list, from where
 * WriteModifiedSectionPages gets it. The process must be attached, with its
 * working set lock held exclusively.
 */
static
SIZE_T
WalkSectionViews(PEPROCESS Process, ULONG_PTR First, ULONG_PTR Last, PULONG Limit, PULONG_PTR Next)
{
    SIZE_T Ret = 0;

    *Next = 0;

    for (PMMADDRESS_NODE Node = FirstVadNode(Process); Node != NULL; Node = MiGetNextNode(Node))
    {
        PMMVAD Vad = (PMMVAD)Node;

        if ((Vad->EndingVpn < First) || (Vad->StartingVpn > Last) || !IsPageFileView(Vad))
            continue;

        ULONG_PTR End = min(Vad->EndingVpn, Last);
        BOOLEAN Checked = FALSE;
        for (ULONG_PTR Vpn = max(Vad->StartingVpn, First); Vpn <= End; Vpn++)
        {
            PVOID Address = (PVOID)(Vpn << PAGE_SHIFT);
            PMMPTE PointerPte = MiAddressToPte(Address);

            if (!Checked || MiIsPteOnPdeBoundary(PointerPte))
            {
                Checked = TRUE;
                if (!MiHasPageTable(Address))
                {
                    /* On to the next page table */
                    Checked = FALSE;
                    Vpn |= PTE_PER_PAGE - 1;
                    continue;
                }
            }

            if (!PointerPte->u.Hard.Valid)
                continue;

            /* A private copy of a page is in the working set */
            PFN_NUMBER Page = PFN_FROM_PTE(PointerPte);
            PMMPFN Pfn = MiGetPfnEntry(Page);
            if ((Pfn == NULL) || MI_IS_ROS_PFN(Pfn) || !Pfn->u3.e1.PrototypePte)
                continue;

            if (*Limit == 0)
            {
                *Next = Vpn;
                return Ret;
            }
            --*Limit;

            /* As in TrimWsList */
            if (PointerPte->u.Hard.Accessed)
            {
                PointerPte->u.Hard.Accessed = 0;
                KeInvalidateTlbEntry(Address);
                continue;
            }

            /* The view goes back to finding the page through its prototype
             * PTE. The protection can be another one than that of the view. */
            MMPTE TempPte = *PointerPte;
            ULONG Protection = MM_READONLY;
            if (MI_IS_PAGE_COPY_ON_WRITE(&TempPte))
                Protection = MM_WRITECOPY;
            else if (MI_IS_PAGE_WRITEABLE(&TempPte))
                Protection = MM_READWRITE;
#if _MI_HAS_NO_EXECUTE
            if (MI_IS_PAGE_EXECUTABLE(&TempPte))
                Protection |= MM_EXECUTE;
#endif
            TempPte = PrototypePte;
            TempPte.u.Soft.Protection = Protection;

            {
                ntoskrnl::MiPfnLockGuard PfnLock;

                /* Locked for I/O: taking it away gains nothing */
                if (Pfn->u3.e2.ReferenceCount != 1)
                    continue;

                /* There is no copy of it in the page file */
                Pfn->u3.e1.Modified = 1;
                MI_WRITE_INVALID_PTE(PointerPte, TempPte);

                /* What MiCompleteProtoPteFault took */
                PFN_NUMBER TablePage = PFN_FROM_PTE(MiAddressToPte(PointerPte));
                MiDecrementShareCount(MiGetPfnEntry(TablePage), TablePage);
                MiDecrementShareCount(Pfn, Page);
            }

            /* The page is not reused before that: it has to be written first,
             * and only this thread does that */
            MiInvalidateTlbEntryAllProcessors(Address);
            Ret++;
        }
    }

    return Ret;
}

/* Takes section pages out of a process, going on where the last visit ended */
static
SIZE_T
TrimSectionViews(PEPROCESS Process, PMMWSL WsList, PULONG ScannedOut)
{
    ULONG Limit = MI_TRIM_MAX_SCAN;
    ULONG_PTR Next;

    /* There is no hash table, as there are no entries for shared pages. Its
     * address is where the sweep over the views goes on. */
    ULONG_PTR Start = (ULONG_PTR)WsList->HashTableStart >> PAGE_SHIFT;

    SIZE_T Ret = WalkSectionViews(Process, Start, MAXULONG_PTR, &Limit, &Next);
    if ((Next == 0) && (Start != 0) && (Limit != 0))
        Ret += WalkSectionViews(Process, 0, Start - 1, &Limit, &Next);

    WsList->HashTableStart = (PVOID)(Next << PAGE_SHIFT);
    *ScannedOut = MI_TRIM_MAX_SCAN - Limit;
    return Ret;
}

/*
 * Ends the pager's ownership of a page taken by TrimWsList or
 * WriteModifiedSectionPages.
 *
 * WrittenOut says whether SwapEntry now holds a good copy of the page. If it
 * does, the mapping becomes a page-file PTE and the page is freed; if it does
 * not, the page goes onto the modified list, still reachable through its
 * transition PTE.
 */
static
VOID
MiReleaseTrimmedPage(PFN_NUMBER Page, SWAPENTRY SwapEntry, BOOLEAN WrittenOut)
{
    ntoskrnl::MiPfnLockGuard PfnLock;

    PMMPFN Pfn = MiGetPfnEntry(Page);

    ASSERT(Pfn->u3.e1.WriteInProgress == 1);
    ASSERT(Pfn->u3.e2.ReferenceCount >= 1);

    Pfn->u3.e1.WriteInProgress = 0;

    /* A shared page can have been mapped, changed and unmapped again while it
     * was written. Being mapped set the flag again. */
    if (Pfn->u3.e1.PrototypePte &&
        (!WrittenOut || Pfn->u3.e1.Modified || MI_IS_PFN_DELETED(Pfn)))
    {
        if (SwapEntry != 0)
            MmFreeSwapPage(SwapEntry);
        Pfn->u3.e1.Modified = 1;

        /* If nobody has it, back to the modified list, or freed */
        MiDecrementReferenceCount(Pfn, Page);
        return;
    }

    if (Pfn->u2.ShareCount != 0)
    {
        /* A fault took the page back while we were writing it, which it may:
         * the page never left memory (see MiResolveTransitionFault). It is
         * mapped and in a working set again, and whatever we wrote is stale
         * or soon will be. Give up the slot and the reference the write
         * held. */
        ASSERT(Pfn->u3.e1.PageLocation == ActiveAndValid);
        ASSERT(Pfn->u3.e2.ReferenceCount >= 2);
        ASSERT(!MI_IS_PFN_DELETED(Pfn));
        if (SwapEntry != 0)
            MmFreeSwapPage(SwapEntry);
        MiDecrementReferenceCount(Pfn, Page);
        return;
    }

    ASSERT(Pfn->u3.e2.ReferenceCount == 1);

    /* Nobody waits for a write: a fault takes the page back instead. And the
     * WsIndex this union held was cleared when the page was trimmed. */
    ASSERT(Pfn->u1.Event == NULL);

    if (MI_IS_PFN_DELETED(Pfn))
    {
        /* The mapping went away while we were writing. MiDeletePte saw our
         * outstanding reference and left the freeing to us; the saved
         * contents are worthless now. */
        if (SwapEntry != 0)
            MmFreeSwapPage(SwapEntry);
        MiDecrementReferenceCount(Pfn, Page);
        return;
    }

    if (!WrittenOut)
    {
        /* Nothing was saved, so the page must stay reachable. Its transition
         * PTE is still in place, so a fault will pull it back off this
         * list. */
        ASSERT(SwapEntry == 0);
        Pfn->u3.e2.ReferenceCount = 0;
        MiInsertPageInList(&MmModifiedPageListHead, Page);
        return;
    }

    PMMPTE PointerPte = Pfn->PteAddress;
    ASSERT(PointerPte->u.Hard.Valid == 0);
    ASSERT(PointerPte->u.Soft.Transition == 1);
    ASSERT(PointerPte->u.Trans.PageFrameNumber == Page);

    /* Publish the page file PTE. MiReadPageFile normalises the slot number
     * itself, so what has to be stored is the *biased* offset -- and a
     * PageFileHigh of zero is exactly what means "not paged out". */
    MMPTE TempPte;
    TempPte.u.Long = 0;
    TempPte.u.Soft.Protection = PointerPte->u.Trans.Protection;
    TempPte.u.Soft.PageFileLow = FILE_FROM_ENTRY(SwapEntry);
    TempPte.u.Soft.PageFileHigh = OFFSET_FROM_ENTRY(SwapEntry);
    ASSERT(TempPte.u.Soft.PageFileHigh != 0);
    MI_WRITE_INVALID_PTE(PointerPte, TempPte);

    /* The transition PTE held a share on the page table; the page-file PTE
     * does not reference the page anymore. The PTE update dirtied the page
     * table itself. Keep an empty private page table on the modified path,
     * since the standby path only supports prototype-backed PFNs. */
    PMMPFN PtePfn = MiGetPfnEntry(Pfn->u4.PteFrame);
    PtePfn->u3.e1.Modified = 1;
    MiDecrementShareCount(PtePfn, Pfn->u4.PteFrame);

    /* And now the page itself is free */
    MI_SET_PFN_DELETED(Pfn);
    Pfn->u3.e1.Modified = 0;
    MiDecrementReferenceCount(Pfn, Page);
}

/*
 * Writes pages handed over by TrimWsList to the page file and frees them.
 *
 * Must run at PASSIVE_LEVEL, attached to the process that owns the pages and
 * with its working set lock dropped: the page file write is synchronous, and
 * Pfn->PteAddress only resolves in the owning address space.
 */
static
ULONG
WriteTrimmedPages(PFN_NUMBER *Victims, ULONG Count)
{
    ULONG Written = 0;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(!MM_ANY_WS_LOCK_HELD(PsGetCurrentThread()));

    ULONG i = 0;

    while (i < Count)
    {
        ULONG Batch = min(Count - i, (ULONG)MI_PAGEFILE_WRITE_CLUSTER);
        SWAPENTRY FirstEntry;
        NTSTATUS Status;

        /* One write for as many pages as the page file will give us in a row.
         * A fragmented file yields a shorter run, never none while there is
         * space left. */
        ULONG Got = MiAllocSwapPageRun(Batch, &FirstEntry);
        if (Got == 0)
        {
            /* Out of page file space. Park the pages on the modified list so a
             * fault can still bring them back, and stop: the next victims
             * would fail the same way. */
            MmShowOutOfSpaceMessagePagingFile();
            for (; i < Count; i++)
                MiReleaseTrimmedPage(Victims[i], 0, FALSE);
            break;
        }

        Status = MmWriteToSwapPages(FirstEntry, &Victims[i], Got);

        if ((Status == STATUS_DEVICE_DATA_ERROR) && (Got > 1))
        {
            /* The file system wrote less than the cluster it was handed. The
             * slots are ours and inside the file, so nothing is wrong except
             * the size of the request -- reissue it one page at a time, which
             * is the shape that has always worked. */
            Status = STATUS_SUCCESS;
            for (ULONG j = 0; j < Got; j++)
            {
                SWAPENTRY One = ENTRY_FROM_FILE_OFFSET(FILE_FROM_ENTRY(FirstEntry),
                                                       OFFSET_FROM_ENTRY(FirstEntry) + j);
                NTSTATUS OneStatus = MmWriteToSwapPage(One, Victims[i + j]);

                if (NT_SUCCESS(OneStatus))
                {
                    MiReleaseTrimmedPage(Victims[i + j], One, TRUE);
                    Written++;
                }
                else
                {
                    MmFreeSwapPage(One);
                    MiReleaseTrimmedPage(Victims[i + j], 0, FALSE);
                }
            }
            i += Got;
            continue;
        }

        for (ULONG j = 0; j < Got; j++)
        {
            /* The slots of a run are consecutive, so the entry for each page
             * follows from the first one. */
            SWAPENTRY Entry = ENTRY_FROM_FILE_OFFSET(FILE_FROM_ENTRY(FirstEntry),
                                                     OFFSET_FROM_ENTRY(FirstEntry) + j);

            if (NT_SUCCESS(Status))
            {
                /* The contents are safe on disk now: publish the page file PTE
                 * and give the page back. */
                MiReleaseTrimmedPage(Victims[i + j], Entry, TRUE);
                Written++;
            }
            else
            {
                MmFreeSwapPage(Entry);
                MiReleaseTrimmedPage(Victims[i + j], 0, FALSE);
            }
        }

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Failed to write %lu pages to the page file: 0x%08lx\n",
                    Got, Status);
        }

        i += Got;
    }

    return Written;
}

/*
 * Writes pages of sections that nobody maps from the modified list to the page
 * file and frees them. The private pages on the list were put there because
 * there was no room in the page file; their PTEs can only be reached from
 * their process, which gets them back when it needs them.
 */
static
ULONG
WriteModifiedSectionPages(VOID)
{
    ULONG Total = 0;

    for (ULONG Batch = 0; Batch < MI_TRIM_CLUSTER_SIZE; Batch++)
    {
        PFN_NUMBER Pages[MI_PAGEFILE_WRITE_CLUSTER];
        ULONG Count = 0;

        if (MmAvailablePages >= MiTrimGoalPages())
            break;

        {
            ntoskrnl::MiPfnLockGuard PfnLock;
            PFN_NUMBER Page = MmModifiedPageListByColor[0].Flink;

            for (ULONG Scanned = 0;
                 (Page != LIST_HEAD) && (Scanned < MI_TRIM_MAX_SCAN) && (Count < MI_PAGEFILE_WRITE_CLUSTER);
                 Scanned++)
            {
                PMMPFN Pfn = MiGetPfnEntry(Page);
                PFN_NUMBER Next = Pfn->u1.Flink;

                if (Pfn->u3.e1.PrototypePte)
                {
                    /* The write holds the only reference. A fault takes the
                     * page back meanwhile, see MiDispatchFault. */
                    MiUnlinkPageFromList(Pfn);
                    Pfn->u3.e2.ReferenceCount = 1;
                    Pfn->u3.e1.PageLocation = TransitionPage;
                    Pfn->u3.e1.WriteInProgress = 1;
                    Pfn->u3.e1.Modified = 0;
                    Pages[Count++] = Page;
                }

                Page = Next;
            }
        }

        if (Count == 0)
            break;

        ULONG Written = WriteTrimmedPages(Pages, Count);
        Total += Written;
        if (Written < Count)
            break;
    }

    return Total;
}

/* GLOBAL FUNCTIONS ***********************************************************/
extern "C"
{

_Use_decl_annotations_
VOID
NTAPI
MiInsertInWorkingSetList(
    _Inout_ PMMSUPPORT Vm,
    _In_ PVOID Address,
    _In_ ULONG Protection)
{
    PMMWSL WsList = Vm->VmWorkingSetList;

    /* Make sure that we are holding the WS lock. */
    ASSERT(MM_ANY_WS_LOCK_HELD_EXCLUSIVE(PsGetCurrentThread()));

    PMMPTE PointerPte = MiAddressToPte(Address);

    /* Make sure we are adding a paged-in address */
    ASSERT(PointerPte->u.Hard.Valid == 1);
    PMMPFN Pfn1 = MiGetPfnEntry(PFN_FROM_PTE(PointerPte));
    ASSERT(Pfn1->u3.e1.PageLocation == ActiveAndValid);

    /* Shared pages not supported yet */
    ASSERT(Pfn1->u1.WsIndex == 0);
    ASSERT(Pfn1->u3.e1.PrototypePte == 0);

    /* Nor are "ROS PFN" */
    ASSERT(MI_IS_ROS_PFN(Pfn1) == FALSE);

    ULONG Index = GetFreeWsleIndex(WsList);
    if (Index == ULONG_MAX)
    {
        /* No room. The page keeps working, it just cannot be trimmed. */
        return;
    }

    Pfn1->u1.WsIndex = Index;
    MMWSLENTRY& NewWsle = WsList->Wsle[Pfn1->u1.WsIndex].u1.e1;
    NewWsle.VirtualPageNumber = reinterpret_cast<ULONG_PTR>(Address) >> PAGE_SHIFT;
    NewWsle.Protection = Protection;
    NewWsle.Direct = 1;
    NewWsle.Hashed = 0;
    NewWsle.LockedInMemory = 0;
    NewWsle.LockedInWs = 0;
    NewWsle.Age = 0;
    NewWsle.Valid = 1;

    Vm->WorkingSetSize += PAGE_SIZE;
    if (Vm->WorkingSetSize > Vm->PeakWorkingSetSize)
        Vm->PeakWorkingSetSize = Vm->WorkingSetSize;
}

_Use_decl_annotations_
VOID
NTAPI
MiRemoveFromWorkingSetList(
    _Inout_ PMMSUPPORT Vm,
    _In_ PVOID Address)
{
    RemoveFromWsList(Vm->VmWorkingSetList, Address, TRUE);

    Vm->WorkingSetSize -= PAGE_SIZE;
}

/*
 * VirtualUnlock on a page that is not locked takes it out of the working set.
 * Only the pager can write a private page to the page file, so leave it in the
 * list, but have the next visit take it, unless it is used until then.
 */
_Use_decl_annotations_
VOID
NTAPI
MiExpireWorkingSetPage(
    PMMSUPPORT Vm,
    PVOID Address)
{
    PMMPTE PointerPte = MiAddressToPte(Address);

    ASSERT(MM_ANY_WS_LOCK_HELD_EXCLUSIVE(PsGetCurrentThread()));
    ASSERT(PointerPte->u.Hard.Valid == 1);

    /* Shared pages have no entry, and neither have those the list had no room for */
    PMMPFN Pfn = MiGetPfnEntry(PFN_FROM_PTE(PointerPte));
    if (MI_IS_ROS_PFN(Pfn) || Pfn->u3.e1.PrototypePte || (Pfn->u1.WsIndex == 0))
        return;

    MMWSLENTRY& Entry = Vm->VmWorkingSetList->Wsle[Pfn->u1.WsIndex].u1.e1;
    ASSERT(Entry.Valid);
    Entry.Age = MI_TRIM_MIN_AGE;

    if (PointerPte->u.Hard.Accessed)
    {
        PointerPte->u.Hard.Accessed = 0;
        KeInvalidateTlbEntry(Address);
    }
}

_Use_decl_annotations_
VOID
NTAPI
MiRemoveFromWorkingSetListPfnHeld(
    _Inout_ PMMSUPPORT Vm,
    _In_ PVOID Address)
{
    /* Same thing, but the caller already owns the PFN lock, so the WSLE array
     * must not try to give its tail back. */
    RemoveFromWsList(Vm->VmWorkingSetList, Address, FALSE);

    Vm->WorkingSetSize -= PAGE_SIZE;
}

_Use_decl_annotations_
VOID
NTAPI
MiDestroyWorkingSetList(_Inout_ PMMSUPPORT Vm)
{
    PMMWSL WsList = Vm->VmWorkingSetList;

    ASSERT(MM_ANY_WS_LOCK_HELD_EXCLUSIVE(PsGetCurrentThread()));

    /* The first page of the array shares the page holding the MMWSL itself,
     * which process teardown frees separately as Process->WorkingSetPage.
     * Only what was grown on top of it belongs here. The page tables are not
     * freed explicitly: every page freed drops a reference on the table that
     * maps it, so a table goes away with its last entry. */
    ULONG_PTR Address = (ULONG_PTR)WsList + PAGE_SIZE;
    ULONG_PTR End = (ULONG_PTR)&WsList->Wsle[WsList->LastInitializedWsle];

    while (Address < End)
    {
        PMMPDE PointerPde = MiAddressToPde((PVOID)Address);

        /* Whole 2 MB chunks of the range may never have been built. */
        if (PointerPde->u.Hard.Valid == 0)
        {
            Address = (Address | (PTE_PER_PAGE * PAGE_SIZE - 1)) + 1;
            continue;
        }

        PMMPTE PointerPte = MiAddressToPte((PVOID)Address);
        if (PointerPte->u.Hard.Valid == 1)
        {
            PFN_NUMBER Page = PFN_FROM_PTE(PointerPte);

            {
                ntoskrnl::MiPfnLockGuard PfnLock;

                PMMPFN Pfn = MiGetPfnEntry(Page);
                MI_SET_PFN_DELETED(Pfn);
                MiDecrementShareCount(MiGetPfnEntry(Pfn->u4.PteFrame), Pfn->u4.PteFrame);
                MiDecrementShareCount(Pfn, Page);
            }

            PointerPte->u.Long = 0;
            KeInvalidateTlbEntry((PVOID)Address);
        }

        Address += PAGE_SIZE;
    }

    /* This is all the array that is still backed. */
    WsList->LastInitializedWsle = (PAGE_SIZE - sizeof(*WsList)) / sizeof(MMWSLE);
}

_Use_decl_annotations_
VOID
NTAPI
MiInitializeWorkingSetList(_Inout_ PMMSUPPORT WorkingSet)
{
    PMMWSL WsList = WorkingSet->VmWorkingSetList;

    /* Initialize some fields */
    WsList->FirstFree = ULONG_MAX;
    WsList->Wsle = reinterpret_cast<PMMWSLE>(WsList + 1);
    WsList->LastEntry = 0;
    /* The first page is already allocated */
    WsList->LastInitializedWsle = (PAGE_SIZE - sizeof(*WsList)) / sizeof(MMWSLE);

    /* Insert the address we already know: our PDE base and the Working Set List */
    if (MI_IS_PROCESS_WORKING_SET(WorkingSet))
    {
        ASSERT(WorkingSet->VmWorkingSetList == MmWorkingSetList);
#if _MI_PAGING_LEVELS == 4
        MiInsertInWorkingSetList(WorkingSet, (PVOID)PXE_BASE, 0U);
#elif _MI_PAGING_LEVELS == 3
        MiInsertInWorkingSetList(WorkingSet, (PVOID)PPE_BASE, 0U);
#elif _MI_PAGING_LEVELS == 2
        MiInsertInWorkingSetList(WorkingSet, (PVOID)PDE_BASE, 0U);
#endif
    }

#if _MI_PAGING_LEVELS == 4
    MiInsertInWorkingSetList(WorkingSet, MiAddressToPpe(WorkingSet->VmWorkingSetList), 0UL);
#endif
#if _MI_PAGING_LEVELS >= 3
    MiInsertInWorkingSetList(WorkingSet, MiAddressToPde(WorkingSet->VmWorkingSetList), 0UL);
#endif
    MiInsertInWorkingSetList(WorkingSet, (PVOID)MiAddressToPte(WorkingSet->VmWorkingSetList), 0UL);
    MiInsertInWorkingSetList(WorkingSet, (PVOID)WorkingSet->VmWorkingSetList, 0UL);

    /* From now on, every added page can be trimmed at any time */
    WsList->FirstDynamic = WsList->LastEntry;

    /* We can add this to our list */
    ExInterlockedInsertTailList(&MmWorkingSetExpansionHead, &WorkingSet->WorkingSetExpansionLinks, &MmExpansionLock);
}

/*
 * Gives the system working set a working set list, so that the pages of paged
 * pool can be trimmed and written to the page file like those of any process,
 * as Windows does. Paged pool pages enter it when a fault makes them resident
 * (MiInsertPagedPoolPageInWorkingSet) and leave it when they are trimmed or
 * freed (MiDeleteSystemPageableVm).
 *
 * The list lives at MmSystemCacheWorkingSetList, in the page table that also
 * maps KUSER_SHARED_DATA: that page directory exists from boot on and is part
 * of every address space, so the list and the page tables it grows into are
 * seen by all processes.
 */
VOID
NTAPI
MiInitializeSystemWorkingSet(VOID)
{
#if defined(_M_AMD64)
    PMMWSL WsList = MmSystemCacheWorkingSetList;
    PMMPTE PointerPte = MiAddressToPte(WsList);
    MMPTE TempPte = ValidKernelPte;

    ASSERT(MmSystemCacheWs.VmWorkingSetList == NULL);
    ASSERT(MiAddressToPxe(WsList)->u.Hard.Valid == 1);
    ASSERT(MiAddressToPpe(WsList)->u.Hard.Valid == 1);

    /* Map the page that holds the MMWSL and the first entries */
    if (!GrowWslePageTable(WsList, WsList))
        KeBugCheckEx(INSTALL_MORE_MEMORY, MmNumberOfPhysicalPages, 0, 0, 1);
    ASSERT(PointerPte->u.Hard.Valid == 0);
    {
        ntoskrnl::MiPfnLockGuard PfnLock;

        PFN_NUMBER Page = MiRemoveZeroPage(MI_GET_NEXT_COLOR());
        if (Page == 0)
            KeBugCheckEx(INSTALL_MORE_MEMORY, MmNumberOfPhysicalPages, 0, 0, 2);
        TempPte.u.Hard.PageFrameNumber = Page;
        MiInitializePfnAndMakePteValid(Page, PointerPte, TempPte);
    }

    WsList->FirstFree = ULONG_MAX;
    WsList->FirstDynamic = 0;
    WsList->LastEntry = 0;
    WsList->NextSlot = 0;
    WsList->Wsle = reinterpret_cast<PMMWSLE>(WsList + 1);
    WsList->LastInitializedWsle = (PAGE_SIZE - sizeof(*WsList)) / sizeof(MMWSLE);

    MmSystemCacheWs.MinimumWorkingSetSize = (ULONG)MmSystemCacheWsMinimum;
    MmSystemCacheWs.MaximumWorkingSetSize = (ULONG)MmSystemCacheWsMaximum;
    MmSystemCacheWs.WorkingSetSize = 0;
    MmSystemCacheWs.VmWorkingSetList = WsList;

    /* Its own page is its first entry, like in a process, and stays for good:
     * the list is never empty, which is what FreeWsleIndex relies upon when it
     * looks for the new last entry. */
    {
        PETHREAD Thread = PsGetCurrentThread();

        MiLockWorkingSet(Thread, &MmSystemCacheWs);
        MiInsertInWorkingSetList(&MmSystemCacheWs, WsList, 0UL);
        WsList->FirstDynamic = WsList->LastEntry;
        MiUnlockWorkingSet(Thread, &MmSystemCacheWs);
    }

    /* And let the working set manager find it */
    ExInterlockedInsertTailList(&MmWorkingSetExpansionHead,
                                &MmSystemCacheWs.WorkingSetExpansionLinks,
                                &MmExpansionLock);
#endif
}

static
ULONG
MiTrimWorkingSetsPass(PULONG ScannedOut, SIZE_T *LargestWs)
{
    SIZE_T Threshold = *LargestWs / MI_TRIM_LARGEST_RATIO;
    PLIST_ENTRY VmListEntry;
    PMMSUPPORT Vm = NULL;
    KIRQL OldIrql;
    ULONG TotalWritten = 0;
    ULONG TotalScanned = 0;

    *LargestWs = 0;

    OldIrql = MiAcquireExpansionLock();

    for (VmListEntry = MmWorkingSetExpansionHead.Flink;
         VmListEntry != &MmWorkingSetExpansionHead;
         VmListEntry = VmListEntry->Flink)
    {
        BOOLEAN TrimHard = MmAvailablePages < MmMinimumFreePages;
        PEPROCESS Process = NULL;

        /* Don't do anything if the reserve is back. */
        if ((MmAvailablePages + MmModifiedPageListHead.Total) >= MiTrimGoalPages())
            break;

        Vm = CONTAINING_RECORD(VmListEntry, MMSUPPORT, WorkingSetExpansionLinks);

        /* Let the legacy Mm System space alone */
        if (Vm == MmGetKernelAddressSpace())
            continue;

        if (MI_IS_PROCESS_WORKING_SET(Vm))
        {
            Process = CONTAINING_RECORD(Vm, EPROCESS, Vm);

            /* Make sure the process is not terminating abd attach to it */
            if (!ExAcquireRundownProtection(&Process->RundownProtect))
                continue;
            ASSERT(!KeIsAttachedProcess());
            KeAttachProcess(&Process->Pcb);
        }
        else if (Vm != &MmSystemCacheWs)
        {
            /* FIXME: Session space unsupported */
            continue;
        }

        /* The system working set (paged pool) needs no attach: its pages are
         * mapped by global PTEs, which Pfn->PteAddress reaches from any
         * address space. */

        MiReleaseExpansionLock(OldIrql);

        /* Vm->WorkingSetSize is a byte count here, while the limits are page
         * counts, as the quota interface reports them. */
        SIZE_T WsPages = Vm->WorkingSetSize / PAGE_SIZE;
        SIZE_T MinimumWs = Vm->MinimumWorkingSetSize;

        if (MinimumWs == 0) MinimumWs = MmMinimumWorkingSetSize;

        /* Once the reserve is half gone, aging alone can no longer keep up:
         * take pages whether or not they were recently touched. Above that
         * mark the ordinary age-based choice reclaims idle pages gently. */
        BOOLEAN Aggressive = MmAvailablePages < (MiTrimGoalPages() / 2);

        /* Every page taken costs one synchronous page file write, so take few
         * of them per visit while the shortage is mild and the whole cluster
         * once the reserve is genuinely running out. */
        ULONG ClusterSize = (TrimHard || Aggressive) ? MI_TRIM_CLUSTER_SIZE
                                                     : MI_TRIM_CLUSTER_SIZE / 4;

        PFN_NUMBER Victims[MI_TRIM_CLUSTER_SIZE];
        ULONG Trimmed = 0;

        /* Share-lock for now, we're only reading */
        MiLockWorkingSetShared(PsGetCurrentThread(), Vm);

        /* Pages of sections are not in the size of the working set */
        SIZE_T ViewPages = Process ? CountSectionViewPages(Process) : 0;
        SIZE_T HeldPages = WsPages + ViewPages;

        /* Taking pages regardless of their age strips a process of what it is
         * using. Do that to the processes that hold the memory, not to all of
         * them alike: a small process gives next to nothing, and would then
         * have to wait for its few pages behind the one that uses up memory. */
        if (HeldPages > *LargestWs) *LargestWs = HeldPages;
        BOOLEAN Spare = Aggressive && (HeldPages < Threshold);

        /* Reaching this point already means the system is short of pages -- the
         * loop breaks out otherwise -- so a process may be trimmed back toward
         * its minimum working set. Waiting for it to exceed its *maximum*
         * first would mean never trimming at all: the default maximum is very
         * nearly the whole of RAM, so no single process reaches it before the
         * free list runs dry. */
        if (!Spare && (HeldPages > MinimumWs) &&
            MiConvertSharedWorkingSetLockToExclusive(PsGetCurrentThread(), Vm))
        {
            /* We're done */
            Vm->Flags.BeingTrimmed = 1;

            ULONG Scanned = 0;

            if (WsPages > MinimumWs)
            {
                Trimmed = TrimWsList(Vm->VmWorkingSetList, Victims, ClusterSize,
                                     Aggressive, &Scanned);
                TotalScanned += Scanned;
            }

            /* Those that hold the memory give section pages in a mild shortage,
             * too. If nobody does, the pager only gets the code pages of
             * everybody, over and over. The first pass finds out who it is. */
            if ((ViewPages != 0) && !Aggressive && (Threshold == 0))
            {
                TotalScanned++;
            }
            else if ((ViewPages != 0) && (HeldPages >= Threshold))
            {
                TrimSectionViews(Process, Vm->VmWorkingSetList, &Scanned);
                TotalScanned += Scanned;
            }

            /* We're done */
            Vm->WorkingSetSize -= Trimmed * PAGE_SIZE;
            Vm->Flags.BeingTrimmed = 0;
            MiUnlockWorkingSet(PsGetCurrentThread(), Vm);
        }
        else
        {
            MiUnlockWorkingSetShared(PsGetCurrentThread(), Vm);
        }

        /* The page file write is synchronous, so it has to happen with the
         * working set lock dropped -- but still attached to the process,
         * because Pfn->PteAddress only means anything in its address space.
         * Writing system pages out may fault on other paged pool pages, which
         * takes the system working set lock again: one more reason to have
         * dropped it. */
        if (Trimmed != 0)
            TotalWritten += WriteTrimmedPages(Victims, Trimmed);

        /* Lock again */
        OldIrql = MiAcquireExpansionLock();

        if (Process)
        {
            KeDetachProcess();
            ExReleaseRundownProtection(&Process->RundownProtect);
        }
    }

    MiReleaseExpansionLock(OldIrql);

    *ScannedOut = TotalScanned;
    return TotalWritten;
}

ULONG
NTAPI
MmWorkingSetManager(VOID)
{
    ULONG TotalWritten = 0;
    SIZE_T LargestWs = 0;

    /* Private pages can only go to a paging file. Without one that has room
     * left -- a live session has none -- taking them out of working sets
     * frees nothing: they are parked on the modified list, still not
     * available, until their owner faults them straight back. */
    if (MiFreeSwapPages == 0)
        return 0;

    /* Taking one cluster from each process and then going back to sleep for a
     * second reclaims far less than a running process dirties in that second,
     * so the free list could only ever go down. Keep sweeping until the
     * reserve is restored, a pass finds nothing left to take, or we have spent
     * long enough here -- the caller has a shortage to answer for either way. */
    for (ULONG Pass = 0; Pass < MI_TRIM_MAX_PASSES; Pass++)
    {
        if (MmAvailablePages >= MiTrimGoalPages())
            break;

        /* The pages of mapped files and images can hold more memory than any
         * working set. The pager may have taken them out of all of them
         * already, and they only wait to be written. Processes that are small
         * next to that are to be left alone just the same: their pages would
         * come straight back, and the writes of the file wait for the disk
         * meanwhile. Not so if the pager gets nothing out of the consumers. */
        if (MmPagerFreesConsumers)
            LargestWs = max(LargestWs, (SIZE_T)MiMemoryConsumers[MC_USER].PagesUsed);

        ULONG Scanned = 0;
        ULONG Written = MiTrimWorkingSetsPass(&Scanned, &LargestWs);
        Written += WriteModifiedSectionPages();

        /* A pass that wrote nothing has not necessarily failed: the first
         * sweep over a large working set finds every page freshly accessed
         * and does no more than clear those bits, which is what lets the next
         * sweep tell a cold page from a hot one. Only give up when there was
         * nothing left even to look at. */
        if ((Written == 0) && (Scanned == 0))
            break;

        TotalWritten += Written;
    }

    return TotalWritten;
}

} // extern "C"
