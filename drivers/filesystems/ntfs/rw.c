/*
 *  ReactOS kernel
 *  Copyright (C) 2002, 2014 ReactOS Team
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA.
 *
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * FILE:             drivers/filesystem/ntfs/rw.c
 * PURPOSE:          NTFS filesystem driver
 * PROGRAMMERS:      Art Yerkes
 *                   Pierre Schweitzer (pierre@reactos.org)
 *                   Trevor Thompson
 */

/* INCLUDES *****************************************************************/

#include <ntddk.h>
#include "ntfs.h"
#include "lfswrite.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS ****************************************************************/

/**
* @name NtfsReadWriteVolume
* @implemented
*
* Serves a read or write made through a handle on the volume itself.
*
* @param DeviceExt
* Points to the target disk's DEVICE_EXTENSION
*
* @param MajorFunction
* IRP_MJ_READ or IRP_MJ_WRITE
*
* @param Buffer
* System-space buffer to transfer to or from
*
* @param Length
* How much to transfer, in bytes
*
* @param Offset
* Byte offset from the start of the volume
*
* @param Irp
* The request being served, so that its buffer can be used directly
*
* @param LengthTransferred
* Receives how much was transferred
*
* @return
* STATUS_SUCCESS on success, otherwise the status of the transfer.
*
* @remarks A volume handle is raw access to the partition: it has no file
* record and no attributes. Running it through the attribute code would
* resolve the volume FCB's MFT index of zero and redirect the transfer into
* $MFT's own $DATA attribute.
*
*/
static
NTSTATUS
NtfsReadWriteVolume(PDEVICE_EXTENSION DeviceExt,
                    UCHAR MajorFunction,
                    PUCHAR Buffer,
                    ULONG Length,
                    LONGLONG Offset,
                    PIRP Irp,
                    PULONG LengthTransferred)
{
    NTFS_IO_RUN_LIST RunList;
    NTSTATUS Status;

    DPRINT("NtfsReadWriteVolume(%p, %u, %p, %lu, %I64u, %p, %p)\n",
           DeviceExt, MajorFunction, Buffer, Length, Offset, Irp, LengthTransferred);

    *LengthTransferred = 0;

    if (Length == 0)
        return STATUS_SUCCESS;

    /* Write-ahead logging: the records of the changes a page of the volume
     * stream holds reach the disk before it does. */
    if (MajorFunction == IRP_MJ_WRITE && (Irp->Flags & IRP_PAGING_IO) &&
        !(DeviceExt->Flags & VCB_VOLUME_DISMOUNTED))
    {
        Status = NtfsLfsForceRange(DeviceExt->LfsWriter, Offset, Length);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    /* A raw handle must observe dirty metadata too. Paging I/O on the
     * internal volume stream is the cache's recursion terminator. */
    if (!(Irp->Flags & IRP_PAGING_IO) &&
        !(DeviceExt->Flags & VCB_VOLUME_DISMOUNTED))
    {
        if (MajorFunction == IRP_MJ_READ)
            Status = NtfsReadDiskCached(DeviceExt, Offset, Length, Buffer);
        else
        {
            Status = NtfsWriteDiskCached(DeviceExt, Offset, Length, Buffer);
            if (NT_SUCCESS(Status))
                Status = NtfsFlushVolume(DeviceExt);
        }
        if (NT_SUCCESS(Status))
            *LengthTransferred = Length;
        return Status;
    }

    NtfsInitIoRunList(&RunList);

    Status = NtfsAddIoRun(&RunList, Offset, Length);
    if (NT_SUCCESS(Status))
    {
        Status = NtfsPerformIrpIoRuns(DeviceExt->StorageDevice,
                                      MajorFunction,
                                      DeviceExt->NtfsInfo.BytesPerSector,
                                      Irp,
                                      Buffer,
                                      &RunList,
                                      FALSE,
                                      LengthTransferred);
    }

    NtfsFreeIoRunList(&RunList);

    return Status;
}

/*
 * An FCB stands for a file, which a file record holds only while the record
 * is in use with the sequence number the FCB was opened with. A section can
 * keep the FCB of a deleted file and page through it after the record has
 * been freed and given to a new file: its write-back would land in the new
 * file's clusters at the same offsets. Like Windows, where the deleted file's
 * stream has no size and no allocation left, such I/O reaches nothing.
 */
static
NTSTATUS
NtfsReadFcbFileRecord(
    _In_ PDEVICE_EXTENSION DeviceExt,
    _In_ PNTFS_FCB Fcb,
    _Out_ PFILE_RECORD_HEADER FileRecord)
{
    NTSTATUS Status;

    Status = ReadFileRecord(DeviceExt, Fcb->MFTIndex, FileRecord);
    if (NT_SUCCESS(Status) &&
        (!(FileRecord->Flags & FRH_IN_USE) || FileRecord->SequenceNumber != Fcb->SequenceNumber))
    {
        DPRINT("File record %I64u no longer holds '%wS' (flags 0x%x, sequence %u, opened as %u)\n",
               Fcb->MFTIndex, Fcb->PathName, FileRecord->Flags, FileRecord->SequenceNumber,
               Fcb->SequenceNumber);
        Status = STATUS_FILE_DELETED;
    }

    return Status;
}

/**
* @name NtfsPreparePagingFile
*
* Looks up the clusters of a paging file whose size has been set, for
* NtfsPagingFileIo().
*/
NTSTATUS
NtfsPreparePagingFile(
    _In_ PDEVICE_EXTENSION DeviceExt,
    _Inout_ PNTFS_FCB Fcb)
{
    PFILE_RECORD_HEADER FileRecord;
    PNTFS_ATTR_CONTEXT Context;
    NTSTATUS Status;

    ASSERT(Fcb->PagingFileContext == NULL);

    FileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (FileRecord == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = NtfsReadFcbFileRecord(DeviceExt, Fcb, FileRecord);
    if (NT_SUCCESS(Status))
        Status = FindAttribute(DeviceExt, FileRecord, AttributeData, Fcb->Stream, wcslen(Fcb->Stream), &Context, NULL);
    ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Only whole clusters of its own can be read and written directly */
    if (!Context->pRecord->IsNonResident ||
        (Context->pRecord->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE)))
    {
        ReleaseAttributeContext(Context);
        return STATUS_NOT_SUPPORTED;
    }

    Context->DirectIo = TRUE;
    Fcb->PagingFileContext = Context;
    return STATUS_SUCCESS;
}

/**
* @name NtfsPagingFileIo
*
* Reads or writes a paging file for Mm.
*
* @remarks Mm resolves faults with this, the pager's and those of the file
* system itself among them, and makes memory free with it. So it must neither
* touch memory that can be paged out nor wait for anyone who does: it takes no
* file resource, and does not look at the file record, which is read through
* the cache.
*/
static
NTSTATUS
NtfsPagingFileIo(
    _In_ PDEVICE_EXTENSION DeviceExt,
    _In_ PNTFS_FCB Fcb,
    _In_ PIRP Irp,
    _In_ BOOLEAN Write,
    _In_ LONGLONG Offset,
    _In_ ULONG Length)
{
    PNTFS_ATTR_CONTEXT Context = Fcb->PagingFileContext;
    PUCHAR Buffer = NtfsGetUserBuffer(Irp, TRUE);
    ULONG Transferred = 0;
    NTSTATUS Status = STATUS_SUCCESS;

    Irp->IoStatus.Information = 0;
    if (Buffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (Offset < 0 || (ULONGLONG)Offset + Length > AttributeDataLength(Context->pRecord))
        return STATUS_END_OF_FILE;

    if (Write)
    {
        Status = WriteAttributeFromIrp(DeviceExt, Context, Offset, Buffer, Length, &Transferred, NULL, Irp);
    }
    else
    {
        Status = ReadAttributeToIrp(DeviceExt, Context, Offset, (PCHAR)Buffer, Length, Irp, &Transferred);
    }
    if (NT_SUCCESS(Status) && Transferred != Length)
        Status = STATUS_UNEXPECTED_IO_ERROR;
    if (NT_SUCCESS(Status))
        Irp->IoStatus.Information = Length;
    return Status;
}

/*
 * FUNCTION: Reads data from a file
 */
static
NTSTATUS
NtfsReadFile(PDEVICE_EXTENSION DeviceExt,
             PFILE_OBJECT FileObject,
             PUCHAR Buffer,
             ULONG Length,
             ULONGLONG ReadOffset,
             ULONG IrpFlags,
             PIRP Irp,
             PULONG LengthRead)
{
    NTSTATUS Status = STATUS_SUCCESS;
    PNTFS_FCB Fcb;
    PFILE_RECORD_HEADER FileRecord = NULL;
    PNTFS_ATTR_CONTEXT DataContext = NULL;
    BOOLEAN CanCacheDataContext;
    BOOLEAN CachedContext = FALSE;
    ULONG RealLength;
    ULONGLONG RealReadOffset;
    ULONG RealLengthRead;
    ULONG ToRead, Valid;
    BOOLEAN AllocatedBuffer = FALSE;
    PCHAR ReadBuffer = (PCHAR)Buffer;
    ULONGLONG StreamSize;

    DPRINT("NtfsReadFile(%p, %p, %p, %lu, %I64u, %lx, %p)\n", DeviceExt, FileObject, Buffer, Length, ReadOffset, IrpFlags, LengthRead);

    *LengthRead = 0;

    if (Length == 0)
    {
        DPRINT1("Null read!\n");
        return STATUS_SUCCESS;
    }

    Fcb = (PNTFS_FCB)FileObject->FsContext;

    if (NtfsFCBIsEncrypted(Fcb))
    {
        DPRINT1("Encrypted file!\n");
        UNIMPLEMENTED;
        return STATUS_NOT_IMPLEMENTED;
    }

    CanCacheDataContext = !(Fcb->Flags & (FCB_IS_VOLUME | FCB_IS_VOLUME_STREAM | FCB_IS_PAGING_FILE)) &&
                          Fcb->FileLock != NULL &&
                          Fcb->LinkCount == 1 &&
                          !Fcb->FileLock->MultipleFcbs &&
                          Fcb->DataCacheGeneration == Fcb->CacheGeneration;

    if (CanCacheDataContext)
    {
        DataContext = (PNTFS_ATTR_CONTEXT)InterlockedCompareExchangePointer((PVOID *)&Fcb->CachedDataContext, NULL, NULL);
        if (DataContext != NULL)
            CachedContext = TRUE;
    }

    if (DataContext == NULL)
    {
        FileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
        if (FileRecord == NULL)
        {
            DPRINT1("Not enough memory!\n");
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        Status = NtfsReadFcbFileRecord(DeviceExt, Fcb, FileRecord);
        if (Status == STATUS_FILE_DELETED && (IrpFlags & IRP_PAGING_IO))
        {
            /* A deleted file's view reads past its end, as zeros */
            ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
            return STATUS_END_OF_FILE;
        }
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Can't find record!\n");
            ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
            return Status;
        }

        Status = FindAttribute(DeviceExt, FileRecord, AttributeData, Fcb->Stream, wcslen(Fcb->Stream), &DataContext, NULL);
        if (!NT_SUCCESS(Status))
        {
            NTSTATUS BrowseStatus;
            FIND_ATTR_CONTXT Context;
            PNTFS_ATTR_RECORD Attribute;

            DPRINT1("No '%S' data stream associated with file '%wS' (MFT record %I64u, record flags 0x%x)!\n",
                    Fcb->Stream, Fcb->ObjectName, Fcb->MFTIndex, FileRecord->Flags);

            BrowseStatus = FindFirstAttribute(&Context, DeviceExt, FileRecord, FALSE, &Attribute);
            while (NT_SUCCESS(BrowseStatus))
            {
                if (Attribute->Type == AttributeData)
                {
                    UNICODE_STRING Name;

                    Name.Length = Attribute->NameLength * sizeof(WCHAR);
                    Name.MaximumLength = Name.Length;
                    Name.Buffer = (PWCHAR)((ULONG_PTR)Attribute + Attribute->NameOffset);
                    DPRINT1("Data stream: '%wZ' available\n", &Name);
                }

                BrowseStatus = FindNextAttribute(&Context, &Attribute);
            }
            FindCloseAttribute(&Context);

            /* FindAttribute() failed, so DataContext was never set; there is
             * nothing to release here. */
            ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
            return Status;
        }

        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
        FileRecord = NULL;

        if (CanCacheDataContext &&
            InterlockedCompareExchangePointer((PVOID *)&Fcb->CachedDataContext, DataContext, NULL) == NULL)
        {
            CachedContext = TRUE;
        }
    }

    StreamSize = AttributeDataLength(DataContext->pRecord);
    if (ReadOffset >= StreamSize)
    {
        DPRINT("Reading beyond stream end!\n");
        if (!CachedContext)
            ReleaseAttributeContext(DataContext);
        return STATUS_END_OF_FILE;
    }

    ToRead = Length;
    if (ReadOffset + Length > StreamSize)
        ToRead = (ULONG)(StreamSize - ReadOffset);

    /* A compressed stream is read unit by unit */
    if (NtfsAttributeIsCompressed(DataContext))
    {
        Status = NtfsReadCompressed(DeviceExt, DataContext, ReadOffset, Buffer, ToRead);
        if (!CachedContext)
            ReleaseAttributeContext(DataContext);
        if (!NT_SUCCESS(Status))
            return Status;

        if (ToRead != Length && (IrpFlags & IRP_PAGING_IO))
            RtlZeroMemory(Buffer + ToRead, Length - ToRead);
        *LengthRead = ToRead;
        return STATUS_SUCCESS;
    }

    /* Past the valid data length the stream reads as zeros, whatever its
     * clusters hold: extending a file doesn't write them (NtfsSetEndOfFile). */
    Valid = ToRead;
    if (DataContext->pRecord->IsNonResident)
    {
        ULONGLONG Initialized = DataContext->pRecord->NonResident.InitializedSize;

        if (ReadOffset >= Initialized)
            Valid = 0;
        else if (ReadOffset + ToRead > Initialized)
            Valid = (ULONG)(Initialized - ReadOffset);
    }
    if (Valid == 0)
    {
        if (!CachedContext)
            ReleaseAttributeContext(DataContext);
        _SEH2_TRY
        {
            RtlZeroMemory(Buffer, (IrpFlags & IRP_PAGING_IO) ? Length : ToRead);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            return _SEH2_GetExceptionCode();
        }
        _SEH2_END;
        *LengthRead = ToRead;
        return STATUS_SUCCESS;
    }

    RealReadOffset = ReadOffset;
    RealLength = Valid;

    if (DeviceExt->StreamFileObject == NULL &&
        DataContext->pRecord->IsNonResident &&
        ((ReadOffset % DeviceExt->NtfsInfo.BytesPerSector) != 0 || (Valid % DeviceExt->NtfsInfo.BytesPerSector) != 0))
    {
        RealReadOffset = ROUND_DOWN(ReadOffset, DeviceExt->NtfsInfo.BytesPerSector);
        /* The aligned window must cover all of [ReadOffset, ReadOffset + Valid),
         * including the sectors the unaligned start pulls in */
        RealLength = (ULONG)(ROUND_UP(ReadOffset + Valid, DeviceExt->NtfsInfo.BytesPerSector) - RealReadOffset);

        ReadBuffer = ExAllocatePoolWithTag(NonPagedPool, RealLength, TAG_NTFS);
        if (ReadBuffer == NULL)
        {
            DPRINT1("Not enough memory!\n");
            if (!CachedContext)
                ReleaseAttributeContext(DataContext);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        AllocatedBuffer = TRUE;
    }

    DPRINT("Effective read: %lu at %I64u for stream '%S'\n", RealLength, RealReadOffset, Fcb->Stream);
    /* Only hand the IRP down when reading straight into its buffer: a
     * forwarded transfer lands at the start of the IRP's MDL, so a bounced
     * read would end up in the wrong place */
    Status = ReadAttributeToIrp(DeviceExt,
                                DataContext,
                                RealReadOffset,
                                (PCHAR)ReadBuffer,
                                RealLength,
                                AllocatedBuffer ? NULL : Irp,
                                &RealLengthRead);
    if (NT_SUCCESS(Status) && RealLengthRead < (ReadOffset - RealReadOffset) + Valid)
        Status = STATUS_FILE_CORRUPT_ERROR;
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Read failure 0x%lx!\n", Status);
        if (!CachedContext)
            ReleaseAttributeContext(DataContext);
        if (AllocatedBuffer)
        {
            ExFreePoolWithTag(ReadBuffer, TAG_NTFS);
        }
        return Status;
    }

    if (!CachedContext)
        ReleaseAttributeContext(DataContext);

    _SEH2_TRY
    {
        if (AllocatedBuffer)
        {
            RtlCopyMemory(Buffer, ReadBuffer + (ReadOffset - RealReadOffset), Valid);
        }

        if (Valid != ToRead)
            RtlZeroMemory(Buffer + Valid, ToRead - Valid);

        if (ToRead != Length && (IrpFlags & IRP_PAGING_IO))
        {
            RtlZeroMemory(Buffer + ToRead, Length - ToRead);
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    if (AllocatedBuffer)
    {
        ExFreePoolWithTag(ReadBuffer, TAG_NTFS);
    }

    if (!NT_SUCCESS(Status))
        return Status;

    *LengthRead = ToRead;

    DPRINT("%lu got read\n", *LengthRead);

    return STATUS_SUCCESS;
}


static
BOOLEAN
NtfsStreamUsesDataCache(PNTFS_FCB Fcb, PFILE_OBJECT FileObject)
{
    /* Separate path FCBs of hard links do not own a shared stream cache.
     * Their I/O stays coherent through the common volume cache instead,
     * including after an unlink leaves one name but several live path FCBs.
     *
     * When no data section or per-file cache map exists yet, serve buffered
     * I/O directly through the common volume stream cache instead of creating
     * a transient per-file SharedCacheMap that duplicates pages and must be
     * flushed and purged on cleanup. Once a data section exists (e.g.
     * CreateFileMapping), buffered I/O uses the per-file cache to stay
     * coherent with mapped views. */
    ASSERT(Fcb->FileLock != NULL);
    return (Fcb->SectionObjectPointers.DataSectionObject != NULL ||
            FileObject->PrivateCacheMap != NULL) &&
           !(FileObject->Flags & FO_NO_INTERMEDIATE_BUFFERING) &&
           !NtfsFCBIsCompressed(Fcb) && !NtfsFCBIsEncrypted(Fcb) &&
           !(Fcb->Entry.FileAttributes & NTFS_FILE_TYPE_SPARSE) &&
           Fcb->LinkCount == 1 && !Fcb->FileLock->MultipleFcbs;
}

static
BOOLEAN
NtfsUseDataCache(PNTFS_FCB Fcb, PFILE_OBJECT FileObject, PIRP Irp)
{
    return !(Irp->Flags & (IRP_PAGING_IO | IRP_NOCACHE)) &&
           NtfsStreamUsesDataCache(Fcb, FileObject);
}

static
NTSTATUS
NtfsCachedReadFile(PFILE_OBJECT FileObject,
                   LARGE_INTEGER Offset,
                   PUCHAR Buffer,
                   ULONG Length,
                   PULONG Read)
{
    PNTFS_FCB Fcb = FileObject->FsContext;
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status = STATUS_SUCCESS;

    *Read = 0;
    if (Length == 0)
        return STATUS_SUCCESS;
    if (Offset.QuadPart >= Fcb->RFCB.FileSize.QuadPart)
        return STATUS_END_OF_FILE;
    Length = (ULONG)min((LONGLONG)Length, Fcb->RFCB.FileSize.QuadPart - Offset.QuadPart);

    _SEH2_TRY
    {
        ASSERT(FileObject->PrivateCacheMap != NULL);
        if (!CcCopyRead(FileObject, &Offset, Length, TRUE, Buffer, &IoStatus))
            Status = STATUS_CANT_WAIT;
        else
        {
            Status = IoStatus.Status;
            *Read = (ULONG)IoStatus.Information;
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    return Status;
}

/* Serve a cached read in the caller: from fast I/O, or for an asynchronous
 * request that must not block. Returns FALSE when the read has to go through
 * the IRP path instead: a resource or pages it may not wait for, a stale or
 * absent stream cache, or an exception (the IRP path reports it). Like
 * Windows, a read at or past the end of the file fails with
 * STATUS_END_OF_FILE here. */
static
BOOLEAN
NtfsTryCachedRead(PNTFS_FCB Fcb,
                  PFILE_OBJECT FileObject,
                  PLARGE_INTEGER Offset,
                  ULONG Length,
                  BOOLEAN Wait,
                  ULONG Key,
                  PVOID Buffer,
                  PIO_STATUS_BLOCK IoStatus)
{
    BOOLEAN Done = FALSE;

    IoStatus->Status = STATUS_SUCCESS;
    IoStatus->Information = 0;

    if (FileObject->PrivateCacheMap == NULL ||
        !NtfsStreamUsesDataCache(Fcb, FileObject))
    {
        return FALSE;
    }

    if (!ExAcquireResourceSharedLite(&Fcb->MainResource, Wait))
        return FALSE;

    if (!ExAcquireResourceSharedLite(&Fcb->PagingIoResource, Wait))
    {
        ExReleaseResourceLite(&Fcb->MainResource);
        return FALSE;
    }

    if (Length == 0)
    {
        Done = TRUE;
    }
    else if (Offset->QuadPart >= Fcb->RFCB.FileSize.QuadPart)
    {
        IoStatus->Status = STATUS_END_OF_FILE;
        Done = TRUE;
    }
    else if (Fcb->DataCacheGeneration == Fcb->CacheGeneration)
    {
        if (!NtfsFastCheckFileLockForRead(Fcb, FileObject, Offset, Length, Key))
        {
            IoStatus->Status = STATUS_FILE_LOCK_CONFLICT;
            Done = TRUE;
        }
        else
        {
            Length = (ULONG)min((LONGLONG)Length, Fcb->RFCB.FileSize.QuadPart - Offset->QuadPart);
            _SEH2_TRY
            {
                Done = CcCopyRead(FileObject, Offset, Length, Wait, Buffer, IoStatus);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                IoStatus->Status = STATUS_SUCCESS;
                IoStatus->Information = 0;
                Done = FALSE;
            }
            _SEH2_END;
        }
    }

    ExReleaseResourceLite(&Fcb->PagingIoResource);
    ExReleaseResourceLite(&Fcb->MainResource);
    return Done;
}

BOOLEAN
NTAPI
NtfsFastIoRead(
    _In_ PFILE_OBJECT FileObject,
    _In_ PLARGE_INTEGER FileOffset,
    _In_ ULONG Length,
    _In_ BOOLEAN Wait,
    _In_ ULONG LockKey,
    _Out_ PVOID Buffer,
    _Out_ PIO_STATUS_BLOCK IoStatus,
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PNTFS_FCB Fcb = FileObject->FsContext;
    BOOLEAN TopLevel, Done;

    /* Only user opens of data streams on a mounted volume; everything else
     * takes the IRP path */
    UNREFERENCED_PARAMETER(DeviceObject);

    if (Fcb == NULL || FileObject->FsContext2 == NULL ||
        (Fcb->Vcb->Flags & VCB_VOLUME_DISMOUNTED) ||
        (Fcb->Flags & (FCB_IS_VOLUME | FCB_IS_VOLUME_STREAM | FCB_IS_PAGING_FILE)) ||
        NtfsFCBIsDirectory(Fcb))
    {
        return FALSE;
    }

    FsRtlEnterFileSystem();
    TopLevel = (IoGetTopLevelIrp() == NULL);
    if (TopLevel)
        IoSetTopLevelIrp((PIRP)FSRTL_FAST_IO_TOP_LEVEL_IRP);

    Done = NtfsTryCachedRead(Fcb, FileObject, FileOffset, Length, Wait, LockKey, Buffer, IoStatus);

    if (TopLevel)
        IoSetTopLevelIrp(NULL);
    FsRtlExitFileSystem();

    if (Done && NT_SUCCESS(IoStatus->Status))
    {
        FileObject->Flags |= FO_FILE_FAST_IO_READ;
        FileObject->CurrentByteOffset.QuadPart = FileOffset->QuadPart + IoStatus->Information;
    }
    return Done;
}

/* Whether a read starts at or past the end of the file. FALSE too if that
 * can't be told without waiting. */
static
BOOLEAN
NtfsIsReadPastEnd(PNTFS_FCB Fcb,
                  PLARGE_INTEGER Offset)
{
    BOOLEAN PastEnd;

    if (!ExAcquireResourceSharedLite(&Fcb->MainResource, FALSE))
        return FALSE;

    PastEnd = (Offset->QuadPart >= Fcb->RFCB.FileSize.QuadPart);
    ExReleaseResourceLite(&Fcb->MainResource);
    return PastEnd;
}

NTSTATUS
NtfsRead(PNTFS_IRP_CONTEXT IrpContext)
{
    PDEVICE_EXTENSION DeviceExt;
    PIO_STACK_LOCATION Stack;
    PFILE_OBJECT FileObject;
    PVOID Buffer;
    ULONG ReadLength;
    LARGE_INTEGER ReadOffset;
    ULONG ReturnedReadLength = 0;
    NTSTATUS Status = STATUS_SUCCESS;
    PIRP Irp;
    PDEVICE_OBJECT DeviceObject;

    DPRINT("NtfsRead(IrpContext %p)\n", IrpContext);

    DeviceObject = IrpContext->DeviceObject;
    Irp = IrpContext->Irp;
    Stack = IrpContext->Stack;
    FileObject = IrpContext->FileObject;

    DeviceExt = DeviceObject->DeviceExtension;
    ReadLength = Stack->Parameters.Read.Length;
    ReadOffset = Stack->Parameters.Read.ByteOffset;
    Buffer = NtfsGetUserBuffer(Irp, BooleanFlagOn(Irp->Flags, IRP_PAGING_IO));

    /* Once dismounted the metadata can't be trusted; only raw volume access
     * is still served */
    if ((DeviceExt->Flags & VCB_VOLUME_DISMOUNTED) &&
        !(((PNTFS_FCB)FileObject->FsContext)->Flags & FCB_IS_VOLUME))
    {
        Irp->IoStatus.Information = 0;
        return STATUS_VOLUME_DISMOUNTED;
    }

    /* A handle on the volume itself is raw access to the partition. */
    if (((PNTFS_FCB)FileObject->FsContext)->Flags & (FCB_IS_VOLUME | FCB_IS_VOLUME_STREAM))
    {
        Status = NtfsReadWriteVolume(DeviceExt,
                                     IRP_MJ_READ,
                                     Buffer,
                                     ReadLength,
                                     ReadOffset.QuadPart,
                                     Irp,
                                     &ReturnedReadLength);
    }
    else if (NtfsFCBIsDirectory((PNTFS_FCB)FileObject->FsContext))
    {
        /* A directory has no data stream to read */
        Irp->IoStatus.Information = 0;
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    else
    {
        PNTFS_FCB Fcb = FileObject->FsContext;
        PERESOURCE Resource = (Irp->Flags & IRP_PAGING_IO) ?
                              &Fcb->PagingIoResource : &Fcb->MainResource;
        IO_STATUS_BLOCK IoStatus;

        if ((Irp->Flags & IRP_PAGING_IO) && Fcb->PagingFileContext != NULL)
            return NtfsPagingFileIo(DeviceExt, Fcb, Irp, FALSE, ReadOffset.QuadPart, ReadLength);

        /* Like Windows, reading nothing succeeds, even at or past the end
         * of the file, and has no buffer to lock */
        if (ReadLength == 0)
        {
            Irp->IoStatus.Information = 0;
            return STATUS_SUCCESS;
        }

        /* Metadata reads may block even for an asynchronous data read.
         * Pin the destination in the caller before posting to a worker. */
        if (!(IrpContext->Flags & IRPCONTEXT_CANWAIT) &&
            !(Irp->Flags & IRP_PAGING_IO) && !(Fcb->Flags & FCB_IS_VOLUME))
        {
            /* Like Windows, serve an asynchronous read from the cache in the
             * caller when nothing has to wait: the request completes before
             * NtReadFile returns STATUS_PENDING, so the caller's IOSB and
             * buffer are already filled. Posting it would complete it later,
             * racing with whatever else the caller does on the handle. */
            if (!(Irp->Flags & IRP_NOCACHE) &&
                NtfsTryCachedRead(Fcb, FileObject, &ReadOffset, ReadLength, FALSE,
                                  IrpContext->Stack->Parameters.Read.Key, Buffer, &IoStatus))
            {
                IrpContext->Flags |= IRPCONTEXT_RETURN_PENDING;
                Irp->IoStatus.Information = NT_SUCCESS(IoStatus.Status) ? IoStatus.Information : 0;
                return IoStatus.Status;
            }

            /* The end of the file needs no cache either. Programs query the
             * file position before they wait on the handle, which signals it:
             * the result has to be there by then. */
            if (NtfsIsReadPastEnd(Fcb, &ReadOffset))
            {
                IrpContext->Flags |= IRPCONTEXT_RETURN_PENDING;
                Irp->IoStatus.Information = 0;
                return STATUS_END_OF_FILE;
            }

            Status = NtfsLockUserBuffer(Irp, ReadLength, IoWriteAccess);
            if (!NT_SUCCESS(Status))
                return Status;
            return NtfsMarkIrpContextForQueue(IrpContext);
        }

        if (!NtfsCheckFileLock(Fcb, Irp, &ReadOffset, ReadLength, FALSE))
        {
            Irp->IoStatus.Information = 0;
            return STATUS_FILE_LOCK_CONFLICT;
        }

        /* Serialize private-map creation before taking main shared. Different
         * reads on the same file object may arrive concurrently. */
        if (NtfsUseDataCache(Fcb, FileObject, Irp) &&
            Fcb->DataCacheGeneration == Fcb->CacheGeneration &&
            FileObject->PrivateCacheMap == NULL)
        {
            ExAcquireResourceExclusiveLite(&Fcb->MainResource, TRUE);
            _SEH2_TRY
            {
                if (FileObject->PrivateCacheMap == NULL)
                {
                    CcInitializeCacheMap(FileObject, (PCC_FILE_SIZES)&Fcb->RFCB.AllocationSize,
                                         FALSE, &NtfsGlobalData->CacheMgrCallbacks, Fcb);
                }
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            ExReleaseResourceLite(&Fcb->MainResource);
            if (!NT_SUCCESS(Status))
            {
                Irp->IoStatus.Information = 0;
                return Status;
            }
        }
        ExAcquireResourceSharedLite(Resource, TRUE);
        if (!(Irp->Flags & IRP_PAGING_IO) &&
            !(NtfsUseDataCache(Fcb, FileObject, Irp) &&
              Fcb->DataCacheGeneration == Fcb->CacheGeneration) &&
            (Fcb->SectionObjectPointers.SharedCacheMap != NULL ||
             Fcb->SectionObjectPointers.DataSectionObject != NULL))
        {
            CcFlushCache(FileObject->SectionObjectPointer, NULL, 0, &IoStatus);
            Status = IoStatus.Status;
        }
        if (NT_SUCCESS(Status))
        {
            if (!(Irp->Flags & IRP_PAGING_IO))
                ExAcquireResourceSharedLite(&Fcb->PagingIoResource, TRUE);
            if (NtfsUseDataCache(Fcb, FileObject, Irp) &&
                Fcb->DataCacheGeneration == Fcb->CacheGeneration)
            {
                Status = NtfsCachedReadFile(FileObject, ReadOffset, Buffer, ReadLength,
                                            &ReturnedReadLength);
            }
            else
            {
                Status = NtfsReadFile(DeviceExt, FileObject, Buffer, ReadLength,
                                      ReadOffset.QuadPart, Irp->Flags, Irp, &ReturnedReadLength);
            }
            if (!(Irp->Flags & IRP_PAGING_IO))
                ExReleaseResourceLite(&Fcb->PagingIoResource);
        }
        ExReleaseResourceLite(Resource);
    }
    if (NT_SUCCESS(Status))
    {
        /* The file pointer belongs to the program: a page fault on a view must not move it */
        if ((FileObject->Flags & FO_SYNCHRONOUS_IO) && !(Irp->Flags & IRP_PAGING_IO))
        {
            FileObject->CurrentByteOffset.QuadPart =
                ReadOffset.QuadPart + ReturnedReadLength;
        }

        Irp->IoStatus.Information = ReturnedReadLength;
    }
    else
    {
        Irp->IoStatus.Information = 0;
    }

    return Status;
}

/* How much of the gap up to a page the modified page writer zeroes at once */
#define NTFS_PAGER_ZERO_LENGTH (1024 * 1024)

/* Writes the valid data length of a nonresident stream to its record. If
 * BaseIsWritten, the caller writes the base record itself later. */
static
NTSTATUS
NtfsSetInitializedSize(PDEVICE_EXTENSION Vcb,
                       PNTFS_ATTR_CONTEXT Context,
                       PFILE_RECORD_HEADER BaseRecord,
                       PFILE_RECORD_HEADER Holder,
                       PULONG AttributeOffset,
                       ULONGLONG Size,
                       BOOLEAN BaseIsWritten)
{
    PNTFS_ATTR_RECORD Attribute;
    PFILE_RECORD_HEADER Record = NULL;
    NTSTATUS Status;

    Status = NtfsResolveAttributeHolder(Vcb, Context, Holder, &Record, AttributeOffset);
    if (NT_SUCCESS(Status))
    {
        Attribute = (PNTFS_ATTR_RECORD)((PUCHAR)Record + *AttributeOffset);
        Attribute->NonResident.InitializedSize = max(Attribute->NonResident.InitializedSize, Size);
        if (!BaseIsWritten || Record != BaseRecord)
            Status = UpdateFileRecord(Vcb, Record->MFTRecordNumber, Record);
    }
    NtfsReleaseAttributeHolder(Vcb, Holder, Record);

    return Status;
}

/**
* @name NtfsWriteFile
* @implemented
*
* Writes a file to the disk. It presently borrows a lot of code from NtfsReadFile() and
* VFatWriteFileData(). It needs some more work before it will be complete; it won't handle
* page files, asnyc io, cached writes, etc.
*
* @param DeviceExt
* Points to the target disk's DEVICE_EXTENSION
*
* @param FileObject
* Pointer to a FILE_OBJECT describing the target file
*
* @param Buffer
* The data that's being written to the file
*
* @Param Length
* The size of the data buffer being written, in bytes
*
* @param WriteOffset
* Offset, in bytes, from the beginning of the file. Indicates where to start
* writing data.
*
* @param IrpFlags
* TODO: flags are presently ignored in code.
*
* @param CaseSensitive
* Boolean indicating if the function should operate in case-sensitive mode. This will be TRUE
* if an application opened the file with the FILE_FLAG_POSIX_SEMANTICS flag.
*
* @param LengthWritten
* Pointer to a ULONG. This ULONG will be set to the number of bytes successfully written.
*
* @return
* STATUS_SUCCESS if successful, STATUS_NOT_IMPLEMENTED if a required feature isn't implemented,
* STATUS_INSUFFICIENT_RESOURCES if an allocation failed, STATUS_ACCESS_DENIED if the write itself fails,
* STATUS_PARTIAL_COPY or STATUS_UNSUCCESSFUL if ReadFileRecord() fails, or
* STATUS_OBJECT_NAME_NOT_FOUND if the file's data stream could not be found.
*
* @remarks Called by NtfsWrite(). It may perform a read-modify-write operation if the requested write is
* not sector-aligned. LengthWritten only refers to how much of the requested data has been written;
* extra data that needs to be written to make the write sector-aligned will not affect it.
*
*/
NTSTATUS NtfsWriteFile(PDEVICE_EXTENSION DeviceExt,
                       PFILE_OBJECT FileObject,
                       const PUCHAR Buffer,
                       ULONG Length,
                       ULONGLONG WriteOffset,
                       ULONG IrpFlags,
                       BOOLEAN CaseSensitive,
                       PIRP Irp,
                       PULONG LengthWritten)
{
    NTSTATUS Status = STATUS_NOT_IMPLEMENTED;
    PNTFS_FCB Fcb;
    PFILE_RECORD_HEADER FileRecord;
    PNTFS_ATTR_CONTEXT DataContext = NULL;
    PFILE_RECORD_HEADER Holder;
    ULONG AttributeOffset;
    ULONGLONG StreamSize, Initialized;
    ULONG RequestedLength = 0;
    BOOLEAN NeedDuplicatedSizeUpdate = FALSE;

    DPRINT("NtfsWriteFile(%p, %p, %p, %lu, %I64u, %x, %s, %p)\n",
           DeviceExt,
           FileObject,
           Buffer,
           Length,
           WriteOffset,
           IrpFlags,
           (CaseSensitive ? "TRUE" : "FALSE"),
           LengthWritten);

    *LengthWritten = 0;

    ASSERT(DeviceExt);

    if (Length == 0)
    {
        if (Buffer == NULL)
            return STATUS_SUCCESS;
        else
            return STATUS_INVALID_PARAMETER;
    }

    // get the File control block
    Fcb = (PNTFS_FCB)FileObject->FsContext;
    ASSERT(Fcb);

    if (ExIsResourceAcquiredExclusiveLite(&Fcb->PagingIoResource))
        NtfsInvalidateCachedDataContext(Fcb);

    DPRINT("Fcb->PathName: %wS\n", Fcb->PathName);
    DPRINT("Fcb->ObjectName: %wS\n", Fcb->ObjectName);

    // allocate non-paged memory for the FILE_RECORD_HEADER
    FileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (FileRecord == NULL)
    {
        DPRINT1("Not enough memory! Can't write %wS!\n", Fcb->PathName);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // read the FILE_RECORD_HEADER from the drive (or cache)
    DPRINT("Reading file record...\n");
    Status = NtfsReadFcbFileRecord(DeviceExt, Fcb, FileRecord);
    if (Status == STATUS_FILE_DELETED && (IrpFlags & IRP_PAGING_IO))
    {
        /* The write-back of a deleted file's view: its clusters are gone, and
         * so is the data. As far as Mm is concerned the pages are written. */
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
        *LengthWritten = Length;
        return STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(Status))
    {
        // We couldn't get the file's record. Free the memory and return the error
        DPRINT1("Can't find record for %wS!\n", Fcb->ObjectName);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
        return Status;
    }

    DPRINT("Found record for %wS\n", Fcb->ObjectName);

    // Find the attribute with the data stream for our file
    DPRINT("Finding Data Attribute...\n");
    Status = FindAttribute(DeviceExt, FileRecord, AttributeData, Fcb->Stream, wcslen(Fcb->Stream), &DataContext,
                           &AttributeOffset);

    // Did we fail to find the attribute?
    if (!NT_SUCCESS(Status))
    {
        NTSTATUS BrowseStatus;
        FIND_ATTR_CONTXT Context;
        PNTFS_ATTR_RECORD Attribute;

        DPRINT1("No '%S' data stream associated with file '%wS' (MFT record %I64u, record flags 0x%x)!\n",
                Fcb->Stream, Fcb->ObjectName, Fcb->MFTIndex, FileRecord->Flags);

        // Couldn't find the requested data stream; print a list of streams available
        BrowseStatus = FindFirstAttribute(&Context, DeviceExt, FileRecord, FALSE, &Attribute);
        while (NT_SUCCESS(BrowseStatus))
        {
            if (Attribute->Type == AttributeData)
            {
                UNICODE_STRING Name;

                Name.Length = Attribute->NameLength * sizeof(WCHAR);
                Name.MaximumLength = Name.Length;
                Name.Buffer = (PWCHAR)((ULONG_PTR)Attribute + Attribute->NameOffset);
                DPRINT1("Data stream: '%wZ' available\n", &Name);
            }

            BrowseStatus = FindNextAttribute(&Context, &Attribute);
        }
        FindCloseAttribute(&Context);

        /* FindAttribute() failed, so DataContext was never set; there is
         * nothing to release here. */
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
        return Status;
    }

    /* Through an $ATTRIBUTE_LIST the stream can live in another record than the base */
    Status = NtfsReadAttributeHolder(DeviceExt, DataContext, FileRecord, &Holder);
    if (!NT_SUCCESS(Status))
    {
        ReleaseAttributeContext(DataContext);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
        return Status;
    }

    // Get the size of the stream on disk
    StreamSize = AttributeDataLength(DataContext->pRecord);

    /* Where the stream's valid data ends before this write. A compressed
     * stream is zeroed unit by unit as it grows, so it is valid to its end. */
    Initialized = StreamSize;
    if (DataContext->pRecord->IsNonResident && !NtfsAttributeIsCompressed(DataContext))
    {
        Initialized = min(DataContext->pRecord->NonResident.InitializedSize, StreamSize);
    }

    /* Everything that changes the file record holds the paging resource
     * exclusive. Only the modified page writer may hold it shared, for a
     * write that doesn't (see NtfsAcquireForModWrite). */
    ASSERT(ExIsResourceAcquiredExclusiveLite(&Fcb->PagingIoResource) ||
           ((IrpFlags & IRP_PAGING_IO) &&
            DataContext->pRecord->IsNonResident &&
            !(DataContext->pRecord->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE)) &&
            WriteOffset + Length <= (ULONGLONG)Fcb->RFCB.ValidDataLength.QuadPart));

    DPRINT("WriteOffset: %I64u\tStreamSize: %I64u\n", WriteOffset, StreamSize);

    // Are we trying to write beyond the end of the stream?
    if (WriteOffset + Length > StreamSize)
    {
        // is increasing the stream size allowed?
        if (!(Fcb->Flags & FCB_IS_VOLUME) &&
            !(IrpFlags & IRP_PAGING_IO))
        {
            LARGE_INTEGER DataSize;

            DataSize.QuadPart = WriteOffset + Length;

            /* Reserve room past the new end, so the appends that follow fit
             * without touching the bitmap or the run list. Cleanup gives back
             * what's left over. */
            if (DataContext->pRecord->IsNonResident &&
                !NtfsAttributeHasUnits(DataContext) &&
                (ULONGLONG)DataSize.QuadPart > DataContext->pRecord->NonResident.AllocatedSize)
            {
                ULONGLONG Ahead;

                Ahead = min(max(DataSize.QuadPart / 4, NTFS_GROW_AHEAD_MIN), NTFS_GROW_AHEAD_MAX);
                Status = NtfsExtendAllocation(DeviceExt,
                                              DataContext,
                                              AttributeOffset,
                                              Holder,
                                              ROUND_UP(DataSize.QuadPart + Ahead, DeviceExt->NtfsInfo.BytesPerCluster));
                if (!NT_SUCCESS(Status))
                {
                    /* Not fatal; SetAttributeDataLength() still allocates what's needed */
                    DPRINT("Couldn't reserve ahead of %wS (Status %lx)\n", Fcb->ObjectName, Status);
                }
            }

            // set the attribute data length
            Status = SetAttributeDataLength(FileObject, Fcb, DataContext, AttributeOffset, Holder, &DataSize);

            if (!NT_SUCCESS(Status))
            {
                ReleaseAttributeContext(DataContext);
                NtfsReleaseAttributeHolder(DeviceExt, FileRecord, Holder);
                ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
                *LengthWritten = 0;
                return Status;
            }

            /* Defer NtfsUpdateDuplicatedInformation until after InitializedSize
             * is updated so both updates share a single UpdateFileRecord when
             * the attribute lives in the base record. */
            NeedDuplicatedSizeUpdate = TRUE;
        }
        else if (IrpFlags & IRP_PAGING_IO)
        {
            /* Mm flushes whole pages, so a file's last page routinely reaches
             * past its end. A paging write must not change the file size, so
             * clamp instead of failing - refusing it would lose the valid
             * bytes before the end too. */
            if (WriteOffset >= StreamSize)
            {
                DPRINT("Paging write entirely past the end of the stream; nothing to do\n");

                ReleaseAttributeContext(DataContext);
                NtfsReleaseAttributeHolder(DeviceExt, FileRecord, Holder);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
                *LengthWritten = Length;
                return STATUS_SUCCESS;
            }

            DPRINT("Clamping paging write of %lu bytes at %I64u to stream size %I64u\n",
                   Length, WriteOffset, StreamSize);

            RequestedLength = Length;
            Length = (ULONG)(StreamSize - WriteOffset);
        }
        else
        {
            /* The volume stream is the size of the volume and cannot grow */
            ReleaseAttributeContext(DataContext);
            NtfsReleaseAttributeHolder(DeviceExt, FileRecord, Holder);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
            *LengthWritten = 0;
            return STATUS_ACCESS_DENIED;
        }
    }

    DPRINT("Length: %lu\tWriteOffset: %I64u\tStreamSize: %I64u\n", Length, WriteOffset, StreamSize);

    /* What lies between the valid data and the write reads as zeros once the
     * write moves the valid data length past it, so it has to be zeros on
     * disk first: the clusters may hold anything (Windows NTFS zeroes it the
     * same way, which is what SetFileValidData skips). */
    if (WriteOffset > Initialized && !(Fcb->Flags & FCB_IS_VOLUME))
    {
        ULONGLONG ZeroEnd = WriteOffset;

        /* The zeros go through the cache of the volume stream, and the
         * modified page writer lives on the last free pages: a large gap would
         * use them up. It gets there step by step, and the cache can be
         * trimmed in between. By then the pages in the gap may be written too. */
        if (IoGetTopLevelIrp() == (PIRP)FSRTL_MOD_WRITE_TOP_LEVEL_IRP &&
            WriteOffset - Initialized > NTFS_PAGER_ZERO_LENGTH)
        {
            ASSERT(IrpFlags & IRP_PAGING_IO);
            ZeroEnd = Initialized + NTFS_PAGER_ZERO_LENGTH;
        }

        Status = NtfsZeroStreamRange(DeviceExt, DataContext, AttributeOffset, Holder, Initialized, ZeroEnd);
        if (NT_SUCCESS(Status) && ZeroEnd != WriteOffset)
        {
            Status = NtfsSetInitializedSize(DeviceExt, DataContext, FileRecord, Holder, &AttributeOffset,
                                            ZeroEnd, FALSE);
            if (NT_SUCCESS(Status))
            {
                Fcb->RFCB.ValidDataLength.QuadPart = ZeroEnd;
                Status = STATUS_RETRY;
            }
        }
        if (!NT_SUCCESS(Status))
        {
            if (NeedDuplicatedSizeUpdate)
            {
                if (Holder != FileRecord)
                    (VOID)ReadFileRecord(DeviceExt, Fcb->MFTIndex, FileRecord);
                (VOID)NtfsUpdateDuplicatedInformation(Fcb->Vcb,
                                                      FileRecord,
                                                      Fcb->MFTIndex,
                                                      NTFS_FILENAME_UPDATE_SIZES,
                                                      CaseSensitive);
            }
            ReleaseAttributeContext(DataContext);
            NtfsReleaseAttributeHolder(DeviceExt, FileRecord, Holder);
            ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
            *LengthWritten = 0;
            return Status;
        }
    }

    // Write the data to the attribute
    /* Buffer is the system mapping of this IRP's MDL, so hand the IRP down too
     * and let the run layer borrow it instead of locking these pages twice,
     * which the paging path forbids */
    if (NtfsAttributeIsCompressed(DataContext))
    {
        /* A compressed stream is written unit by unit */
        Status = NtfsWriteCompressed(DeviceExt, DataContext, AttributeOffset, Holder, WriteOffset, Buffer, Length);
        if (NT_SUCCESS(Status))
            *LengthWritten = Length;
    }
    else
    {
        Status = WriteAttributeFromIrp(DeviceExt, DataContext, WriteOffset, Buffer, Length, LengthWritten, Holder, Irp);
    }

    // Did the write fail?
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Write failure!\n");
        if (NeedDuplicatedSizeUpdate)
        {
            if (Holder != FileRecord)
                (VOID)ReadFileRecord(DeviceExt, Fcb->MFTIndex, FileRecord);
            (VOID)NtfsUpdateDuplicatedInformation(Fcb->Vcb,
                                                  FileRecord,
                                                  Fcb->MFTIndex,
                                                  NTFS_FILENAME_UPDATE_SIZES,
                                                  CaseSensitive);
        }
        ReleaseAttributeContext(DataContext);
        NtfsReleaseAttributeHolder(DeviceExt, FileRecord, Holder);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);

        return Status;
    }

    // This should never happen:
    if (*LengthWritten != Length)
    {
        DPRINT1("\a\tNTFS DRIVER ERROR: length written (%lu) differs from requested (%lu), but no error was indicated!\n",
            *LengthWritten, Length);
        Status = STATUS_UNEXPECTED_IO_ERROR;
    }

    /* A dirty mapped page initializes data just as an ordinary write does.
     * Persist that boundary before the section's final reference is dropped. */
    if (NT_SUCCESS(Status) &&
        WriteOffset + Length > (ULONGLONG)Fcb->RFCB.ValidDataLength.QuadPart)
    {
        if (DataContext->pRecord->IsNonResident)
        {
            Status = NtfsSetInitializedSize(DeviceExt, DataContext, FileRecord, Holder, &AttributeOffset,
                                            WriteOffset + Length, NeedDuplicatedSizeUpdate);
        }
        if (NT_SUCCESS(Status))
        {
            Fcb->RFCB.ValidDataLength.QuadPart = WriteOffset + Length;
            /* A paging write may be Cc's own flush. Do not call back into
             * the cache manager from its writeback path. */
            if (!(IrpFlags & IRP_PAGING_IO) &&
                (FileObject->PrivateCacheMap != NULL ||
                 Fcb->SectionObjectPointers.SharedCacheMap != NULL))
            {
                CcSetFileSizes(FileObject, (PCC_FILE_SIZES)&Fcb->RFCB.AllocationSize);
            }
        }
    }

    if (NeedDuplicatedSizeUpdate)
    {
        NTSTATUS DupStatus = STATUS_SUCCESS;

        /* Growing a stream in an extension record can rewrite the base record's
         * $ATTRIBUTE_LIST (extents); the copy here must not undo that */
        if (Holder != FileRecord)
            DupStatus = ReadFileRecord(DeviceExt, Fcb->MFTIndex, FileRecord);
        if (NT_SUCCESS(DupStatus))
            DupStatus = NtfsUpdateDuplicatedInformation(Fcb->Vcb,
                                                        FileRecord,
                                                        Fcb->MFTIndex,
                                                        NTFS_FILENAME_UPDATE_SIZES,
                                                        CaseSensitive);
        if (NT_SUCCESS(Status))
            Status = DupStatus;
    }

    // A clamped paging write stored all the stream had room for, so as far as
    // Mm is concerned the whole page is done
    if (RequestedLength != 0 && NT_SUCCESS(Status))
        *LengthWritten = RequestedLength;

    ReleaseAttributeContext(DataContext);
    NtfsReleaseAttributeHolder(DeviceExt, FileRecord, Holder);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);

    return Status;
}

/* After the last other hard link is unlinked, sizes and clean private pages
 * may describe an older version written through that other path. Refresh both
 * before returning this FCB to the regular file cache path. */
static
NTSTATUS
NtfsRefreshDataCache(PDEVICE_EXTENSION Vcb, PFILE_OBJECT FileObject)
{
    PNTFS_FCB Fcb = FileObject->FsContext;
    PFILE_RECORD_HEADER Record;
    PNTFS_ATTR_CONTEXT Context = NULL;
    NTSTATUS Status;
    ULONG Generation = Fcb->CacheGeneration;

    NtfsInvalidateCachedDataContext(Fcb);
    Status = NtfsFlushFileCache(FileObject, TRUE);
    if (!NT_SUCCESS(Status))
        return Status;
    Record = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (Record == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = ReadFileRecord(Vcb, Fcb->MFTIndex, Record);
    if (NT_SUCCESS(Status))
        Status = FindAttribute(Vcb, Record, AttributeData, Fcb->Stream, wcslen(Fcb->Stream), &Context, NULL);
    if (NT_SUCCESS(Status))
    {
        Fcb->RFCB.FileSize.QuadPart = AttributeDataLength(Context->pRecord);
        Fcb->RFCB.AllocationSize.QuadPart = Context->pRecord->IsNonResident ?
                                          Context->pRecord->NonResident.AllocatedSize :
                                          Context->pRecord->Resident.ValueLength;
        Fcb->RFCB.ValidDataLength.QuadPart = Context->pRecord->IsNonResident ?
            min(Context->pRecord->NonResident.InitializedSize, Fcb->RFCB.FileSize.QuadPart) :
            Fcb->RFCB.FileSize.QuadPart;
        CcSetFileSizes(FileObject, (PCC_FILE_SIZES)&Fcb->RFCB.AllocationSize);
        Fcb->DataCacheGeneration = Generation;
        ReleaseAttributeContext(Context);
    }
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Record);
    return Status;
}

/* Preserve our cached-write path. Flush each copy before reporting completion, as on the source branch; the
 * volume cache still coalesces the resulting data and metadata writes. */
static
NTSTATUS
NtfsCachedWriteFile(PDEVICE_EXTENSION Vcb,
                    PFILE_OBJECT FileObject,
                    PUCHAR Buffer,
                    LARGE_INTEGER Offset,
                    ULONG Length,
                    BOOLEAN CaseSensitive,
                    PULONG Written)
{
    PNTFS_FCB Fcb = FileObject->FsContext;
    LARGE_INTEGER End;
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status = STATUS_SUCCESS;

    /* The caller holds the main resource exclusive. Sizes change under the
     * paging resource too, so the modified page writer, which holds only
     * that, sees them stable. */
    ASSERT(ExIsResourceAcquiredExclusiveLite(&Fcb->MainResource));
    ASSERT(!ExIsResourceAcquiredSharedLite(&Fcb->PagingIoResource));
    *Written = 0;
    End.QuadPart = Offset.QuadPart + Length;
    if (Fcb->DataCacheGeneration != Fcb->CacheGeneration ||
        End.QuadPart > Fcb->RFCB.FileSize.QuadPart)
    {
        ExAcquireResourceExclusiveLite(&Fcb->PagingIoResource, TRUE);
        if (Fcb->DataCacheGeneration != Fcb->CacheGeneration)
            Status = NtfsRefreshDataCache(Vcb, FileObject);
        if (NT_SUCCESS(Status) && End.QuadPart > Fcb->RFCB.FileSize.QuadPart)
            Status = NtfsSetEndOfFile(Fcb, FileObject, Vcb, 0, CaseSensitive, &End);
        ExReleaseResourceLite(&Fcb->PagingIoResource);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    _SEH2_TRY
    {
        if (FileObject->PrivateCacheMap == NULL)
        {
            CcInitializeCacheMap(FileObject, (PCC_FILE_SIZES)&Fcb->RFCB.AllocationSize,
                                 FALSE, &NtfsGlobalData->CacheMgrCallbacks, Fcb);
        }
        if (!CcCopyWrite(FileObject, &Offset, Length, TRUE, Buffer))
            Status = STATUS_CANT_WAIT;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
        return Status;

    CcFlushCache(FileObject->SectionObjectPointer, &Offset, Length, &IoStatus);
    if (!NT_SUCCESS(IoStatus.Status))
        return IoStatus.Status;

    if (End.QuadPart > Fcb->RFCB.ValidDataLength.QuadPart)
    {
        ExAcquireResourceExclusiveLite(&Fcb->PagingIoResource, TRUE);
        if (End.QuadPart > Fcb->RFCB.ValidDataLength.QuadPart)
            Status = NtfsSetValidDataLength(Vcb, Fcb, FileObject, End.QuadPart, NULL);
        ExReleaseResourceLite(&Fcb->PagingIoResource);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    *Written = Length;
    return STATUS_SUCCESS;
}

/**
* @name NtfsWrite
* @implemented
*
* Handles IRP_MJ_WRITE I/O Request Packets for NTFS. This code borrows a lot from
* VfatWrite, and needs a lot of cleaning up. It also needs a lot more of the code
* from VfatWrite integrated.
*
* @param IrpContext
* Points to an NTFS_IRP_CONTEXT which describes the write
*
* @return
* STATUS_SUCCESS if successful,
* STATUS_INSUFFICIENT_RESOURCES if an allocation failed,
* STATUS_INVALID_DEVICE_REQUEST if called on the main device object,
* STATUS_NOT_IMPLEMENTED or STATUS_ACCESS_DENIED if a required feature isn't implemented.
* STATUS_PARTIAL_COPY, STATUS_UNSUCCESSFUL, or STATUS_OBJECT_NAME_NOT_FOUND if NtfsWriteFile() fails.
*
* @remarks Called by NtfsDispatch() in response to an IRP_MJ_WRITE request. Page files are not implemented.
* Support for large files (>4gb) is not implemented. Cached writes, file locks, transactions, etc - not implemented.
*
*/
NTSTATUS
NtfsWrite(PNTFS_IRP_CONTEXT IrpContext)
{
    PNTFS_FCB Fcb;
    PERESOURCE Resource = NULL;
    LARGE_INTEGER ByteOffset;
    PUCHAR Buffer;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Length = 0;
    ULONG ReturnedWriteLength = 0;
    ULONG NotifyFilter = 0;
    PDEVICE_OBJECT DeviceObject = NULL;
    PDEVICE_EXTENSION DeviceExt = NULL;
    PFILE_OBJECT FileObject = NULL;
    PIRP Irp = NULL;
    ULONG BytesPerSector;
    BOOLEAN PagingResourceAcquired = FALSE;
    BOOLEAN StreamAcquired = FALSE;
    BOOLEAN Append = FALSE;
    BOOLEAN UseDataCache;

    DPRINT("NtfsWrite(IrpContext %p)\n", IrpContext);
    ASSERT(IrpContext);

    // get the I/O request packet
    Irp = IrpContext->Irp;

    // This request is not allowed on the main device object
    if (IrpContext->DeviceObject == NtfsGlobalData->DeviceObject)
    {
        DPRINT1("\t\t\t\tNtfsWrite is called with the main device object.\n");

        Irp->IoStatus.Information = 0;
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    // get the File control block
    Fcb = (PNTFS_FCB)IrpContext->FileObject->FsContext;
    ASSERT(Fcb);

    DPRINT("About to write %wS\n", Fcb->ObjectName);
    DPRINT("NTFS Version: %d.%d\n", Fcb->Vcb->NtfsInfo.MajorVersion, Fcb->Vcb->NtfsInfo.MinorVersion);

    // setup some more locals
    FileObject = IrpContext->FileObject;
    DeviceObject = IrpContext->DeviceObject;
    DeviceExt = DeviceObject->DeviceExtension;
    BytesPerSector = DeviceExt->StorageDevice->SectorSize;
    Length = IrpContext->Stack->Parameters.Write.Length;

    // get the file offset we'll be writing to
    ByteOffset = IrpContext->Stack->Parameters.Write.ByteOffset;
    if (ByteOffset.u.LowPart == FILE_WRITE_TO_END_OF_FILE &&
        ByteOffset.u.HighPart == -1)
    {
        ByteOffset.QuadPart = Fcb->RFCB.FileSize.QuadPart;
        Append = TRUE;
    }

    DPRINT("ByteOffset: %I64u\tLength: %lu\tBytes per sector: %lu\n", ByteOffset.QuadPart,
        Length, BytesPerSector);

    // Is this a non-cached write? A non-buffered write?
    if (IrpContext->Irp->Flags & (IRP_PAGING_IO | IRP_NOCACHE) || (Fcb->Flags & FCB_IS_VOLUME) ||
        IrpContext->FileObject->Flags & FILE_NO_INTERMEDIATE_BUFFERING)
    {
        // non-cached and non-buffered writes must be sector aligned
        if (ByteOffset.QuadPart % BytesPerSector != 0 || Length % BytesPerSector != 0)
        {
            DPRINT1("Non-cached writes and non-buffered writes must be sector aligned!\n");
            return STATUS_INVALID_PARAMETER;
        }
    }

    /* A zero length write is a valid no-op */
    if (Length == 0)
    {
        // FIXME: Update last write time
        IrpContext->Irp->IoStatus.Information = 0;
        return STATUS_SUCCESS;
    }

    /* Is this an async request to a file? Serving a write means reading the
     * file record, walking its attributes and possibly growing the allocation,
     * all of it blocking metadata I/O, so post it to a worker thread which
     * runs the same path with IRPCONTEXT_CANWAIT set. Lock the user buffer
     * here, while we're still in the requesting thread's address space. */
    if (!(IrpContext->Flags & IRPCONTEXT_CANWAIT) && !(Fcb->Flags & FCB_IS_VOLUME) &&
        !(Irp->Flags & IRP_PAGING_IO) && !(Fcb->Flags & FCB_IS_VOLUME_STREAM) &&
        ByteOffset.QuadPart + Length > Fcb->RFCB.FileSize.QuadPart)
    {
        /* Like Windows (and FastFat), a write that extends the file is
         * served synchronously in the caller even on an asynchronous handle:
         * NtWriteFile still returns STATUS_PENDING, but with the IOSB already
         * written and the event signaled (ntdll:file 767-769, #1432). */
        IrpContext->Flags |= IRPCONTEXT_CANWAIT | IRPCONTEXT_RETURN_PENDING;
    }
    else if (!(IrpContext->Flags & IRPCONTEXT_CANWAIT) && !(Fcb->Flags & FCB_IS_VOLUME))
    {
        Status = NtfsLockUserBuffer(Irp, Length, IoReadAccess);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Unable to lock user buffer!\n");
            return Status;
        }

        return NtfsMarkIrpContextForQueue(IrpContext);
    }

    // get the Resource
    if (Fcb->Flags & FCB_IS_VOLUME_STREAM)
    {
        Resource = &Fcb->PagingIoResource;
    }
    else if (Fcb->Flags & FCB_IS_VOLUME)
    {
        Resource = &DeviceExt->DirResource;
    }
    else if (IrpContext->Irp->Flags & IRP_PAGING_IO)
    {
        Resource = &Fcb->PagingIoResource;
    }
    else
    {
        Resource = &Fcb->MainResource;
    }

    if ((Irp->Flags & IRP_PAGING_IO) && Fcb->PagingFileContext != NULL)
        return NtfsPagingFileIo(DeviceExt, Fcb, Irp, TRUE, ByteOffset.QuadPart, Length);

    /* A paging write issued by the modified page writer, the lazy writer or
     * a flush runs under the paging resource its issuer already holds;
     * recurse in that mode. The modified page writer holds it shared only
     * for a write that leaves the file record alone. */
    if (Resource == &Fcb->PagingIoResource && ExIsResourceAcquiredSharedLite(Resource))
    {
        ExAcquireResourceSharedLite(Resource, TRUE);
    }
    /* The modified page writer must not wait for a file, as in
     * NtfsAcquireForModWrite: who has it may be waiting for a page, and there
     * are none until the writer goes on. It comes back for this one later.
     * The volume stream is another matter: what is written to it from here is
     * part of writing the file, which already began. */
    else if (!ExAcquireResourceExclusiveLite(Resource,
                                             BooleanFlagOn(IrpContext->Flags, IRPCONTEXT_CANWAIT) &&
                                             !((Irp->Flags & IRP_PAGING_IO) && !(Fcb->Flags & FCB_IS_VOLUME_STREAM) &&
                                               IoGetTopLevelIrp() == (PIRP)FSRTL_MOD_WRITE_TOP_LEVEL_IRP)))
    {
        return STATUS_CANT_WAIT;
    }

    if (Resource == &Fcb->MainResource)
    {
        NtfsAcquireStream(Fcb);
        StreamAcquired = TRUE;

        /* The end of the file may have moved while this write waited for its turn */
        if (Append && ByteOffset.QuadPart != Fcb->RFCB.FileSize.QuadPart)
        {
            ByteOffset.QuadPart = Fcb->RFCB.FileSize.QuadPart;
            if (((Irp->Flags & IRP_NOCACHE) || (FileObject->Flags & FILE_NO_INTERMEDIATE_BUFFERING)) &&
                ByteOffset.QuadPart % BytesPerSector != 0)
            {
                NtfsReleaseStream(Fcb);
                ExReleaseResourceLite(Resource);
                return STATUS_INVALID_PARAMETER;
            }
        }
    }

    /* Like Windows, a paging write from the end of the file on writes
     * nothing: Mm flushes whole pages, and the pages of a file deleted under
     * its view (cleanup leaves it no size) have nowhere to go */
    if ((Irp->Flags & IRP_PAGING_IO) &&
        !(Fcb->Flags & (FCB_IS_VOLUME | FCB_IS_VOLUME_STREAM)) &&
        ByteOffset.QuadPart >= Fcb->RFCB.FileSize.QuadPart)
    {
        if (StreamAcquired)
            NtfsReleaseStream(Fcb);
        ExReleaseResourceLite(Resource);
        Irp->IoStatus.Information = Length;
        return STATUS_SUCCESS;
    }

    UseDataCache = !(Fcb->Flags & (FCB_IS_VOLUME | FCB_IS_VOLUME_STREAM)) &&
                   !NtfsFCBIsDirectory(Fcb) &&
                   NtfsUseDataCache(Fcb, FileObject, Irp);

    /* A cached write holds the main resource only, as reads do, and takes the
     * paging resource around the size changes it makes. Holding it while the
     * copy waits for memory would keep the modified page writer from the
     * file's pages. A non-cached write changes sizes as it goes. */
    if (Resource == &Fcb->MainResource && !UseDataCache)
    {
        ExAcquireResourceExclusiveLite(&Fcb->PagingIoResource, TRUE);
        PagingResourceAcquired = TRUE;
    }

    /* A directory has no data stream and no byte-range locks; it is
     * refused below. */
    if (!(Fcb->Flags & (FCB_IS_VOLUME | FCB_IS_VOLUME_STREAM)) &&
        !NtfsFCBIsDirectory(Fcb) &&
        !NtfsCheckFileLock(Fcb, Irp, &ByteOffset, Length, TRUE))
    {
        if (PagingResourceAcquired)
            ExReleaseResourceLite(&Fcb->PagingIoResource);
        if (StreamAcquired)
            NtfsReleaseStream(Fcb);
        ExReleaseResourceLite(Resource);
        Irp->IoStatus.Information = 0;
        return STATUS_FILE_LOCK_CONFLICT;
    }

    // get the buffer of data the user is trying to write
    Buffer = NtfsGetUserBuffer(Irp, BooleanFlagOn(Irp->Flags, IRP_PAGING_IO));
    ASSERT(Buffer);

    // lock the buffer
    Status = NtfsLockUserBuffer(Irp, Length, IoReadAccess);

    // were we unable to lock the buffer?
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Unable to lock user buffer!\n");

        if (PagingResourceAcquired)
            ExReleaseResourceLite(&Fcb->PagingIoResource);
        if (StreamAcquired)
            NtfsReleaseStream(Fcb);
        ExReleaseResourceLite(Resource);
        return Status;
    }

    DPRINT("Existing File Size(Fcb->RFCB.FileSize.QuadPart): %I64u\n", Fcb->RFCB.FileSize.QuadPart);
    DPRINT("About to write the data. Length: %lu\n", Length);

    /* See NtfsRead() */
    if ((DeviceExt->Flags & VCB_VOLUME_DISMOUNTED) &&
        !(Fcb->Flags & FCB_IS_VOLUME))
    {
        if (PagingResourceAcquired)
            ExReleaseResourceLite(&Fcb->PagingIoResource);
        if (StreamAcquired)
            NtfsReleaseStream(Fcb);
        ExReleaseResourceLite(Resource);
        Irp->IoStatus.Information = 0;
        return STATUS_VOLUME_DISMOUNTED;
    }

    // write the file
    if (Fcb->Flags & (FCB_IS_VOLUME | FCB_IS_VOLUME_STREAM))
    {
        /* Raw access to the partition, including after a dismount. */
        Status = NtfsReadWriteVolume(DeviceExt,
                                     IRP_MJ_WRITE,
                                     Buffer,
                                     Length,
                                     ByteOffset.QuadPart,
                                     Irp,
                                     &ReturnedWriteLength);
    }
    else if (NtfsFCBIsDirectory(Fcb))
    {
        /* A directory has no data stream to write */
        if (PagingResourceAcquired)
            ExReleaseResourceLite(&Fcb->PagingIoResource);
        if (StreamAcquired)
            NtfsReleaseStream(Fcb);
        ExReleaseResourceLite(Resource);
        Irp->IoStatus.Information = 0;
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    else
    {
        LONGLONG OldSize = Fcb->RFCB.FileSize.QuadPart;

        Status = NtfsCheckQuotaGrowth(IrpContext);
        if (!NT_SUCCESS(Status))
            goto WriteDone;

        if (UseDataCache)
        {
            Status = NtfsCachedWriteFile(DeviceExt, FileObject, Buffer, ByteOffset, Length,
                                         BooleanFlagOn(IrpContext->Stack->Flags, SL_CASE_SENSITIVE),
                                         &ReturnedWriteLength);
        }
        else
        {
            /* Direct writes must invalidate the file cache after flushing it.
             * Paging writes are themselves that flush, and must never purge. */
            if (!(Irp->Flags & IRP_PAGING_IO) &&
                (Fcb->SectionObjectPointers.SharedCacheMap != NULL ||
                 Fcb->SectionObjectPointers.DataSectionObject != NULL))
            {
                IO_STATUS_BLOCK IoStatus;
                CcFlushCache(FileObject->SectionObjectPointer, NULL, 0, &IoStatus);
                Status = IoStatus.Status;
                if (NT_SUCCESS(Status))
                    CcPurgeCacheSection(FileObject->SectionObjectPointer, NULL, 0, FALSE);
            }
            if (NT_SUCCESS(Status))
            {
                Status = NtfsWriteFile(DeviceExt, FileObject, Buffer, Length,
                                       ByteOffset.QuadPart, Irp->Flags,
                                       BooleanFlagOn(IrpContext->Stack->Flags, SL_CASE_SENSITIVE),
                                       Irp, &ReturnedWriteLength);
            }
        }

        /* Paging I/O only writes back what a write already told the journal about */
        if (NT_SUCCESS(Status) && !(Irp->Flags & IRP_PAGING_IO) && ReturnedWriteLength != 0)
        {
            NotifyFilter = FILE_NOTIFY_CHANGE_LAST_WRITE;
            if (Fcb->RFCB.FileSize.QuadPart != OldSize)
                NotifyFilter |= FILE_NOTIFY_CHANGE_SIZE;
            NtfsPostUsnChange(DeviceExt,
                              Fcb,
                              NtfsUsnDataReason(Fcb,
                                                ByteOffset.QuadPart + ReturnedWriteLength > OldSize ?
                                                USN_REASON_DATA_EXTEND : USN_REASON_DATA_OVERWRITE));
        }
    }

WriteDone:
    IrpContext->Irp->IoStatus.Status = Status;

    // was the write successful?
    if (NT_SUCCESS(Status))
    {
        if ((FileObject->Flags & FO_SYNCHRONOUS_IO) && !(IrpContext->Irp->Flags & IRP_PAGING_IO))
        {
            // advance the file pointer
            FileObject->CurrentByteOffset.QuadPart = ByteOffset.QuadPart + ReturnedWriteLength;
        }

        IrpContext->PriorityBoost = IO_DISK_INCREMENT;
    }
    else
    {
        if (Status != STATUS_RETRY)
            DPRINT1("Write not Succesful!\tReturned length: %lu\n", ReturnedWriteLength);
    }

    Irp->IoStatus.Information = ReturnedWriteLength;

    // Note: We leave the user buffer that we locked alone, it's up to the I/O manager to unlock and free it

    if (PagingResourceAcquired)
        ExReleaseResourceLite(&Fcb->PagingIoResource);
    if (StreamAcquired)
        NtfsReleaseStream(Fcb);
    ExReleaseResourceLite(Resource);

    if (NotifyFilter != 0)
        NtfsReportDataChange(Fcb, NotifyFilter);

    if (NT_SUCCESS(Status) && !(Irp->Flags & IRP_PAGING_IO) && ReturnedWriteLength != 0)
    {
        FileObject->Flags |= FO_FILE_MODIFIED;
        /* The cached path has already flushed the written range of the file
         * into the volume stream, and the direct path wrote it there. */
        if (!(Fcb->Flags & (FCB_IS_VOLUME | FCB_IS_VOLUME_STREAM)) &&
            ((FileObject->Flags & FO_WRITE_THROUGH) || (Irp->Flags & IRP_NOCACHE)))
        {
            Status = NtfsWriteThroughRange(DeviceExt,
                                           Fcb,
                                           ByteOffset.QuadPart,
                                           ReturnedWriteLength,
                                           BooleanFlagOn(FileObject->Flags, FO_WRITE_THROUGH));
            if (!NT_SUCCESS(Status))
            {
                Irp->IoStatus.Information = 0;
                if (FileObject->Flags & FO_SYNCHRONOUS_IO)
                    FileObject->CurrentByteOffset = ByteOffset;
            }
        }
        else if (FileObject->Flags & FO_WRITE_THROUGH)
        {
            Status = NtfsFlushVolumeStream(DeviceExt);
        }
    }
    return Status;
}

/* EOF */
