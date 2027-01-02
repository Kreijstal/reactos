/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS kernel
 * FILE:            ntoskrnl/cc/pin.c
 * PURPOSE:         Implements cache managers pinning interface
 *
 * PROGRAMMERS:     ?
                    Pierre Schweitzer (pierre@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

extern NPAGED_LOOKASIDE_LIST iBcbLookasideList;

/* Counters:
 * - Number of calls to CcMapData that could wait
 * - Number of calls to CcMapData that couldn't wait
 * - Number of calls to CcPinRead that could wait
 * - Number of calls to CcPinRead that couldn't wait
 * - Number of calls to CcPinMappedDataCount
 */
ULONG CcMapDataWait = 0;
ULONG CcMapDataNoWait = 0;
ULONG CcPinReadWait = 0;
ULONG CcPinReadNoWait = 0;
ULONG CcPinMappedDataCount = 0;

/* FUNCTIONS *****************************************************************/

static
PINTERNAL_BCB
NTAPI
CcpFindBcb(
    IN PROS_SHARED_CACHE_MAP SharedCacheMap,
    IN PLARGE_INTEGER FileOffset,
    IN ULONG Length,
    IN BOOLEAN Pinned)
{
    PINTERNAL_BCB Bcb;
    BOOLEAN Found = FALSE;
    PLIST_ENTRY NextEntry;

    for (NextEntry = SharedCacheMap->BcbList.Flink;
         NextEntry != &SharedCacheMap->BcbList;
         NextEntry = NextEntry->Flink)
    {
        Bcb = CONTAINING_RECORD(NextEntry, INTERNAL_BCB, BcbEntry);

        if (Bcb->PFCB.MappedFileOffset.QuadPart <= FileOffset->QuadPart &&
            (Bcb->PFCB.MappedFileOffset.QuadPart + Bcb->PFCB.MappedLength) >=
            (FileOffset->QuadPart + Length))
        {
            /* A mapped BCB is never pinned, nor the other way round: when it
             * is unpinned, nothing else tells whether there is a lock to release */
            if (Bcb->Pinned == Pinned)
            {
                Found = TRUE;
                break;
            }
        }
    }

    return (Found ? Bcb : NULL);
}

/*
 * Called with the BcbSpinLock held, before pinning in Vacb. If the lazy
 * writer is writing that view, wait for it (the lock is dropped meanwhile and
 * TRUE returned: the caller looks again) or, if the caller cannot wait, return
 * FALSE with WaitFailed set.
 */
static
BOOLEAN
CcpWaitForWriteBehind(
    IN PROS_SHARED_CACHE_MAP SharedCacheMap,
    IN PROS_VACB Vacb,
    IN BOOLEAN Wait,
    IN OUT PKIRQL OldIrql,
    OUT PBOOLEAN WaitFailed)
{
    *WaitFailed = FALSE;
    if (SharedCacheMap->WriteBehindVacb != Vacb)
        return FALSE;

    if (!Wait)
    {
        *WaitFailed = TRUE;
        return FALSE;
    }

    KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, *OldIrql);
    KeWaitForSingleObject(&SharedCacheMap->WriteBehindDone, Executive, KernelMode, FALSE, NULL);
    KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
    return TRUE;
}

static
VOID
CcpDereferenceBcb(
    IN PROS_SHARED_CACHE_MAP SharedCacheMap,
    IN PINTERNAL_BCB Bcb);

/*
 * An explicit flush of a part of a view of a pinned stream. Windows' CcFlushCache
 * acquires the resource of each dirty BCB before it writes it, so it waits
 * for a pinner that has not made its change yet (fastfat puts a FAT sector in
 * its DirtyFatMcb before it changes the entry, and its volume-file write takes
 * the sector off after writing it: a write in between loses the change).
 * Wait until no other thread has a BCB of the range pinned (PinnedElsewhere
 * tells whether another part of the view is: that must not be written, and
 * waiting for it can take forever), then keep new pins of the view waiting, as for the lazy writer, until
 * CcRosUngateVacbForFlush. A repinned BCB is done with its change and is not
 * waited for, nor is a pin the flushing thread holds itself. Returns FALSE
 * if the stream is not pinned, and nothing is to be undone.
 */
