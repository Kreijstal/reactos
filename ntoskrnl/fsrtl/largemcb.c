/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL v2 - See COPYING in the top level directory
 * FILE:            ntoskrnl/fsrtl/largemcb.c
 * PURPOSE:         Large Mapped Control Block (MCB) support for File System Drivers
 * PROGRAMMERS:     Aleksey Bragin <aleksey@reactos.org>
 *                  Jan Kratochvil <project-captive@jankratochvil.net>
 *                  Trevor Thompson
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

PAGED_LOOKASIDE_LIST FsRtlFirstMappingLookasideList;
NPAGED_LOOKASIDE_LIST FsRtlFastMutexLookasideList;

#define TAG_MCB_MAPPING 'CBSF'

/* The Lbn of a hole */
#define MCB_UNUSED_LBN  (-1LL)

/*
 * The runs, holes included, are kept in an array sorted by Vbn. A run starts
 * where the run before it ends, the first one starts at Vbn 0. Neighbours that
 * could be one run always are one, and the last run is never a hole.
 */
typedef struct _BASE_MCB_MAPPING
{
    LONGLONG NextVbn;
    LONGLONG Lbn;
} BASE_MCB_MAPPING, *PBASE_MCB_MAPPING;

typedef struct _BASE_MCB_INTERNAL
{
    ULONG MaximumPairCount;
    ULONG PairCount;
    USHORT PoolType;
    USHORT Flags;
    PBASE_MCB_MAPPING Mapping;
} BASE_MCB_INTERNAL, *PBASE_MCB_INTERNAL;

/* PRIVATE FUNCTIONS *********************************************************/

FORCEINLINE
LONGLONG
FsRtlpMcbStartingVbn(
    _In_ PBASE_MCB_INTERNAL Mcb,
    _In_ ULONG Index)
{
    return Index ? Mcb->Mapping[Index - 1].NextVbn : 0;
}

/* Returns the index of the run with this Vbn, PairCount if it is behind the last run */
static
ULONG
FsRtlpMcbFindRun(
    _In_ PBASE_MCB_INTERNAL Mcb,
    _In_ LONGLONG Vbn)
{
    ULONG Low = 0, High = Mcb->PairCount, Middle;

    while (Low < High)
    {
        Middle = Low + (High - Low) / 2;
        if (Mcb->Mapping[Middle].NextVbn <= Vbn)
            Low = Middle + 1;
        else
            High = Middle;
    }

    return Low;
}

static
VOID
FsRtlpMcbFreeMapping(
    _In_ PBASE_MCB_INTERNAL Mcb)
{
    if (Mcb->PoolType == PagedPool && Mcb->MaximumPairCount == MAXIMUM_PAIR_COUNT)
        ExFreeToPagedLookasideList(&FsRtlFirstMappingLookasideList, Mcb->Mapping);
    else
        ExFreePoolWithTag(Mcb->Mapping, TAG_MCB_MAPPING);
}

/* Raises STATUS_INSUFFICIENT_RESOURCES if there is no memory, the runs are unchanged then */
static
VOID
FsRtlpMcbReserve(
    _Inout_ PBASE_MCB_INTERNAL Mcb,
    _In_ ULONG PairCount)
{
    PBASE_MCB_MAPPING Mapping;
    ULONG MaximumPairCount = Mcb->MaximumPairCount;

    if (PairCount <= MaximumPairCount)
        return;

    while (MaximumPairCount < PairCount)
    {
        if (MaximumPairCount > MAXULONG / (2 * sizeof(*Mapping)))
            ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
        MaximumPairCount *= 2;
    }

    Mapping = ExAllocatePoolWithTag(Mcb->PoolType,
                                    MaximumPairCount * sizeof(*Mapping),
                                    TAG_MCB_MAPPING);
    if (!Mapping)
        ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);

    RtlCopyMemory(Mapping, Mcb->Mapping, Mcb->PairCount * sizeof(*Mapping));
    FsRtlpMcbFreeMapping(Mcb);
    Mcb->Mapping = Mapping;
    Mcb->MaximumPairCount = MaximumPairCount;
}

