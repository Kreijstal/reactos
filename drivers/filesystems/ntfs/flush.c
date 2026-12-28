

/* INCLUDES *****************************************************************/

#include "ntfs.h"
#include "lfswrite.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS ****************************************************************/

/* Cc may issue paging writes while flushing. Hold the directory resource,
 * which stabilizes the FCB table, but never its spin lock across Cc calls. */
NTSTATUS
NtfsFlushVolume(PDEVICE_EXTENSION Vcb)
{
    PLIST_ENTRY Entry;
    PNTFS_FCB Fcb;
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;

    Status = NtfsCheckpointUsnJournal(Vcb);
    if (!NT_SUCCESS(Status))
        return Status;
    ExAcquireResourceExclusiveLite(&Vcb->DirResource, TRUE);
    for (Entry = Vcb->FcbListHead.Flink;
         Entry != &Vcb->FcbListHead;
         Entry = Entry->Flink)
    {
        Fcb = CONTAINING_RECORD(Entry, NTFS_FCB, FcbListEntry);
        if (NtfsFCBIsDirectory(Fcb))
            continue;
        ExAcquireResourceExclusiveLite(&Fcb->MainResource, TRUE);
        CcFlushCache(&Fcb->SectionObjectPointers, NULL, 0, &IoStatus);
        ExReleaseResourceLite(&Fcb->MainResource);
        if (!NT_SUCCESS(IoStatus.Status) && NT_SUCCESS(Status))
            Status = IoStatus.Status;
    }

    /* Data writeback can itself dirty metadata. Flush the volume stream last. */
    if (Vcb->StreamFileObject != NULL)
    {
        CcFlushCache(Vcb->StreamFileObject->SectionObjectPointer, NULL, 0, &IoStatus);
        if (!NT_SUCCESS(IoStatus.Status) && NT_SUCCESS(Status))
            Status = IoStatus.Status;
    }
    ExReleaseResourceLite(&Vcb->DirResource);

    if (NT_SUCCESS(Status))
        Status = NtfsFlushDevice(Vcb->StorageDevice);
    /* Everything logged so far is on disk: a checkpoint. */
    if (NT_SUCCESS(Status))
        Status = NtfsLfsCheckpoint(Vcb->LfsWriter);
    return Status;
}

/* Make what this volume's writes have put in the volume stream durable.
 * File data reaches storage through the volume stream, so a file whose own
 * cache has been flushed is on the media once the volume stream and the
 * device are. Other files' caches are not touched. */
NTSTATUS
NtfsFlushVolumeStream(PDEVICE_EXTENSION Vcb)
{
    IO_STATUS_BLOCK IoStatus;

    CcFlushCache(Vcb->StreamFileObject->SectionObjectPointer, NULL, 0, &IoStatus);
    if (!NT_SUCCESS(IoStatus.Status))
        return IoStatus.Status;
    return NtfsFlushDevice(Vcb->StorageDevice);
}

/* Write the clusters of a range of a file from the volume stream to the disk.
 * *Known tells whether the clusters could be found; if not, nothing is done. */