BOOLEAN
CcRosGateVacbForFlush(
    _In_ PROS_SHARED_CACHE_MAP SharedCacheMap,
    _In_ PROS_VACB Vacb,
    _In_ LONGLONG Start,
    _In_ LONGLONG End,
    _Out_ PBOOLEAN PinnedElsewhere)
{
    PLIST_ENTRY Entry;
    PINTERNAL_BCB Bcb;
    KIRQL OldIrql;

    *PinnedElsewhere = FALSE;
    if (!SharedCacheMap->PinAccess)
        return FALSE;

    /* A page-out write comes here at APC_LEVEL when the file system has to flush
     * its metadata. No wait below needs an APC to be delivered. */
    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);

    KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);
    for (;;)
    {
        /* The lazy writer is writing a view of this stream */
        if (SharedCacheMap->WriteBehindVacb != NULL)
        {
            KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
            KeWaitForSingleObject(&SharedCacheMap->WriteBehindDone, Executive, KernelMode, FALSE, NULL);
            KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);
            continue;
        }

        Bcb = NULL;
        *PinnedElsewhere = FALSE;
        for (Entry = SharedCacheMap->BcbList.Flink;
             Entry != &SharedCacheMap->BcbList;
             Entry = Entry->Flink)
        {
            PINTERNAL_BCB Candidate = CONTAINING_RECORD(Entry, INTERNAL_BCB, BcbEntry);

            if (Candidate->Vacb == Vacb && Candidate->PinCount != 0 &&
                !ExIsResourceAcquiredSharedLite(&Candidate->Lock))
            {
                /* A file system can keep a BCB pinned for long, and flush
                 * only what is around it (ext2) */
                if (Candidate->PFCB.MappedFileOffset.QuadPart >= End ||
                    Candidate->PFCB.MappedFileOffset.QuadPart + Candidate->PFCB.MappedLength <= Start)
                {
                    *PinnedElsewhere = TRUE;
                    continue;
                }

                Bcb = Candidate;
                break;
            }
        }

        if (Bcb == NULL)
        {
            SharedCacheMap->WriteBehindVacb = Vacb;
            KeClearEvent(&SharedCacheMap->WriteBehindDone);
            KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
            return TRUE;
        }

        /* Wait for its pinner to unpin */
        ++Bcb->RefCount;
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);

        KeEnterCriticalRegion();
        ExAcquireResourceExclusiveLite(&Bcb->Lock, TRUE);
        ExReleaseResourceLite(&Bcb->Lock);
        KeLeaveCriticalRegion();

        CcpDereferenceBcb(SharedCacheMap, Bcb);
        KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);
    }
}

VOID
CcRosUngateVacbForFlush(
    _In_ PROS_SHARED_CACHE_MAP SharedCacheMap,
    _In_ PROS_VACB Vacb)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);
    ASSERT(SharedCacheMap->WriteBehindVacb == Vacb);
    SharedCacheMap->WriteBehindVacb = NULL;
    KeSetEvent(&SharedCacheMap->WriteBehindDone, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
}

static
VOID
CcpReleasePinHold(
    IN PROS_SHARED_CACHE_MAP SharedCacheMap,
    IN PROS_VACB Vacb)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);
    ASSERT(Vacb->PinHolds != 0);
    Vacb->PinHolds--;
    KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
}

/*
 * Make the data a pinner modified eligible for write-behind.
 *
 * Callers of CcSetDirtyPinnedData may mark a BCB dirty BEFORE they modify the
 * pinned buffer (fastfat's FatPrepareWriteVolumeFile pins the FAT and sets it
 * "pre-dirty", then the caller writes the FAT entries).  Mm's segment dirty
 * bit is the only record of what must be written (PTE dirty bits of the cache
 * views are not consulted), and a flush clears it before writing.  Setting it
 * at CcSetDirtyPinnedData time therefore lets a lazy write that runs between
 * the mark and the modification write the OLD bytes and consume the mark: the
 * modification is never written (lost FAT links -> lost clusters, file chains
 * truncated on disk).  Windows never writes back a range while a BCB covering
 * it is pinned; dirty pinned data becomes eligible when it is unpinned.  Do
 * the same: CcSetDirtyPinnedData only records the BCB as dirty, and every
 * unpin of a dirty BCB -- after which that pinner's modifications are
 * complete -- marks the range dirty in Mm and puts the VACB on the dirty list.
 */