/* Appends a run that ends at NextVbn to a short list, or extends the last run of that list */
static
VOID
FsRtlpMcbAppend(
    _Inout_updates_(*Count + 1) PBASE_MCB_MAPPING Runs,
    _Inout_ PULONG Count,
    _In_ LONGLONG FirstVbn,
    _In_ LONGLONG Vbn,
    _In_ LONGLONG NextVbn,
    _In_ LONGLONG Lbn)
{
    PBASE_MCB_MAPPING Last;
    LONGLONG LastVbn;

    if (*Count)
    {
        Last = &Runs[*Count - 1];
        LastVbn = *Count > 1 ? Runs[*Count - 2].NextVbn : FirstVbn;

        if ((Last->Lbn == MCB_UNUSED_LBN) ? (Lbn == MCB_UNUSED_LBN)
                                          : (Lbn != MCB_UNUSED_LBN && Last->Lbn + (Vbn - LastVbn) == Lbn))
        {
            Last->NextVbn = NextVbn;
            return;
        }
    }

    Runs[*Count].NextVbn = NextVbn;
    Runs[*Count].Lbn = Lbn;
    ++*Count;
}

/* Maps Vbn ... NextVbn - 1 to Lbn, or makes it a hole. Whatever was there before is gone. */
static
VOID
FsRtlpMcbSetRange(
    _Inout_ PBASE_MCB_INTERNAL Mcb,
    _In_ LONGLONG Vbn,
    _In_ LONGLONG NextVbn,
    _In_ LONGLONG Lbn)
{
    BASE_MCB_MAPPING Runs[6];
    PBASE_MCB_MAPPING Run;
    ULONG First, Last, Count = 0, NewPairCount;
    LONGLONG FirstVbn, RunVbn;

    ASSERT(Vbn >= 0 && Vbn < NextVbn);

    /* Replace the runs from First up to, not including, Last. The neighbours
     * are among them, as they may become one run with the new one. */
    First = FsRtlpMcbFindRun(Mcb, Vbn);
    if (First && FsRtlpMcbStartingVbn(Mcb, First) >= Vbn)
        First--;
    else if (First && First == Mcb->PairCount)
        First--;
    FirstVbn = FsRtlpMcbStartingVbn(Mcb, First);

    /* What is left in front of the new run */
    if (First < Mcb->PairCount && FirstVbn < Vbn)
    {
        Run = &Mcb->Mapping[First];
        FsRtlpMcbAppend(Runs, &Count, FirstVbn, FirstVbn, min(Run->NextVbn, Vbn), Run->Lbn);
    }
    RunVbn = Count ? Runs[Count - 1].NextVbn : FirstVbn;
    if (RunVbn < Vbn)
        FsRtlpMcbAppend(Runs, &Count, FirstVbn, RunVbn, Vbn, MCB_UNUSED_LBN);

    FsRtlpMcbAppend(Runs, &Count, FirstVbn, Vbn, NextVbn, Lbn);

    /* What is left behind it */
    Last = FsRtlpMcbFindRun(Mcb, NextVbn);
    if (Last < Mcb->PairCount)
    {
        Run = &Mcb->Mapping[Last];
        RunVbn = FsRtlpMcbStartingVbn(Mcb, Last);
        FsRtlpMcbAppend(Runs,
                        &Count,
                        FirstVbn,
                        NextVbn,
                        Run->NextVbn,
                        Run->Lbn == MCB_UNUSED_LBN ? MCB_UNUSED_LBN : Run->Lbn + (NextVbn - RunVbn));
        Last++;
    }
    else if (Runs[Count - 1].Lbn == MCB_UNUSED_LBN)
    {
        /* There is no hole at the end */
        Count--;
    }

    ASSERT(Count <= RTL_NUMBER_OF(Runs));

    NewPairCount = Mcb->PairCount - (Last - First) + Count;
    FsRtlpMcbReserve(Mcb, NewPairCount);

    RtlMoveMemory(&Mcb->Mapping[First + Count],
                  &Mcb->Mapping[Last],
                  (Mcb->PairCount - Last) * sizeof(*Run));
    RtlCopyMemory(&Mcb->Mapping[First], Runs, Count * sizeof(*Run));
    Mcb->PairCount = NewPairCount;
}

/* PUBLIC FUNCTIONS **********************************************************/

/*
 * @implemented
 * @Mcb: #PLARGE_MCB initialized by FsRtlInitializeLargeMcb().
 * %NULL value is forbidden.
 * @Vbn: Starting virtual block number of the wished range.
 * @Lbn: Starting logical block number of the wished range.
 * @SectorCount: Length of the wished range.
 * Value less or equal to %0 is forbidden; FIXME: Is the reject of %0 W32 compliant?
 *
 * Adds the specified range @Vbn ... @Vbn+@SectorCount-1 to @Mcb.
 * Any mappings previously in this range are deleted first.
 *
 * Returns: %TRUE if successful.
 */
