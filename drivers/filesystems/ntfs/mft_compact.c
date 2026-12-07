/*
 * PROJECT:     ReactOS NTFS driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Recover mapping-pair space when the MFT base record fills up.
 */
#include "ntfs.h"
#include "lfswrite.h"
#define NDEBUG
#include <debug.h>

/* Caller owns MftAllocationResource. Keep the bootstrap extent in place;
 * replace only the fragmented tail. Retain the old allocation until the copied
 * data and record 0 are durable and recovery is checkpointed. This fallback
 * requires contiguous free space; arbitrary MFT continuation extents remain a
 * separate feature. */
NTSTATUS
NtfsCompactMftAllocation(PNTFS_VCB Vcb)
{
    PNTFS_ATTR_CONTEXT Old = Vcb->MFTContext, New = NULL;
    PFILE_RECORD_HEADER Record = NULL;
    PUCHAR Buffer = NULL;
    ULONG ClusterSize = Vcb->NtfsInfo.BytesPerCluster;
    ULONG ChunkSize = max(65536, ClusterSize);
    ULONGLONG OldClusters = Old->pRecord->NonResident.AllocatedSize / ClusterSize;
    ULONGLONG Vcn, Prefix;
    LONGLONG FirstLcn, FirstCount, Lcn, Count;
    ULONG NewLcn = 0, NewCount = 0, Wanted, Piece;
    BOOLEAN Allocated = FALSE, RootWritten = FALSE, Replaced = FALSE;
    NTSTATUS Status, UndoStatus;

    KeEnterCriticalRegion();
    /* Physical allocation precedes the shared MFT mapping lock everywhere. */
    ExAcquireResourceExclusiveLite(&Vcb->BitmapResource, TRUE);
    ExAcquireResourceExclusiveLite(&Vcb->MftContextResource, TRUE);

    if (FsRtlNumberOfRunsInLargeMcb(&Old->DataRunsMCB) <= 2 ||
        !FsRtlLookupLargeMcbEntry(&Old->DataRunsMCB, 0, &FirstLcn, &FirstCount, NULL, NULL, NULL) ||
        FirstLcn < 0 || FirstCount <= 0 || (ULONGLONG)FirstCount >= OldClusters ||
        (ULONGLONG)FirstCount * ClusterSize < Vcb->NtfsInfo.BytesPerFileRecord ||
        OldClusters > MAXULONG)
    {
        Status = STATUS_DISK_FULL;
        goto Cleanup;
    }
    Prefix = FirstCount;
    Record = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    Buffer = ExAllocatePoolWithTag(NonPagedPool, ChunkSize, TAG_NTFS);
    New = PrepareAttributeContext(Old->pRecord);
    if (!Record || !Buffer || !New)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }
    New->FileMFTIndex = Old->FileMFTIndex;
    New->FileOwnerMFTIndex = 0;
    RtlCopyMemory(Record, Vcb->MasterFileTable, Vcb->NtfsInfo.BytesPerFileRecord);

    /* Leave growth space after the new tail before other files can take it. */
    Wanted = (ULONG)(OldClusters - Prefix);
    if (Wanted <= MAXULONG - max(1, 1048576 / ClusterSize) &&
        Vcb->FreeClusterCount >= Wanted + max(1, 1048576 / ClusterSize))
        Wanted += max(1, 1048576 / ClusterSize);
    Status = NtfsAllocateClusters(Vcb, 0, Wanted, &NewLcn, &NewCount);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Allocated = TRUE;
    if (NewCount < OldClusters - Prefix)
    {
        Status = STATUS_DISK_FULL;
        goto Cleanup;
    }

    /* Include allocated padding past logical EOF. All MFT record I/O is
     * excluded, so file records cannot change under the copy. */
    for (Vcn = Prefix; Vcn < OldClusters; Vcn += Piece / ClusterSize)
    {
        if (!FsRtlLookupLargeMcbEntry(&Old->DataRunsMCB, Vcn, &Lcn, &Count, NULL, NULL, NULL) ||
            Lcn < 0 || Count <= 0)
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
            goto Cleanup;
        }
        Piece = (ULONG)min((ULONGLONG)ChunkSize,
                          min((ULONGLONG)Count, OldClusters - Vcn) * ClusterSize);
        Status = NtfsReadDiskCached(Vcb, Lcn * ClusterSize, Piece, Buffer);
        if (NT_SUCCESS(Status))
            Status = NtfsWriteDiskCached(Vcb, ((ULONGLONG)NewLcn + Vcn - Prefix) * ClusterSize,
                                         Piece, Buffer);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
    }
    RtlZeroMemory(Buffer, ChunkSize);
    for (; Vcn < Prefix + NewCount; Vcn += Piece / ClusterSize)
    {
        Piece = (ULONG)min((ULONGLONG)ChunkSize, (Prefix + NewCount - Vcn) * ClusterSize);
        Status = NtfsWriteDiskCached(Vcb, ((ULONGLONG)NewLcn + Vcn - Prefix) * ClusterSize,
                                     Piece, Buffer);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
    }
    Status = NtfsFlushVolumeStream(Vcb);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    FsRtlTruncateLargeMcb(&New->DataRunsMCB, Prefix);
    _SEH2_TRY
    {
        Status = FsRtlAddLargeMcbEntry(&New->DataRunsMCB, Prefix, NewLcn, NewCount) ?
                 STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    if (NT_SUCCESS(Status))
        Status = NtfsStoreMappingPairs(Vcb, New, Vcb->MftDataOffset, Record, Prefix + NewCount);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    RootWritten = TRUE; /* A failed write may still have reached the device. */
    Status = UpdateFileRecord(Vcb, NTFS_FILE_MFT, Record);
    if (NT_SUCCESS(Status))
        Status = NtfsFlushVolumeStream(Vcb);
    if (NT_SUCCESS(Status))
        Status = NtfsLfsCheckpoint(Vcb->LfsWriter);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    RtlCopyMemory(Vcb->MasterFileTable, Record, Vcb->NtfsInfo.BytesPerFileRecord);
    Vcb->MFTContext = New;
    New = NULL;
    Replaced = TRUE;
    Allocated = FALSE;
    for (Vcn = Prefix; Vcn < OldClusters; Vcn += Count)
    {
        if (!FsRtlLookupLargeMcbEntry(&Old->DataRunsMCB, Vcn, &Lcn, &Count, NULL, NULL, NULL))
            break;
        Count = min((ULONGLONG)Count, OldClusters - Vcn);
        UndoStatus = NtfsFreeClusterRange(Vcb, (ULONG)Lcn, (ULONG)Count);
        /* Reclamation failure may leak space, but must never undo a durable
         * mapping or make its new clusters available to another file. */
        if (!NT_SUCCESS(UndoStatus))
            DPRINT1("Couldn't reclaim old MFT tail (Status %lx)\n", UndoStatus);
    }
    DPRINT1("Compacted MFT tail: %I64u clusters, reserved %lu clusters\n",
            OldClusters - Prefix, NewCount);
    Status = STATUS_SUCCESS;

Cleanup:
    if (!NT_SUCCESS(Status) && RootWritten && !Replaced)
    {
        UndoStatus = UpdateFileRecord(Vcb, NTFS_FILE_MFT, Vcb->MasterFileTable);
        if (NT_SUCCESS(UndoStatus))
            UndoStatus = NtfsFlushVolumeStream(Vcb);
        if (NT_SUCCESS(UndoStatus))
            UndoStatus = NtfsLfsCheckpoint(Vcb->LfsWriter);
        if (!NT_SUCCESS(UndoStatus))
        {
            /* Keep both allocations if the old mapping cannot be restored.
             * Prevent mutations until the volume can be checked. */
            Vcb->Flags |= VCB_VOLUME_READ_ONLY | VCB_VOLUME_CORRUPT;
            Allocated = FALSE;
            DPRINT1("Couldn't restore MFT mapping (Status %lx)\n", UndoStatus);
        }
    }
    if (Allocated)
        (VOID)NtfsFreeClusterRange(Vcb, NewLcn, NewCount);
    ExReleaseResourceLite(&Vcb->MftContextResource);
    ExReleaseResourceLite(&Vcb->BitmapResource);
    KeLeaveCriticalRegion();
    if (Replaced) ReleaseAttributeContext(Old);
    if (New) ReleaseAttributeContext(New);
    if (Buffer) ExFreePoolWithTag(Buffer, TAG_NTFS);
    if (Record) ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Record);
    return Status;
}