static
VOID
CcpMarkBcbDataDirty(
    IN PINTERNAL_BCB Bcb)
{
    PROS_VACB Vacb = Bcb->Vacb;

    if (!Bcb->Dirty)
        return;

    MmMakeSegmentDirty(Vacb->SharedCacheMap->FileObject->SectionObjectPointer,
                       Bcb->PFCB.MappedFileOffset.QuadPart,
                       Bcb->PFCB.MappedLength);

    if (!Vacb->Dirty)
    {
        CcRosMarkDirtyVacb(Vacb);
    }
}

static
VOID
CcpDereferenceBcb(
    IN PROS_SHARED_CACHE_MAP SharedCacheMap,
    IN PINTERNAL_BCB Bcb)
{
    ULONG RefCount;
    KIRQL OldIrql;

    KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);
    RefCount = --Bcb->RefCount;
    if (RefCount == 0)
    {
        RemoveEntryList(&Bcb->BcbEntry);
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);

        ASSERT(Bcb->PinCount == 0);
        /*
         * Don't mark dirty, if it was dirty,
         * the VACB was already marked as such
         * when the BCB was unpinned (CcpMarkBcbDataDirty)
         */
        CcRosReleaseVacb(SharedCacheMap,
                         Bcb->Vacb,
                         FALSE,
                         FALSE);

        ExDeleteResourceLite(&Bcb->Lock);
        ExFreeToNPagedLookasideList(&iBcbLookasideList, Bcb);
    }
    else
    {
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
    }
}

static
PVOID
CcpGetAppropriateBcb(
    IN PROS_SHARED_CACHE_MAP SharedCacheMap,
    IN PROS_VACB Vacb,
    IN PLARGE_INTEGER FileOffset,
    IN ULONG Length,
    IN ULONG PinFlags,
    IN BOOLEAN ToPin)
{
    KIRQL OldIrql;
    BOOLEAN Result;
    PINTERNAL_BCB iBcb, DupBcb;

    iBcb = ExAllocateFromNPagedLookasideList(&iBcbLookasideList);
    if (iBcb == NULL)
    {
        CcRosReleaseVacb(SharedCacheMap, Vacb, FALSE, FALSE);
        return NULL;
    }

    RtlZeroMemory(iBcb, sizeof(*iBcb));
    iBcb->PFCB.NodeTypeCode = 0x2FD; /* As per KMTests */
    iBcb->PFCB.NodeByteSize = 0;
    iBcb->PFCB.MappedLength = Length;
    iBcb->PFCB.MappedFileOffset = *FileOffset;
    iBcb->Vacb = Vacb;
    iBcb->PinCount = 0;
    iBcb->Pinned = ToPin;
    iBcb->RefCount = 1;
    ExInitializeResourceLite(&iBcb->Lock);

    KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);

    if (ToPin)
    {
        BOOLEAN WaitFailed;

        while (CcpWaitForWriteBehind(SharedCacheMap, Vacb, BooleanFlagOn(PinFlags, PIN_WAIT),
                                     &OldIrql, &WaitFailed));
        if (WaitFailed)
        {
            /* The caller releases the VACB */
            KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
            ExDeleteResourceLite(&iBcb->Lock);
            ExFreeToNPagedLookasideList(&iBcbLookasideList, iBcb);
            return NULL;
        }
    }

    /* Check if we raced with another BCB creation */
    DupBcb = CcpFindBcb(SharedCacheMap, FileOffset, Length, ToPin);
    /* Yes, and we've lost */
    if (DupBcb != NULL)
    {
        /* We will return that BCB */
        ++DupBcb->RefCount;
        if (ToPin)
        {
            DupBcb->Vacb->PinHolds++;
            InterlockedIncrement((PLONG)&DupBcb->PinCount);
        }
        Result = TRUE;
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);

        if (ToPin)
        {
            if (BooleanFlagOn(PinFlags, PIN_EXCLUSIVE))
            {
                Result = ExAcquireResourceExclusiveLite(&DupBcb->Lock, BooleanFlagOn(PinFlags, PIN_WAIT));
            }
            else
            {
                Result = ExAcquireSharedStarveExclusive(&DupBcb->Lock, BooleanFlagOn(PinFlags, PIN_WAIT));
            }

            if (Result)
            {
                DupBcb->ResourceThreadId = ExGetCurrentResourceThread();
            }
            else
            {
                InterlockedDecrement((PLONG)&DupBcb->PinCount);
                CcpReleasePinHold(SharedCacheMap, DupBcb->Vacb);
                CcpDereferenceBcb(SharedCacheMap, DupBcb);
                DupBcb = NULL;
            }
        }

        /* Delete the loser. Without a BCB, the caller releases the VACB */
        if (DupBcb != NULL)
            CcRosReleaseVacb(SharedCacheMap, Vacb, FALSE, FALSE);
        ExDeleteResourceLite(&iBcb->Lock);
        ExFreeToNPagedLookasideList(&iBcbLookasideList, iBcb);

        /* Return the winner - no need to update buffer address, it's
         * relative to the VACB, which is unchanged.
         */
        iBcb = DupBcb;
    }
    /* Nope, insert ourselves */
    else
    {
        if (ToPin)
        {
            iBcb->PinCount++;

            if (BooleanFlagOn(PinFlags, PIN_EXCLUSIVE))
            {
                Result = ExAcquireResourceExclusiveLite(&iBcb->Lock, BooleanFlagOn(PinFlags, PIN_WAIT));
            }
            else
            {
                Result = ExAcquireSharedStarveExclusive(&iBcb->Lock, BooleanFlagOn(PinFlags, PIN_WAIT));
            }

            ASSERT(Result);

            iBcb->ResourceThreadId = ExGetCurrentResourceThread();
            Vacb->PinHolds++;
        }

        InsertTailList(&SharedCacheMap->BcbList, &iBcb->BcbEntry);
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
    }

    return iBcb;
}