BOOLEAN
NTAPI
FsRtlAddBaseMcbEntry(IN PBASE_MCB OpaqueMcb,
                     IN LONGLONG Vbn,
                     IN LONGLONG Lbn,
                     IN LONGLONG SectorCount)
{
    PBASE_MCB_INTERNAL Mcb = (PBASE_MCB_INTERNAL)OpaqueMcb;
    PBASE_MCB_MAPPING Run;
    LONGLONG RunVbn;
    ULONG Index;

    DPRINT("FsRtlAddBaseMcbEntry(%p, %I64d, %I64d, %I64d)\n", OpaqueMcb, Vbn, Lbn, SectorCount);

    if (Vbn < 0 || SectorCount <= 0 || SectorCount > MAXLONGLONG - Vbn)
        return FALSE;

    Index = FsRtlpMcbFindRun(Mcb, Vbn);
    if (Index < Mcb->PairCount && Mcb->Mapping[Index].Lbn != MCB_UNUSED_LBN)
    {
        Run = &Mcb->Mapping[Index];
        RunVbn = FsRtlpMcbStartingVbn(Mcb, Index);

        /* An existing mapping cannot be changed */
        if (Run->Lbn + (Vbn - RunVbn) != Lbn)
            return FALSE;

        /* Is everything mapped already? */
        if (Run->NextVbn - Vbn >= SectorCount)
            return TRUE;
    }

    FsRtlpMcbSetRange(Mcb, Vbn, Vbn + SectorCount, Lbn);
    return TRUE;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
FsRtlAddLargeMcbEntry(IN PLARGE_MCB Mcb,
                      IN LONGLONG Vbn,
                      IN LONGLONG Lbn,
                      IN LONGLONG SectorCount)
{
    BOOLEAN Result;

    DPRINT("FsRtlAddLargeMcbEntry(%p, %I64d, %I64d, %I64d)\n", Mcb, Vbn, Lbn, SectorCount);

    KeAcquireGuardedMutex(Mcb->GuardedMutex);
    _SEH2_TRY
    {
        Result = FsRtlAddBaseMcbEntry(&(Mcb->BaseMcb),
                                      Vbn,
                                      Lbn,
                                      SectorCount);
    }
    _SEH2_FINALLY
    {
        KeReleaseGuardedMutex(Mcb->GuardedMutex);
    }
    _SEH2_END;

    DPRINT("FsRtlAddLargeMcbEntry(%p, %I64d, %I64d, %I64d) = %d\n", Mcb, Vbn, Lbn, SectorCount, Result);

    return Result;
}

/*
 * @implemented
 * @Mcb: #PLARGE_MCB initialized by FsRtlInitializeLargeMcb().
 * %NULL value is forbidden.
 * @RunIndex: Requested range index to retrieve.
 * @Vbn: Returns the starting virtual block number of the wished range.
 * %NULL pointer is forbidden.
 * @Lbn: Returns the starting logical block number of the wished range (or -1 if it is a hole).
 * %NULL pointer is forbidden.
 * @SectorCount: Returns the length of the wished range.
 * %NULL pointer is forbidden.
 * Value less or equal to %0 is forbidden; FIXME: Is the reject of %0 W32 compliant?
 *
 * Retrieves the parameters of the specified run with index @RunIndex.
 *
 * Mapping %0 always starts at virtual block %0, either as 'hole' or as 'real' mapping.
 * libcaptive does not store 'hole' information to its #GTree.
 * Last run is always a 'real' run. 'hole' runs appear as mapping to constant @Lbn value %-1.
 *
 * Returns: %TRUE if successful.
 */
BOOLEAN
NTAPI
FsRtlGetNextBaseMcbEntry(IN PBASE_MCB OpaqueMcb,
    IN ULONG RunIndex,
    OUT PLONGLONG Vbn,
    OUT PLONGLONG Lbn,
    OUT PLONGLONG SectorCount)
{
    PBASE_MCB_INTERNAL Mcb = (PBASE_MCB_INTERNAL)OpaqueMcb;

    if (RunIndex >= Mcb->PairCount)
        return FALSE;

    *Vbn = FsRtlpMcbStartingVbn(Mcb, RunIndex);
    *Lbn = Mcb->Mapping[RunIndex].Lbn;
    *SectorCount = Mcb->Mapping[RunIndex].NextVbn - *Vbn;
    return TRUE;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
FsRtlGetNextLargeMcbEntry(IN PLARGE_MCB Mcb,
                          IN ULONG RunIndex,
                          OUT PLONGLONG Vbn,
                          OUT PLONGLONG Lbn,
                          OUT PLONGLONG SectorCount)
{
    BOOLEAN Result;

    DPRINT("FsRtlGetNextLargeMcbEntry(%p, %d, %p, %p, %p)\n", Mcb, RunIndex, Vbn, Lbn, SectorCount);

    KeAcquireGuardedMutex(Mcb->GuardedMutex);
    Result = FsRtlGetNextBaseMcbEntry(&(Mcb->BaseMcb),
                                      RunIndex,
                                      Vbn,
                                      Lbn,
                                      SectorCount);
    KeReleaseGuardedMutex(Mcb->GuardedMutex);

    DPRINT("FsRtlGetNextLargeMcbEntry(%p, %d, %p, %p, %p) = %d (%I64d, %I64d, %I64d)\n", Mcb, RunIndex, Vbn, Lbn, SectorCount, Result, *Vbn, *Lbn, *SectorCount);

    return Result;
}

/*
 * @implemented
 */
VOID
NTAPI
FsRtlInitializeBaseMcb(IN PBASE_MCB OpaqueMcb,
                       IN POOL_TYPE PoolType)
{
    PBASE_MCB_INTERNAL Mcb = (PBASE_MCB_INTERNAL)OpaqueMcb;

    if (PoolType == PagedPool)
    {
        Mcb->Mapping = ExAllocateFromPagedLookasideList(&FsRtlFirstMappingLookasideList);
    }
    else
    {
        Mcb->Mapping = ExAllocatePoolWithTag(PoolType | POOL_RAISE_IF_ALLOCATION_FAILURE,
                                             MAXIMUM_PAIR_COUNT * sizeof(BASE_MCB_MAPPING),
                                             TAG_MCB_MAPPING);
    }

    Mcb->PoolType = PoolType;
    Mcb->PairCount = 0;
    Mcb->MaximumPairCount = MAXIMUM_PAIR_COUNT;
}

/*
 * @implemented
 */
VOID
NTAPI
FsRtlInitializeLargeMcb(IN PLARGE_MCB Mcb,
                        IN POOL_TYPE PoolType)
{
    BOOLEAN _SEH2_VOLATILE Initialized = FALSE;

    DPRINT("FsRtlInitializeLargeMcb(%p, %d)\n", Mcb, PoolType);

    Mcb->GuardedMutex = ExAllocateFromNPagedLookasideList(&FsRtlFastMutexLookasideList);

    KeInitializeGuardedMutex(Mcb->GuardedMutex);

    /* The caller gets the exception if there is no memory */
    _SEH2_TRY
    {
        FsRtlInitializeBaseMcb(&(Mcb->BaseMcb), PoolType);
        Initialized = TRUE;
    }
    _SEH2_FINALLY
    {
        if (!Initialized)
        {
            ExFreeToNPagedLookasideList(&FsRtlFastMutexLookasideList,
                                        Mcb->GuardedMutex);
            Mcb->GuardedMutex = NULL;
        }
    }
    _SEH2_END;
}

/*
 * @implemented
 */
CODE_SEG("INIT")
VOID
NTAPI
FsRtlInitializeLargeMcbs(VOID)
{
    /* Initialize the list for the MCB */
    ExInitializePagedLookasideList(&FsRtlFirstMappingLookasideList,
                                   NULL,
                                   NULL,
                                   POOL_RAISE_IF_ALLOCATION_FAILURE,
                                   MAXIMUM_PAIR_COUNT * sizeof(BASE_MCB_MAPPING),
                                   TAG_MCB_MAPPING,
                                   0); /* FIXME: Should be 4 */

    /* Initialize the list for the guarded mutex */
    ExInitializeNPagedLookasideList(&FsRtlFastMutexLookasideList,
                                    NULL,
                                    NULL,
                                    POOL_RAISE_IF_ALLOCATION_FAILURE,
                                    sizeof(KGUARDED_MUTEX),
                                    IFS_POOL_TAG,
                                    0); /* FIXME: Should be 32 */
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
FsRtlLookupBaseMcbEntry(IN PBASE_MCB OpaqueMcb,
    IN LONGLONG Vbn,
    OUT PLONGLONG Lbn OPTIONAL,
    OUT PLONGLONG SectorCountFromLbn OPTIONAL,
    OUT PLONGLONG StartingLbn OPTIONAL,
    OUT PLONGLONG SectorCountFromStartingLbn OPTIONAL,
    OUT PULONG Index OPTIONAL)
{
    PBASE_MCB_INTERNAL Mcb = (PBASE_MCB_INTERNAL)OpaqueMcb;
    PBASE_MCB_MAPPING Run;
    LONGLONG RunVbn;
    ULONG RunIndex;

    DPRINT("FsRtlLookupBaseMcbEntry(%p, %I64d)\n", OpaqueMcb, Vbn);

    if (Vbn < 0)
        return FALSE;

    RunIndex = FsRtlpMcbFindRun(Mcb, Vbn);
    if (RunIndex >= Mcb->PairCount)
        return FALSE;

    Run = &Mcb->Mapping[RunIndex];
    RunVbn = FsRtlpMcbStartingVbn(Mcb, RunIndex);

    if (Lbn)
        *Lbn = Run->Lbn == MCB_UNUSED_LBN ? MCB_UNUSED_LBN : Run->Lbn + (Vbn - RunVbn);
    if (SectorCountFromLbn)
        *SectorCountFromLbn = Run->NextVbn - Vbn;
    if (StartingLbn)
        *StartingLbn = Run->Lbn;
    if (SectorCountFromStartingLbn)
        *SectorCountFromStartingLbn = Run->NextVbn - RunVbn;
    if (Index)
        *Index = RunIndex;

    return TRUE;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
FsRtlLookupLargeMcbEntry(IN PLARGE_MCB Mcb,
                         IN LONGLONG Vbn,
                         OUT PLONGLONG Lbn OPTIONAL,
                         OUT PLONGLONG SectorCountFromLbn OPTIONAL,
                         OUT PLONGLONG StartingLbn OPTIONAL,
                         OUT PLONGLONG SectorCountFromStartingLbn OPTIONAL,
                         OUT PULONG Index OPTIONAL)
{
    BOOLEAN Result;

    DPRINT("FsRtlLookupLargeMcbEntry(%p, %I64d, %p, %p, %p, %p, %p)\n", Mcb, Vbn, Lbn, SectorCountFromLbn, StartingLbn, SectorCountFromStartingLbn, Index);

    KeAcquireGuardedMutex(Mcb->GuardedMutex);
    Result = FsRtlLookupBaseMcbEntry(&(Mcb->BaseMcb),
                                     Vbn,
                                     Lbn,
                                     SectorCountFromLbn,
                                     StartingLbn,
                                     SectorCountFromStartingLbn,
                                     Index);
    KeReleaseGuardedMutex(Mcb->GuardedMutex);

    DPRINT("FsRtlLookupLargeMcbEntry(%p, %I64d, %p, %p, %p, %p, %p) = %d (%I64d, %I64d, %I64d, %I64d, %d)\n",
           Mcb, Vbn, Lbn, SectorCountFromLbn, StartingLbn, SectorCountFromStartingLbn, Index, Result,
           (Lbn ? *Lbn : (ULONGLONG)-1), (SectorCountFromLbn ? *SectorCountFromLbn : (ULONGLONG)-1), (StartingLbn ? *StartingLbn : (ULONGLONG)-1),
           (SectorCountFromStartingLbn ? *SectorCountFromStartingLbn : (ULONGLONG)-1), (Index ? *Index : (ULONG)-1));

    return Result;
}

static BOOLEAN
NTAPI
FsRtlLookupLastLargeMcbEntryAndIndex_internal(IN PBASE_MCB_INTERNAL Mcb,
                                              OUT PLONGLONG Vbn,
                                              OUT PLONGLONG Lbn,
                                              OUT PULONG Index OPTIONAL)
{
    PBASE_MCB_MAPPING Run;
    ULONG RunIndex;

    if (!Mcb->PairCount)
        return FALSE;

    RunIndex = Mcb->PairCount - 1;
    Run = &Mcb->Mapping[RunIndex];

    if (Vbn)
        *Vbn = Run->NextVbn - 1;
    if (Lbn)
        *Lbn = Run->Lbn + (Run->NextVbn - FsRtlpMcbStartingVbn(Mcb, RunIndex)) - 1;
    if (Index)
        *Index = RunIndex;

    return TRUE;
}


/*
 * @implemented
 */
BOOLEAN
NTAPI
FsRtlLookupLastBaseMcbEntryAndIndex(IN PBASE_MCB OpaqueMcb,
                                    IN OUT PLONGLONG LargeVbn,
                                    IN OUT PLONGLONG LargeLbn,
                                    IN OUT PULONG Index)
{
    BOOLEAN Result;
    PBASE_MCB_INTERNAL Mcb = (PBASE_MCB_INTERNAL)OpaqueMcb;

    DPRINT("FsRtlLookupLastBaseMcbEntryAndIndex(%p, %p, %p, %p)\n", OpaqueMcb, LargeVbn, LargeLbn, Index);

    Result = FsRtlLookupLastLargeMcbEntryAndIndex_internal(Mcb, LargeVbn, LargeLbn, Index);

    DPRINT("FsRtlLookupLastBaseMcbEntryAndIndex(%p, %p, %p, %p) = %d (%I64d, %I64d, %d)\n", OpaqueMcb, LargeVbn, LargeLbn, Index, Result, *LargeVbn, *LargeLbn, *Index);

    return Result;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
FsRtlLookupLastLargeMcbEntryAndIndex(IN PLARGE_MCB OpaqueMcb,
                                     OUT PLONGLONG LargeVbn,
                                     OUT PLONGLONG LargeLbn,
                                     OUT PULONG Index)
{
    BOOLEAN Result;

    DPRINT("FsRtlLookupLastLargeMcbEntryAndIndex(%p, %p, %p, %p)\n", OpaqueMcb, LargeVbn, LargeLbn, Index);

    KeAcquireGuardedMutex(OpaqueMcb->GuardedMutex);
    Result = FsRtlLookupLastBaseMcbEntryAndIndex(&(OpaqueMcb->BaseMcb),
                                                 LargeVbn,
                                                 LargeLbn,
                                                 Index);
    KeReleaseGuardedMutex(OpaqueMcb->GuardedMutex);

    DPRINT("FsRtlLookupLastLargeMcbEntryAndIndex(%p, %p, %p, %p) = %d (%I64d, %I64d, %d)\n", OpaqueMcb, LargeVbn, LargeLbn, Index, Result, *LargeVbn, *LargeLbn, *Index);

    return Result;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
FsRtlLookupLastBaseMcbEntry(IN PBASE_MCB OpaqueMcb,
                            OUT PLONGLONG Vbn,
                            OUT PLONGLONG Lbn)
{
    BOOLEAN Result;
    PBASE_MCB_INTERNAL Mcb = (PBASE_MCB_INTERNAL)OpaqueMcb;

    DPRINT("FsRtlLookupLastBaseMcbEntry(%p, %p, %p)\n", OpaqueMcb, Vbn, Lbn);

    Result = FsRtlLookupLastLargeMcbEntryAndIndex_internal(Mcb, Vbn, Lbn, NULL); /* Index */

    DPRINT("FsRtlLookupLastBaseMcbEntry(%p, %p, %p) = %d (%I64d, %I64d)\n", Mcb, Vbn, Lbn, Result, *Vbn, *Lbn);

    return Result;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
FsRtlLookupLastLargeMcbEntry(IN PLARGE_MCB Mcb,
                             OUT PLONGLONG Vbn,
                             OUT PLONGLONG Lbn)
{
    BOOLEAN Result;

    DPRINT("FsRtlLookupLastLargeMcbEntry(%p, %p, %p)\n", Mcb, Vbn, Lbn);

    KeAcquireGuardedMutex(Mcb->GuardedMutex);
    Result = FsRtlLookupLastBaseMcbEntry(&(Mcb->BaseMcb),
                                         Vbn,
                                         Lbn);
    KeReleaseGuardedMutex(Mcb->GuardedMutex);

    DPRINT("FsRtlLookupLastLargeMcbEntry(%p, %p, %p) = %d (%I64d, %I64d)\n", Mcb, Vbn, Lbn, Result, *Vbn, *Lbn);

    return Result;
}

/*
 * @implemented
 */
ULONG
NTAPI
FsRtlNumberOfRunsInBaseMcb(IN PBASE_MCB OpaqueMcb)
{
    return ((PBASE_MCB_INTERNAL)OpaqueMcb)->PairCount;
}

/*
 * @implemented
 */
ULONG
NTAPI
FsRtlNumberOfRunsInLargeMcb(IN PLARGE_MCB Mcb)
{
    ULONG NumberOfRuns;

    DPRINT("FsRtlNumberOfRunsInLargeMcb(%p)\n", Mcb);

    /* Read the number of runs while holding the MCB lock */
    KeAcquireGuardedMutex(Mcb->GuardedMutex);
    NumberOfRuns = FsRtlNumberOfRunsInBaseMcb(&(Mcb->BaseMcb));
    KeReleaseGuardedMutex(Mcb->GuardedMutex);

    DPRINT("FsRtlNumberOfRunsInLargeMcb(%p) = %d\n", Mcb, NumberOfRuns);

    /* Return the count */
    return NumberOfRuns;
}

/*
 * @implemented
 * @Mcb: #PLARGE_MCB initialized by FsRtlInitializeLargeMcb().
 * %NULL value is forbidden.
 * @Vbn: Starting virtual block number to specify the range to delete.
 * @SectorCount: Length of the range to delete.
 * Value less or equal to %0 is forbidden; FIXME: Is the reject of %0 W32 compliant?
 *
 * Deletes any possible @Mcb mappings in the given range @Vbn ... @Vbn+@SectorCount-1.
 * This call has no problems if no mappings exist there yet.
 */
BOOLEAN
NTAPI
FsRtlRemoveBaseMcbEntry(IN PBASE_MCB OpaqueMcb,
                        IN LONGLONG Vbn,
                        IN LONGLONG SectorCount)
{
    PBASE_MCB_INTERNAL Mcb = (PBASE_MCB_INTERNAL)OpaqueMcb;

    DPRINT("FsRtlRemoveBaseMcbEntry(%p, %I64d, %I64d)\n", OpaqueMcb, Vbn, SectorCount);

    if (Vbn < 0 || SectorCount <= 0 || SectorCount > MAXLONGLONG - Vbn)
        return FALSE;

    /* Behind the last run there is nothing to remove */
    if (Vbn < FsRtlpMcbStartingVbn(Mcb, Mcb->PairCount))
        FsRtlpMcbSetRange(Mcb, Vbn, Vbn + SectorCount, MCB_UNUSED_LBN);

    return TRUE;
}

/*
 * @implemented
 */
VOID
NTAPI
FsRtlRemoveLargeMcbEntry(IN PLARGE_MCB Mcb,
                         IN LONGLONG Vbn,
                         IN LONGLONG SectorCount)
{
    DPRINT("FsRtlRemoveLargeMcbEntry(%p, %I64d, %I64d)\n", Mcb, Vbn, SectorCount);

    KeAcquireGuardedMutex(Mcb->GuardedMutex);
    _SEH2_TRY
    {
        FsRtlRemoveBaseMcbEntry(&(Mcb->BaseMcb), Vbn, SectorCount);
    }
    _SEH2_FINALLY
    {
        KeReleaseGuardedMutex(Mcb->GuardedMutex);
    }
    _SEH2_END;
}

/*
 * @implemented
 */
VOID
NTAPI
FsRtlResetBaseMcb(IN PBASE_MCB OpaqueMcb)
{
    DPRINT("FsRtlResetBaseMcb(%p)\n", OpaqueMcb);

    /* Keep the array for the next runs */
    ((PBASE_MCB_INTERNAL)OpaqueMcb)->PairCount = 0;
}

/*
 * @implemented
 */
VOID
NTAPI
FsRtlResetLargeMcb(IN PLARGE_MCB Mcb,
                   IN BOOLEAN SelfSynchronized)
{
    DPRINT("FsRtlResetLargeMcb(%p, %d)\n", Mcb, SelfSynchronized);

    if (!SelfSynchronized)
        KeAcquireGuardedMutex(Mcb->GuardedMutex);

    FsRtlResetBaseMcb(&Mcb->BaseMcb);

    if (!SelfSynchronized)
        KeReleaseGuardedMutex(Mcb->GuardedMutex);
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
FsRtlSplitBaseMcb(IN PBASE_MCB OpaqueMcb,
                  IN LONGLONG Vbn,
                  IN LONGLONG Amount)
{
    PBASE_MCB_INTERNAL Mcb = (PBASE_MCB_INTERNAL)OpaqueMcb;
    LONGLONG RunVbn;
    ULONG Index, Insert, i;

    DPRINT("FsRtlSplitBaseMcb(%p, %I64d, %I64d)\n", OpaqueMcb, Vbn, Amount);

    if (Vbn < 0 || Amount <= 0)
        return FALSE;

    /* Behind the last run there is nothing to move */
    Index = FsRtlpMcbFindRun(Mcb, Vbn);
    if (Index >= Mcb->PairCount)
        return TRUE;

    if (Amount > MAXLONGLONG - FsRtlpMcbStartingVbn(Mcb, Mcb->PairCount))
        return FALSE;

    RunVbn = FsRtlpMcbStartingVbn(Mcb, Index);

    if (Mcb->Mapping[Index].Lbn == MCB_UNUSED_LBN)
        Insert = 0;             /* The hole that is there gets larger */
    else if (Vbn > RunVbn)
        Insert = 2;             /* The first part of the run, and the hole */
    else if (Index && Mcb->Mapping[Index - 1].Lbn == MCB_UNUSED_LBN)
    {
        Insert = 0;             /* The hole in front of the run gets larger */
        Index--;
    }
    else
        Insert = 1;             /* The hole */

    if (Insert)
    {
        FsRtlpMcbReserve(Mcb, Mcb->PairCount + Insert);
        RtlMoveMemory(&Mcb->Mapping[Index + Insert],
                      &Mcb->Mapping[Index],
                      (Mcb->PairCount - Index) * sizeof(BASE_MCB_MAPPING));
        Mcb->PairCount += Insert;

        if (Insert == 2)
        {
            Mcb->Mapping[Index].NextVbn = Vbn;
            Mcb->Mapping[Index + 2].Lbn += Vbn - RunVbn;
            Index++;
        }

        Mcb->Mapping[Index].NextVbn = Vbn;
        Mcb->Mapping[Index].Lbn = MCB_UNUSED_LBN;
    }

    for (i = Index; i < Mcb->PairCount; i++)
        Mcb->Mapping[i].NextVbn += Amount;

    return TRUE;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
FsRtlSplitLargeMcb(IN PLARGE_MCB Mcb,
                   IN LONGLONG Vbn,
                   IN LONGLONG Amount)
{
    BOOLEAN Result;

    DPRINT("FsRtlSplitLargeMcb(%p, %I64d, %I64d)\n", Mcb, Vbn, Amount);

    KeAcquireGuardedMutex(Mcb->GuardedMutex);
    _SEH2_TRY
    {
        Result = FsRtlSplitBaseMcb(&(Mcb->BaseMcb),
                                   Vbn,
                                   Amount);
    }
    _SEH2_FINALLY
    {
        KeReleaseGuardedMutex(Mcb->GuardedMutex);
    }
    _SEH2_END;

    DPRINT("FsRtlSplitLargeMcb(%p, %I64d, %I64d) = %d\n", Mcb, Vbn, Amount, Result);

    return Result;
}

/*
 * @implemented
 */
VOID
NTAPI
FsRtlTruncateBaseMcb(IN PBASE_MCB OpaqueMcb,
                     IN LONGLONG Vbn)
{
    DPRINT("FsRtlTruncateBaseMcb(%p, %I64d)\n", OpaqueMcb, Vbn);

    FsRtlRemoveBaseMcbEntry(OpaqueMcb, Vbn, MAXLONGLONG - Vbn);
}

/*
 * @implemented
 */
VOID
NTAPI
FsRtlTruncateLargeMcb(IN PLARGE_MCB Mcb,
                      IN LONGLONG Vbn)
{
    DPRINT("FsRtlTruncateLargeMcb(%p, %I64d)\n", Mcb, Vbn);

    KeAcquireGuardedMutex(Mcb->GuardedMutex);
    _SEH2_TRY
    {
        FsRtlTruncateBaseMcb(&(Mcb->BaseMcb), Vbn);
    }
    _SEH2_FINALLY
    {
        KeReleaseGuardedMutex(Mcb->GuardedMutex);
    }
    _SEH2_END;
}

/*
 * @implemented
 */
VOID
NTAPI
FsRtlUninitializeBaseMcb(IN PBASE_MCB Mcb)
{
    DPRINT("FsRtlUninitializeBaseMcb(%p)\n", Mcb);

    FsRtlpMcbFreeMapping((PBASE_MCB_INTERNAL)Mcb);
}

/*
 * @implemented
 */
VOID
NTAPI
FsRtlUninitializeLargeMcb(IN PLARGE_MCB Mcb)
{
    DPRINT("FsRtlUninitializeLargeMcb(%p)\n", Mcb);

    if (Mcb->GuardedMutex)
    {
        ExFreeToNPagedLookasideList(&FsRtlFastMutexLookasideList,
                                    Mcb->GuardedMutex);
        FsRtlUninitializeBaseMcb(&(Mcb->BaseMcb));
    }
}