static
NTSTATUS
NtfsFlushFileClusters(PDEVICE_EXTENSION Vcb, PNTFS_FCB Fcb, LONGLONG Start, LONGLONG End, PBOOLEAN Known)
{
    PFILE_RECORD_HEADER FileRecord;
    PNTFS_ATTR_CONTEXT DataContext = NULL;
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;
    ULONG Index;

    *Known = FALSE;

    FileRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (FileRecord == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    ExAcquireResourceSharedLite(&Fcb->MainResource, TRUE);
    Status = ReadFileRecord(Vcb, Fcb->MFTIndex, FileRecord);
    if (NT_SUCCESS(Status))
        Status = FindAttribute(Vcb, FileRecord, AttributeData, Fcb->Stream, wcslen(Fcb->Stream), &DataContext, NULL);
    if (NT_SUCCESS(Status))
        *Known = TRUE;
    /* Resident data is in the file record, which the log covers */
    if (NT_SUCCESS(Status) && DataContext->pRecord->IsNonResident)
    {
        LONGLONG Vcn, Lcn, Count;

        /* A compression unit is stored as a whole */
        if (DataContext->pRecord->NonResident.CompressionUnit != 0)
        {
            Start = 0;
            End = MAXLONGLONG;
        }

        for (Index = 0;
             NT_SUCCESS(Status) && FsRtlGetNextLargeMcbEntry(&DataContext->DataRunsMCB, Index, &Vcn, &Lcn, &Count);
             Index++)
        {
            LARGE_INTEGER Offset;
            LONGLONG RunStart = Vcn * Vcb->NtfsInfo.BytesPerCluster;
            LONGLONG RunEnd = RunStart + Count * Vcb->NtfsInfo.BytesPerCluster;
            LONGLONG Length;

            if (Lcn == -1 || RunEnd <= Start || RunStart >= End)
                continue;
            Offset.QuadPart = Lcn * Vcb->NtfsInfo.BytesPerCluster + max(Start - RunStart, 0);
            Length = min(End, RunEnd) - max(Start, RunStart);
            while (Length > 0 && NT_SUCCESS(Status))
            {
                ULONG Chunk = (ULONG)min(Length, (LONGLONG)(MAXULONG & ~(PAGE_SIZE - 1)));

                CcFlushCache(Vcb->StreamFileObject->SectionObjectPointer, &Offset, Chunk, &IoStatus);
                Status = IoStatus.Status;
                Offset.QuadPart += Chunk;
                Length -= Chunk;
            }
        }
    }
    if (DataContext != NULL)
        ReleaseAttributeContext(DataContext);
    ExReleaseResourceLite(&Fcb->MainResource);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);

    return Status;
}

/* Make a range of a file durable, as Windows NTFS does: its data, and the log.
 * Metadata reaches the volume stream only after the records of its changes
 * are logged (lfslog.c), so once the log is forced recovery redoes whatever
 * of it is not on disk; the file's data is not logged, so the clusters it
 * occupies are written. The rest of the volume stream - other files' data,
 * metadata the log covers - stays for the lazy writer. A change the log does
 * not cover (an unlogged write, a page the dirty page table lost) takes a
 * checkpoint, which writes the whole volume stream then; without a log, or
 * when the file's clusters are unknown, the whole stream is flushed. */
static
NTSTATUS
NtfsFlushFileData(PDEVICE_EXTENSION Vcb, PNTFS_FCB Fcb, LONGLONG Start, LONGLONG End)
{
    NTSTATUS Status;
    BOOLEAN Known;

    if (!NtfsLfsWriterEnabled(Vcb->LfsWriter) || Vcb->StreamFileObject == NULL)
        return NtfsFlushVolumeStream(Vcb);

    Status = NtfsFlushFileClusters(Vcb, Fcb, Start, End, &Known);
    if (!Known)
    {
        /* No data stream (a directory), or its runs are unknown: the whole
         * volume stream holds whatever it has */
        return NtfsFlushVolumeStream(Vcb);
    }
    if (!NT_SUCCESS(Status))
        return Status;

    /* The records of the file's metadata changes, or a checkpoint when the
     * log alone cannot redo them; then a barrier behind the data */
    if (NtfsLfsNeedsFullFlush(Vcb->LfsWriter))
        Status = NtfsLfsCheckpoint(Vcb->LfsWriter);
    else
        Status = NtfsLfsForce(Vcb->LfsWriter);
    if (NT_SUCCESS(Status))
        Status = NtfsFlushDevice(Vcb->StorageDevice);
    return Status;
}