static
BOOLEAN
CcpPinData(
    IN PROS_SHARED_CACHE_MAP SharedCacheMap,
    IN PLARGE_INTEGER FileOffset,
    IN ULONG Length,
    IN ULONG Flags,
    OUT	PVOID * Bcb,
    OUT	PVOID * Buffer)
{
    PINTERNAL_BCB NewBcb;
    KIRQL OldIrql;
    ULONG VacbOffset;
    NTSTATUS Status;
    _SEH2_VOLATILE BOOLEAN Result;
    BOOLEAN WaitFailed = FALSE;

    VacbOffset = (ULONG)(FileOffset->QuadPart % VACB_MAPPING_GRANULARITY);

    if ((VacbOffset + Length) > VACB_MAPPING_GRANULARITY)
    {
        /* Complain loudly, we shoud pin the whole range */
        DPRINT1("TRUNCATING DATA PIN FROM %lu to %lu!\n", Length, VACB_MAPPING_GRANULARITY - VacbOffset);
        Length = VACB_MAPPING_GRANULARITY - VacbOffset;
    }

    KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);
    for (;;)
    {
        NewBcb = CcpFindBcb(SharedCacheMap, FileOffset, Length, TRUE);
        if (NewBcb == NULL ||
            !CcpWaitForWriteBehind(SharedCacheMap, NewBcb->Vacb, BooleanFlagOn(Flags, PIN_WAIT),
                                   &OldIrql, &WaitFailed))
        {
            break;
        }
    }

    if (NewBcb != NULL && WaitFailed)
    {
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
        return FALSE;
    }

    if (NewBcb != NULL)
    {
        BOOLEAN Result;

        ++NewBcb->RefCount;
        NewBcb->Vacb->PinHolds++;
        InterlockedIncrement((PLONG)&NewBcb->PinCount);
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);

        if (BooleanFlagOn(Flags, PIN_EXCLUSIVE))
            Result = ExAcquireResourceExclusiveLite(&NewBcb->Lock, BooleanFlagOn(Flags, PIN_WAIT));
        else
            Result = ExAcquireSharedStarveExclusive(&NewBcb->Lock, BooleanFlagOn(Flags, PIN_WAIT));

        if (!Result)
        {
            InterlockedDecrement((PLONG)&NewBcb->PinCount);
            CcpReleasePinHold(SharedCacheMap, NewBcb->Vacb);
            CcpDereferenceBcb(SharedCacheMap, NewBcb);
            return FALSE;
        }

        NewBcb->ResourceThreadId = ExGetCurrentResourceThread();
    }
    else
    {
        LONGLONG ROffset;
        PROS_VACB Vacb;

        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);

        if (BooleanFlagOn(Flags, PIN_IF_BCB))
        {
            return FALSE;
        }

        /* Properly round offset and call internal helper for getting a VACB */
        ROffset = ROUND_DOWN(FileOffset->QuadPart, VACB_MAPPING_GRANULARITY);
        Status = CcRosGetVacb(SharedCacheMap, ROffset, &Vacb);
        if (!NT_SUCCESS(Status))
        {
            CCTRACE(CC_API_DEBUG, "FileObject=%p FileOffset=%p Length=%lu Flags=0x%lx -> FALSE\n",
                SharedCacheMap->FileObject, FileOffset, Length, Flags);
            ExRaiseStatus(Status);
            return FALSE;
        }

        NewBcb = CcpGetAppropriateBcb(SharedCacheMap, Vacb, FileOffset, Length, Flags, TRUE);
        if (NewBcb == NULL)
        {
            CcRosReleaseVacb(SharedCacheMap, Vacb, FALSE, FALSE);
            /*
             * A FALSE return means "couldn't pin without waiting", which is
             * only valid for a non-waiting caller.  When PIN_WAIT is set the
             * caller is promised either success or a raised exception, never
             * FALSE (see CcMapData, which raises here too).  Returning FALSE
             * to a waiting caller trips e.g. fastfat's FatPrepareWriteVolumeFile
             * ASSERT and bugchecks under low memory, so raise instead.
             */
            if (BooleanFlagOn(Flags, PIN_WAIT))
                ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
            return FALSE;
        }
    }

    Result = FALSE;
    _SEH2_TRY
    {
        /* Ensure the pages are resident */
        Result = CcRosEnsureVacbResident(NewBcb->Vacb,
                BooleanFlagOn(Flags, PIN_WAIT),
                BooleanFlagOn(Flags, PIN_NO_READ),
                VacbOffset, Length);
    }
    _SEH2_FINALLY
    {
        if (!Result)
        {
            CCTRACE(CC_API_DEBUG, "FileObject=%p FileOffset=%p Length=%lu Flags=0x%lx -> FALSE\n",
                            SharedCacheMap->FileObject, FileOffset, Length, Flags);
            CcUnpinData(&NewBcb->PFCB);
            *Bcb = NULL;
            *Buffer = NULL;
        }
    }
    _SEH2_END;

    if (Result)
    {
        *Bcb = &NewBcb->PFCB;
        *Buffer = (PVOID)((ULONG_PTR)NewBcb->Vacb->BaseAddress + VacbOffset);
    }
    else if (BooleanFlagOn(Flags, PIN_WAIT))
    {
        /*
         * CcRosEnsureVacbResident only returns FALSE for a waiting caller when
         * the data could not be made resident due to low memory.  As above,
         * a waiting caller must be given an exception rather than FALSE.
         */
        ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
    }

    return Result;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
CcMapData (
    IN PFILE_OBJECT FileObject,
    IN PLARGE_INTEGER FileOffset,
    IN ULONG Length,
    IN ULONG Flags,
    OUT PVOID *pBcb,
    OUT PVOID *pBuffer)
{
    KIRQL OldIrql;
    PINTERNAL_BCB iBcb;
    PROS_VACB Vacb;
    PROS_SHARED_CACHE_MAP SharedCacheMap;
    ULONG VacbOffset;
    NTSTATUS Status;
    _SEH2_VOLATILE BOOLEAN Result;

    CCTRACE(CC_API_DEBUG, "CcMapData(FileObject 0x%p, FileOffset 0x%I64x, Length %lu, Flags 0x%lx,"
           " pBcb 0x%p, pBuffer 0x%p)\n", FileObject, FileOffset->QuadPart,
           Length, Flags, pBcb, pBuffer);

    ASSERT(FileObject);
    ASSERT(FileObject->SectionObjectPointer);
    ASSERT(FileObject->SectionObjectPointer->SharedCacheMap);

    SharedCacheMap = FileObject->SectionObjectPointer->SharedCacheMap;
    ASSERT(SharedCacheMap);

    if (Flags & MAP_WAIT)
    {
        ++CcMapDataWait;
    }
    else
    {
        ++CcMapDataNoWait;
    }

    VacbOffset = (ULONG)(FileOffset->QuadPart % VACB_MAPPING_GRANULARITY);
    /* KMTests seem to show that it is allowed to call accross mapping granularity */
    if ((VacbOffset + Length) > VACB_MAPPING_GRANULARITY)
    {
        DPRINT1("TRUNCATING DATA MAP FROM %lu to %lu!\n", Length, VACB_MAPPING_GRANULARITY - VacbOffset);
        Length = VACB_MAPPING_GRANULARITY - VacbOffset;
    }

    KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);
    iBcb = CcpFindBcb(SharedCacheMap, FileOffset, Length, FALSE);

    if (iBcb == NULL)
    {
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);

        /* Call internal helper for getting a VACB */
        Status = CcRosGetVacb(SharedCacheMap, FileOffset->QuadPart, &Vacb);
        if (!NT_SUCCESS(Status))
        {
            CCTRACE(CC_API_DEBUG, "FileObject=%p FileOffset=%p Length=%lu Flags=0x%lx -> FALSE\n",
                SharedCacheMap->FileObject, FileOffset, Length, Flags);
            ExRaiseStatus(Status);
        }

        iBcb = CcpGetAppropriateBcb(SharedCacheMap, Vacb, FileOffset, Length, 0, FALSE);
        if (iBcb == NULL)
        {
            CcRosReleaseVacb(SharedCacheMap, Vacb, FALSE, FALSE);
            CCTRACE(CC_API_DEBUG, "FileObject=%p FileOffset=%p Length=%lu Flags=0x%lx -> FALSE\n",
                SharedCacheMap->FileObject, FileOffset, Length, Flags);
            *pBcb = NULL; // If you ever remove this for compat, make sure to review all callers for using an unititialized value
            ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
        }
    }
    else
    {
        ++iBcb->RefCount;
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
    }

    _SEH2_TRY
    {
        Result = FALSE;
        /* Ensure the pages are resident */
        Result = CcRosEnsureVacbResident(iBcb->Vacb, BooleanFlagOn(Flags, MAP_WAIT),
                BooleanFlagOn(Flags, MAP_NO_READ), VacbOffset, Length);
    }
    _SEH2_FINALLY
    {
        if (!Result)
        {
            CcpDereferenceBcb(SharedCacheMap, iBcb);
            *pBcb = NULL;
            *pBuffer = NULL;
        }
    }
    _SEH2_END;

    if (Result)
    {
        *pBcb = &iBcb->PFCB;
        *pBuffer = (PVOID)((ULONG_PTR)iBcb->Vacb->BaseAddress + VacbOffset);
    }
    else if (BooleanFlagOn(Flags, MAP_WAIT))
    {
        /*
         * A waiting caller is promised success or a raised exception, never
         * FALSE.  CcRosEnsureVacbResident only fails a waiting caller on low
         * memory, so raise it (the BCB-allocation path above raises too).
         */
        ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
    }

    CCTRACE(CC_API_DEBUG, "FileObject=%p FileOffset=%p Length=%lu Flags=0x%lx -> TRUE Bcb=%p, Buffer %p\n",
        FileObject, FileOffset, Length, Flags, *pBcb, *pBuffer);
    return Result;
}