static
NTSTATUS
NtfsFlushFileStream(PDEVICE_EXTENSION Vcb, PFILE_OBJECT FileObject)
{
    NTSTATUS Status;

    Status = NtfsFlushFileCache(FileObject, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    return NtfsFlushFileData(Vcb, FileObject->FsContext, 0, MAXLONGLONG);
}

/* Finish a write that does not stay in memory. The data is in the volume
 * stream now. An unbuffered write has it on the disk when it returns, and
 * write-through also makes the metadata durable. No locks of the file may
 * be held. */
NTSTATUS
NtfsWriteThroughRange(PDEVICE_EXTENSION Vcb, PNTFS_FCB Fcb, LONGLONG Offset, ULONG Length, BOOLEAN Durable)
{
    NTSTATUS Status;
    BOOLEAN Known;

    if (Durable)
        return NtfsFlushFileData(Vcb, Fcb, Offset, Offset + Length);

    if (Vcb->StreamFileObject == NULL)
        return STATUS_SUCCESS;

    Status = NtfsFlushFileClusters(Vcb, Fcb, Offset, Offset + Length, &Known);
    return Known ? Status : NtfsFlushVolumeStream(Vcb);
}

/* Flush before invalidation, and leave dirty pages intact on an I/O error. */
NTSTATUS
NtfsFlushFileCache(PFILE_OBJECT FileObject, BOOLEAN Purge)
{
    IO_STATUS_BLOCK IoStatus;

    if (FileObject->SectionObjectPointer == NULL ||
        (FileObject->SectionObjectPointer->SharedCacheMap == NULL &&
         FileObject->SectionObjectPointer->DataSectionObject == NULL))
    {
        return STATUS_SUCCESS;
    }

    CcFlushCache(FileObject->SectionObjectPointer, NULL, 0, &IoStatus);
    if (!NT_SUCCESS(IoStatus.Status))
        return IoStatus.Status;
    if (Purge)
        CcPurgeCacheSection(FileObject->SectionObjectPointer, NULL, 0, FALSE);
    return STATUS_SUCCESS;
}

/**
* @name NtfsFlushBuffers
* @implemented
*
* Handles IRP_MJ_FLUSH_BUFFERS.
*
* @param IrpContext
* Points to an NTFS_IRP_CONTEXT which describes the request
*
* @return
* STATUS_SUCCESS if everything reached the media, otherwise the status the
* storage stack returned.
*
*/
NTSTATUS
NtfsFlushBuffers(PNTFS_IRP_CONTEXT IrpContext)
{
    PDEVICE_EXTENSION DeviceExt;

    DPRINT("NtfsFlushBuffers(%p)\n", IrpContext);

    IrpContext->Irp->IoStatus.Information = 0;

    /* Nothing is mounted on the main device object */
    if (IrpContext->DeviceObject == NtfsGlobalData->DeviceObject)
    {
        return STATUS_SUCCESS;
    }

    DeviceExt = IrpContext->DeviceObject->DeviceExtension;

    if (DeviceExt->Flags & VCB_VOLUME_DISMOUNTED)
    {
        /* Offline format/repair writes use the existing raw volume handle.
         * Its flush must reach storage without revisiting stale metadata. */
        if (IrpContext->FileObject != NULL)
        {
            PNTFS_FCB Fcb = IrpContext->FileObject->FsContext;

            ASSERT(Fcb != NULL);
            if (Fcb->Flags & FCB_IS_VOLUME)
                return NtfsFlushDevice(DeviceExt->StorageDevice);
        }
        return STATUS_VOLUME_DISMOUNTED;
    }

    /* A volume handle flushes the volume. A file handle flushes that file
     * and the metadata describing it, as on Windows: not every other file. */
    if (IrpContext->FileObject != NULL &&
        !(((PNTFS_FCB)IrpContext->FileObject->FsContext)->Flags & FCB_IS_VOLUME))
    {
        return NtfsFlushFileStream(DeviceExt, IrpContext->FileObject);
    }
    return NtfsFlushVolume(DeviceExt);
}

/* EOF */