/*
 * @unimplemented
 */
BOOLEAN
NTAPI
CcPinMappedData (
    IN	PFILE_OBJECT FileObject,
    IN	PLARGE_INTEGER FileOffset,
    IN	ULONG Length,
    IN	ULONG Flags,
    OUT	PVOID * Bcb)
{
    BOOLEAN Result;
    PVOID Buffer;
    PINTERNAL_BCB iBcb;
    PROS_SHARED_CACHE_MAP SharedCacheMap;

    CCTRACE(CC_API_DEBUG, "FileObject=%p FileOffset=%p Length=%lu Flags=0x%lx\n",
        FileObject, FileOffset, Length, Flags);

    ASSERT(FileObject);
    ASSERT(FileObject->SectionObjectPointer);
    ASSERT(FileObject->SectionObjectPointer->SharedCacheMap);

    SharedCacheMap = FileObject->SectionObjectPointer->SharedCacheMap;
    ASSERT(SharedCacheMap);
    if (!SharedCacheMap->PinAccess)
    {
        DPRINT1("FIXME: Pinning a file with no pin access!\n");
        return FALSE;
    }

    iBcb = *Bcb ? CONTAINING_RECORD(*Bcb, INTERNAL_BCB, PFCB) : NULL;

    ++CcPinMappedDataCount;

    Result = CcpPinData(SharedCacheMap, FileOffset, Length, Flags, Bcb, &Buffer);
    if (Result && iBcb != NULL)
    {
        CcpDereferenceBcb(SharedCacheMap, iBcb);
    }

    return Result;
}

/*
 * @unimplemented
 */
BOOLEAN
NTAPI
CcPinRead (
    IN	PFILE_OBJECT FileObject,
    IN	PLARGE_INTEGER FileOffset,
    IN	ULONG Length,
    IN	ULONG Flags,
    OUT	PVOID * Bcb,
    OUT	PVOID * Buffer)
{
    PROS_SHARED_CACHE_MAP SharedCacheMap;

    CCTRACE(CC_API_DEBUG, "FileOffset=%p FileOffset=%p Length=%lu Flags=0x%lx\n",
        FileObject, FileOffset, Length, Flags);

    ASSERT(FileObject);
    ASSERT(FileObject->SectionObjectPointer);
    ASSERT(FileObject->SectionObjectPointer->SharedCacheMap);

    SharedCacheMap = FileObject->SectionObjectPointer->SharedCacheMap;
    ASSERT(SharedCacheMap);
    if (!SharedCacheMap->PinAccess)
    {
        DPRINT1("FIXME: Pinning a file with no pin access!\n");
        return FALSE;
    }

    if (Flags & PIN_WAIT)
    {
        ++CcPinReadWait;
    }
    else
    {
        ++CcPinReadNoWait;
    }

    return CcpPinData(SharedCacheMap, FileOffset, Length, Flags, Bcb, Buffer);
}

/*
 * @unimplemented
 */
BOOLEAN
NTAPI
CcPreparePinWrite (
    IN	PFILE_OBJECT FileObject,
    IN	PLARGE_INTEGER FileOffset,
    IN	ULONG Length,
    IN	BOOLEAN Zero,
    IN	ULONG Flags,
    OUT	PVOID * Bcb,
    OUT	PVOID * Buffer)
{
    CCTRACE(CC_API_DEBUG, "FileOffset=%p FileOffset=%p Length=%lu Zero=%d Flags=0x%lx\n",
        FileObject, FileOffset, Length, Zero, Flags);

    /*
     * FIXME: This is function is similar to CcPinRead, but doesn't
     * read the data if they're not present. Instead it should just
     * prepare the VACBs and zero them out if Zero != FALSE.
     *
     * For now calling CcPinRead is better than returning error or
     * just having UNIMPLEMENTED here.
     */
    return CcPinRead(FileObject, FileOffset, Length, Flags, Bcb, Buffer);
}

/*
 * @implemented
 */
VOID NTAPI
CcSetDirtyPinnedData (
    IN PVOID Bcb,
    IN PLARGE_INTEGER Lsn)
{
    PINTERNAL_BCB iBcb = CONTAINING_RECORD(Bcb, INTERNAL_BCB, PFCB);

    CCTRACE(CC_API_DEBUG, "Bcb=%p Lsn=%p\n", Bcb, Lsn);

    /* The caller may not have modified the data yet: defer telling Mm and
     * the lazy writer until it unpins (see CcpMarkBcbDataDirty). */
    iBcb->Dirty = TRUE;
}


/*
 * @implemented
 */
VOID NTAPI
CcUnpinData (
    IN PVOID Bcb)
{
    CCTRACE(CC_API_DEBUG, "Bcb=%p\n", Bcb);

    CcUnpinDataForThread(Bcb, (ERESOURCE_THREAD)PsGetCurrentThread());
}

/*
 * @unimplemented
 */
VOID
NTAPI
CcUnpinDataForThread (
    IN	PVOID Bcb,
    IN	ERESOURCE_THREAD ResourceThreadId)
{
    PINTERNAL_BCB iBcb = CONTAINING_RECORD(Bcb, INTERNAL_BCB, PFCB);
    PROS_SHARED_CACHE_MAP SharedCacheMap = iBcb->Vacb->SharedCacheMap;

    CCTRACE(CC_API_DEBUG, "Bcb=%p ResourceThreadId=%lu\n", Bcb, ResourceThreadId);

    /* This pinner is done modifying the data: make it eligible for write */
    CcpMarkBcbDataDirty(iBcb);

    if (iBcb->Pinned)
    {
        ASSERT(iBcb->PinCount != 0);

        /* An owner set by CcSetBcbOwnerPointer, or another thread, is the one
         * that has to be released */
        if (ResourceThreadId == ExGetCurrentResourceThread() &&
            (ExIsResourceAcquiredLite(&iBcb->Lock) == 0) &&
            (iBcb->ResourceThreadId != 0))
        {
            ResourceThreadId = iBcb->ResourceThreadId;
        }

        /* Who waits for the resource looks at the count next */
        InterlockedDecrement((PLONG)&iBcb->PinCount);
        ExReleaseResourceForThreadLite(&iBcb->Lock, ResourceThreadId);
        CcpReleasePinHold(SharedCacheMap, iBcb->Vacb);
    }

    CcpDereferenceBcb(SharedCacheMap, iBcb);
}

/*
 * @implemented
 */
VOID
NTAPI
CcRepinBcb (
    IN	PVOID Bcb)
{
    PINTERNAL_BCB iBcb = CONTAINING_RECORD(Bcb, INTERNAL_BCB, PFCB);

    PROS_SHARED_CACHE_MAP SharedCacheMap = iBcb->Vacb->SharedCacheMap;
    KIRQL OldIrql;

    CCTRACE(CC_API_DEBUG, "Bcb=%p\n", Bcb);

    /* A repinned BCB stays pinned, for the lazy writer, until
     * CcUnpinRepinnedBcb */
    KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);
    iBcb->RefCount++;
    iBcb->Vacb->PinHolds++;
    KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
}

/*
 * @unimplemented
 */
VOID
NTAPI
CcUnpinRepinnedBcb (
    IN	PVOID Bcb,
    IN	BOOLEAN WriteThrough,
    IN	PIO_STATUS_BLOCK IoStatus)
{
    PINTERNAL_BCB iBcb = CONTAINING_RECORD(Bcb, INTERNAL_BCB, PFCB);
    KIRQL OldIrql;
    PROS_SHARED_CACHE_MAP SharedCacheMap;

    CCTRACE(CC_API_DEBUG, "Bcb=%p WriteThrough=%d\n", Bcb, WriteThrough);

    SharedCacheMap = iBcb->Vacb->SharedCacheMap;
    IoStatus->Status = STATUS_SUCCESS;

    /* Make the modifications eligible for write first, so a write-through
     * flush below actually writes them */
    CcpMarkBcbDataDirty(iBcb);

    if (WriteThrough)
    {
        CcFlushCache(iBcb->Vacb->SharedCacheMap->FileObject->SectionObjectPointer,
                     &iBcb->PFCB.MappedFileOffset,
                     iBcb->PFCB.MappedLength,
                     IoStatus);
    }
    else
    {
        IoStatus->Status = STATUS_SUCCESS;
        IoStatus->Information = 0;
    }

    KeAcquireSpinLock(&SharedCacheMap->BcbSpinLock, &OldIrql);
    ASSERT(iBcb->Vacb->PinHolds != 0);
    iBcb->Vacb->PinHolds--;
    if (--iBcb->RefCount == 0)
    {
        /* Pins never unpinned go with it */
        ASSERT(iBcb->Vacb->PinHolds >= iBcb->PinCount);
        iBcb->Vacb->PinHolds -= iBcb->PinCount;
        RemoveEntryList(&iBcb->BcbEntry);
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);

        if (iBcb->PinCount != 0)
        {
            if (iBcb->Lock.ActiveEntries != 0)
            {
                ExReleaseResourceForThreadLite(&iBcb->Lock,
                                               iBcb->ResourceThreadId != 0 ?
                                               iBcb->ResourceThreadId :
                                               ExGetCurrentResourceThread());
            }
            else
            {
                ExReinitializeResourceLite(&iBcb->Lock);
            }

            iBcb->PinCount = 0;
            iBcb->ResourceThreadId = 0;
            ASSERT(iBcb->PinCount == 0);
        }

        /*
         * Don't mark dirty, if it was dirty,
         * the VACB was already marked as such
         * when the BCB was unpinned (CcpMarkBcbDataDirty)
         */
        CcRosReleaseVacb(iBcb->Vacb->SharedCacheMap,
                         iBcb->Vacb,
                         FALSE,
                         FALSE);

        ExDeleteResourceLite(&iBcb->Lock);
        ExFreeToNPagedLookasideList(&iBcbLookasideList, iBcb);
    }
    else
    {
        KeReleaseSpinLock(&SharedCacheMap->BcbSpinLock, OldIrql);
    }
}
