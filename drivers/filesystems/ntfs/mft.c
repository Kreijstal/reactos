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
 * FILE:             drivers/filesystem/ntfs/mft.c
 * PURPOSE:          NTFS filesystem driver
 * PROGRAMMERS:      Eric Kohl
 *                   Valentin Verkhovsky
 *                   Pierre Schweitzer (pierre@reactos.org)
 *                   Hervé Poussineau (hpoussin@reactos.org)
 *                   Trevor Thompson
 */

/* INCLUDES *****************************************************************/

#include "ntfs.h"
#include "lfswrite.h"
#include <ntintsafe.h>

#define NDEBUG
#include <debug.h>

/* FUNCTIONS ****************************************************************/

PNTFS_ATTR_CONTEXT
PrepareAttributeContext(PNTFS_ATTR_RECORD AttrRecord)
{
    PNTFS_ATTR_CONTEXT Context;

    Context = ExAllocateFromNPagedLookasideList(&NtfsGlobalData->AttrCtxtLookasideList);
    if(!Context)
    {
        DPRINT1("Error: Unable to allocate memory for context!\n");
        return NULL;
    }

    Context->DirectIo = FALSE;
    Context->FirstExtentEnd = 0;

    // Allocate memory for a copy of the attribute
    Context->pRecord = ExAllocatePoolWithTag(NonPagedPool, AttrRecord->Length, TAG_NTFS);
    if(!Context->pRecord)
    {
        DPRINT1("Error: Unable to allocate memory for attribute record!\n");
        ExFreeToNPagedLookasideList(&NtfsGlobalData->AttrCtxtLookasideList, Context);
        return NULL;
    }

    // Copy the attribute
    RtlCopyMemory(Context->pRecord, AttrRecord, AttrRecord->Length);

    if (AttrRecord->IsNonResident)
    {
        LONGLONG DataRunOffset;
        ULONGLONG DataRunLength;
        /* An extent's runs map its VCNs from its LowestVCN on */
        ULONGLONG NextVBN = AttrRecord->NonResident.LowestVCN;
        BOOLEAN IsSparse;
        PUCHAR DataRun = (PUCHAR)((ULONG_PTR)Context->pRecord + Context->pRecord->NonResident.MappingPairsOffset);

        // Convert the data runs to a map control block. This also checks
        // that they lie within the attribute, before anything decodes them.
        if (!NT_SUCCESS(ConvertDataRunsToLargeMCB(DataRun,
                                                  (PUCHAR)Context->pRecord + Context->pRecord->Length,
                                                  &Context->DataRunsMCB,
                                                  &NextVBN)))
        {
            DPRINT1("Unable to convert data runs to MCB!\n");
            ExFreePoolWithTag(Context->pRecord, TAG_NTFS);
            ExFreeToNPagedLookasideList(&NtfsGlobalData->AttrCtxtLookasideList, Context);
            return NULL;
        }

        Context->CacheRun = DataRun;
        Context->CacheRunOffset = 0;
        Context->CacheRun = DecodeRun(Context->CacheRun, &DataRunOffset, &DataRunLength, &IsSparse);
        Context->CacheRunLength = DataRunLength;
        if (!IsSparse)
        {
            /* Normal run. */
            Context->CacheRunStartLCN =
            Context->CacheRunLastLCN = DataRunOffset;
        }
        else
        {
            /* Sparse run. */
            Context->CacheRunStartLCN = -1;
            Context->CacheRunLastLCN = 0;
        }
        Context->CacheRunCurrentOffset = 0;
    }

    return Context;
}


VOID
ReleaseAttributeContext(PNTFS_ATTR_CONTEXT Context)
{
    if (Context->pRecord)
    {
        if (Context->pRecord->IsNonResident)
        {
            FsRtlUninitializeLargeMcb(&Context->DataRunsMCB);
        }

        ExFreePoolWithTag(Context->pRecord, TAG_NTFS);
    }

    ExFreeToNPagedLookasideList(&NtfsGlobalData->AttrCtxtLookasideList, Context);
}


/**
* @name NtfsAttributeNamesEqual
*
* Attribute names, stream names among them, compare without regard to case, the way
* NTFS folds it.
*/
BOOLEAN
NtfsAttributeNamesEqual(
    _In_ PDEVICE_EXTENSION Vcb,
    _In_ PCWSTR Name1,
    _In_ PCWSTR Name2,
    _In_ ULONG Length)
{
    ULONG i;

    for (i = 0; i < Length; i++)
    {
        if (NtfsUpcaseChar(Vcb, Name1[i]) != NtfsUpcaseChar(Vcb, Name2[i]))
            return FALSE;
    }

    return TRUE;
}

/* The attribute a list entry names, in the extension record that holds it */
static
NTSTATUS
NtfsFindListedAttribute(PDEVICE_EXTENSION Vcb,
                        PFILE_RECORD_HEADER Record,
                        PNTFS_ATTRIBUTE_LIST_ITEM Item,
                        PNTFS_ATTR_CONTEXT *AttrCtx,
                        PULONG Offset)
{
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Record->AttributeOffset);
    PNTFS_ATTR_RECORD End = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Record->BytesInUse);

    while (Attribute < End && Attribute->Type != AttributeEnd && Attribute->Length != 0)
    {
        if (Attribute->Type == Item->Type && Attribute->Instance == Item->Instance)
        {
            *AttrCtx = PrepareAttributeContext(Attribute);
            if (*AttrCtx == NULL)
                return STATUS_INSUFFICIENT_RESOURCES;

            (*AttrCtx)->FileMFTIndex = Record->MFTRecordNumber;
            if (Offset != NULL)
                *Offset = (ULONG)((ULONG_PTR)Attribute - (ULONG_PTR)Record);
            return STATUS_SUCCESS;
        }

        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Attribute + Attribute->Length);
    }

    DPRINT("Record %I64u lacks the attribute its list entry names\n", Record->MFTRecordNumber);
    return STATUS_FILE_CORRUPT_ERROR;
}

/* A context found through a base record also maps the extents that follow the first one */
static
NTSTATUS
NtfsFindAttributeExtents(PDEVICE_EXTENSION Vcb,
                         PFILE_RECORD_HEADER MftRecord,
                         PNTFS_ATTR_CONTEXT *AttrCtx)
{
    NTSTATUS Status;

    if (MftRecord->BaseFileRecord != 0)
        return STATUS_SUCCESS;

    Status = NtfsLoadAttributeExtents(Vcb, MftRecord, *AttrCtx);
    if (!NT_SUCCESS(Status))
    {
        ReleaseAttributeContext(*AttrCtx);
        *AttrCtx = NULL;
    }

    return Status;
}

/**
* @name FindAttribute
* @implemented
*
* Searches a file record for an attribute matching the given type and name.
*
* @param Offset
* Optional pointer to a ULONG that will receive the offset of the found attribute
* from the beginning of the record. Can be set to NULL.
*/
NTSTATUS
FindAttribute(PDEVICE_EXTENSION Vcb,
              PFILE_RECORD_HEADER MftRecord,
              ULONG Type,
              PCWSTR Name,
              ULONG NameLength,
              PNTFS_ATTR_CONTEXT * AttrCtx,
              PULONG Offset)
{
    BOOLEAN Found;
    NTSTATUS Status;
    FIND_ATTR_CONTXT Context;
    PNTFS_ATTR_RECORD Attribute;
    PNTFS_ATTRIBUTE_LIST_ITEM AttrListItem;

    DPRINT("FindAttribute(%p, %p, 0x%x, %S, %lu, %p, %p)\n", Vcb, MftRecord, Type, Name, NameLength, AttrCtx, Offset);

    Found = FALSE;
    Status = FindFirstAttribute(&Context, Vcb, MftRecord, FALSE, &Attribute);
    while (NT_SUCCESS(Status))
    {
        /* Of an attribute split into extents, the first one stands for it */
        if (Attribute->Type == Type && Attribute->NameLength == NameLength &&
            (!Attribute->IsNonResident || Attribute->NonResident.LowestVCN == 0))
        {
            if (NameLength != 0)
            {
                PWCHAR AttrName;

                AttrName = (PWCHAR)((PCHAR)Attribute + Attribute->NameOffset);
                DPRINT("%.*S, %.*S\n", Attribute->NameLength, AttrName, NameLength, Name);
                if (NtfsAttributeNamesEqual(Vcb, AttrName, Name, NameLength))
                {
                    Found = TRUE;
                }
            }
            else
            {
                Found = TRUE;
            }

            if (Found)
            {
                /* Found it, fill up the context and return. */
                DPRINT("Found context\n");
                *AttrCtx = PrepareAttributeContext(Attribute);
                if (*AttrCtx == NULL)
                {
                    FindCloseAttribute(&Context);
                    return STATUS_INSUFFICIENT_RESOURCES;
                }

                (*AttrCtx)->FileMFTIndex = MftRecord->MFTRecordNumber;

                if (Offset != NULL)
                    *Offset = Context.Offset;

                FindCloseAttribute(&Context);
                return NtfsFindAttributeExtents(Vcb, MftRecord, AttrCtx);
            }
        }

        Status = FindNextAttribute(&Context, &Attribute);
    }

    /* No attribute found, check if it is referenced in another file record */
    Status = FindFirstAttributeListItem(&Context, &AttrListItem);
    while (NT_SUCCESS(Status))
    {
        if (AttrListItem->Type == Type && AttrListItem->NameLength == NameLength)
        {
            if (NameLength != 0)
            {
                PWCHAR AttrName;

                AttrName = (PWCHAR)((PCHAR)AttrListItem + AttrListItem->NameOffset);
                DPRINT("%.*S, %.*S\n", AttrListItem->NameLength, AttrName, NameLength, Name);
                if (NtfsAttributeNamesEqual(Vcb, AttrName, Name, NameLength))
                {
                    Found = TRUE;
                }
            }
            else
            {
                Found = TRUE;
            }

            /* The list is sorted by starting VCN: the first entry is the first extent */
            if (Found == TRUE)
            {
                /* Get the MFT Index of attribute */
                ULONGLONG MftIndex;
                PFILE_RECORD_HEADER RemoteHdr;

                MftIndex = AttrListItem->MFTIndex & NTFS_MFT_MASK;
                RemoteHdr = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);

                if (RemoteHdr == NULL)
                {
                    FindCloseAttribute(&Context);
                    return STATUS_INSUFFICIENT_RESOURCES;
                }

                /* Check we are not reading ourselves */
                if (MftRecord->MFTRecordNumber == MftIndex)
                {
                    DPRINT1("Attribute list references missing attribute to this file entry !");
                    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, RemoteHdr);
                    FindCloseAttribute(&Context);
                    return STATUS_OBJECT_NAME_NOT_FOUND;
                }
                /* Read the new file record, and the attribute the entry names in it */
                Status = NtfsReadExtensionRecord(Vcb, MftRecord, MftIndex, RemoteHdr);
                if (NT_SUCCESS(Status))
                    Status = NtfsFindListedAttribute(Vcb, RemoteHdr, AttrListItem, AttrCtx, Offset);
                ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, RemoteHdr);
                FindCloseAttribute(&Context);
                if (NT_SUCCESS(Status))
                    Status = NtfsFindAttributeExtents(Vcb, MftRecord, AttrCtx);
                return Status;
            }
        }
        Status = FindNextAttributeListItem(&Context, &AttrListItem);
    }
    FindCloseAttribute(&Context);
    return STATUS_OBJECT_NAME_NOT_FOUND;
}


ULONGLONG
AttributeAllocatedLength(PNTFS_ATTR_RECORD AttrRecord)
{
    if (AttrRecord->IsNonResident)
        return AttrRecord->NonResident.AllocatedSize;
    else
        return ALIGN_UP_BY(AttrRecord->Resident.ValueLength, ATTR_RECORD_ALIGNMENT);
}


/* What a stream has allocated as Windows reports it (TotalAllocated): the clusters a sparse
 * or compressed one really has, holes not counted, otherwise its allocation */
ULONGLONG
AttributeTotalAllocated(PNTFS_ATTR_RECORD AttrRecord)
{
    if (AttrRecord->IsNonResident && (AttrRecord->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE)))
        return AttrRecord->NonResident.CompressedSize;
    return AttributeAllocatedLength(AttrRecord);
}


ULONGLONG
AttributeDataLength(PNTFS_ATTR_RECORD AttrRecord)
{
    if (AttrRecord->IsNonResident)
        return AttrRecord->NonResident.DataSize;
    else
        return AttrRecord->Resident.ValueLength;
}

NTSTATUS
NtfsGetDataSizes(PDEVICE_EXTENSION Vcb,
                 PFILE_RECORD_HEADER FileRecord,
                 PCWSTR Stream,
                 ULONG StreamLength,
                 PULONGLONG DataSize,
                 PULONGLONG AllocatedSize,
                 PULONGLONG TotalAllocated,
                 PULONGLONG ValidDataLength)
{
    FIND_ATTR_CONTXT Context;
    PNTFS_ATTR_RECORD Attribute;
    NTSTATUS Status;

    Status = FindFirstAttribute(&Context, Vcb, FileRecord, FALSE, &Attribute);
    while (NT_SUCCESS(Status))
    {
        if (Attribute->Type == AttributeData && Attribute->NameLength == StreamLength &&
            (!Attribute->IsNonResident || Attribute->NonResident.LowestVCN == 0))
        {
            BOOLEAN Match = (StreamLength == 0);
            if (!Match)
            {
                PWCHAR AttrName = (PWCHAR)((PCHAR)Attribute + Attribute->NameOffset);
                Match = NtfsAttributeNamesEqual(Vcb, AttrName, Stream, StreamLength);
            }
            if (Match)
            {
                ULONGLONG Size = AttributeDataLength(Attribute);
                if (DataSize != NULL)
                    *DataSize = Size;
                if (AllocatedSize != NULL)
                    *AllocatedSize = AttributeAllocatedLength(Attribute);
                if (TotalAllocated != NULL)
                    *TotalAllocated = AttributeTotalAllocated(Attribute);
                if (ValidDataLength != NULL)
                    *ValidDataLength = Attribute->IsNonResident ?
                                       min(Size, Attribute->NonResident.InitializedSize) : Size;
                FindCloseAttribute(&Context);
                return STATUS_SUCCESS;
            }
        }
        Status = FindNextAttribute(&Context, &Attribute);
    }

    if (Context.NonResidentStart != NULL)
    {
        PNTFS_ATTR_CONTEXT DataContext;

        FindCloseAttribute(&Context);
        Status = FindAttribute(Vcb, FileRecord, AttributeData, Stream, StreamLength, &DataContext, NULL);
        if (NT_SUCCESS(Status))
        {
            ULONGLONG Size = AttributeDataLength(DataContext->pRecord);
            if (DataSize != NULL)
                *DataSize = Size;
            if (AllocatedSize != NULL)
                *AllocatedSize = AttributeAllocatedLength(DataContext->pRecord);
            if (TotalAllocated != NULL)
                *TotalAllocated = AttributeTotalAllocated(DataContext->pRecord);
            if (ValidDataLength != NULL)
                *ValidDataLength = DataContext->pRecord->IsNonResident ?
                                   min(Size, DataContext->pRecord->NonResident.InitializedSize) : Size;
            ReleaseAttributeContext(DataContext);
        }
        return Status;
    }

    FindCloseAttribute(&Context);
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/**
* @name IncreaseMftSize
* @implemented
*
* Increases the size of the master file table on a volume, increasing the space available for file records.
*
* @param Vcb
* Pointer to the VCB (DEVICE_EXTENSION) of the target volume.
*
*
* @param CanWait
* Boolean indicating if the function is allowed to wait for exclusive access to the master file table.
* This will only be relevant if the MFT doesn't have any free file records and needs to be enlarged.
*
* @return
* STATUS_SUCCESS on success.
* STATUS_INSUFFICIENT_RESOURCES if an allocation fails.
* STATUS_INVALID_PARAMETER if there was an error reading the Mft's bitmap.
* STATUS_CANT_WAIT if CanWait was FALSE and the function could not get immediate, exclusive access to the MFT.
*
* @remarks
* Increases the size of the Master File Table by 64 records. Bitmap entries for the new records are cleared,
* and the bitmap is also enlarged if needed. Mimicking Windows' behavior when enlarging the mft is still TODO.
* This function will wait for exlusive access to the volume fcb.
*/
NTSTATUS
IncreaseMftSize(PDEVICE_EXTENSION Vcb, BOOLEAN CanWait)
{
    PNTFS_ATTR_CONTEXT BitmapContext;
    LARGE_INTEGER BitmapSize;
    LARGE_INTEGER DataSize;
    LONGLONG BitmapSizeDifference;
    ULONG NewRecords = ATTR_RECORD_ALIGNMENT * 8;  // Allocate one new record for every bit of every byte we'll be adding to the bitmap
    ULONG DataSizeDifference = Vcb->NtfsInfo.BytesPerFileRecord * NewRecords;
    ULONG BitmapOffset;
    PUCHAR BitmapBuffer;
    ULONGLONG BitmapBytes;
    ULONGLONG NewBitmapSize;
    ULONGLONG FirstNewMftIndex;
    ULONG BytesRead;
    ULONG LengthWritten;
    PFILE_RECORD_HEADER BlankFileRecord;
    ULONG i;
    NTSTATUS Status;

    DPRINT("IncreaseMftSize(%p, %s)\n", Vcb, CanWait ? "TRUE" : "FALSE");

    // We need exclusive access to the mft while we change its size
    if (!ExAcquireResourceExclusiveLite(&(Vcb->MftAllocationResource), CanWait))
    {
        return STATUS_CANT_WAIT;
    }

    // Create a blank file record that will be used later
    BlankFileRecord = NtfsCreateEmptyFileRecord(Vcb);
    if (!BlankFileRecord)
    {
        DPRINT1("Error: Unable to create empty file record!\n");
        ExReleaseResourceLite(&Vcb->MftAllocationResource);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // Clear the flags (file record is not in use)
    BlankFileRecord->Flags = 0;

    // Find the bitmap attribute of master file table
    Status = FindAttribute(Vcb, Vcb->MasterFileTable, AttributeBitmap, L"", 0, &BitmapContext, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't find $BITMAP attribute of Mft!\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
        ExReleaseResourceLite(&(Vcb->MftAllocationResource));
        return Status;
    }

    // Get size of Bitmap Attribute
    BitmapSize.QuadPart = AttributeDataLength(BitmapContext->pRecord);

    // Calculate the new mft size
    DataSize.QuadPart = AttributeDataLength(Vcb->MFTContext->pRecord) + DataSizeDifference;

    // Find the index of the first Mft entry that will be created
    FirstNewMftIndex = AttributeDataLength(Vcb->MFTContext->pRecord) / Vcb->NtfsInfo.BytesPerFileRecord;

    // Determine how many bytes will make up the bitmap
    BitmapBytes = DataSize.QuadPart / Vcb->NtfsInfo.BytesPerFileRecord / 8;
    if ((DataSize.QuadPart / Vcb->NtfsInfo.BytesPerFileRecord) % 8 != 0)
        BitmapBytes++;

    // Windows will always keep the number of bytes in a bitmap as a multiple of 8, so no bytes are wasted on slack
    BitmapBytes = ALIGN_UP_BY(BitmapBytes, ATTR_RECORD_ALIGNMENT);

    // Determine how much we need to adjust the bitmap size (it's possible we don't)
    BitmapSizeDifference = BitmapBytes - BitmapSize.QuadPart;
    NewBitmapSize = max(BitmapSize.QuadPart + BitmapSizeDifference, BitmapSize.QuadPart);

    // Allocate memory for the bitmap
    BitmapBuffer = ExAllocatePoolWithTag(NonPagedPool, NewBitmapSize, TAG_NTFS);
    if (!BitmapBuffer)
    {
        DPRINT1("ERROR: Unable to allocate memory for bitmap attribute!\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
        ExReleaseResourceLite(&(Vcb->MftAllocationResource));
        ReleaseAttributeContext(BitmapContext);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // Zero the bytes we'll be adding
    RtlZeroMemory(BitmapBuffer, NewBitmapSize);

    // Read the bitmap attribute
    BytesRead = ReadAttribute(Vcb,
                              BitmapContext,
                              0,
                              (PCHAR)BitmapBuffer,
                              BitmapSize.LowPart);
    if (BytesRead != BitmapSize.LowPart)
    {
        DPRINT1("ERROR: Bytes read != Bitmap size!\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
        ExReleaseResourceLite(&(Vcb->MftAllocationResource));
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        return STATUS_INVALID_PARAMETER;
    }

    // Increase the mft size
    Status = SetNonResidentAttributeDataLength(Vcb, Vcb->MFTContext, Vcb->MftDataOffset, Vcb->MasterFileTable, &DataSize);
    if (!NT_SUCCESS(Status))
    {
        /* A fragmented MFT can exhaust mapping-pair space in record 0 while
         * the volume still has ample free clusters. AddRun has already undone
         * its failed extension. Compact outside its context lock, then retry
         * with fresh attribute offsets and a fresh bitmap context. */
        if (Status == STATUS_DISK_FULL)
        {
            Status = NtfsCompactMftAllocation(Vcb);
            if (NT_SUCCESS(Status))
            {
                ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
                ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
                ReleaseAttributeContext(BitmapContext);
                ExReleaseResourceLite(&Vcb->MftAllocationResource);
                return IncreaseMftSize(Vcb, CanWait);
            }
        }
        DPRINT1("ERROR: Failed to set size of $MFT data attribute!\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
        ExReleaseResourceLite(&(Vcb->MftAllocationResource));
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        return Status;
    }

    // We'll need to find the bitmap again, because its offset will have changed after resizing the data attribute
    ReleaseAttributeContext(BitmapContext);
    Status = FindAttribute(Vcb, Vcb->MasterFileTable, AttributeBitmap, L"", 0, &BitmapContext, &BitmapOffset);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't find $BITMAP attribute of Mft!\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
        ExReleaseResourceLite(&(Vcb->MftAllocationResource));
        return Status;
    }

    // If the bitmap grew
    if (BitmapSizeDifference > 0)
    {
        // Set the new bitmap size
        BitmapSize.QuadPart = NewBitmapSize;
        if (BitmapContext->pRecord->IsNonResident)
            Status = SetNonResidentAttributeDataLength(Vcb, BitmapContext, BitmapOffset, Vcb->MasterFileTable, &BitmapSize);
        else
            Status = SetResidentAttributeDataLength(Vcb, BitmapContext, BitmapOffset, Vcb->MasterFileTable, &BitmapSize);

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ERROR: Failed to set size of bitmap attribute!\n");
            ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
            ExReleaseResourceLite(&(Vcb->MftAllocationResource));
            ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
            ReleaseAttributeContext(BitmapContext);
            return Status;
        }
    }

    // Update the file record with the new attribute sizes
    Status = UpdateFileRecord(Vcb, Vcb->VolumeFcb->MFTIndex, Vcb->MasterFileTable);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to update $MFT file record!\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
        ExReleaseResourceLite(&(Vcb->MftAllocationResource));
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        return Status;
    }

    // Write out the new bitmap
    Status = WriteAttribute(Vcb, BitmapContext, 0, BitmapBuffer, NewBitmapSize, &LengthWritten, Vcb->MasterFileTable);
    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
        ExReleaseResourceLite(&(Vcb->MftAllocationResource));
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        DPRINT1("ERROR: Couldn't write to bitmap attribute of $MFT!\n");
        return Status;
    }

    // Create blank records for the new file record entries.
    for (i = 0; i < NewRecords; i++)
    {
        Status = UpdateFileRecord(Vcb, FirstNewMftIndex + i, BlankFileRecord);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ERROR: Failed to write blank file record!\n");
            ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
            ExReleaseResourceLite(&(Vcb->MftAllocationResource));
            ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
            ReleaseAttributeContext(BitmapContext);
            return Status;
        }
    }

    // Update the mft mirror
    Status = UpdateMftMirror(Vcb);

    // Cleanup
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BlankFileRecord);
    ExReleaseResourceLite(&(Vcb->MftAllocationResource));
    ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
    ReleaseAttributeContext(BitmapContext);

    return Status;
}

/**
* @name MoveAttributes
* @implemented
*
* Moves a block of attributes to a new location in the file Record. The attribute at FirstAttributeToMove
* and every attribute after that will be moved to MoveTo.
*
* @param DeviceExt
* Pointer to the DEVICE_EXTENSION (VCB) of the target volume.
*
* @param FirstAttributeToMove
* Pointer to the first NTFS_ATTR_RECORD that needs to be moved. This pointer must reside within a file record.
*
* @param FirstAttributeOffset
* Offset of FirstAttributeToMove relative to the beginning of the file record.
*
* @param MoveTo
* ULONG_PTR with the memory location that will be the new location of the first attribute being moved.
*
* @return
* The new location of the final attribute (i.e. AttributeEnd marker).
*/
PNTFS_ATTR_RECORD
MoveAttributes(PDEVICE_EXTENSION DeviceExt,
               PNTFS_ATTR_RECORD FirstAttributeToMove,
               ULONG FirstAttributeOffset,
               ULONG_PTR MoveTo)
{
    // Get the size of all attributes after this one
    ULONG MemBlockSize = 0;
    PNTFS_ATTR_RECORD CurrentAttribute = FirstAttributeToMove;
    ULONG CurrentOffset = FirstAttributeOffset;
    PNTFS_ATTR_RECORD FinalAttribute;

    while (CurrentAttribute->Type != AttributeEnd && CurrentOffset < DeviceExt->NtfsInfo.BytesPerFileRecord)
    {
        CurrentOffset += CurrentAttribute->Length;
        MemBlockSize += CurrentAttribute->Length;
        CurrentAttribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)CurrentAttribute + CurrentAttribute->Length);
    }

    FinalAttribute = (PNTFS_ATTR_RECORD)(MoveTo + MemBlockSize);
    MemBlockSize += sizeof(ULONG) * 2;  // Add the AttributeEnd and file record end

    ASSERT(MemBlockSize % ATTR_RECORD_ALIGNMENT == 0);

    // Move the attributes after this one
    RtlMoveMemory((PCHAR)MoveTo, FirstAttributeToMove, MemBlockSize);

    return FinalAttribute;
}

NTSTATUS
InternalSetResidentAttributeLength(PDEVICE_EXTENSION DeviceExt,
                                   PNTFS_ATTR_CONTEXT AttrContext,
                                   PFILE_RECORD_HEADER FileRecord,
                                   ULONG AttrOffset,
                                   ULONG DataSize)
{
    PNTFS_ATTR_RECORD Destination = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + AttrOffset);
    PNTFS_ATTR_RECORD NextAttribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Destination + Destination->Length);
    PNTFS_ATTR_RECORD FinalAttribute;
    PNTFS_ATTR_RECORD NewContextRecord = NULL;
    ULONG OldAttributeLength = Destination->Length;
    ULONG OldValueLength = Destination->Resident.ValueLength;
    ULONG NewAttributeLength;
    ULONG NextAttributeOffset;
    ULONG TrailingSize;

    ASSERT(!AttrContext->pRecord->IsNonResident);
    ASSERT(FileRecord->BytesInUse >= AttrOffset + OldAttributeLength);

    /* Preflight the complete record before changing either copy. */
    if (DataSize > DeviceExt->NtfsInfo.BytesPerFileRecord)
        return STATUS_BUFFER_OVERFLOW;
    NewAttributeLength = ALIGN_UP_BY(DataSize + Destination->Resident.ValueOffset,
                                     ATTR_RECORD_ALIGNMENT);
    NextAttributeOffset = AttrOffset + NewAttributeLength;
    TrailingSize = FileRecord->BytesInUse - AttrOffset - OldAttributeLength;
    if (NextAttributeOffset + TrailingSize > DeviceExt->NtfsInfo.BytesPerFileRecord)
        return STATUS_BUFFER_OVERFLOW;

    if (NewAttributeLength > OldAttributeLength)
    {
        NewContextRecord = ExAllocatePoolWithTag(NonPagedPool, NewAttributeLength, TAG_NTFS);
        if (NewContextRecord == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
    }

    Destination->Resident.ValueLength = DataSize;
    Destination->Length = NewAttributeLength;

    // Are there attributes after this one that need to be moved?
    if (NextAttribute->Type != AttributeEnd)
    {
        // Move the attributes after this one
        FinalAttribute = MoveAttributes(DeviceExt, NextAttribute, NextAttributeOffset, (ULONG_PTR)Destination + Destination->Length);
    }
    else
    {
        // advance to the final "attribute," adjust for the changed length of the attribute we're resizing
        FinalAttribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)NextAttribute - OldAttributeLength + Destination->Length);
    }

    // A value that grew reads as zeros past its old end
    if (DataSize > OldValueLength)
    {
        RtlZeroMemory((PUCHAR)Destination + Destination->Resident.ValueOffset + OldValueLength,
                      DataSize - OldValueLength);
    }

    if (NewContextRecord != NULL)
    {
        ExFreePoolWithTag(AttrContext->pRecord, TAG_NTFS);
        AttrContext->pRecord = NewContextRecord;
    }
    RtlCopyMemory(AttrContext->pRecord, Destination, Destination->Length);

    // set the file record end
    SetFileRecordEnd(FileRecord, FinalAttribute, FILE_RECORD_END);

    //NtfsDumpFileRecord(DeviceExt, FileRecord);

    return STATUS_SUCCESS;
}

/**
*   @parameter FileRecord
*   Pointer to a file record. Must be a full record at least
*   Fcb->Vcb->NtfsInfo.BytesPerFileRecord bytes large, not just the header.
*/
/* A run-list resize can move its attribute while this operation still owns
 * the original record buffer. Commit the current owner, not the old slot. */
NTSTATUS
NtfsCommitAttributeContext(PDEVICE_EXTENSION Vcb,
                           PNTFS_ATTR_CONTEXT Context,
                           PFILE_RECORD_HEADER Record)
{
    PFILE_RECORD_HEADER Holder;
    PNTFS_ATTR_RECORD Attribute;
    ULONG Offset;
    NTSTATUS Status;

    Status = NtfsResolveAttributeHolder(Vcb, Context, Record, &Holder, &Offset);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Holder != Record)
    {
        Attribute = (PNTFS_ATTR_RECORD)((PUCHAR)Holder + Offset);
        ASSERT(Attribute->Length == Context->pRecord->Length);
        RtlCopyMemory(Attribute, Context->pRecord, Attribute->Length);
        if (Attribute->IsNonResident)
            Attribute->NonResident.HighestVCN = NtfsFirstExtentHighestVcn(Context);
    }
    Status = UpdateFileRecord(Vcb, Context->FileMFTIndex & NTFS_MFT_MASK, Holder);
    NtfsReleaseAttributeHolder(Vcb, Record, Holder);
    return Status;
}

NTSTATUS
SetAttributeDataLength(PFILE_OBJECT FileObject,
                       PNTFS_FCB Fcb,
                       PNTFS_ATTR_CONTEXT AttrContext,
                       ULONG AttrOffset,
                       PFILE_RECORD_HEADER FileRecord,
                       PLARGE_INTEGER DataSize)
{
    NTSTATUS Status = STATUS_SUCCESS;

    DPRINT("SetAttributeDataLength(%p, %p, %p, %lu, %p, %I64u)\n",
            FileObject,
            Fcb,
            AttrContext,
            AttrOffset,
            FileRecord,
            DataSize->QuadPart);

    if (Fcb != NULL)
        NtfsInvalidateCachedDataContext(Fcb);

    // are we truncating the file?
    if (DataSize->QuadPart < AttributeDataLength(AttrContext->pRecord))
    {
        if (!MmCanFileBeTruncated(FileObject->SectionObjectPointer, DataSize))
        {
            DPRINT1("Can't truncate a memory-mapped file!\n");
            return STATUS_USER_MAPPED_FILE;
        }
    }

    if (AttrContext->pRecord->IsNonResident)
    {
        Status = SetNonResidentAttributeDataLength(Fcb->Vcb,
                                                   AttrContext,
                                                   AttrOffset,
                                                   FileRecord,
                                                   DataSize);
    }
    else
    {
        // resident attribute
        Status = SetResidentAttributeDataLength(Fcb->Vcb,
                                                AttrContext,
                                                AttrOffset,
                                                FileRecord,
                                                DataSize);
    }

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to set size of attribute!\n");
        return Status;
    }

    //NtfsDumpFileAttributes(Fcb->Vcb, FileRecord);

    // write the updated file record back to disk: the record that holds the attribute
    Status = NtfsCommitAttributeContext(Fcb->Vcb, AttrContext, FileRecord);

    if (NT_SUCCESS(Status))
    {
        if (AttrContext->pRecord->IsNonResident)
            Fcb->RFCB.AllocationSize.QuadPart = AttrContext->pRecord->NonResident.AllocatedSize;
        else
            Fcb->RFCB.AllocationSize = *DataSize;
        Fcb->RFCB.FileSize = *DataSize;
        if (Fcb->RFCB.ValidDataLength.QuadPart > DataSize->QuadPart)
            Fcb->RFCB.ValidDataLength = *DataSize;
        NtfsShareFileSizes(Fcb);
        CcSetFileSizes(FileObject, (PCC_FILE_SIZES)&Fcb->RFCB.AllocationSize);
    }

    return Status;
}

/**
* @name NtfsZeroAttributeRange
* @implemented
*
* Makes [Start, End) of an attribute's value read as zeros: the range a file grows by,
* which would otherwise show whatever its clusters held before.
*
* @param Vcb
* Pointer to a DEVICE_EXTENSION describing the target disk.
*
* @param AttrContext
* Context of the attribute, already sized to at least End.
*
* @param FileRecord
* The complete file record holding the attribute.
*
* @return
* STATUS_SUCCESS, or the status of an allocation or write that failed.
*
* @remarks
* A resident value is zeroed by InternalSetResidentAttributeLength() as it grows. A sparse
* stream's holes read as zeros already; its allocated runs are written over like any other.
*/
NTSTATUS
NtfsZeroAttributeRange(PDEVICE_EXTENSION Vcb,
                       PNTFS_ATTR_CONTEXT AttrContext,
                       PFILE_RECORD_HEADER FileRecord,
                       ULONGLONG Start,
                       ULONGLONG End)
{
    const ULONG ChunkSize = 64 * 1024;
    PUCHAR Zeros;
    NTSTATUS Status = STATUS_SUCCESS;

    ASSERT(End <= AttributeDataLength(AttrContext->pRecord));

    /* A compressed stream is zeroed unit by unit, NtfsZeroStreamRange() */
    ASSERT(!NtfsAttributeIsCompressed(AttrContext));

    if (Start >= End || !AttrContext->pRecord->IsNonResident)
        return STATUS_SUCCESS;

    Zeros = ExAllocatePoolWithTag(NonPagedPool, ChunkSize, TAG_NTFS);
    if (Zeros == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Zeros, ChunkSize);

    while (Start < End && NT_SUCCESS(Status))
    {
        ULONG Length = (ULONG)min(End - Start, ChunkSize);
        ULONG Written;

        /* The holes of a sparse stream read as zeros already */
        if (NtfsAttributeIsSparse(AttrContext))
        {
            ULONG BytesPerCluster = Vcb->NtfsInfo.BytesPerCluster;
            LONGLONG Lbn, Count;
            ULONGLONG RunEnd;

            if (!FsRtlLookupLargeMcbEntry(&AttrContext->DataRunsMCB, Start / BytesPerCluster, &Lbn, &Count, NULL, NULL, NULL))
                break;

            RunEnd = (Start / BytesPerCluster + Count) * BytesPerCluster;
            if (Lbn == -1)
            {
                Start = min(RunEnd, End);
                continue;
            }
            Length = (ULONG)min(Length, RunEnd - Start);
        }

        Status = WriteAttribute(Vcb, AttrContext, Start, Zeros, Length, &Written, FileRecord);
        if (NT_SUCCESS(Status) && Written != Length)
            Status = STATUS_UNEXPECTED_IO_ERROR;

        Start += Length;
    }

    ExFreePoolWithTag(Zeros, TAG_NTFS);

    return Status;
}

/**
* @name NtfsSetAllocationSize
* @implemented
*
* FileAllocationInformation: gives a stream at least AllocationSize bytes of clusters, or
* gives back what it has beyond that. NTFS rounds the request to clusters before
* deciding whether EOF must move down (MS-FSA 2.1.5.15.1, footnote 178).
*
* @param FileObject
* File object the request came on.
*
* @param Fcb
* FCB of the stream.
*
* @param AttrContext
* Context of the stream's $DATA attribute.
*
* @param AttrOffset
* Offset of the attribute in FileRecord.
*
* @param FileRecord
* The complete file record. Written back to disk.
*
* @param AllocationSize
* The allocation asked for.
*/
NTSTATUS
NtfsSetAllocationSize(PFILE_OBJECT FileObject,
                      PNTFS_FCB Fcb,
                      PNTFS_ATTR_CONTEXT AttrContext,
                      ULONG AttrOffset,
                      PFILE_RECORD_HEADER FileRecord,
                      ULONGLONG AllocationSize)
{
    PDEVICE_EXTENSION Vcb = Fcb->Vcb;
    ULONG BytesPerCluster = Vcb->NtfsInfo.BytesPerCluster;
    ULONGLONG DataSize = AttributeDataLength(AttrContext->pRecord);
    ULONGLONG Wanted;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Fcb != NULL)
        NtfsInvalidateCachedDataContext(Fcb);

    Wanted = ROUND_UP(AllocationSize, BytesPerCluster);
    if (Wanted < DataSize)
    {
        LARGE_INTEGER NewSize;

        NewSize.QuadPart = Wanted;
        return SetAttributeDataLength(FileObject, Fcb, AttrContext, AttrOffset, FileRecord, &NewSize);
    }

    if (!AttrContext->pRecord->IsNonResident)
    {
        LARGE_INTEGER CurrentSize;

        /* A resident value has no allocation of its own to grow */
        if (AllocationSize <= DataSize)
            return STATUS_SUCCESS;

        CurrentSize.QuadPart = DataSize;
        Status = ConvertResidentAttributeToNonResident(Vcb, AttrContext, AttrOffset, FileRecord, &CurrentSize);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    /* Compressed and sparse streams count their allocation differently; leave them be */
    if (AttrContext->pRecord->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE))
        return STATUS_SUCCESS;

    if (Wanted > AttrContext->pRecord->NonResident.AllocatedSize)
    {
        Status = NtfsExtendAllocation(Vcb, AttrContext, AttrOffset, FileRecord, Wanted);
    }
    else if (Wanted < AttrContext->pRecord->NonResident.AllocatedSize)
    {
        Status = FreeClusters(Vcb,
                              AttrContext,
                              AttrOffset,
                              FileRecord,
                              (ULONG)((AttrContext->pRecord->NonResident.AllocatedSize - Wanted) / BytesPerCluster));
        if (NT_SUCCESS(Status))
            AttrContext->pRecord->NonResident.AllocatedSize = Wanted;
    }

    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtfsCommitAttributeContext(Vcb, AttrContext, FileRecord);
    if (NT_SUCCESS(Status))
    {
        Fcb->RFCB.AllocationSize.QuadPart = AttrContext->pRecord->NonResident.AllocatedSize;
        NtfsShareFileSizes(Fcb);
        CcSetFileSizes(FileObject, (PCC_FILE_SIZES)&Fcb->RFCB.AllocationSize);
    }

    return Status;
}

/**
* @name SetFileRecordEnd
* @implemented
*
* This small function sets a new endpoint for the file record. It set's the final
* AttrEnd->Type to AttributeEnd and recalculates the bytes used by the file record.
*
* @param FileRecord
* Pointer to the file record whose endpoint (length) will be set.
*
* @param AttrEnd
* Pointer to section of memory that will receive the AttributeEnd marker. This must point
* to memory allocated for the FileRecord. Must be aligned to an 8-byte boundary (relative to FileRecord).
*
* @param EndMarker
* This value will be written after AttributeEnd but isn't critical at all. When Windows resizes
* a file record, it preserves the final ULONG that previously ended the record, even though this
* value is (to my knowledge) never used. We emulate this behavior.
*
*/
VOID
SetFileRecordEnd(PFILE_RECORD_HEADER FileRecord,
                 PNTFS_ATTR_RECORD AttrEnd,
                 ULONG EndMarker)
{
    // Ensure AttrEnd is aligned on an 8-byte boundary, relative to FileRecord
    ASSERT(((ULONG_PTR)AttrEnd - (ULONG_PTR)FileRecord) % ATTR_RECORD_ALIGNMENT == 0);

    // mark the end of attributes
    AttrEnd->Type = AttributeEnd;

    // Restore the "file-record-end marker." The value is never checked but this behavior is consistent with Win2k3.
    AttrEnd->Length = EndMarker;

    // recalculate bytes in use
    FileRecord->BytesInUse = (ULONG_PTR)AttrEnd - (ULONG_PTR)FileRecord + sizeof(ULONG) * 2;
}

/**
* @name NtfsExtendAllocation
* @implemented
*
* Assigns clusters to a non-resident attribute until its allocation reaches AllocationSize.
* Data size is left alone, so this also reserves room ahead of a growing file.
*
* @param Vcb
* Pointer to a DEVICE_EXTENSION describing the target disk.
*
* @param AttrContext
* PNTFS_ATTR_CONTEXT describing the attribute to extend.
*
* @param AttrOffset
* Offset, from the beginning of the record, of the attribute.
*
* @param FileRecord
* Pointer to a complete copy of the file record containing the attribute.
*
* @param AllocationSize
* New allocation in bytes. Must be a multiple of the cluster size.
*
* @return
* STATUS_SUCCESS on success, or the error from NtfsAllocateClusters() or AddRun().
*
* @remarks
* AddRun() commits the mapping pairs and their allocation size together for each
* successfully assigned run. The caller commits any change to the logical size.
*/
NTSTATUS
NtfsExtendAllocation(
    _In_ PDEVICE_EXTENSION Vcb,
    _In_ PNTFS_ATTR_CONTEXT AttrContext,
    _In_ ULONG AttrOffset,
    _In_ PFILE_RECORD_HEADER FileRecord,
    _In_ ULONGLONG AllocationSize)
{
    NTSTATUS Status;
    ULONG BytesPerCluster = Vcb->NtfsInfo.BytesPerCluster;
    ULONGLONG ExistingClusters = AttrContext->pRecord->NonResident.AllocatedSize / BytesPerCluster;
    ULONGLONG TotalNeeded;
    ULONG ClustersNeeded;
    ULONG DesiredCluster = 0;
    LONGLONG LastVbn;
    LONGLONG LastLbn;
    ULONG NextAssignedCluster;
    ULONG AssignedClusters;

    ASSERT(AttrContext->pRecord->IsNonResident);
    ASSERT(AllocationSize % BytesPerCluster == 0);

    if (AttrContext->pRecord->NonResident.AllocatedSize >= AllocationSize)
        return STATUS_SUCCESS;

    /* The cluster bitmap is indexed by ULONG; no volume has more free clusters than that */
    TotalNeeded = AllocationSize / BytesPerCluster - ExistingClusters;
    if (TotalNeeded > MAXULONG)
        return STATUS_DISK_FULL;

    ClustersNeeded = (ULONG)TotalNeeded;

    /* Ask for the clusters right after the last one the stream owns. The
     * tail of a sparse stream is a hole, so look at the last mapping, not
     * at HighestVCN. */
    if (ExistingClusters != 0 &&
        FsRtlLookupLastLargeMcbEntry(&AttrContext->DataRunsMCB, &LastVbn, &LastLbn) &&
        LastLbn != -1)
    {
        DesiredCluster = (ULONG)LastLbn + 1;
    }

    DPRINT("DesiredCluster: %lu\n", DesiredCluster);
    DPRINT("Highest VCN of record: %I64u\n", AttrContext->pRecord->NonResident.HighestVCN);

    while (ClustersNeeded > 0)
    {
        ULONGLONG BeforeRun;

        Status = NtfsAllocateClusters(Vcb,
                                      DesiredCluster,
                                      ClustersNeeded,
                                      &NextAssignedCluster,
                                      &AssignedClusters);

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Error: Unable to allocate requested clusters!\n");
            return Status;
        }

        // now we need to add the clusters we allocated to the data run
        BeforeRun = AttrContext->pRecord->NonResident.AllocatedSize;
        Status = AddRun(Vcb, AttrContext, AttrOffset, FileRecord, NextAssignedCluster, AssignedClusters);
        if (!NT_SUCCESS(Status))
        {
            NTSTATUS RollbackStatus;

            DPRINT1("Error: Unable to add data run!\n");
            if (AttrContext->pRecord->NonResident.AllocatedSize == BeforeRun)
            {
                RollbackStatus = NtfsFreeClusterRange(Vcb, NextAssignedCluster, AssignedClusters);
                if (!NT_SUCCESS(RollbackStatus))
                    DPRINT1("Couldn't release unlinked allocation (Status %lx)\n", RollbackStatus);
            }
            return Status;
        }

        /* AddRun persisted the allocation size together with its mappings. */

        ClustersNeeded -= AssignedClusters;
        DesiredCluster = NextAssignedCluster + AssignedClusters;
    }

    return STATUS_SUCCESS;
}

/**
* @name NtfsTrimAllocation
* @implemented
*
* Gives back clusters a growing file reserved past its end. Called when the last
* handle goes away.
*
* @param Fcb
* FCB of the file. The caller holds its MainResource exclusively.
*
* @return
* STATUS_SUCCESS on success, including when there's nothing to trim.
*/
NTSTATUS
NtfsTrimAllocation(
    _In_ PNTFS_FCB Fcb)
{
    PDEVICE_EXTENSION Vcb = Fcb->Vcb;
    ULONG BytesPerCluster = Vcb->NtfsInfo.BytesPerCluster;
    PFILE_RECORD_HEADER FileRecord;
    PNTFS_ATTR_CONTEXT DataContext;
    ULONG AttributeOffset;
    ULONGLONG NeededSize = 0;
    NTSTATUS Status;

    FileRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (FileRecord == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* Paging writes look the runs up again; keep them out while the tail goes */
    ExAcquireResourceExclusiveLite(&Fcb->PagingIoResource, TRUE);

    NtfsInvalidateCachedDataContext(Fcb);

    Status = ReadFileRecord(Vcb, Fcb->MFTIndex, FileRecord);
    if (!NT_SUCCESS(Status))
        goto Quit;

    Status = FindAttribute(Vcb, FileRecord, AttributeData, Fcb->Stream, wcslen(Fcb->Stream), &DataContext, &AttributeOffset);
    if (!NT_SUCCESS(Status))
        goto Quit;

    /* Only the record holding the stream changes; read it if that isn't the base */
    if ((DataContext->FileMFTIndex & NTFS_MFT_MASK) != Fcb->MFTIndex)
    {
        Status = ReadFileRecord(Vcb, DataContext->FileMFTIndex & NTFS_MFT_MASK, FileRecord);
        if (!NT_SUCCESS(Status))
        {
            ReleaseAttributeContext(DataContext);
            goto Quit;
        }
    }

    if (DataContext->pRecord->IsNonResident)
        NeededSize = ROUND_UP(DataContext->pRecord->NonResident.DataSize, BytesPerCluster);

    /* Compressed and sparse streams round their allocation differently; leave them be */
    if (DataContext->pRecord->IsNonResident &&
        !(DataContext->pRecord->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE)) &&
        DataContext->pRecord->NonResident.AllocatedSize > NeededSize)
    {
        Status = FreeClusters(Vcb,
                              DataContext,
                              AttributeOffset,
                              FileRecord,
                              (ULONG)((DataContext->pRecord->NonResident.AllocatedSize - NeededSize) / BytesPerCluster));
        /* FreeClusters() wrote the shorter allocation; the stream may have moved to
         * another record on the way, so the context says where it is now */
        if (NT_SUCCESS(Status))
        {
            ASSERT(DataContext->pRecord->NonResident.AllocatedSize == NeededSize);
            Fcb->RFCB.AllocationSize.QuadPart = NeededSize;
            NtfsShareFileSizes(Fcb);
        }
    }

    ReleaseAttributeContext(DataContext);

Quit:
    ExReleaseResourceLite(&Fcb->PagingIoResource);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);

    return Status;
}

/**
* @name NtfsResizeSparseAllocation
*
* Sizes the allocation of a sparse attribute for DataSize bytes, in whole units: growth is a
* hole, and the units a shrink leaves past the end give their clusters back.
*/
static
NTSTATUS
NtfsResizeSparseAllocation(PDEVICE_EXTENSION Vcb,
                           PNTFS_ATTR_CONTEXT AttrContext,
                           ULONG AttrOffset,
                           PFILE_RECORD_HEADER FileRecord,
                           ULONGLONG DataSize)
{
    ULONG UnitBytes = NtfsSparseUnitClusters(AttrContext) * Vcb->NtfsInfo.BytesPerCluster;
    ULONGLONG NewVcns = ROUND_UP(DataSize, UnitBytes) / Vcb->NtfsInfo.BytesPerCluster;
    ULONGLONG OldVcns = AttrContext->pRecord->NonResident.AllocatedSize / Vcb->NtfsInfo.BytesPerCluster;
    NTSTATUS Status;

    if (NewVcns == OldVcns)
        return STATUS_SUCCESS;

    if (NewVcns < OldVcns)
    {
        Status = NtfsDeallocateSparseRange(Vcb, AttrContext, AttrOffset, FileRecord, NewVcns, OldVcns - NewVcns);
        if (!NT_SUCCESS(Status))
            return Status;
        FsRtlTruncateLargeMcb(&AttrContext->DataRunsMCB, NewVcns);
    }

    return NtfsStoreMappingPairs(Vcb, AttrContext, AttrOffset, FileRecord, NewVcns);
}

/**
* @name SetNonResidentAttributeDataLength
* @implemented
*
* Called by SetAttributeDataLength() and IncreaseMftSize() to set the size of a non-resident attribute. Doesn't update
* the file record.
*
* @param Vcb
* Pointer to a DEVICE_EXTENSION describing the target disk.
*
* @param AttrContext
* PNTFS_ATTR_CONTEXT describing the location of the attribute whose size is being set.
*
* @param AttrOffset
* Offset, from the beginning of the record, of the attribute being sized.
*
* @param FileRecord
* Pointer to a file record containing the attribute to be resized. Must be a complete file record,
* not just the header.
*
* @param DataSize
* Pointer to a LARGE_INTEGER describing the new size of the attribute's data.
*
* @return
* STATUS_SUCCESS on success;
* STATUS_INSUFFICIENT_RESOURCES if an allocation fails.
* STATUS_INVALID_PARAMETER if we can't find the last cluster in the data run.
*
* @remarks
* Called by SetAttributeDataLength() and IncreaseMftSize(). Use SetAttributeDataLength() unless you have a good
* reason to use this. Doesn't update the file record on disk. Doesn't inform the cache controller of changes with
* any associated files. Synchronization is the callers responsibility.
* Growing never gives back clusters reserved by NtfsExtendAllocation(); only a truncate does.
*/
NTSTATUS
SetNonResidentAttributeDataLength(PDEVICE_EXTENSION Vcb,
                                  PNTFS_ATTR_CONTEXT AttrContext,
                                  ULONG AttrOffset,
                                  PFILE_RECORD_HEADER FileRecord,
                                  PLARGE_INTEGER DataSize)
{
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN MasterContext = (AttrContext == Vcb->MFTContext);
    ULONG BytesPerCluster = Vcb->NtfsInfo.BytesPerCluster;
    ULONGLONG AllocationSize = ROUND_UP(DataSize->QuadPart, BytesPerCluster);
    PNTFS_ATTR_RECORD DestinationAttribute;
    ULONG ExistingClusters = AttrContext->pRecord->NonResident.AllocatedSize / BytesPerCluster;

    ASSERT(AttrContext->pRecord->IsNonResident);

    /* A sparse or compressed stream grows by a hole, and shrinks by giving back its units
     * past the end */
    if (NtfsAttributeHasUnits(AttrContext))
    {
        Status = NtfsResizeSparseAllocation(Vcb, AttrContext, AttrOffset, FileRecord, DataSize->QuadPart);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    // do we need to increase the allocation size?
    else if (AttrContext->pRecord->NonResident.AllocatedSize < AllocationSize)
    {
        ULONGLONG ReserveSize = AllocationSize;

        if (AttrContext->pRecord->Type == AttributeIndexAllocation)
        {
            ULONGLONG Ahead = min(max(AllocationSize, NTFS_GROW_AHEAD_MIN),
                                  NTFS_GROW_AHEAD_MAX);
            ReserveSize = ROUND_UP(AllocationSize + Ahead, BytesPerCluster);
        }
        Status = NtfsExtendAllocation(Vcb, AttrContext, AttrOffset, FileRecord, ReserveSize);
        if (!NT_SUCCESS(Status) && ReserveSize != AllocationSize)
            Status = NtfsExtendAllocation(Vcb, AttrContext, AttrOffset, FileRecord, AllocationSize);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    else if (AttrContext->pRecord->NonResident.AllocatedSize > AllocationSize &&
             (ULONGLONG)DataSize->QuadPart < AttrContext->pRecord->NonResident.DataSize)
    {
        // shrink allocation size
        ULONG ClustersToFree = ExistingClusters - (AllocationSize / BytesPerCluster);
        ASSERT(ExistingClusters == AttrContext->pRecord->NonResident.HighestVCN + 1);
        Status = FreeClusters(Vcb, AttrContext, AttrOffset, FileRecord, ClustersToFree);
        if (!NT_SUCCESS(Status))
            return Status;
        AttrContext->pRecord->NonResident.AllocatedSize = AllocationSize;
    }

    // TODO: is the file compressed, encrypted, or sparse?

    if (MasterContext)
    {
        KeEnterCriticalRegion();
        ExAcquireResourceExclusiveLite(&Vcb->MftContextResource, TRUE);
    }
    /* Shrinking keeps a valid data length below the new end: what lies past it
     * was never written (NtfsSetEndOfFile doesn't zero an extension). */
    if ((ULONGLONG)DataSize->QuadPart < AttrContext->pRecord->NonResident.DataSize)
    {
        AttrContext->pRecord->NonResident.InitializedSize =
            min(AttrContext->pRecord->NonResident.InitializedSize, (ULONGLONG)DataSize->QuadPart);
    }
    else
    {
        AttrContext->pRecord->NonResident.InitializedSize = DataSize->QuadPart;
    }
    AttrContext->pRecord->NonResident.DataSize = DataSize->QuadPart;

    if ((AttrContext->FileMFTIndex & NTFS_MFT_MASK) != FileRecord->MFTRecordNumber)
    {
        Status = NtfsCommitAttributeContext(Vcb, AttrContext, FileRecord);
        goto UnlockContext;
    }

    DestinationAttribute = (PNTFS_ATTR_RECORD)((PUCHAR)FileRecord + AttrOffset);
    DestinationAttribute->NonResident.AllocatedSize = AttrContext->pRecord->NonResident.AllocatedSize;
    DestinationAttribute->NonResident.DataSize = DataSize->QuadPart;
    DestinationAttribute->NonResident.InitializedSize = AttrContext->pRecord->NonResident.InitializedSize;

    /* AddRun() and FreeClusters() keep HighestVCN on the last VCN the runs
     * describe, holes included, so it's carried over rather than recomputed.
     * Of an attribute split into extents, this record maps only the first. */
    DestinationAttribute->NonResident.HighestVCN = NtfsFirstExtentHighestVcn(AttrContext);

    DPRINT("Allocated Size: %I64u\n", DestinationAttribute->NonResident.AllocatedSize);

UnlockContext:
    if (MasterContext)
    {
        ExReleaseResourceLite(&Vcb->MftContextResource);
        KeLeaveCriticalRegion();
    }
    return Status;
}

/**
* @name ConvertResidentAttributeToNonResident
* @implemented
*
* Moves the value of a resident attribute into clusters of its own and sizes it to DataSize.
*
* @param Vcb
* Pointer to a DEVICE_EXTENSION describing the target disk.
*
* @param AttrContext
* Context of the resident attribute. Describes the non-resident attribute on return.
*
* @param AttrOffset
* Offset of the attribute in FileRecord.
*
* @param FileRecord
* The complete file record holding the attribute. Written back to disk.
*
* @param DataSize
* The size the attribute's value is to have, at least its current one.
*
* @return
* STATUS_SUCCESS, STATUS_DISK_FULL if the record can't hold the non-resident header, or an
* allocation or I/O error.
*
* @remarks
* The attribute need not be the last in the record: a named stream sorts wherever its name
* falls, and an unnamed $DATA has the named ones behind it. Whatever follows it is moved to
* follow the new, non-resident header.
*/
static NTSTATUS
NtfsMakeRoomToConvert(PDEVICE_EXTENSION Vcb,
                      PNTFS_ATTR_CONTEXT AttrContext,
                      PULONG AttrOffset,
                      PFILE_RECORD_HEADER FileRecord,
                      ULONG NewRecordLength);

NTSTATUS
ConvertResidentAttributeToNonResident(PDEVICE_EXTENSION Vcb,
                                      PNTFS_ATTR_CONTEXT AttrContext,
                                      ULONG AttrOffset,
                                      PFILE_RECORD_HEADER FileRecord,
                                      PLARGE_INTEGER DataSize)
{
    PNTFS_ATTR_RECORD Destination, SavedRecord, NewRecord = NULL;
    PFILE_RECORD_HEADER WriteImage = NULL;
    PVOID Data = NULL;
    ULONG ValueLength, NewLength, OldLength, TailLength;
    ULONG FirstCluster, AssignedClusters, Written, RunBytes, Clusters, Vcn = 0;
    LONGLONG RunVbn, RunLbn, RunCount;
    ULONG i;
    BOOLEAN McbInitialized = FALSE, KeepAllocation = FALSE;
    NTSTATUS Status;

    ASSERT(!AttrContext->pRecord->IsNonResident);
    ASSERT((ULONGLONG)DataSize->QuadPart >= AttrContext->pRecord->Resident.ValueLength);

    /* Stage the existing value first. Growth beyond it is a separate step:
     * a failed reservation must leave the original bytes and EOF intact. */
    Destination = (PNTFS_ATTR_RECORD)((PUCHAR)FileRecord + AttrOffset);
    ValueLength = Destination->Resident.ValueLength;
    ASSERT(!(Destination->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE)));
    Clusters = ROUND_UP(ValueLength, Vcb->NtfsInfo.BytesPerCluster) / Vcb->NtfsInfo.BytesPerCluster;
    NewLength = Vcb->NtfsInfo.BytesPerFileRecord;
    NewRecord = ExAllocatePoolWithTag(NonPagedPool, NewLength, TAG_NTFS);
    WriteImage = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (NewRecord == NULL || WriteImage == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }
    if (ValueLength != 0)
    {
        Data = ExAllocatePoolWithTag(NonPagedPool, ValueLength, TAG_NTFS);
        if (Data == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Cleanup;
        }
        RtlCopyMemory(Data, (PUCHAR)Destination + Destination->Resident.ValueOffset, ValueLength);
    }
    RtlZeroMemory(NewRecord, NewLength);
    RtlCopyMemory(NewRecord, Destination, FIELD_OFFSET(NTFS_ATTR_RECORD, Resident.ValueLength));
    NewRecord->Length = NewLength;
    NewRecord->IsNonResident = 1;
    NewRecord->NameOffset = 0x40;
    RtlCopyMemory((PUCHAR)NewRecord + NewRecord->NameOffset,
                  (PUCHAR)Destination + Destination->NameOffset,
                  Destination->NameLength * sizeof(WCHAR));
    NewRecord->NonResident.MappingPairsOffset = 0x40 + Destination->NameLength * sizeof(WCHAR);
    NewRecord->NonResident.HighestVCN = (ULONGLONG)Clusters - 1;
    NewRecord->NonResident.AllocatedSize = (ULONGLONG)Clusters * Vcb->NtfsInfo.BytesPerCluster;
    NewRecord->NonResident.DataSize = ValueLength;
    NewRecord->NonResident.InitializedSize = ValueLength;
    /* LARGE_MCB's allocation table points back to its containing BASE_MCB.
     * Initialize it at the final address; it cannot be moved by assignment. */
    _SEH2_TRY
    {
        FsRtlInitializeLargeMcb(&AttrContext->DataRunsMCB, NonPagedPool);
        McbInitialized = TRUE;
        Status = STATUS_SUCCESS;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    while (Vcn < Clusters)
    {
        Status = NtfsAllocateClusters(Vcb, 0, Clusters - Vcn, &FirstCluster, &AssignedClusters);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
        _SEH2_TRY
        {
            Status = FsRtlAddLargeMcbEntry(&AttrContext->DataRunsMCB, Vcn, FirstCluster, AssignedClusters) ?
                     STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
        if (!NT_SUCCESS(Status))
        {
            (VOID)NtfsFreeClusterRange(Vcb, FirstCluster, AssignedClusters);
            goto Cleanup;
        }
        Vcn += AssignedClusters;
    }
    Status = ConvertLargeMCBToDataRuns(&AttrContext->DataRunsMCB, Clusters,
                                       (PUCHAR)NewRecord + NewRecord->NonResident.MappingPairsOffset,
                                       NewLength - NewRecord->NonResident.MappingPairsOffset, &RunBytes);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    NewLength = ALIGN_UP_BY(NewRecord->NonResident.MappingPairsOffset + RunBytes, ATTR_RECORD_ALIGNMENT);
    NewRecord->Length = NewLength;
    Status = NtfsMakeRoomToConvert(Vcb, AttrContext, &AttrOffset, FileRecord, NewLength);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Destination = (PNTFS_ATTR_RECORD)((PUCHAR)FileRecord + AttrOffset);
    OldLength = Destination->Length;

    if (ValueLength != 0)
    {
        SavedRecord = AttrContext->pRecord;
        AttrContext->pRecord = NewRecord;
        _SEH2_TRY
        {
            Status = WriteAttribute(Vcb, AttrContext, 0, Data, ValueLength, &Written, NULL);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
        AttrContext->pRecord = SavedRecord;
        if (NT_SUCCESS(Status) && Written != ValueLength)
            Status = STATUS_UNEXPECTED_IO_ERROR;
        if (!NT_SUCCESS(Status))
            goto Cleanup;
    }

    /* Publish only after the new allocation contains the complete old value. */
    RtlCopyMemory(WriteImage, FileRecord, Vcb->NtfsInfo.BytesPerFileRecord);
    TailLength = WriteImage->BytesInUse - AttrOffset - OldLength;
    RtlMoveMemory((PUCHAR)WriteImage + AttrOffset + NewLength,
                  (PUCHAR)WriteImage + AttrOffset + OldLength, TailLength);
    WriteImage->BytesInUse = WriteImage->BytesInUse - OldLength + NewLength;
    RtlCopyMemory((PUCHAR)WriteImage + AttrOffset, NewRecord, NewLength);
    ASSERT(WriteImage->BytesInUse <= Vcb->NtfsInfo.BytesPerFileRecord);
    Status = UpdateFileRecord(Vcb, AttrContext->FileMFTIndex, WriteImage);
    if (!NT_SUCCESS(Status))
    {
        NTSTATUS RestoreStatus = UpdateFileRecord(Vcb, AttrContext->FileMFTIndex, FileRecord);
        if (!NT_SUCCESS(RestoreStatus))
        {
            KeepAllocation = TRUE;
            DPRINT1("Couldn't restore resident record after conversion failure: %lx\n", RestoreStatus);
        }
        goto Cleanup;
    }
    RtlCopyMemory(FileRecord, WriteImage, Vcb->NtfsInfo.BytesPerFileRecord);
    ExFreePoolWithTag(AttrContext->pRecord, TAG_NTFS);
    AttrContext->pRecord = NewRecord;
    NewRecord = NULL;
    McbInitialized = FALSE;
    Status = SetNonResidentAttributeDataLength(Vcb, AttrContext, AttrOffset, FileRecord, DataSize);

Cleanup:
    if (McbInitialized && !KeepAllocation)
    {
        for (i = 0; FsRtlGetNextLargeMcbEntry(&AttrContext->DataRunsMCB, i, &RunVbn, &RunLbn, &RunCount); i++)
        {
            ASSERT(RunLbn != -1 && RunCount > 0);
            (VOID)NtfsFreeClusterRange(Vcb, (ULONG)RunLbn, (ULONG)RunCount);
        }
    }
    if (McbInitialized)
        FsRtlUninitializeLargeMcb(&AttrContext->DataRunsMCB);
    if (Data != NULL)
        ExFreePoolWithTag(Data, TAG_NTFS);
    if (NewRecord != NULL)
        ExFreePoolWithTag(NewRecord, TAG_NTFS);
    if (WriteImage != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, WriteImage);
    return Status;
}

/*
 * NTFS keeps $STANDARD_INFORMATION, $FILE_NAME, $OBJECT_ID, $INDEX_ROOT,
 * $VOLUME_NAME, $VOLUME_INFORMATION and $EA_INFORMATION resident at all times;
 * everything else may have its value moved into clusters of its own.
 */
static
BOOLEAN
NtfsAttributeCanBeNonResident(ULONG Type)
{
    switch (Type)
    {
        case AttributeSecurityDescriptor:
        case AttributeData:
        case AttributeBitmap:
        case AttributeReparsePoint:
        case AttributeEA:
        case AttributeLoggedUtilityStream:
            return TRUE;

        default:
            return FALSE;
    }
}

/**
* @name NtfsMakeRoomInFileRecord
* @implemented
*
* Frees space in a file record by moving resident values out into clusters of their own,
* biggest gain first, until the record has BytesNeeded bytes free.
*
* @param DeviceExt
* Pointer to a DEVICE_EXTENSION describing the target disk.
*
* @param FileRecord
* The complete base file record. Updated in place and on disk; attribute offsets the caller
* held are stale afterwards.
*
* @param BytesNeeded
* Number of free bytes the record needs to end up with.
*
* @param KeepInstance
* Instance of an attribute to leave resident, MAXULONG for none.
*
* @return
* STATUS_SUCCESS once the record has the room, STATUS_DISK_FULL if no resident value is
* left to move out, or the status of a conversion that failed.
*/
NTSTATUS
NtfsMakeRoomInFileRecord(PDEVICE_EXTENSION DeviceExt,
                         PFILE_RECORD_HEADER FileRecord,
                         ULONG BytesNeeded,
                         ULONG KeepInstance)
{
    while (DeviceExt->NtfsInfo.BytesPerFileRecord - FileRecord->BytesInUse < BytesNeeded)
    {
        PNTFS_ATTR_CONTEXT AttrContext;
        PNTFS_ATTR_RECORD Attribute;
        LARGE_INTEGER AttributeSize;
        ULONG Offset = FileRecord->AttributeOffset;
        ULONG BestOffset = 0;
        ULONG BestGain = 0;
        NTSTATUS Status;

        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + Offset);
        while (Attribute->Type != AttributeEnd)
        {
            /* Compressed, encrypted and sparse values would need their own conversion */
            if (!Attribute->IsNonResident &&
                Attribute->Flags == 0 &&
                Attribute->Instance != KeepInstance &&
                NtfsAttributeCanBeNonResident(Attribute->Type))
            {
                ULONG NonResidentLength = ALIGN_UP_BY(0x41 + Attribute->NameLength * sizeof(WCHAR),
                                                      ATTR_RECORD_ALIGNMENT);

                if (Attribute->Length > NonResidentLength &&
                    Attribute->Length - NonResidentLength > BestGain)
                {
                    BestGain = Attribute->Length - NonResidentLength;
                    BestOffset = Offset;
                }
            }

            Offset += Attribute->Length;
            Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + Offset);
        }

        if (BestGain == 0)
            return STATUS_DISK_FULL;

        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + BestOffset);
        AttrContext = PrepareAttributeContext(Attribute);
        if (AttrContext == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        AttrContext->FileMFTIndex = FileRecord->MFTRecordNumber;
        AttributeSize.QuadPart = Attribute->Resident.ValueLength;

        Status = ConvertResidentAttributeToNonResident(DeviceExt, AttrContext, BestOffset, FileRecord, &AttributeSize);
        ReleaseAttributeContext(AttrContext);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    return STATUS_SUCCESS;
}

/**
* @name NtfsGrowStream
*
* Makes a stream of a file at least Size bytes long; what it grows by reads as zeros.
*/
static
NTSTATUS
NtfsGrowStream(PDEVICE_EXTENSION Vcb,
               PNTFS_ATTR_CONTEXT AttrContext,
               ULONG AttrOffset,
               PFILE_RECORD_HEADER Holder,
               ULONGLONG Size)
{
    ULONGLONG OldSize = AttributeDataLength(AttrContext->pRecord);
    LARGE_INTEGER NewSize;
    NTSTATUS Status;

    if (Size <= OldSize)
        return STATUS_SUCCESS;

    NewSize.QuadPart = Size;
    if (AttrContext->pRecord->IsNonResident)
        Status = SetNonResidentAttributeDataLength(Vcb, AttrContext, AttrOffset, Holder, &NewSize);
    else
        Status = SetResidentAttributeDataLength(Vcb, AttrContext, AttrOffset, Holder, &NewSize);

    if (NT_SUCCESS(Status))
        Status = NtfsCommitAttributeContext(Vcb, AttrContext, Holder);
    if (NT_SUCCESS(Status))
        Status = NtfsZeroAttributeRange(Vcb, AttrContext, Holder, OldSize, Size);

    return Status;
}

/**
* @name NtfsWriteStreamAt
* @implemented
*
* Writes to a stream of a metadata file ($SDS of $Secure, $J of $UsnJrnl, ...) that has no
* FCB, growing it as needed. The caller serializes the writes to the stream.
*
* @param MftIndex
* The file's base record.
*/
NTSTATUS
NtfsWriteStreamAt(PDEVICE_EXTENSION Vcb,
                  ULONGLONG MftIndex,
                  PCWSTR StreamName,
                  ULONG StreamNameLength,
                  ULONGLONG Offset,
                  PVOID Buffer,
                  ULONG Length)
{
    PFILE_RECORD_HEADER BaseRecord, Holder = NULL;
    PNTFS_ATTR_CONTEXT AttrContext;
    ULONG AttrOffset, Written;
    NTSTATUS Status;

    BaseRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (BaseRecord == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = ReadFileRecord(Vcb, MftIndex, BaseRecord);
    if (NT_SUCCESS(Status))
        Status = FindAttribute(Vcb, BaseRecord, AttributeData, StreamName, StreamNameLength, &AttrContext, &AttrOffset);
    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BaseRecord);
        return Status;
    }

    Status = NtfsReadAttributeHolder(Vcb, AttrContext, BaseRecord, &Holder);
    if (NT_SUCCESS(Status))
        Status = NtfsGrowStream(Vcb, AttrContext, AttrOffset, Holder, Offset + Length);
    if (NT_SUCCESS(Status))
        Status = WriteAttribute(Vcb, AttrContext, Offset, Buffer, Length, &Written, Holder);
    if (NT_SUCCESS(Status) && Written != Length)
        Status = STATUS_UNEXPECTED_IO_ERROR;

    NtfsReleaseAttributeHolder(Vcb, BaseRecord, Holder);
    ReleaseAttributeContext(AttrContext);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, BaseRecord);

    return Status;
}

/**
* @name NtfsMakeRoomToConvert
*
* Makes sure a record has room for a resident attribute to become non-resident, whose header
* is bigger than an empty value's: other values move out to clusters of their own first.
*
* @param AttrOffset
* Offset of the attribute in FileRecord. Updated, along with AttrContext's copy of the
* attribute, when other attributes move.
*/
static
NTSTATUS
NtfsMakeRoomToConvert(PDEVICE_EXTENSION Vcb,
                      PNTFS_ATTR_CONTEXT AttrContext,
                      PULONG AttrOffset,
                      PFILE_RECORD_HEADER FileRecord,
                      ULONG NewRecordLength)
{
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + *AttrOffset);
    USHORT Instance = Attribute->Instance;
    PNTFS_ATTR_RECORD Copy;
    ULONG Offset;
    NTSTATUS Status;

    if (NewRecordLength <= Attribute->Length ||
        FileRecord->BytesInUse + (NewRecordLength - Attribute->Length) <= Vcb->NtfsInfo.BytesPerFileRecord)
    {
        return STATUS_SUCCESS;
    }

    Status = NtfsMakeRoomInFileRecord(Vcb, FileRecord, NewRecordLength - Attribute->Length, Instance);
    if (!NT_SUCCESS(Status))
        return Status;

    // Find the attribute again: what was before it may have shrunk
    for (Offset = FileRecord->AttributeOffset; ; Offset += Attribute->Length)
    {
        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + Offset);
        ASSERT(Attribute->Type != AttributeEnd);
        if (Attribute->Instance == Instance)
            break;
    }

    ASSERT(!Attribute->IsNonResident);

    Copy = ExAllocatePoolWithTag(NonPagedPool, Attribute->Length, TAG_NTFS);
    if (Copy == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlCopyMemory(Copy, Attribute, Attribute->Length);
    ExFreePoolWithTag(AttrContext->pRecord, TAG_NTFS);
    AttrContext->pRecord = Copy;
    *AttrOffset = Offset;

    return STATUS_SUCCESS;
}

/**
* @name SetResidentAttributeDataLength
* @implemented
*
* Called by SetAttributeDataLength() to set the size of a resident attribute, moving it out
* of the record when the record can't hold it.
*/
NTSTATUS
SetResidentAttributeDataLength(PDEVICE_EXTENSION Vcb,
                               PNTFS_ATTR_CONTEXT AttrContext,
                               ULONG AttrOffset,
                               PFILE_RECORD_HEADER FileRecord,
                               PLARGE_INTEGER DataSize)
{
    NTSTATUS Status;
    ULONG FreeBytes = Vcb->NtfsInfo.BytesPerFileRecord - FileRecord->BytesInUse;
    ULONG MaxValueLength;

    ASSERT(!AttrContext->pRecord->IsNonResident);

    // The value can grow into the attribute's own padding and whatever the record has free;
    // the attributes behind it move along (InternalSetResidentAttributeLength)
    MaxValueLength = AttrContext->pRecord->Length - AttrContext->pRecord->Resident.ValueOffset + FreeBytes;

    if (DataSize->QuadPart > AttrContext->pRecord->Resident.ValueLength &&
        (ULONGLONG)DataSize->QuadPart > MaxValueLength)
    {
        // The data no longer fits in the file record: push the attribute out of it, after
        // moving other values out if even its non-resident header doesn't fit
        Status = ConvertResidentAttributeToNonResident(Vcb,
                                                       AttrContext,
                                                       AttrOffset,
                                                       FileRecord,
                                                       DataSize);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    // set the new length of the resident attribute (if we didn't migrate it)
    if (!AttrContext->pRecord->IsNonResident)
        return InternalSetResidentAttributeLength(Vcb, AttrContext, FileRecord, AttrOffset, DataSize->LowPart);

    return STATUS_SUCCESS;
}

/**
* @name NtfsMapAttributeRuns
* @implemented
*
* Maps a byte range of a non-resident attribute onto the volume, collecting the
* physically contiguous runs it spans into a run list.
*
* @param Vcb
* Volume the attribute lives on
*
* @param Context
* Attribute to map. Its data run cache is updated to reflect where the mapping
* stopped.
*
* @param Offset
* Byte offset into the attribute to start mapping at
*
* @param Length
* How many bytes to map
*
* @param RunList
* Receives the runs. Must have been initialized by NtfsInitIoRunList().
*
* @param MappedLength
* Receives how many bytes were actually mapped, which is less than Length if
* the attribute's allocation ends first.
*
* @return
* STATUS_SUCCESS if the range was mapped, STATUS_END_OF_FILE if Offset lies
* beyond the last allocated cluster, or STATUS_INSUFFICIENT_RESOURCES.
*
* @remarks Holes are recorded as NTFS_SPARSE_LBO runs rather than rejected
* here: reads satisfy them by zeroing and writes fail on them, so the policy
* belongs to the caller.
*
*/
static
NTSTATUS
NtfsMapAttributeRuns(PDEVICE_EXTENSION Vcb,
                     PNTFS_ATTR_CONTEXT Context,
                     ULONGLONG Offset,
                     ULONG Length,
                     PNTFS_IO_RUN_LIST RunList,
                     PULONG MappedLength)
{
    const ULONG ClusterSize = Vcb->NtfsInfo.BytesPerCluster;
    ULONGLONG Vcn = Offset / ClusterSize;
    ULONGLONG TotalVcns = Context->pRecord->NonResident.HighestVCN + 1;
    ULONG WithinCluster = Offset % ClusterSize;
    NTSTATUS Status = STATUS_SUCCESS;

    *MappedLength = 0;
    if (Length && Vcn >= TotalVcns)
        return STATUS_END_OF_FILE;

    /* The MCB is already indexed by VCN. Re-encoding the entire stream for
     * every read both made lookup linear and capped it at one file record. */
    while (Length && Vcn < TotalVcns)
    {
        LONGLONG Lcn, Clusters;
        ULONGLONG Bytes;
        ULONG Piece;

        if (!FsRtlLookupLargeMcbEntry(&Context->DataRunsMCB, Vcn, &Lcn, &Clusters, NULL, NULL, NULL))
        {
            /* An unallocated tail is not represented by the MCB. */
            Lcn = -1;
            Clusters = TotalVcns - Vcn;
        }
        if (Clusters <= 0)
            return STATUS_FILE_CORRUPT_ERROR;
        Clusters = min((ULONGLONG)Clusters, TotalVcns - Vcn);
        Bytes = (ULONGLONG)Clusters * ClusterSize - WithinCluster;
        Piece = (ULONG)min(Bytes, Length);
        Status = NtfsAddIoRun(RunList, Lcn == -1 ? NTFS_SPARSE_LBO :
                              Lcn * ClusterSize + WithinCluster, Piece);
        if (!NT_SUCCESS(Status))
            break;
        *MappedLength += Piece;
        Length -= Piece;
        Vcn += ((ULONGLONG)WithinCluster + Piece) / ClusterSize;
        WithinCluster = ((ULONGLONG)WithinCluster + Piece) % ClusterSize;
    }
    return Status;
}

/**
* @name ReadAttributeToIrp
* @implemented
*
* Reads a range of an attribute, serving it out of the given IRP where the
* shape of the request allows it.
*
* @param Vcb
* Volume the attribute lives on
*
* @param Context
* Attribute to read from
*
* @param Offset
* Byte offset into the attribute to start reading at
*
* @param Buffer
* System-space buffer receiving the data
*
* @param Length
* How much to read, in bytes
*
* @param Irp
* The request being served, or NULL. When supplied and the range is a single
* aligned contiguous piece of the volume, the IRP goes straight to the storage
* stack and the disk transfers directly into the caller's pages.
*
* @param LengthRead
* Receives how much was read: less than Length at the end of the attribute, and
* zero on failure.
*
* @return
* The status of the transfer, so that of the disk if it could not be read.
*
* @remarks An IRP may only be passed when Buffer is the start of that IRP's
* buffer and nothing has been realigned or bounced, since a forwarded transfer
* lands at the beginning of the IRP's MDL.
*
*/
/* Keep attribute reads and writes coherent with metadata in the volume cache.
 * Before mount has initialized that cache, retain the IO-run bootstrap path. */
static
NTSTATUS
NtfsTransferAttributeRuns(PDEVICE_EXTENSION Vcb,
                          UCHAR MajorFunction,
                          PIRP Irp,
                          PUCHAR Buffer,
                          PNTFS_IO_RUN_LIST RunList,
                          BOOLEAN Direct,
                          PULONG Transferred)
{
    ULONG Index;
    NTSTATUS Status = STATUS_SUCCESS;

    *Transferred = 0;
    /* Paging file I/O goes straight to the disk. It is how Mm makes memory
     * free, so it must not need cache pages of its own, and nothing but Mm
     * ever reads or writes those clusters. */
    if (Vcb->StreamFileObject == NULL || Direct)
    {
        return NtfsPerformIrpIoRuns(Vcb->StorageDevice, MajorFunction,
                                    Vcb->NtfsInfo.BytesPerSector, Irp, Buffer,
                                    RunList, FALSE, Transferred);
    }

    for (Index = 0; Index < RunList->Count; Index++)
    {
        PNTFS_IO_RUN Run = &RunList->Runs[Index];
        PUCHAR Data = Buffer + Run->BufferOffset;

        if (Run->Lbo == NTFS_SPARSE_LBO)
        {
            ASSERT(MajorFunction == IRP_MJ_READ);
            _SEH2_TRY
            {
                RtlZeroMemory(Data, Run->ByteCount);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
        }
        else if (MajorFunction == IRP_MJ_READ)
        {
            Status = NtfsReadDiskCached(Vcb, Run->Lbo, Run->ByteCount, Data);
        }
        else
        {
            Status = NtfsWriteDiskCached(Vcb, Run->Lbo, Run->ByteCount, Data);
        }
        if (!NT_SUCCESS(Status))
            break;
        *Transferred += Run->ByteCount;
    }
    return Status;
}

NTSTATUS
ReadAttributeToIrp(PDEVICE_EXTENSION Vcb,
                   PNTFS_ATTR_CONTEXT Context,
                   ULONGLONG Offset,
                   PCHAR Buffer,
                   ULONG Length,
                   PIRP Irp,
                   PULONG LengthRead)
{
    ULONG AlreadyRead = 0;
    ULONG Transferred = 0;
    NTSTATUS Status = STATUS_SUCCESS;
    NTFS_IO_RUN_LIST RunList;

    *LengthRead = 0;

    if (!Context->pRecord->IsNonResident)
    {
        // We need to truncate Offset to a ULONG for pointer arithmetic
        // The check below should ensure that Offset is well within the range of 32 bits
        ULONG LittleOffset = (ULONG)Offset;

        // Ensure that offset isn't beyond the end of the attribute
        if (Offset > Context->pRecord->Resident.ValueLength)
            return STATUS_END_OF_FILE;
        if (Offset + Length > Context->pRecord->Resident.ValueLength)
            Length = (ULONG)(Context->pRecord->Resident.ValueLength - Offset);

        _SEH2_TRY
        {
            RtlCopyMemory(Buffer, (PVOID)((ULONG_PTR)Context->pRecord + Context->pRecord->Resident.ValueOffset + LittleOffset), Length);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
        if (NT_SUCCESS(Status))
            *LengthRead = Length;
        return Status;
    }

    /*
     * Non-resident attribute: map the requested range onto the volume, then
     * issue every run it spans in a single parallel batch.
     */

    NtfsInitIoRunList(&RunList);

    Status = NtfsMapAttributeRuns(Vcb, Context, Offset, Length, &RunList, &AlreadyRead);

    if (NT_SUCCESS(Status) && AlreadyRead != 0)
    {
        Status = NtfsTransferAttributeRuns(Vcb, IRP_MJ_READ, Irp, (PUCHAR)Buffer,
                                            &RunList, Context->DirectIo, &Transferred);
    }

    NtfsFreeIoRunList(&RunList);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Read failure (Status %lx)\n", Status);
        return Status;
    }

    if (Transferred < AlreadyRead)
    {
        DPRINT1("Short read: expected %lu bytes, got %lu\n", AlreadyRead, Transferred);
        AlreadyRead = Transferred;
    }

    *LengthRead = AlreadyRead;
    return STATUS_SUCCESS;
}

/* Reads a whole range of an attribute, or fails. */
NTSTATUS
ReadAttributeRange(PDEVICE_EXTENSION Vcb,
                   PNTFS_ATTR_CONTEXT Context,
                   ULONGLONG Offset,
                   PCHAR Buffer,
                   ULONG Length)
{
    ULONG LengthRead;
    NTSTATUS Status;

    Status = ReadAttributeToIrp(Vcb, Context, Offset, Buffer, Length, NULL, &LengthRead);
    if (NT_SUCCESS(Status) && LengthRead != Length)
        Status = STATUS_FILE_CORRUPT_ERROR;
    return Status;
}

/* The same with the number of bytes read as the result, 0 on failure. */

ULONG
ReadAttribute(PDEVICE_EXTENSION Vcb,
              PNTFS_ATTR_CONTEXT Context,
              ULONGLONG Offset,
              PCHAR Buffer,
              ULONG Length)
{
    ULONG LengthRead;

    ReadAttributeToIrp(Vcb, Context, Offset, Buffer, Length, NULL, &LengthRead);
    return LengthRead;
}


/**
* @name NtfsFillHolesForWrite
*
* Gives the holes of a sparse attribute that a write of Length bytes at Offset lands in
* their clusters, in whole allocation units, and writes the record holding the attribute.
*
* @param FileRecord
* The record holding the attribute, or NULL to read it.
*/
static
NTSTATUS
NtfsFillHolesForWrite(PDEVICE_EXTENSION Vcb,
                      PNTFS_ATTR_CONTEXT Context,
                      PFILE_RECORD_HEADER FileRecord,
                      ULONGLONG Offset,
                      ULONG Length)
{
    ULONG BytesPerCluster = Vcb->NtfsInfo.BytesPerCluster;
    ULONG Unit = NtfsAttributeIsSparse(Context) ? NtfsSparseUnitClusters(Context) : 1;
    ULONGLONG TotalVcns = Context->pRecord->NonResident.HighestVCN + 1;
    ULONGLONG StartVcn = (Offset / BytesPerCluster) / Unit * Unit;
    ULONGLONG EndVcn = min(ALIGN_UP_BY((Offset + Length + BytesPerCluster - 1) / BytesPerCluster, Unit), TotalVcns);
    ULONGLONG Vcn;
    PFILE_RECORD_HEADER Holder = FileRecord;
    PNTFS_ATTR_RECORD Attribute;
    ULONG AttrOffset;
    NTSTATUS Status;

    /* Nothing to do unless part of the range is a hole */
    for (Vcn = StartVcn; Vcn < EndVcn; )
    {
        LONGLONG Lbn, Count;

        if (!FsRtlLookupLargeMcbEntry(&Context->DataRunsMCB, Vcn, &Lbn, &Count, NULL, NULL, NULL) || Lbn == -1)
            break;
        Vcn += Count;
    }
    if (Vcn >= EndVcn)
        return STATUS_SUCCESS;

    /* A store earlier in this operation can have moved the stream out of the base record */
    if (Holder != NULL && Holder->MFTRecordNumber != (Context->FileMFTIndex & NTFS_MFT_MASK))
        Holder = NULL;

    if (Holder == NULL)
    {
        Holder = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
        if (Holder == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        Status = ReadFileRecord(Vcb, Context->FileMFTIndex & NTFS_MFT_MASK, Holder);
        if (!NT_SUCCESS(Status))
        {
            ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Holder);
            return Status;
        }
    }

    /* The attribute is the one of the record with its instance number */
    for (AttrOffset = Holder->AttributeOffset; ; AttrOffset += Attribute->Length)
    {
        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Holder + AttrOffset);
        ASSERT(Attribute->Type != AttributeEnd);
        if (Attribute->Type == AttributeEnd || Attribute->Instance == Context->pRecord->Instance)
            break;
    }

    if (Attribute->Type == AttributeEnd)
        Status = STATUS_FILE_CORRUPT_ERROR;
    else
        Status = NtfsAllocateSparseRange(Vcb, Context, AttrOffset, Holder, StartVcn, EndVcn - StartVcn);

    if (NT_SUCCESS(Status))
        Status = NtfsCommitAttributeContext(Vcb, Context, Holder);

    if (Holder != FileRecord)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Holder);

    return Status;
}

/**
* @name WriteAttribute
* @implemented
*
* Writes an NTFS attribute to the disk. It presently borrows a lot of code from ReadAttribute(),
* and it still needs more documentation / cleaning up.
*
* @param Vcb
* Volume Control Block indicating which volume to write the attribute to
*
* @param Context
* Pointer to an NTFS_ATTR_CONTEXT that has information about the attribute
*
* @param Offset
* Offset, in bytes, from the beginning of the attribute indicating where to start
* writing data
*
* @param Buffer
* The data that's being written to the device
*
* @param Length
* How much data will be written, in bytes
*
* @param RealLengthWritten
* Pointer to a ULONG which will receive how much data was written, in bytes
*
* @param FileRecord
* Optional pointer to a FILE_RECORD_HEADER that contains a copy of the file record
* being written to. Can be NULL, in which case the file record will be read from disk.
* If not-null, WriteAttribute() will skip reading from disk, and FileRecord
* will be updated with the newly-written attribute before the function returns.
*
* @return
* STATUS_SUCCESS if successful, an error code otherwise. STATUS_NOT_IMPLEMENTED if
* writing to a sparse file.
*
* @remarks Note that in this context the word "attribute" isn't referring read-only, hidden,
* etc. - the file's data is actually stored in an attribute in NTFS parlance.
*
*/

/* Non-resident metadata, which is logged here: everything but file data,
 * and the file records themselves, whose writes UpdateFileRecord logs. */
BOOLEAN
NtfsAttributeIsMetadata(PNTFS_ATTR_CONTEXT Context)
{
    return Context->pRecord->Type != AttributeData ||
           Context->FileMFTIndex < NTFS_FILE_FIRST_USER_FILE;
}

static NTSTATUS
NtfsLogMetadataRuns(PDEVICE_EXTENSION Vcb,
                    PNTFS_IO_RUN_LIST RunList,
                    const UCHAR *Buffer,
                    ULONGLONG Offset,
                    PNTFS_LOG_METADATA_WRITE LogWrite)
{
    NTFS_LOG_EXTENT Extents[NTFS_LOG_METADATA_EXTENTS];
    ULONG i;
    NTSTATUS Status;

    if (RunList->Count > RTL_NUMBER_OF(Extents))
    {
        /* Too fragmented to log: the volume is checked after a crash. */
        LogWrite->Pending.Lsn = 0;
        Status = NtfsLfsBeginUnloggedWrite(Vcb->LfsWriter);
        LogWrite->Unlogged = NT_SUCCESS(Status);
        return Status;
    }
    for (i = 0; i < RunList->Count; i++)
    {
        /* Holes are filled before a write maps its runs. */
        ASSERT(RunList->Runs[i].Lbo != NTFS_SPARSE_LBO);
        Extents[i].DiskOffset = RunList->Runs[i].Lbo;
        Extents[i].Length = RunList->Runs[i].ByteCount;
        Extents[i].BufferOffset = RunList->Runs[i].BufferOffset;
    }
    return NtfsLfsBeginMetadataWrite(Vcb->LfsWriter, Extents, RunList->Count, Buffer, Offset, LogWrite);
}

static NTSTATUS
WriteAttributeInternal(PDEVICE_EXTENSION Vcb,
                       PNTFS_ATTR_CONTEXT Context,
                       ULONGLONG Offset,
                       const PUCHAR Buffer,
                       ULONG Length,
                       PULONG RealLengthWritten,
                       PFILE_RECORD_HEADER FileRecord,
                       PIRP Irp,
                       BOOLEAN Logged)
{
    ULONG MappedLength = 0;
    ULONG Transferred = 0;
    NTSTATUS Status;
    BOOLEAN FileRecordAllocated = FALSE;
    NTFS_IO_RUN_LIST RunList;


    DPRINT("WriteAttribute(%p, %p, %I64u, %p, %lu, %p, %p)\n", Vcb, Context, Offset, Buffer, Length, RealLengthWritten, FileRecord);

    *RealLengthWritten = 0;
    NtfsInitIoRunList(&RunList);

    // is this a resident attribute?
    if (!Context->pRecord->IsNonResident)
    {
        ULONG AttributeOffset;
        PNTFS_ATTR_CONTEXT FoundContext;
        PNTFS_ATTR_RECORD Destination;
        PFILE_RECORD_HEADER Holder;

        // Ensure requested data is within the bounds of the attribute
        ASSERT(Offset + Length <= Context->pRecord->Resident.ValueLength);

        if (Offset + Length > Context->pRecord->Resident.ValueLength)
        {
            DPRINT1("DRIVER ERROR: Attribute is too small!\n");
            return STATUS_INVALID_PARAMETER;
        }

        // Do we need to read the file record?
        if (FileRecord == NULL)
        {
            FileRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
            if (!FileRecord)
            {
                DPRINT1("Error: Couldn't allocate file record!\n");
                return STATUS_NO_MEMORY;
            }

            FileRecordAllocated = TRUE;

            // read the file record
            Status = ReadFileRecord(Vcb, Context->FileMFTIndex & NTFS_MFT_MASK, FileRecord);
            if (!NT_SUCCESS(Status))
            {
                ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);
                return Status;
            }
        }

        // find where to write the attribute data to
        Status = FindAttribute(Vcb, FileRecord,
                               Context->pRecord->Type,
                               (PCWSTR)((ULONG_PTR)Context->pRecord + Context->pRecord->NameOffset),
                               Context->pRecord->NameLength,
                               &FoundContext,
                               &AttributeOffset);

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ERROR: Couldn't find matching attribute!\n");
            if(FileRecordAllocated)
                ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);
            return Status;
        }

        // The attribute list of a base record can lead to another record: the offset is one in that
        Status = NtfsReadAttributeHolder(Vcb, FoundContext, FileRecord, &Holder);
        if (!NT_SUCCESS(Status))
        {
            ReleaseAttributeContext(FoundContext);
            if (FileRecordAllocated)
                ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);
            return Status;
        }

        Destination = (PNTFS_ATTR_RECORD)((ULONG_PTR)Holder + AttributeOffset);

        DPRINT("Offset: %I64u, AttributeOffset: %u, ValueOffset: %u\n", Offset, AttributeOffset, Context->pRecord->Resident.ValueLength);

        // Will we be writing past the end of the allocated file record?
        if (Offset + Length + AttributeOffset + Context->pRecord->Resident.ValueOffset > Vcb->NtfsInfo.BytesPerFileRecord)
        {
            DPRINT1("DRIVER ERROR: Data being written extends past end of file record!\n");
            NtfsReleaseAttributeHolder(Vcb, FileRecord, Holder);
            ReleaseAttributeContext(FoundContext);
            if (FileRecordAllocated)
                ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);
            return STATUS_INVALID_PARAMETER;
        }

        // copy the data being written into the file record. We cast Offset to ULONG, which is safe because it's range has been verified.
        RtlCopyMemory((PCHAR)((ULONG_PTR)Destination + Context->pRecord->Resident.ValueOffset + (ULONG)Offset), Buffer, Length);

        Status = UpdateFileRecord(Vcb, Holder->MFTRecordNumber, Holder);

        // Update the context's copy of the resident attribute
        ASSERT(Context->pRecord->Length == Destination->Length);
        RtlCopyMemory((PVOID)Context->pRecord, Destination, Context->pRecord->Length);

        NtfsReleaseAttributeHolder(Vcb, FileRecord, Holder);
        ReleaseAttributeContext(FoundContext);
        if (FileRecordAllocated)
            ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);

        if (NT_SUCCESS(Status))
            *RealLengthWritten = Length;

        return Status;
    }

    // This is a non-resident attribute: map the requested range onto the
    // volume, then issue every run it spans in a single parallel batch.

    /* A write into a hole gives the attribute clusters first. Holes belong to sparse
     * attributes; a compressed one stores its units differently. */
    if (!(Context->pRecord->Flags & NTFS_ATTR_COMPRESSION_MASK))
    {
        Status = NtfsFillHolesForWrite(Vcb, Context, FileRecord, Offset, Length);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    Status = NtfsMapAttributeRuns(Vcb, Context, Offset, Length, &RunList, &MappedLength);

    if (NT_SUCCESS(Status) && MappedLength < Length)
    {
        // The attribute's allocation ends before the request does.
        // TODO: assign new clusters to the end of the file.
        // [We can reach here by creating a new file record when the MFT isn't large enough]
        DPRINT1("FIXME: Attribute needs to be enlarged (mapped %lu of %lu bytes).\n",
                MappedLength, Length);
        Status = STATUS_END_OF_FILE;
    }

    if (NT_SUCCESS(Status))
    {
        BOOLEAN Metadata = !Logged && !Context->DirectIo && NtfsAttributeIsMetadata(Context);
        NTFS_LOG_METADATA_WRITE LogWrite;

        /* Metadata is logged before it is written, as file records are. */
        if (Metadata)
            Status = NtfsLogMetadataRuns(Vcb, &RunList, Buffer, Offset, &LogWrite);
        /* NtfsPerformIrpIoRuns() rejects sparse runs on IRP_MJ_WRITE: holes are
         * filled above, and only a compressed attribute still has them */
        if (NT_SUCCESS(Status))
        {
            Status = NtfsTransferAttributeRuns(Vcb, IRP_MJ_WRITE, Irp, (PUCHAR)Buffer,
                                                &RunList, Context->DirectIo, &Transferred);
            if (Metadata)
                NtfsLfsEndMetadataWrite(Vcb->LfsWriter, &LogWrite);
        }
    }

    NtfsFreeIoRunList(&RunList);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Write failure (Status %lx)\n", Status);
        *RealLengthWritten = 0;
        return Status;
    }

    *RealLengthWritten = Transferred;

    if (Transferred < Length)
    {
        DPRINT1("Short write: expected %lu bytes, wrote %lu\n", Length, Transferred);
        Status = STATUS_UNEXPECTED_IO_ERROR;
    }

    return Status;
}

NTSTATUS
WriteAttributeFromIrp(PDEVICE_EXTENSION Vcb,
                      PNTFS_ATTR_CONTEXT Context,
                      ULONGLONG Offset,
                      const PUCHAR Buffer,
                      ULONG Length,
                      PULONG RealLengthWritten,
                      PFILE_RECORD_HEADER FileRecord,
                      PIRP Irp)
{
    return WriteAttributeInternal(Vcb, Context, Offset, Buffer, Length,
                                  RealLengthWritten, FileRecord, Irp, FALSE);
}

NTSTATUS
WriteAttribute(PDEVICE_EXTENSION Vcb,
               PNTFS_ATTR_CONTEXT Context,
               ULONGLONG Offset,
               const PUCHAR Buffer,
               ULONG Length,
               PULONG RealLengthWritten,
               PFILE_RECORD_HEADER FileRecord)
{
    return WriteAttributeInternal(Vcb, Context, Offset, Buffer, Length,
                                  RealLengthWritten, FileRecord, NULL, FALSE);
}

/**
* @name NtfsReadUpCaseTable
* @implemented
*
* Loads the volume's $UpCase file, which defines how NTFS folds case.
*
* @param Vcb
* Volume to load the table for
*
* @return
* STATUS_SUCCESS if the table was loaded, otherwise the failure that stopped
* us. A volume without a usable $UpCase is not a valid NTFS volume.
*
* @remarks Every NTFS volume carries this file at a fixed MFT index. It is one
* upcased code point per UCS-2 value, so exactly 128 KB.
*
*/
static
NTSTATUS
NtfsReadUpCaseTable(PDEVICE_EXTENSION Vcb)
{
    PFILE_RECORD_HEADER FileRecord;
    PNTFS_ATTR_CONTEXT DataContext;
    NTSTATUS Status;
    ULONGLONG Size;
    ULONG Read;

    FileRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (FileRecord == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = ReadFileRecord(Vcb, NTFS_FILE_UPCASE, FileRecord);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Couldn't read the $UpCase file record!\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);
        return Status;
    }

    Status = FindAttribute(Vcb, FileRecord, AttributeData, L"", 0, &DataContext, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("$UpCase has no data stream!\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);
        return Status;
    }

    Size = AttributeDataLength(DataContext->pRecord);
    if (Size != (0x10000 * sizeof(WCHAR)))
    {
        DPRINT1("$UpCase is %I64u bytes, expected %u\n", Size, 0x10000 * sizeof(WCHAR));
        ReleaseAttributeContext(DataContext);
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);
        return STATUS_UNRECOGNIZED_VOLUME;
    }

    Vcb->UpCaseTable = ExAllocatePoolWithTag(NonPagedPool, (ULONG)Size, TAG_NTFS);
    if (Vcb->UpCaseTable == NULL)
    {
        ReleaseAttributeContext(DataContext);
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Read = ReadAttribute(Vcb, DataContext, 0, (PCHAR)Vcb->UpCaseTable, (ULONG)Size);

    ReleaseAttributeContext(DataContext);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);

    if (Read != Size)
    {
        DPRINT1("Short read of $UpCase: %lu of %I64u bytes\n", Read, Size);
        ExFreePoolWithTag(Vcb->UpCaseTable, TAG_NTFS);
        Vcb->UpCaseTable = NULL;
        return STATUS_UNSUCCESSFUL;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
NtfsLoadUpCaseTable(PDEVICE_EXTENSION Vcb)
{
    return NtfsReadUpCaseTable(Vcb);
}

/* Turns a file record from its on-disk form into the one in memory. */
static NTSTATUS
NtfsFixupFileRecord(PDEVICE_EXTENSION Vcb,
                    PFILE_RECORD_HEADER Record)
{
    ULONG RecordSize = Vcb->NtfsInfo.BytesPerFileRecord;

    ASSERT(Vcb->NtfsInfo.BytesPerSector != 0);
    if (Record->Ntfs.Type != NRH_FILE_TYPE ||
        Record->Ntfs.UsaCount != RecordSize / Vcb->NtfsInfo.BytesPerSector + 1 ||
        Record->Ntfs.UsaOffset < sizeof(NTFS_RECORD_HEADER) ||
        (ULONG)Record->Ntfs.UsaOffset + Record->Ntfs.UsaCount * sizeof(USHORT) > RecordSize)
        return STATUS_FILE_CORRUPT_ERROR;

    /* Apply update sequence array fixups. */
    DPRINT("Sequence number: %u\n", Record->SequenceNumber);
    return FixupUpdateSequenceArray(Vcb, &Record->Ntfs, RecordSize);
}

/* Reads one of the first records of the MFT from its copy in $MFTMirr, which
 * the boot sector locates: $MFT's own record can be the one that is damaged,
 * when the power went away while it was written. */
NTSTATUS
NtfsReadFileRecordCopy(PDEVICE_EXTENSION Vcb,
                       ULONGLONG Index,
                       PFILE_RECORD_HEADER Record)
{
    NTSTATUS Status;

    if (Index >= NTFS_MIRRORED_RECORDS ||
        Vcb->NtfsInfo.MftMirrStart.QuadPart == 0 ||
        Vcb->NtfsInfo.MftMirrStart.QuadPart >= Vcb->NtfsInfo.ClusterCount)
        return STATUS_FILE_CORRUPT_ERROR;

    Status = NtfsReadDiskCached(Vcb,
                                Vcb->NtfsInfo.MftMirrStart.QuadPart * Vcb->NtfsInfo.BytesPerCluster +
                                Index * Vcb->NtfsInfo.BytesPerFileRecord,
                                Vcb->NtfsInfo.BytesPerFileRecord,
                                (PUCHAR)Record);
    if (NT_SUCCESS(Status))
        Status = NtfsFixupFileRecord(Vcb, Record);
    if (NT_SUCCESS(Status))
        Status = NtfsCheckFileRecord(Vcb, Index, Record);
    if (NT_SUCCESS(Status))
        DPRINT1("File record %I64u is damaged, using its copy\n", Index);
    return Status;
}

static NTSTATUS
NtfsReadMftRecord(PDEVICE_EXTENSION Vcb,
               ULONGLONG index,
               PFILE_RECORD_HEADER file,
               BOOLEAN AllowUnused)
{
    ULONG i, RecordSize = Vcb->NtfsInfo.BytesPerFileRecord;
    NTSTATUS Status;

    DPRINT("ReadFileRecord(%p, %I64x, %p)\n", Vcb, index, file);

    /* Not while the record is being written: see MftRecordResource */
    ExAcquireResourceSharedLite(&Vcb->MftRecordResource, TRUE);
    _SEH2_TRY
    {
        Status = ReadAttributeRange(Vcb, Vcb->MFTContext, index * RecordSize, (PCHAR)file, RecordSize);
    }
    _SEH2_FINALLY
    {
        ExReleaseResourceLite(&Vcb->MftRecordResource);
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Reading file record %I64u failed: 0x%lx\n", index, Status);
        return Status;
    }

    /* A bitmap-selected free slot can be uninitialized. It has no sequence
     * number or update sequence array to recover yet. */
    if (AllowUnused)
    {
        for (i = 0; i < RecordSize; ++i)
            if (((PUCHAR)file)[i] != 0)
                break;
        if (i == RecordSize)
            return STATUS_SUCCESS;
    }

    Status = NtfsFixupFileRecord(Vcb, file);
    if (!NT_SUCCESS(Status))
        return Status;

    /* A free slot is only taken for its sequence number: it may hold anything */
    if (AllowUnused && !(file->Flags & FRH_IN_USE))
        return STATUS_SUCCESS;

    return NtfsCheckFileRecord(Vcb, index, file);
}

static NTSTATUS
ReadFileRecordInternal(PDEVICE_EXTENSION Vcb,
                       ULONGLONG Index,
                       PFILE_RECORD_HEADER Record,
                       BOOLEAN AllowUnused)
{
    NTSTATUS Status;

    Status = NtfsReadMftRecord(Vcb, Index, Record, AllowUnused);
    if (!NT_SUCCESS(Status) && Index < NTFS_MIRRORED_RECORDS &&
        NT_SUCCESS(NtfsReadFileRecordCopy(Vcb, Index, Record)))
    {
        Status = STATUS_SUCCESS;
    }
    return Status;
}

NTSTATUS
NtfsReadFileRecordEx(PDEVICE_EXTENSION Vcb, ULONGLONG Index,
                     PFILE_RECORD_HEADER Record, BOOLEAN AllowUnused)
{
    NTSTATUS Status;

    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(&Vcb->MftContextResource, TRUE);
    _SEH2_TRY
    {
        Status = ReadFileRecordInternal(Vcb, Index, Record, AllowUnused);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
        ExReleaseResourceLite(&Vcb->MftContextResource);
        KeLeaveCriticalRegion();
        _SEH2_YIELD(ExRaiseStatus(Status));
    }
    _SEH2_END;
    ExReleaseResourceLite(&Vcb->MftContextResource);
    KeLeaveCriticalRegion();
    return Status;
}

NTSTATUS
ReadFileRecord(PDEVICE_EXTENSION Vcb, ULONGLONG Index, PFILE_RECORD_HEADER Record)
{
    return NtfsReadFileRecordEx(Vcb, Index, Record, FALSE);
}

/* Reads a record that the attribute list of BaseRecord names. One that isn't in use, or
 * belongs to another file, must not be read or changed as part of this one. */
NTSTATUS
NtfsReadExtensionRecord(PDEVICE_EXTENSION Vcb,
                        PFILE_RECORD_HEADER BaseRecord,
                        ULONGLONG Index,
                        PFILE_RECORD_HEADER Record)
{
    NTSTATUS Status;

    Status = ReadFileRecord(Vcb, Index, Record);
    if (!NT_SUCCESS(Status))
        return Status;

    if (!(Record->Flags & FRH_IN_USE) ||
        Record->BaseFileRecord == 0 ||
        (Record->BaseFileRecord & NTFS_MFT_MASK) != BaseRecord->MFTRecordNumber)
    {
        DPRINT1("Record %I64u isn't an extension record of file %lu\n", Index, BaseRecord->MFTRecordNumber);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    return STATUS_SUCCESS;
}

/**
* @name NtfsUpdateDuplicatedInformation
* @implemented
*
* Pushes the fields NTFS keeps in more than one place out to all of them.
*
* @param Vcb
* Volume the file lives on
*
* @param FileRecord
* The file's record, already holding the new values in $STANDARD_INFORMATION
* and its $DATA attribute
*
* @param MFTIndex
* MFT index of the file
*
* @param Flags
* Which groups of fields changed; see NTFS_FILENAME_UPDATE_*
*
* @param CaseSensitive
* Whether the parent's index should be searched case-sensitively
*
* @return
* STATUS_SUCCESS once every copy agrees, or the status of the failing update.
*
* @remarks NTFS stores a file's sizes, timestamps and attributes three times:
* in $STANDARD_INFORMATION, in the record's own $FILE_NAME, and again in the
* parent directory's index entry. Windows funnels all three through one
* routine (NtfsUpdateDuplicateInfo) precisely so they cannot drift; this is
* that funnel. Callers change $STANDARD_INFORMATION and then say what moved.
*
* The file record is written back here, so callers need not write it again.
*
* The directory flag is the one field that does not come from
* $STANDARD_INFORMATION -- NTFS masks it out of there and keeps it in the
* record header -- so it is restored from the header on the way past.
*/
NTSTATUS
NtfsUpdateDuplicatedInformation(PDEVICE_EXTENSION Vcb,
                                PFILE_RECORD_HEADER FileRecord,
                                ULONGLONG MFTIndex,
                                ULONG Flags,
                                BOOLEAN CaseSensitive)
{
    NTFS_FILENAME_UPDATE Update;
    PSTANDARD_INFORMATION StdInfo;
    PFILENAME_ATTRIBUTE FileName;
    PFILE_RECORD_HEADER Holder;
    UNICODE_STRING Name;
    ULONGLONG ParentMFTIndex;
    ULONG DirFlag;
    NTSTATUS Status;

    if (Flags == 0)
        return STATUS_SUCCESS;

    StdInfo = GetStandardInformationFromRecord(Vcb, FileRecord);
    if (!StdInfo)
        return STATUS_FILE_CORRUPT_ERROR;

    Status = NtfsGetFileNameHolder(Vcb, FileRecord, &Holder, &FileName);
    /* A POSIX unlink can leave a nameless file open. */
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND && FileRecord->LinkCount == 0)
        return UpdateFileRecord(Vcb, MFTIndex, FileRecord);
    if (!NT_SUCCESS(Status))
        return Status;

    DirFlag = (FileRecord->Flags & FRH_DIRECTORY) ? NTFS_FILE_TYPE_DIRECTORY : 0;

    RtlZeroMemory(&Update, sizeof(Update));
    Update.Flags = Flags;

    if (Flags & NTFS_FILENAME_UPDATE_TIMES)
    {
        Update.CreationTime = StdInfo->CreationTime;
        Update.LastWriteTime = StdInfo->LastWriteTime;
        Update.ChangeTime = StdInfo->ChangeTime;
        Update.LastAccessTime = StdInfo->LastAccessTime;

        FileName->CreationTime = StdInfo->CreationTime;
        FileName->LastWriteTime = StdInfo->LastWriteTime;
        FileName->ChangeTime = StdInfo->ChangeTime;
        FileName->LastAccessTime = StdInfo->LastAccessTime;
    }

    if (Flags & NTFS_FILENAME_UPDATE_ATTRS)
    {
        Update.FileAttributes = StdInfo->FileAttribute | DirFlag;
        FileName->FileAttributes = Update.FileAttributes;
    }

    if (Flags & NTFS_FILENAME_UPDATE_SIZES)
    {
        /* Sizes come from the unnamed $DATA attribute, the same way the times
         * come from $STANDARD_INFORMATION: one source of truth per field. */
        Update.DataSize = NtfsGetFileSize(Vcb, FileRecord, L"", 0, &Update.AllocatedSize);

        FileName->DataSize = Update.DataSize;
        FileName->AllocatedSize = Update.AllocatedSize;
    }

    Status = UpdateFileRecord(Vcb, MFTIndex, FileRecord);
    if (NT_SUCCESS(Status) && Holder != FileRecord)
        Status = UpdateFileRecord(Vcb, Holder->MFTRecordNumber, Holder);
    if (NT_SUCCESS(Status))
    {
        ParentMFTIndex = FileName->DirectoryFileReferenceNumber & NTFS_MFT_MASK;
        Name.Buffer = FileName->Name;
        Name.Length = Name.MaximumLength = FileName->NameLength * sizeof(WCHAR);
        Status = UpdateFileNameRecord(Vcb, ParentMFTIndex, &Name, FALSE, &Update, CaseSensitive);
    }
    NtfsReleaseAttributeHolder(Vcb, FileRecord, Holder);
    return Status;
}

/**
* Searches a file's parent directory (given the parent's index in the mft)
* for the given file. Upon finding an index entry for that file, refreshes the
* fields of that entry's $FILE_NAME attribute named by Update->Flags.
*
* (Most of this code was copied from NtfsFindMftRecord)
*/
static
NTSTATUS
UpdateFileNameRecordWorker(PDEVICE_EXTENSION Vcb,
                           ULONGLONG ParentMFTIndex,
                           PUNICODE_STRING FileName,
                           BOOLEAN DirSearch,
                           PNTFS_FILENAME_UPDATE Update,
                           BOOLEAN CaseSensitive)
{
    PFILE_RECORD_HEADER MftRecord;
    PNTFS_ATTR_CONTEXT IndexRootCtx;
    PINDEX_ROOT_ATTRIBUTE IndexRoot;
    PCHAR IndexRecord;
    PINDEX_ENTRY_ATTRIBUTE IndexEntry, IndexEntryEnd;
    NTSTATUS Status;
    ULONG CurrentEntry = 0;

    DPRINT("UpdateFileNameRecord(%p, %I64d, %wZ, %s, %lx, %s)\n",
           Vcb,
           ParentMFTIndex,
           FileName,
           DirSearch ? "TRUE" : "FALSE",
           Update->Flags,
           CaseSensitive ? "TRUE" : "FALSE");

    if (Update->Flags == 0)
        return STATUS_SUCCESS;

    MftRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (MftRecord == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = ReadFileRecord(Vcb, ParentMFTIndex, MftRecord);
    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MftRecord);
        return Status;
    }

    ASSERT(MftRecord->Ntfs.Type == NRH_FILE_TYPE);
    Status = FindAttribute(Vcb, MftRecord, AttributeIndexRoot, L"$I30", 4, &IndexRootCtx, NULL);
    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MftRecord);
        return Status;
    }

    IndexRecord = ExAllocatePoolWithTag(NonPagedPool, Vcb->NtfsInfo.BytesPerIndexRecord, TAG_NTFS);
    if (IndexRecord == NULL)
    {
        ReleaseAttributeContext(IndexRootCtx);
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MftRecord);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // ReadAttribute returns the bytes it read
    if (ReadAttribute(Vcb, IndexRootCtx, 0, IndexRecord, (ULONG)AttributeDataLength(IndexRootCtx->pRecord)) !=
        AttributeDataLength(IndexRootCtx->pRecord))
    {
        Status = STATUS_UNEXPECTED_IO_ERROR;
        DPRINT1("ERROR: Failed to read Index Root!\n");
        ExFreePoolWithTag(IndexRecord, TAG_NTFS);
        ReleaseAttributeContext(IndexRootCtx);
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MftRecord);
        return Status;
    }

    IndexRoot = (PINDEX_ROOT_ATTRIBUTE)IndexRecord;
    IndexEntry = (PINDEX_ENTRY_ATTRIBUTE)((PCHAR)&IndexRoot->Header + IndexRoot->Header.FirstEntryOffset);
    // Index root is always resident.
    /* TotalSizeOfEntries is measured from the index header, not from the
     * start of the attribute, and FirstEntryOffset above already is. */
    IndexEntryEnd = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&IndexRoot->Header + IndexRoot->Header.TotalSizeOfEntries);

    DPRINT("IndexRecordSize: %x IndexBlockSize: %x\n", Vcb->NtfsInfo.BytesPerIndexRecord, IndexRoot->SizeOfEntry);

    Status = UpdateIndexEntryFileName(Vcb,
                                      MftRecord,
                                      IndexRecord,
                                      IndexRoot->SizeOfEntry,
                                      IndexEntry,
                                      IndexEntryEnd,
                                      FileName,
                                      &CurrentEntry,
                                      &CurrentEntry,
                                      DirSearch,
                                      Update,
                                      CaseSensitive);

    if (Status == STATUS_PENDING)
    {
        // we need to write the index root attribute back to disk
        ULONG LengthWritten;
        Status = WriteAttribute(Vcb, IndexRootCtx, 0, (PUCHAR)IndexRecord, AttributeDataLength(IndexRootCtx->pRecord), &LengthWritten, MftRecord);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ERROR: Couldn't update Index Root!\n");
        }

    }

    ReleaseAttributeContext(IndexRootCtx);
    ExFreePoolWithTag(IndexRecord, TAG_NTFS);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MftRecord);

    return Status;
}

/* The worker rewrites the directory record from a copy it reads, so it
 * must not overlap any other update of a directory index */
NTSTATUS
UpdateFileNameRecord(PDEVICE_EXTENSION Vcb,
                     ULONGLONG ParentMFTIndex,
                     PUNICODE_STRING FileName,
                     BOOLEAN DirSearch,
                     PNTFS_FILENAME_UPDATE Update,
                     BOOLEAN CaseSensitive)
{
    NTSTATUS Status;

    KeEnterCriticalRegion();
    NtfsAcquireIndexExclusive(Vcb);
    Status = UpdateFileNameRecordWorker(Vcb, ParentMFTIndex, FileName, DirSearch, Update, CaseSensitive);
    NtfsReleaseIndexExclusive(Vcb);
    KeLeaveCriticalRegion();

    return Status;
}

static
PINDEX_ENTRY_ATTRIBUTE
SeekIndexEntry(PUNICODE_STRING FileName,
               PINDEX_ENTRY_ATTRIBUTE FirstEntry,
               PINDEX_ENTRY_ATTRIBUTE LastEntry,
               BOOLEAN CaseSensitive,
               PBOOLEAN Found);

static
VOID
NtfsApplyFileNameUpdate(PINDEX_ENTRY_ATTRIBUTE IndexEntry,
                        PNTFS_FILENAME_UPDATE Update)
{
    if (Update->Flags & NTFS_FILENAME_UPDATE_REPLACE)
    {
        /* The name collates to the existing key, so its place and
         * length in the index do not change. */
        ASSERT(IndexEntry->FileName.NameLength == Update->FileName->NameLength);
        IndexEntry->Data.Directory.IndexedFile = Update->FileReference;
        RtlCopyMemory(&IndexEntry->FileName, Update->FileName,
                      FIELD_OFFSET(FILENAME_ATTRIBUTE, Name) +
                      Update->FileName->NameLength * sizeof(WCHAR));
    }

    if (Update->Flags & NTFS_FILENAME_UPDATE_SIZES)
    {
        IndexEntry->FileName.DataSize = Update->DataSize;
        IndexEntry->FileName.AllocatedSize = Update->AllocatedSize;
    }

    if (Update->Flags & NTFS_FILENAME_UPDATE_TIMES)
    {
        IndexEntry->FileName.CreationTime = Update->CreationTime;
        IndexEntry->FileName.ChangeTime = Update->ChangeTime;
        IndexEntry->FileName.LastWriteTime = Update->LastWriteTime;
        IndexEntry->FileName.LastAccessTime = Update->LastAccessTime;
    }

    if (Update->Flags & NTFS_FILENAME_UPDATE_ATTRS)
    {
        IndexEntry->FileName.FileAttributes = Update->FileAttributes;
    }
}

/**
* Searches a directory index and applies the requested update to the $FILE_NAME
* attribute of the proper index entry.
*/
NTSTATUS
UpdateIndexEntryFileName(PDEVICE_EXTENSION Vcb,
                         PFILE_RECORD_HEADER MftRecord,
                         PCHAR IndexRecord,
                         ULONG IndexBlockSize,
                         PINDEX_ENTRY_ATTRIBUTE FirstEntry,
                         PINDEX_ENTRY_ATTRIBUTE LastEntry,
                         PUNICODE_STRING FileName,
                         PULONG StartEntry,
                         PULONG CurrentEntry,
                         BOOLEAN DirSearch,
                         PNTFS_FILENAME_UPDATE Update,
                         BOOLEAN CaseSensitive)
{
    NTSTATUS Status;
    ULONG RecordOffset;
    PINDEX_ENTRY_ATTRIBUTE IndexEntry;
    PNTFS_ATTR_CONTEXT IndexAllocationCtx;
    ULONGLONG IndexAllocationSize;
    PINDEX_BUFFER IndexBuffer;

    DPRINT("UpdateIndexEntryFileName(%p, %p, %p, %lu, %p, %p, %wZ, %lu, %lu, %s, %lx, %s)\n",
           Vcb,
           MftRecord,
           IndexRecord,
           IndexBlockSize,
           FirstEntry,
           LastEntry,
           FileName,
           *StartEntry,
           *CurrentEntry,
           DirSearch ? "TRUE" : "FALSE",
           Update->Flags,
           CaseSensitive ? "TRUE" : "FALSE");

    /* Exact lookup fast path: descend the $I30 B-tree iteratively in O(log N)
     * instead of scanning every index allocation block linearly. */
    if (!DirSearch && IndexRecord != NULL && Vcb != NULL && MftRecord != NULL)
    {
        BOOLEAN Found;

        IndexEntry = SeekIndexEntry(FileName, FirstEntry, LastEntry, CaseSensitive, &Found);
        if (Found)
        {
            NtfsApplyFileNameUpdate(IndexEntry, Update);
            return STATUS_PENDING;
        }

        if (!(IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE))
            return STATUS_OBJECT_PATH_NOT_FOUND;

        Status = FindAttribute(Vcb, MftRecord, AttributeIndexAllocation, L"$I30", 4, &IndexAllocationCtx, NULL);
        if (!NT_SUCCESS(Status))
        {
            DPRINT("Corrupted filesystem!\n");
            return Status;
        }

        IndexAllocationSize = AttributeDataLength(IndexAllocationCtx->pRecord);
        {
            ULONGLONG Vcn = GetIndexEntryVCN(IndexEntry);
            ULONG Depth;

            Status = STATUS_OBJECT_PATH_NOT_FOUND;
            for (Depth = 0; Depth < NTFS_MAX_INDEX_DEPTH; Depth++)
            {
                ULONGLONG Offset = GetAllocationOffsetFromVCN(Vcb, IndexBlockSize, Vcn);
                if (Offset + IndexBlockSize > IndexAllocationSize)
                {
                    Status = STATUS_DATA_ERROR;
                    break;
                }

                if (ReadAttribute(Vcb, IndexAllocationCtx, Offset, IndexRecord, IndexBlockSize) != IndexBlockSize)
                {
                    Status = STATUS_UNSUCCESSFUL;
                    break;
                }

                Status = NtfsFixupIndexBuffer(Vcb, IndexAllocationCtx, (PINDEX_BUFFER)IndexRecord, IndexBlockSize);
                if (!NT_SUCCESS(Status))
                    break;

                IndexBuffer = (PINDEX_BUFFER)IndexRecord;
                if (IndexBuffer->Ntfs.Type != NRH_INDX_TYPE)
                {
                    Status = STATUS_DATA_ERROR;
                    break;
                }
                ASSERT(IndexBuffer->Header.AllocatedSize + FIELD_OFFSET(INDEX_BUFFER, Header) == IndexBlockSize);
                FirstEntry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&IndexBuffer->Header + IndexBuffer->Header.FirstEntryOffset);
                LastEntry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&IndexBuffer->Header + IndexBuffer->Header.TotalSizeOfEntries);
                ASSERT(LastEntry <= (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)IndexBuffer + IndexBlockSize));

                IndexEntry = SeekIndexEntry(FileName, FirstEntry, LastEntry, CaseSensitive, &Found);
                if (Found)
                {
                    ULONG Written;

                    NtfsApplyFileNameUpdate(IndexEntry, Update);
                    Status = AddFixupArray(Vcb, &((PFILE_RECORD_HEADER)IndexRecord)->Ntfs);
                    if (!NT_SUCCESS(Status))
                    {
                        DPRINT1("Error: Failed to update fixup sequence array!\n");
                        break;
                    }

                    Status = WriteAttribute(Vcb, IndexAllocationCtx, Offset, (const PUCHAR)IndexRecord, IndexBlockSize, &Written, MftRecord);
                    if (!NT_SUCCESS(Status))
                    {
                        DPRINT1("ERROR Performing write!\n");
                        break;
                    }

                    Status = STATUS_SUCCESS;
                    break;
                }

                if (!(IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE))
                {
                    Status = STATUS_OBJECT_PATH_NOT_FOUND;
                    break;
                }

                Vcn = GetIndexEntryVCN(IndexEntry);
            }
        }

        ReleaseAttributeContext(IndexAllocationCtx);
        return Status;
    }

    // find the index entry responsible for the file we're trying to update
    IndexEntry = FirstEntry;
    while (IndexEntry < LastEntry &&
           !(IndexEntry->Flags & NTFS_INDEX_ENTRY_END))
    {
        if ((IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK) > NTFS_FILE_FIRST_USER_FILE &&
            *CurrentEntry >= *StartEntry &&
            (!DirSearch || IndexEntry->FileName.NameType != NTFS_FILE_NAME_DOS) &&
            CompareFileName(Vcb, FileName, IndexEntry, DirSearch, CaseSensitive))
        {
            *StartEntry = *CurrentEntry;
            NtfsApplyFileNameUpdate(IndexEntry, Update);
            // indicate that the caller will still need to write the structure to the disk
            return STATUS_PENDING;
        }

        (*CurrentEntry) += 1;
        ASSERT(IndexEntry->Length >= sizeof(INDEX_ENTRY_ATTRIBUTE));
        IndexEntry = (PINDEX_ENTRY_ATTRIBUTE)((PCHAR)IndexEntry + IndexEntry->Length);
    }

    /* If we're already browsing a subnode */
    if (IndexRecord == NULL)
    {
        return STATUS_OBJECT_PATH_NOT_FOUND;
    }

    /* If there's no subnode */
    if (!(IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE))
    {
        return STATUS_OBJECT_PATH_NOT_FOUND;
    }

    Status = FindAttribute(Vcb, MftRecord, AttributeIndexAllocation, L"$I30", 4, &IndexAllocationCtx, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT("Corrupted filesystem!\n");
        return Status;
    }

    IndexAllocationSize = AttributeDataLength(IndexAllocationCtx->pRecord);
    Status = STATUS_OBJECT_PATH_NOT_FOUND;
    for (RecordOffset = 0; RecordOffset < IndexAllocationSize; RecordOffset += IndexBlockSize)
    {
        if (ReadAttribute(Vcb, IndexAllocationCtx, RecordOffset, IndexRecord, IndexBlockSize) != IndexBlockSize)
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }
        Status = NtfsFixupIndexBuffer(Vcb, IndexAllocationCtx, (PINDEX_BUFFER)IndexRecord, IndexBlockSize);
        if (!NT_SUCCESS(Status))
        {
            break;
        }

        IndexBuffer = (PINDEX_BUFFER)IndexRecord;
        ASSERT(IndexBuffer->Ntfs.Type == NRH_INDX_TYPE);
        ASSERT(IndexBuffer->Header.AllocatedSize + FIELD_OFFSET(INDEX_BUFFER, Header) == IndexBlockSize);
        FirstEntry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&IndexBuffer->Header + IndexBuffer->Header.FirstEntryOffset);
        LastEntry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&IndexBuffer->Header + IndexBuffer->Header.TotalSizeOfEntries);
        ASSERT(LastEntry <= (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)IndexBuffer + IndexBlockSize));

        Status = UpdateIndexEntryFileName(NULL,
                                          NULL,
                                          NULL,
                                          0,
                                          FirstEntry,
                                          LastEntry,
                                          FileName,
                                          StartEntry,
                                          CurrentEntry,
                                          DirSearch,
                                          Update,
                                          CaseSensitive);
        if (Status == STATUS_PENDING)
        {
            // write the index record back to disk
            ULONG Written;

            // first we need to update the fixup values for the index block
            Status = AddFixupArray(Vcb, &((PFILE_RECORD_HEADER)IndexRecord)->Ntfs);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("Error: Failed to update fixup sequence array!\n");
                break;
            }

            Status = WriteAttribute(Vcb, IndexAllocationCtx, RecordOffset, (const PUCHAR)IndexRecord, IndexBlockSize, &Written, MftRecord);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("ERROR Performing write!\n");
                break;
            }

            Status = STATUS_SUCCESS;
            break;
        }
        if (NT_SUCCESS(Status))
        {
            break;
        }
    }

    ReleaseAttributeContext(IndexAllocationCtx);
    return Status;
}

/**
* @name UpdateFileRecord
* @implemented
*
* Writes a file record to the master file table, at a given index.
*
* @param Vcb
* Pointer to the DEVICE_EXTENSION of the target drive being written to.
*
* @param MftIndex
* Target index in the master file table to store the file record.
*
* @param FileRecord
* Pointer to the complete file record which will be written to the master file table.
*
* @return
* STATUS_SUCCESSFUL on success. An error passed from WriteAttribute() otherwise.
*
*/
/* $MFTMirr holds copies of the first records of the MFT ($MFT, $MFTMirr,
 * $LogFile, $Volume); Windows writes a mirrored record to both, so the copy
 * never falls behind. Image is the on-disk form of record MftIndex. The
 * caller holds MftContextResource. */
static NTSTATUS
NtfsMirrorFileRecord(PDEVICE_EXTENSION Vcb,
                     ULONGLONG MftIndex,
                     PFILE_RECORD_HEADER Image)
{
    PFILE_RECORD_HEADER Mirror;
    PNTFS_ATTR_CONTEXT Data = NULL;
    ULONG RecordSize = Vcb->NtfsInfo.BytesPerFileRecord;
    ULONG Written;
    NTSTATUS Status;

    /* The mirror is four records, or one cluster when a cluster holds more;
     * its $DATA length below has the last word. */
    if (MftIndex >= max(4, Vcb->NtfsInfo.BytesPerCluster / RecordSize))
        return STATUS_SUCCESS;

    Mirror = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (Mirror == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = ReadFileRecordInternal(Vcb, NTFS_FILE_MFTMIRR, Mirror, FALSE);
    if (NT_SUCCESS(Status))
        Status = FindAttribute(Vcb, Mirror, AttributeData, L"", 0, &Data, NULL);
    /* Logged as the metadata write it is: recovery replays it with the
     * record's own write. */
    if (NT_SUCCESS(Status) &&
        (MftIndex + 1) * RecordSize <= AttributeDataLength(Data->pRecord))
    {
        Status = WriteAttributeInternal(Vcb, Data, MftIndex * RecordSize, (const PUCHAR)Image,
                                        RecordSize, &Written, Mirror, NULL, FALSE);
    }
    if (Data != NULL)
        ReleaseAttributeContext(Data);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Mirror);
    return Status;
}

/* Recovery's write of a file record image (on-disk form) to its mirror. */
NTSTATUS
NtfsWriteFileRecordMirror(PDEVICE_EXTENSION Vcb,
                          ULONGLONG MftIndex,
                          PFILE_RECORD_HEADER Image)
{
    NTSTATUS Status;

    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(&Vcb->MftContextResource, TRUE);
    Status = NtfsMirrorFileRecord(Vcb, MftIndex, Image);
    ExReleaseResourceLite(&Vcb->MftContextResource);
    KeLeaveCriticalRegion();
    return Status;
}

/* Brings the first records of the MFT and their copies in $MFTMirr in step, for
 * a volume whose log is clean: a record that a power failure damaged is put
 * back from its copy, and a copy that fell behind is made anew. Nobody else
 * uses the volume yet. */
VOID
NtfsSyncMftMirror(PDEVICE_EXTENSION Vcb)
{
    ULONG RecordSize = Vcb->NtfsInfo.BytesPerFileRecord, Written, i;
    LONGLONG CopyOffset = Vcb->NtfsInfo.MftMirrStart.QuadPart * Vcb->NtfsInfo.BytesPerCluster;
    PUCHAR Record, Copy, Check;
    BOOLEAN Changed = FALSE;
    NTSTATUS Status;

    if ((Vcb->Flags & VCB_VOLUME_READ_ONLY) ||
        Vcb->NtfsInfo.MftMirrStart.QuadPart == 0 ||
        Vcb->NtfsInfo.MftMirrStart.QuadPart >= Vcb->NtfsInfo.ClusterCount)
        return;

    Record = ExAllocatePoolWithTag(NonPagedPool, 3 * RecordSize, TAG_NTFS);
    if (Record == NULL)
        return;
    Copy = Record + RecordSize;
    Check = Copy + RecordSize;

    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(&Vcb->MftContextResource, TRUE);
    for (i = 0; i < NTFS_MIRRORED_RECORDS; i++)
    {
        if (ReadAttribute(Vcb, Vcb->MFTContext, (ULONGLONG)i * RecordSize, (PCHAR)Record, RecordSize) != RecordSize ||
            !NT_SUCCESS(NtfsReadDiskCached(Vcb, CopyOffset + i * RecordSize, RecordSize, Copy)) ||
            RtlEqualMemory(Record, Copy, RecordSize))
        {
            continue;
        }

        RtlCopyMemory(Check, Record, RecordSize);
        Status = NtfsFixupFileRecord(Vcb, (PFILE_RECORD_HEADER)Check);
        if (NT_SUCCESS(Status))
            Status = NtfsCheckFileRecord(Vcb, i, (PFILE_RECORD_HEADER)Check);
        if (NT_SUCCESS(Status))
        {
            Status = NtfsWriteDiskCached(Vcb, CopyOffset + i * RecordSize, RecordSize, Record);
        }
        else
        {
            RtlCopyMemory(Check, Copy, RecordSize);
            Status = NtfsFixupFileRecord(Vcb, (PFILE_RECORD_HEADER)Check);
            if (NT_SUCCESS(Status))
                Status = NtfsCheckFileRecord(Vcb, i, (PFILE_RECORD_HEADER)Check);
            if (NT_SUCCESS(Status))
            {
                DPRINT1("Putting file record %lu back from its copy\n", i);
                Status = WriteAttributeInternal(Vcb, Vcb->MFTContext, (ULONGLONG)i * RecordSize, Copy, RecordSize,
                                                &Written, Vcb->MasterFileTable, NULL, TRUE);
            }
        }
        if (NT_SUCCESS(Status))
            Changed = TRUE;
        else
            DPRINT1("File record %lu and its copy still differ (%lx)\n", i, Status);
    }
    ExReleaseResourceLite(&Vcb->MftContextResource);
    KeLeaveCriticalRegion();
    ExFreePoolWithTag(Record, TAG_NTFS);

    if (Changed && !NT_SUCCESS(NtfsFlushVolumeStream(Vcb)))
        DPRINT1("Couldn't flush the first file records\n");
}

static NTSTATUS
UpdateFileRecordInternal(PDEVICE_EXTENSION Vcb,
                 ULONGLONG MftIndex,
                 PFILE_RECORD_HEADER FileRecord,
                 PNTFS_LOG_PENDING LogPending)
{
    ULONG BytesWritten;
    NTSTATUS Status = STATUS_SUCCESS;
    PFILE_RECORD_HEADER WriteImage;

    DPRINT("UpdateFileRecord(%p, 0x%I64x, %p)\n", Vcb, MftIndex, FileRecord);

    // Stamp the fixup array into a private copy: the caller's record may be
    // shared, like Vcb->MasterFileTable, and must never hold the on-disk form
    WriteImage = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (WriteImage == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(WriteImage, FileRecord, Vcb->NtfsInfo.BytesPerFileRecord);

    // Add the fixup array to prepare the data for writing to disk
    AddFixupArray(Vcb, &WriteImage->Ntfs);

    // The log describes the bytes the disk will hold
    Status = NtfsLfsLogFileRecord(Vcb->LfsWriter, MftIndex, WriteImage, LogPending);
    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, WriteImage);
        return Status;
    }
    if (LogPending->Lsn != 0)
        FileRecord->Ntfs.Lsn = WriteImage->Ntfs.Lsn = LogPending->Lsn;

    // Keep the caller's update sequence number in step with the disk
    ((PFIXUP_ARRAY)((ULONG_PTR)FileRecord + FileRecord->Ntfs.UsaOffset))->USN =
        ((PFIXUP_ARRAY)((ULONG_PTR)WriteImage + WriteImage->Ntfs.UsaOffset))->USN;

    // write the file record to the master file table, in one step for
    // readers of records (MftRecordResource)
    ExAcquireResourceExclusiveLite(&Vcb->MftRecordResource, TRUE);
    _SEH2_TRY
    {
        Status = WriteAttributeInternal(Vcb,
                                        Vcb->MFTContext,
                                        MftIndex * Vcb->NtfsInfo.BytesPerFileRecord,
                                        (const PUCHAR)WriteImage,
                                        Vcb->NtfsInfo.BytesPerFileRecord,
                                        &BytesWritten,
                                        FileRecord,
                                        NULL,
                                        TRUE);
    }
    _SEH2_FINALLY
    {
        ExReleaseResourceLite(&Vcb->MftRecordResource);
    }
    _SEH2_END;

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("UpdateFileRecord failed: %lu written, %lu expected\n", BytesWritten, Vcb->NtfsInfo.BytesPerFileRecord);
    }
    else
    {
        Status = NtfsMirrorFileRecord(Vcb, MftIndex, WriteImage);
    }
    // Issued (or failed): a checkpoint's flush now covers it
    NtfsLfsFileRecordWritten(Vcb->LfsWriter, LogPending);

    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, WriteImage);

    return Status;
}

NTSTATUS
UpdateFileRecord(PDEVICE_EXTENSION Vcb, ULONGLONG Index, PFILE_RECORD_HEADER Record)
{
    NTSTATUS Status;
    NTFS_LOG_PENDING LogPending;

    LogPending.Lsn = 0;
    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(&Vcb->MftContextResource, TRUE);
    _SEH2_TRY
    {
        Status = UpdateFileRecordInternal(Vcb, Index, Record, &LogPending);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
        NtfsLfsFileRecordWritten(Vcb->LfsWriter, &LogPending);
        ExReleaseResourceLite(&Vcb->MftContextResource);
        KeLeaveCriticalRegion();
        _SEH2_YIELD(ExRaiseStatus(Status));
    }
    _SEH2_END;
    ExReleaseResourceLite(&Vcb->MftContextResource);
    KeLeaveCriticalRegion();
    return Status;
}


NTSTATUS
FixupUpdateSequenceArray(PDEVICE_EXTENSION Vcb,
                         PNTFS_RECORD_HEADER Record,
                         ULONG RecordSize)
{
    USHORT *USA;
    USHORT USANumber;
    USHORT USACount;
    USHORT *Block;

    /* The header comes from the disk: the array and all sectors it covers must
     * lie within the record, or the loop below writes behind the buffer. */
    if (Record->UsaCount == 0 ||
        (Record->UsaCount - 1) * Vcb->NtfsInfo.BytesPerSector > RecordSize ||
        (Record->UsaOffset % sizeof(USHORT)) != 0 ||
        Record->UsaOffset < sizeof(NTFS_RECORD_HEADER) ||
        Record->UsaOffset + Record->UsaCount * sizeof(USHORT) > RecordSize)
    {
        DPRINT1("Broken update sequence array: offset %u, count %u, record size %lu\n",
                Record->UsaOffset, Record->UsaCount, RecordSize);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    USA = (USHORT*)((PCHAR)Record + Record->UsaOffset);
    USANumber = *(USA++);
    USACount = Record->UsaCount - 1; /* Exclude the USA Number. */
    Block = (USHORT*)((PCHAR)Record + Vcb->NtfsInfo.BytesPerSector - 2);

    DPRINT("FixupUpdateSequenceArray(%p, %p)\nUSANumber: %u\tUSACount: %u\n", Vcb, Record, USANumber, USACount);

    while (USACount)
    {
        if (*Block != USANumber)
        {
            DPRINT1("Mismatch with USA: %u read, %u expected\n" , *Block, USANumber);
            return STATUS_UNSUCCESSFUL;
        }
        *Block = *(USA++);
        Block = (USHORT*)((PCHAR)Block + Vcb->NtfsInfo.BytesPerSector);
        USACount--;
    }

    return STATUS_SUCCESS;
}

/* Whether the $BITMAP of $MFT has a bit for each of its records, and for the reserved ones */
static
BOOLEAN
NtfsIsMftBitmapValid(PDEVICE_EXTENSION Vcb,
                     PNTFS_ATTR_CONTEXT BitmapContext)
{
    ULONGLONG Size = AttributeDataLength(BitmapContext->pRecord);
    ULONGLONG Records = AttributeDataLength(Vcb->MFTContext->pRecord) / Vcb->NtfsInfo.BytesPerFileRecord;

    if (Size >= 3 && Size <= MAXULONG - sizeof(ULONG) && Size * 8 >= Records)
        return TRUE;

    DPRINT1("The $MFT bitmap has %I64u bytes for %I64u records\n", Size, Records);
    return FALSE;
}

/**
* @name NtfsWriteMftBitmapBit
*
* Writes the sector of the $BITMAP of $MFT that holds the bit of a record. The bitmap of an
* old volume is large and in many pieces: writing all of it for each file that is created or
* deleted makes the log track every one of them.
*/
static
NTSTATUS
NtfsWriteMftBitmapBit(PDEVICE_EXTENSION Vcb,
                      PNTFS_ATTR_CONTEXT BitmapContext,
                      const PUCHAR BitmapData,
                      ULONGLONG BitmapDataSize,
                      ULONGLONG MftIndex,
                      PFILE_RECORD_HEADER FileRecord)
{
    ULONG SectorSize = Vcb->NtfsInfo.BytesPerSector;
    ULONG Start = ROUND_DOWN((ULONG)(MftIndex / 8), SectorSize);
    ULONG Length = (ULONG)min(BitmapDataSize - Start, SectorSize);
    ULONG LengthWritten;

    ASSERT(MftIndex / 8 < BitmapDataSize);
    return WriteAttribute(Vcb, BitmapContext, Start, BitmapData + Start, Length, &LengthWritten, FileRecord);
}

/**
* @name AddNewMftEntry
* @implemented
*
* Adds a file record to the master file table of a given device.
*
* @param FileRecord
* Pointer to a complete file record which will be saved to disk.
*
* @param DeviceExt
* Pointer to the DEVICE_EXTENSION of the target drive.
*
* @param DestinationIndex
* Pointer to a ULONGLONG which will receive the MFT index where the file record was stored.
*
* @param CanWait
* Boolean indicating if the function is allowed to wait for exclusive access to the master file table.
* This will only be relevant if the MFT doesn't have any free file records and needs to be enlarged.
*
* @return
* STATUS_SUCCESS on success.
* STATUS_OBJECT_NAME_NOT_FOUND if we can't find the MFT's $Bitmap or if we weren't able
* to read the attribute.
* STATUS_INSUFFICIENT_RESOURCES if we can't allocate enough memory for a copy of $Bitmap.
* STATUS_CANT_WAIT if CanWait was FALSE and the function could not get immediate, exclusive access to the MFT.
*/
static NTSTATUS
AddNewMftEntryInternal(PFILE_RECORD_HEADER FileRecord,
               PDEVICE_EXTENSION DeviceExt,
               PULONGLONG DestinationIndex,
               BOOLEAN CanWait)
{
    NTSTATUS Status = STATUS_SUCCESS;
    ULONGLONG MftIndex;
    RTL_BITMAP Bitmap;
    ULONGLONG BitmapDataSize;
    ULONGLONG AttrBytesRead;
    PUCHAR BitmapData;
    PUCHAR BitmapBuffer;
    PNTFS_ATTR_CONTEXT BitmapContext;
    LARGE_INTEGER BitmapBits;
    UCHAR SystemReservedBits;

    DPRINT("AddNewMftEntry(%p, %p, %p, %s)\n", FileRecord, DeviceExt, DestinationIndex, CanWait ? "TRUE" : "FALSE");

    // First, we have to read the mft's $Bitmap attribute

    // Find the attribute
    Status = FindAttribute(DeviceExt, DeviceExt->MasterFileTable, AttributeBitmap, L"", 0, &BitmapContext, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't find $Bitmap attribute of master file table!\n");
        return Status;
    }

    // Get size of bitmap
    BitmapDataSize = AttributeDataLength(BitmapContext->pRecord);
    if (!NtfsIsMftBitmapValid(DeviceExt, BitmapContext))
    {
        ReleaseAttributeContext(BitmapContext);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    // RtlInitializeBitmap wants a ULONG-aligned pointer, and wants the memory passed to it to be a ULONG-multiple
    // Allocate a buffer for the $Bitmap attribute plus enough to ensure we can get a ULONG-aligned pointer
    BitmapBuffer = ExAllocatePoolWithTag(NonPagedPool, BitmapDataSize + sizeof(ULONG), TAG_NTFS);
    if (!BitmapBuffer)
    {
        ReleaseAttributeContext(BitmapContext);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(BitmapBuffer, BitmapDataSize + sizeof(ULONG));

    // Get a ULONG-aligned pointer for the bitmap itself
    BitmapData = (PUCHAR)ALIGN_UP_BY((ULONG_PTR)BitmapBuffer, sizeof(ULONG));

    // read $Bitmap attribute
    AttrBytesRead = ReadAttribute(DeviceExt, BitmapContext, 0, (PCHAR)BitmapData, BitmapDataSize);

    if (AttrBytesRead != BitmapDataSize)
    {
        DPRINT1("ERROR: Unable to read $Bitmap attribute of master file table!\n");
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    // We need to backup the bits for records 0x10 - 0x17 (3rd byte of bitmap) and mark these records
    // as in-use so we don't assign files to those indices. They're reserved for the system (e.g. ChkDsk).
    SystemReservedBits = BitmapData[2];
    BitmapData[2] = 0xff;

    // Calculate bit count
    BitmapBits.QuadPart = AttributeDataLength(DeviceExt->MFTContext->pRecord) /
                          DeviceExt->NtfsInfo.BytesPerFileRecord;
    if (BitmapBits.HighPart != 0)
    {
        DPRINT1("\tFIXME: bitmap sizes beyond 32bits are not yet supported! (Your NTFS volume is too large)\n");
        NtfsGlobalData->EnableWriteSupport = FALSE;
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        return STATUS_NOT_IMPLEMENTED;
    }

    // convert buffer into bitmap
    RtlInitializeBitMap(&Bitmap, (PULONG)BitmapData, BitmapBits.LowPart);

    // set next available bit, preferrably after 23rd bit
    MftIndex = RtlFindClearBitsAndSet(&Bitmap, 1, 24);
    if ((LONG)MftIndex == -1)
    {
        DPRINT("Couldn't find free space in MFT for file record, increasing MFT size.\n");

        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);

        // Couldn't find a free record in the MFT, add some blank records and try again
        Status = IncreaseMftSize(DeviceExt, CanWait);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ERROR: Couldn't find space in MFT for file or increase MFT size!\n");
            return Status;
        }

        return AddNewMftEntry(FileRecord, DeviceExt, DestinationIndex, CanWait);
    }

    DPRINT("Creating file record at MFT index: %I64u\n", MftIndex);

    // update file record with index
    FileRecord->MFTRecordNumber = MftIndex;

    // [BitmapData should have been updated via RtlFindClearBitsAndSet()]

    // Restore the system reserved bits
    BitmapData[2] = SystemReservedBits;

    /* FreeMftEntry already advanced this slot's sequence number. Preserve it
     * rather than the new-record template's 1, without advancing it twice. */
    {
        PFILE_RECORD_HEADER PreviousRecord;

        PreviousRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
        if (PreviousRecord == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
        else
        {
            Status = NtfsReadFileRecordEx(DeviceExt, MftIndex, PreviousRecord, TRUE);
            if (NT_SUCCESS(Status))
            {
                FileRecord->SequenceNumber = PreviousRecord->SequenceNumber;
                if (FileRecord->SequenceNumber == 0)
                    FileRecord->SequenceNumber = 1;
            }
            ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, PreviousRecord);
        }
        if (!NT_SUCCESS(Status))
        {
            ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
            ReleaseAttributeContext(BitmapContext);
            return Status;
        }
    }

    // write the bitmap back to the MFT's $Bitmap attribute
    Status = NtfsWriteMftBitmapBit(DeviceExt, BitmapContext, BitmapData, BitmapDataSize, MftIndex,
                                   DeviceExt->MasterFileTable);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR encountered when writing $Bitmap attribute!\n");
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        return Status;
    }

    // update the file record (write it to disk)
    Status = UpdateFileRecord(DeviceExt, MftIndex, FileRecord);

    if (!NT_SUCCESS(Status))
    {
        NTSTATUS RollbackStatus;

        DPRINT1("ERROR: Unable to write file record!\n");
        RtlClearBits(&Bitmap, (ULONG)MftIndex, 1);
        RollbackStatus = NtfsWriteMftBitmapBit(DeviceExt, BitmapContext, BitmapData, BitmapDataSize, MftIndex,
                                               DeviceExt->MasterFileTable);
        if (!NT_SUCCESS(RollbackStatus))
            DPRINT1("Couldn't roll back MFT bitmap allocation %I64u (Status %lx)\n", MftIndex, RollbackStatus);
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        return Status;
    }

    *DestinationIndex = MftIndex;

    ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
    ReleaseAttributeContext(BitmapContext);

    return Status;
}

NTSTATUS
AddNewMftEntry(PFILE_RECORD_HEADER Record, PDEVICE_EXTENSION Vcb, PULONGLONG Index, BOOLEAN CanWait)
{
    NTSTATUS Status;

    KeEnterCriticalRegion();
    if (!ExAcquireResourceExclusiveLite(&Vcb->MftAllocationResource, CanWait))
    {
        KeLeaveCriticalRegion();
        return STATUS_CANT_WAIT;
    }
    _SEH2_TRY
    {
        Status = AddNewMftEntryInternal(Record, Vcb, Index, CanWait);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
        ExReleaseResourceLite(&Vcb->MftAllocationResource);
        KeLeaveCriticalRegion();
        _SEH2_YIELD(ExRaiseStatus(Status));
    }
    _SEH2_END;
    ExReleaseResourceLite(&Vcb->MftAllocationResource);
    KeLeaveCriticalRegion();
    return Status;
}

/**
* @name GetMaxIndexRootSize
* @implemented
*
* Calculates how many bytes of index entries the index root can hold, given the space
* left in the file record.
*
* @param DeviceExt
* Points to the target disk's DEVICE_EXTENSION.
*
* @param FileRecord
* Pointer to the file record containing the index root.
*
* @param IndexRootOffset
* Offset of the index root attribute within FileRecord.
*
* @param IndexRootRecord
* Pointer to the index root attribute record.
*
* @return
* The maximum size of the index root's entries, leaving room for any attributes that
* follow the index root.
*/
static
ULONG
GetMaxIndexRootSize(PDEVICE_EXTENSION DeviceExt,
                    PFILE_RECORD_HEADER FileRecord,
                    ULONG IndexRootOffset,
                    PNTFS_ATTR_RECORD IndexRootRecord)
{
    ULONG MaxIndexRootSize;
    PNTFS_ATTR_RECORD CurrentAttribute;

    // First, find the max index size assuming index root is the last attribute
    MaxIndexRootSize = DeviceExt->NtfsInfo.BytesPerFileRecord   // Start with the size of a file record
                       - IndexRootOffset                        // Subtract the length of everything that comes before index root
                       - IndexRootRecord->Resident.ValueOffset  // Subtract the length of the attribute header for index root
                       - sizeof(INDEX_ROOT_ATTRIBUTE)           // Subtract the length of the index root header
                       - (sizeof(ULONG) * 2);                   // Subtract the length of the file record end marker and padding

    // Leave room for any attributes after this one, not counting the end marker
    CurrentAttribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + IndexRootOffset + IndexRootRecord->Length);
    while (CurrentAttribute->Type != AttributeEnd)
    {
        MaxIndexRootSize -= CurrentAttribute->Length;
        CurrentAttribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)CurrentAttribute + CurrentAttribute->Length);
    }

    return MaxIndexRootSize;
}

/**
* @name InsertIndexEntryWorker
* @implemented
*
* Adds an entry to an index of a file record: a $FILE_NAME to a directory's $I30, or a view
* index entry, such as an object ID to $O of $Extend\$ObjId.
*
* @param DeviceExt
* Points to the target disk's DEVICE_EXTENSION.
*
* @param DirectoryMftIndex
* Mft index of the file record holding the index.
*
* @param IndexName
* Name of the index ($I30, $O, ...), IndexNameLength characters long.
*
* @param Entry
* The index entry to add, without a child. A copy is made.
*
* @param CaseSensitive
* Boolean indicating if the function should operate in case-sensitive mode. This will be TRUE
* if an application created the file with the FILE_FLAG_POSIX_SEMANTICS flag.
*
* @return
* STATUS_SUCCESS on success.
* STATUS_INSUFFICIENT_RESOURCES if an allocation fails.
* STATUS_NOT_IMPLEMENTED if target address isn't at the end of the given file record.
*
* @remarks
* WIP - Can only support a few files in a directory.
* One FILENAME_ATTRIBUTE is added to the directory's index for each link to that file. So, each
* file which contains one FILENAME_ATTRIBUTE for a long name and another for the 8.3 name, will
* get both attributes added to its parent directory.
*/
/* Index growth may commit the temporarily shortened root. Restore its original
 * record on failure; any newly orphaned allocations can then be reclaimed. */
static VOID
NtfsRestoreDirectoryRecord(PDEVICE_EXTENSION Vcb,
                           ULONGLONG MftIndex,
                           PFILE_RECORD_HEADER Record)
{
    NTSTATUS Status;

    if (Record == NULL)
        return;
    Status = UpdateFileRecord(Vcb, MftIndex, Record);
    if (!NT_SUCCESS(Status))
        DPRINT1("Unable to restore directory record %I64u: %lx\n", MftIndex, Status);
}

static NTSTATUS
NtfsRefreshIndexRootContext(PDEVICE_EXTENSION Vcb,
                            PFILE_RECORD_HEADER Record,
                            PCWSTR IndexName,
                            ULONG IndexNameLength,
                            PNTFS_ATTR_CONTEXT *Context,
                            PULONG Offset)
{
    PNTFS_ATTR_CONTEXT NewContext;
    NTSTATUS Status;

    Status = FindAttribute(Vcb, Record, AttributeIndexRoot, IndexName,
                           IndexNameLength, &NewContext, Offset);
    if (NT_SUCCESS(Status))
    {
        ReleaseAttributeContext(*Context);
        *Context = NewContext;
    }
    return Status;
}

/* The size the entries of an index root can have in the record that holds it, which is an
 * extension record when the attribute list of Record says so */
static
NTSTATUS
NtfsGetRoomForIndexRoot(PDEVICE_EXTENSION Vcb,
                        PFILE_RECORD_HEADER Record,
                        PNTFS_ATTR_CONTEXT Context,
                        PULONG MaxIndexRootSize)
{
    PFILE_RECORD_HEADER Holder;
    ULONG Offset;
    NTSTATUS Status;

    Status = NtfsResolveAttributeHolder(Vcb, Context, Record, &Holder, &Offset);
    if (!NT_SUCCESS(Status))
        return Status;

    *MaxIndexRootSize = GetMaxIndexRootSize(Vcb, Holder, Offset, Context->pRecord);
    NtfsReleaseAttributeHolder(Vcb, Record, Holder);

    return STATUS_SUCCESS;
}

/* Gives an index its new root, and writes the record holding it. Record, the base record,
 * is written as well: the update of the index allocation may have changed it. */
static
NTSTATUS
NtfsStoreIndexRoot(PDEVICE_EXTENSION Vcb,
                   PFILE_RECORD_HEADER Record,
                   PNTFS_ATTR_CONTEXT Context,
                   PINDEX_ROOT_ATTRIBUTE IndexRoot,
                   ULONG Length)
{
    PFILE_RECORD_HEADER Holder;
    PNTFS_ATTR_RECORD Attribute;
    ULONG Offset;
    NTSTATUS Status;

    Status = NtfsResolveAttributeHolder(Vcb, Context, Record, &Holder, &Offset);
    if (!NT_SUCCESS(Status))
        return Status;

    /* $INDEX_ROOT is always resident, so it can't be resized as other attributes are */
    Status = InternalSetResidentAttributeLength(Vcb, Context, Holder, Offset, Length);
    if (NT_SUCCESS(Status))
    {
        Attribute = (PNTFS_ATTR_RECORD)((PUCHAR)Holder + Offset);
        RtlCopyMemory((PUCHAR)Attribute + Attribute->Resident.ValueOffset, IndexRoot, Length);
        NT_ASSERT(Holder->BytesInUse <= Vcb->NtfsInfo.BytesPerFileRecord);

        if (Holder != Record)
            Status = UpdateFileRecord(Vcb, Holder->MFTRecordNumber, Holder);
        if (NT_SUCCESS(Status))
            Status = UpdateFileRecord(Vcb, Record->MFTRecordNumber, Record);
    }
    NtfsReleaseAttributeHolder(Vcb, Record, Holder);

    return Status;
}

static
NTSTATUS
InsertIndexEntryWorker(PDEVICE_EXTENSION DeviceExt,
                       ULONGLONG DirectoryMftIndex,
                       PCWSTR IndexName,
                       ULONG IndexNameLength,
                       PINDEX_ENTRY_ATTRIBUTE Entry,
                       BOOLEAN CaseSensitive)
{
    NTSTATUS Status = STATUS_SUCCESS;
    PFILE_RECORD_HEADER ParentFileRecord;
    PFILE_RECORD_HEADER PristineRecord = NULL;
    PNTFS_ATTR_CONTEXT IndexRootContext;
    PINDEX_ROOT_ATTRIBUTE I30IndexRoot;
    ULONG IndexRootOffset;
    ULONGLONG I30IndexRootLength;
    PINDEX_ROOT_ATTRIBUTE NewIndexRoot;
    ULONG AttributeLength;
    PB_TREE NewTree;
    ULONG BtreeIndexLength;
    ULONG MaxIndexRootSize;
    PB_TREE_KEY NewLeftKey;
    PB_TREE_FILENAME_NODE NewRightHandNode;
    LARGE_INTEGER MinIndexRootSize;
    ULONG NewMaxIndexRootSize;
    ULONG NodeSize;

    // Allocate memory for the parent directory
    ParentFileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (!ParentFileRecord)
    {
        DPRINT1("ERROR: Couldn't allocate memory for file record!\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // Open the parent directory
    Status = ReadFileRecord(DeviceExt, DirectoryMftIndex, ParentFileRecord);
    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        DPRINT1("ERROR: Couldn't read parent directory with index %I64u\n",
                DirectoryMftIndex);
        return Status;
    }

#ifndef NDEBUG
    DPRINT1("Dumping old parent file record:\n");
    NtfsDumpFileRecord(DeviceExt, ParentFileRecord);
#endif

    // Find the index root attribute for the index
    Status = FindAttribute(DeviceExt,
                           ParentFileRecord,
                           AttributeIndexRoot,
                           IndexName,
                           IndexNameLength,
                           &IndexRootContext,
                           &IndexRootOffset);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't find %.*S $INDEX_ROOT attribute in MFT #: %I64u!\n",
                IndexNameLength, IndexName, DirectoryMftIndex);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

    // Find the maximum index size given what the file record can hold
    Status = NtfsGetRoomForIndexRoot(DeviceExt, ParentFileRecord, IndexRootContext, &MaxIndexRootSize);
    if (!NT_SUCCESS(Status))
    {
        ReleaseAttributeContext(IndexRootContext);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

    // Allocate memory for the index root data
    I30IndexRootLength = AttributeDataLength(IndexRootContext->pRecord);
    I30IndexRoot = ExAllocatePoolWithTag(NonPagedPool, I30IndexRootLength, TAG_NTFS);
    if (!I30IndexRoot)
    {
        DPRINT1("ERROR: Couldn't allocate memory for index root attribute!\n");
        ReleaseAttributeContext(IndexRootContext);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // Read the Index Root
    // ReadAttribute returns the bytes it read
    if (ReadAttribute(DeviceExt, IndexRootContext, 0, (PCHAR)I30IndexRoot, I30IndexRootLength) != I30IndexRootLength)
    {
        Status = STATUS_UNEXPECTED_IO_ERROR;
        DPRINT1("ERROR: Couln't read index root attribute for Mft index #%I64u\n", DirectoryMftIndex);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

    // Convert the index to a B*Tree
    Status = CreateBTreeFromIndex(DeviceExt,
                                  ParentFileRecord,
                                  IndexRootContext,
                                  I30IndexRoot,
                                  &NewTree);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to create B-Tree from Index!\n");
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

#ifndef NDEBUG
    DumpBTree(NewTree);
#endif

    // Insert the key for the entry we're adding
    Status = NtfsInsertIndexKey(NewTree,
                                Entry,
                                NewTree->RootNode,
                                CaseSensitive,
                                MaxIndexRootSize,
                                I30IndexRoot->SizeOfEntry,
                                &NewLeftKey,
                                &NewRightHandNode);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to insert into index %.*S of MFT record %I64u (Status %lx)\n",
                IndexNameLength,
                IndexName,
                DirectoryMftIndex,
                Status);
        DestroyBTree(NewTree);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

#ifndef NDEBUG
    DumpBTree(NewTree);
#endif

    // The root node can't be split
    ASSERT(NewLeftKey == NULL);
    ASSERT(NewRightHandNode == NULL);

    // Convert B*Tree back to Index

    // Updating the index allocation can change the size available for the index root,
    // And if the index root is demoted, the index allocation will need to be updated again,
    // which may change the size available for index root... etc.
    // My solution is to decrease index root to the size it would be if it was demoted,
    // then UpdateIndexAllocation will have an accurate representation of the maximum space
    // it can use in the file record. There's still a chance that the act of allocating an
    // index node after demoting the index root will increase the size of the file record beyond
    // it's limit, but if that happens, an attribute-list will most definitely be needed.
    // This a bit hacky, but it seems to be functional.

    // Calculate the minimum size of the index root attribute, considering one dummy key and one VCN
    MinIndexRootSize.QuadPart = sizeof(INDEX_ROOT_ATTRIBUTE) // size of the index root headers
                                + 0x18; // Size of dummy key with a VCN for a subnode
    ASSERT(MinIndexRootSize.QuadPart % ATTR_RECORD_ALIGNMENT == 0);

    PristineRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (PristineRecord == NULL)
    {
        DestroyBTree(NewTree);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlCopyMemory(PristineRecord, ParentFileRecord, DeviceExt->NtfsInfo.BytesPerFileRecord);

    // Temporarily shrink the index root to it's minimal size
    AttributeLength = MinIndexRootSize.LowPart;


    // Update the length of the attribute in the file record of the parent directory.
    // An index root in an extension record takes no room from the index allocation there.
    if ((IndexRootContext->FileMFTIndex & NTFS_MFT_MASK) == ParentFileRecord->MFTRecordNumber)
    {
        Status = InternalSetResidentAttributeLength(DeviceExt,
                                                    IndexRootContext,
                                                    ParentFileRecord,
                                                    IndexRootOffset,
                                                    AttributeLength);
    }
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Unable to set length of index root!\n");
        DestroyBTree(NewTree);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        NtfsRestoreDirectoryRecord(DeviceExt, DirectoryMftIndex, PristineRecord);
        if (PristineRecord != NULL)
            ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, PristineRecord);
        return Status;
    }

    // Update the index allocation
    Status = UpdateIndexAllocation(DeviceExt, NewTree, I30IndexRoot->SizeOfEntry, ParentFileRecord);
    if (NT_SUCCESS(Status))
        Status = NtfsRefreshIndexRootContext(DeviceExt, ParentFileRecord, IndexName,
                                             IndexNameLength, &IndexRootContext, &IndexRootOffset);
    if (NT_SUCCESS(Status))
        Status = NtfsGetRoomForIndexRoot(DeviceExt, ParentFileRecord, IndexRootContext, &NewMaxIndexRootSize);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to update index allocation from B-Tree!\n");
        DestroyBTree(NewTree);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        NtfsRestoreDirectoryRecord(DeviceExt, DirectoryMftIndex, PristineRecord);
        if (PristineRecord != NULL)
            ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, PristineRecord);
        return Status;
    }

#ifndef NDEBUG
    DPRINT1("Index Allocation updated\n");
    DumpBTree(NewTree);
#endif

    // The index allocation and index bitmap may have grown, leaving less room for the index root,
    // so now we need to double-check that index root isn't too large
    NodeSize = GetSizeOfIndexEntries(NewTree->RootNode);
    if (NodeSize > NewMaxIndexRootSize)
    {
        DPRINT("Demoting index root.\nNodeSize: 0x%lx\nNewMaxIndexRootSize: 0x%lx\n", NodeSize, NewMaxIndexRootSize);

        Status = DemoteBTreeRoot(NewTree);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ERROR: Failed to demote index root!\n");
            DestroyBTree(NewTree);
            ReleaseAttributeContext(IndexRootContext);
            ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
            ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
            NtfsRestoreDirectoryRecord(DeviceExt, DirectoryMftIndex, PristineRecord);
            if (PristineRecord != NULL)
                ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, PristineRecord);
            return Status;
        }

        // We need to update the index allocation once more
        Status = UpdateIndexAllocation(DeviceExt, NewTree, I30IndexRoot->SizeOfEntry, ParentFileRecord);
        if (NT_SUCCESS(Status))
            Status = NtfsRefreshIndexRootContext(DeviceExt, ParentFileRecord, IndexName,
                                                 IndexNameLength, &IndexRootContext, &IndexRootOffset);
        if (NT_SUCCESS(Status))
            Status = NtfsGetRoomForIndexRoot(DeviceExt, ParentFileRecord, IndexRootContext, &NewMaxIndexRootSize);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ERROR: Failed to update index allocation from B-Tree!\n");
            DestroyBTree(NewTree);
            ReleaseAttributeContext(IndexRootContext);
            ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
            ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
            NtfsRestoreDirectoryRecord(DeviceExt, DirectoryMftIndex, PristineRecord);
            if (PristineRecord != NULL)
                ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, PristineRecord);
            return Status;
        }
    }

    // Create the Index Root from the B*Tree
    Status = CreateIndexRootFromBTree(DeviceExt, NewTree, NewMaxIndexRootSize, &NewIndexRoot, &BtreeIndexLength);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to create Index root from B-Tree!\n");
        DestroyBTree(NewTree);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        NtfsRestoreDirectoryRecord(DeviceExt, DirectoryMftIndex, PristineRecord);
        if (PristineRecord != NULL)
            ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, PristineRecord);
        return Status;
    }

    // We're done with the B-Tree now
    DestroyBTree(NewTree);

    // Write back the new index root attribute to the parent directory file record

    // First, we need to resize the attribute.
    // CreateIndexRootFromBTree() should have verified that the index root fits within MaxIndexSize.
    // We can't set the size as we normally would, because $INDEX_ROOT must always be resident.
    AttributeLength = NewIndexRoot->Header.AllocatedSize + FIELD_OFFSET(INDEX_ROOT_ATTRIBUTE, Header);

    Status = NtfsStoreIndexRoot(DeviceExt, ParentFileRecord, IndexRootContext, NewIndexRoot, AttributeLength);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Unable to store the new index root of MFT record %I64u!\n", DirectoryMftIndex);
        ExFreePoolWithTag(NewIndexRoot, TAG_NTFS);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        NtfsRestoreDirectoryRecord(DeviceExt, DirectoryMftIndex, PristineRecord);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, PristineRecord);
        return Status;
    }

    ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, PristineRecord);
    PristineRecord = NULL;

    // re-read the parent file record, so we can dump it
    Status = ReadFileRecord(DeviceExt, DirectoryMftIndex, ParentFileRecord);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't read parent directory after messing with it!\n");
    }
    else
    {
#ifndef NDEBUG
        DPRINT1("Dumping new B-Tree:\n");

        Status = CreateBTreeFromIndex(DeviceExt, ParentFileRecord, IndexRootContext, NewIndexRoot, &NewTree);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ERROR: Couldn't re-create b-tree\n");
            NtfsRestoreDirectoryRecord(DeviceExt, DirectoryMftIndex, PristineRecord);
            if (PristineRecord != NULL)
                ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, PristineRecord);
            return Status;
        }

        DumpBTree(NewTree);

        DestroyBTree(NewTree);

        NtfsDumpFileRecord(DeviceExt, ParentFileRecord);
#endif
    }

    // Cleanup
    ExFreePoolWithTag(NewIndexRoot, TAG_NTFS);
    ReleaseAttributeContext(IndexRootContext);
    ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
    ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);

    return Status;
}

/* The worker rewrites the record from a copy it reads, so it must not
 * overlap any other update of an index */
NTSTATUS
NtfsInsertIndexEntry(PDEVICE_EXTENSION DeviceExt,
                     ULONGLONG MftIndex,
                     PCWSTR IndexName,
                     ULONG IndexNameLength,
                     PINDEX_ENTRY_ATTRIBUTE Entry,
                     BOOLEAN CaseSensitive)
{
    NTSTATUS Status;

    KeEnterCriticalRegion();
    NtfsAcquireIndexExclusive(DeviceExt);
    Status = InsertIndexEntryWorker(DeviceExt, MftIndex, IndexName, IndexNameLength, Entry, CaseSensitive);
    NtfsReleaseIndexExclusive(DeviceExt);
    KeLeaveCriticalRegion();

    return Status;
}

/**
* @name NtfsAddFilenameToDirectory
* @implemented
*
* Adds a $FILE_NAME attribute to a given directory index.
*
* @param DirectoryMftIndex
* Mft index of the parent directory which will receive the file.
*
* @param FileReferenceNumber
* File reference of the file to be added to the directory. This is a combination of the
* Mft index and sequence number.
*
* @param FilenameAttribute
* Pointer to the FILENAME_ATTRIBUTE of the file being added to the directory.
*
* @remarks
* One FILENAME_ATTRIBUTE is added to the directory's index for each link to that file. So, each
* file which contains one FILENAME_ATTRIBUTE for a long name and another for the 8.3 name, will
* get both attributes added to its parent directory.
*/
NTSTATUS
NtfsAddFilenameToDirectory(PDEVICE_EXTENSION DeviceExt,
                           ULONGLONG DirectoryMftIndex,
                           ULONGLONG FileReferenceNumber,
                           PFILENAME_ATTRIBUTE FilenameAttribute,
                           BOOLEAN CaseSensitive)
{
    NTSTATUS Status;
    PB_TREE_KEY FileNameKey = CreateBTreeKeyFromFilename(FileReferenceNumber, FilenameAttribute);

    if (!FileNameKey)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = NtfsInsertIndexEntry(DeviceExt, DirectoryMftIndex, L"$I30", 4, FileNameKey->IndexEntry, CaseSensitive);

    DestroyBTreeKey(FileNameKey);

    return Status;
}

/**
* @name NtfsRemoveFilenameFromDirectory
* @implemented
*
* Removes a $FILE_NAME attribute from a given directory index.
*
* @param DeviceExt
* Points to the target disk's DEVICE_EXTENSION.
*
* @param DirectoryMftIndex
* Mft index of the parent directory the file is being removed from.
*
* @param FilenameAttribute
* Pointer to the FILENAME_ATTRIBUTE of the file being removed from the directory.
*
* @param CaseSensitive
* Boolean indicating if the function should operate in case-sensitive mode. This will be TRUE
* if an application created the file with the FILE_FLAG_POSIX_SEMANTICS flag.
*
* @return
* STATUS_SUCCESS on success.
* STATUS_OBJECT_NAME_NOT_FOUND if the name isn't in the directory's index.
* STATUS_INSUFFICIENT_RESOURCES if an allocation fails.
*
* @remarks
* The inverse of NtfsAddFilenameToDirectory(). One $FILE_NAME attribute is indexed per link, so
* a file carrying both a long name and an 8.3 name needs one call for each.
*/
static
NTSTATUS
RemoveIndexEntryWorker(PDEVICE_EXTENSION DeviceExt,
                       ULONGLONG DirectoryMftIndex,
                       PCWSTR IndexName,
                       ULONG IndexNameLength,
                       PINDEX_ENTRY_ATTRIBUTE Entry,
                       BOOLEAN CaseSensitive)
{
    NTSTATUS Status;
    PFILE_RECORD_HEADER ParentFileRecord;
    PNTFS_ATTR_CONTEXT IndexRootContext;
    PINDEX_ROOT_ATTRIBUTE I30IndexRoot;
    PINDEX_ROOT_ATTRIBUTE NewIndexRoot;
    ULONG IndexRootOffset;
    ULONGLONG I30IndexRootLength;
    ULONG AttributeLength;
    ULONG BtreeIndexLength;
    ULONG MaxIndexRootSize;
    PB_TREE Tree;
    PB_TREE_KEY SearchKey;

    DPRINT("RemoveIndexEntryWorker(%p, %I64u, %.*S, %p, %s)\n",
           DeviceExt, DirectoryMftIndex, IndexNameLength, IndexName, Entry, CaseSensitive ? "TRUE" : "FALSE");

    ParentFileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (!ParentFileRecord)
    {
        DPRINT1("ERROR: Couldn't allocate memory for file record!\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = ReadFileRecord(DeviceExt, DirectoryMftIndex, ParentFileRecord);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't read parent directory with index %I64u\n", DirectoryMftIndex);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

    Status = FindAttribute(DeviceExt,
                           ParentFileRecord,
                           AttributeIndexRoot,
                           IndexName,
                           IndexNameLength,
                           &IndexRootContext,
                           &IndexRootOffset);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't find %.*S $INDEX_ROOT attribute in MFT #: %I64u!\n",
                IndexNameLength, IndexName, DirectoryMftIndex);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

    I30IndexRootLength = AttributeDataLength(IndexRootContext->pRecord);
    I30IndexRoot = ExAllocatePoolWithTag(NonPagedPool, I30IndexRootLength, TAG_NTFS);
    if (!I30IndexRoot)
    {
        DPRINT1("ERROR: Couldn't allocate memory for index root attribute!\n");
        ReleaseAttributeContext(IndexRootContext);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // ReadAttribute returns the bytes it read
    if (ReadAttribute(DeviceExt, IndexRootContext, 0, (PCHAR)I30IndexRoot, I30IndexRootLength) != I30IndexRootLength)
    {
        Status = STATUS_UNEXPECTED_IO_ERROR;
        DPRINT1("ERROR: Couldn't read index root attribute for Mft index #%I64u\n", DirectoryMftIndex);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

    Status = CreateBTreeFromIndex(DeviceExt, ParentFileRecord, IndexRootContext, I30IndexRoot, &Tree);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to create B-Tree from Index!\n");
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

    // NtfsRemoveKey() compares only the key, so a $FILE_NAME's file reference is only a placeholder
    SearchKey = CreateBTreeKeyFromEntry(Entry);
    if (!SearchKey)
    {
        DestroyBTree(Tree);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = NtfsRemoveKey(Tree, Tree->RootNode, SearchKey, CaseSensitive);

    DestroyBTreeKey(SearchKey);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to remove a key from index %.*S of MFT record %I64u (Status %lx)\n",
                IndexNameLength,
                IndexName,
                DirectoryMftIndex,
                Status);
        DestroyBTree(Tree);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

    // Push the tree back out to the index allocation before sizing the index root, for the same
    // reason the insert path does: growing or shrinking the allocation changes how much of the
    // file record is left for the root.
    Status = UpdateIndexAllocation(DeviceExt, Tree, I30IndexRoot->SizeOfEntry, ParentFileRecord);
    if (NT_SUCCESS(Status))
        Status = NtfsRefreshIndexRootContext(DeviceExt, ParentFileRecord, IndexName,
                                             IndexNameLength, &IndexRootContext, &IndexRootOffset);
    // Find the maximum index root size given what the file record can hold
    if (NT_SUCCESS(Status))
        Status = NtfsGetRoomForIndexRoot(DeviceExt, ParentFileRecord, IndexRootContext, &MaxIndexRootSize);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to update index allocation from B-Tree!\n");
        DestroyBTree(Tree);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

    Status = CreateIndexRootFromBTree(DeviceExt, Tree, MaxIndexRootSize, &NewIndexRoot, &BtreeIndexLength);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to create Index root from B-Tree!\n");
        DestroyBTree(Tree);
        ReleaseAttributeContext(IndexRootContext);
        ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);
        return Status;
    }

    DestroyBTree(Tree);

    // $INDEX_ROOT must always be resident, so its length is set directly rather than through
    // the usual attribute-resizing path.
    AttributeLength = NewIndexRoot->Header.AllocatedSize + FIELD_OFFSET(INDEX_ROOT_ATTRIBUTE, Header);

    Status = NtfsStoreIndexRoot(DeviceExt, ParentFileRecord, IndexRootContext, NewIndexRoot, AttributeLength);
    if (!NT_SUCCESS(Status))
        DPRINT1("ERROR: Unable to store the new index root of MFT record %I64u!\n", DirectoryMftIndex);

    ExFreePoolWithTag(NewIndexRoot, TAG_NTFS);
    ReleaseAttributeContext(IndexRootContext);
    ExFreePoolWithTag(I30IndexRoot, TAG_NTFS);
    ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, ParentFileRecord);

    return Status;
}

/* The worker rewrites the record from a copy it reads, so it must not
 * overlap any other update of an index */
NTSTATUS
NtfsRemoveIndexEntry(PDEVICE_EXTENSION DeviceExt,
                     ULONGLONG MftIndex,
                     PCWSTR IndexName,
                     ULONG IndexNameLength,
                     PINDEX_ENTRY_ATTRIBUTE Entry,
                     BOOLEAN CaseSensitive)
{
    NTSTATUS Status;

    KeEnterCriticalRegion();
    NtfsAcquireIndexExclusive(DeviceExt);
    Status = RemoveIndexEntryWorker(DeviceExt, MftIndex, IndexName, IndexNameLength, Entry, CaseSensitive);
    NtfsReleaseIndexExclusive(DeviceExt);
    KeLeaveCriticalRegion();

    return Status;
}

NTSTATUS
NtfsRemoveFilenameFromDirectory(PDEVICE_EXTENSION DeviceExt,
                                ULONGLONG DirectoryMftIndex,
                                PFILENAME_ATTRIBUTE FilenameAttribute,
                                BOOLEAN CaseSensitive)
{
    NTSTATUS Status;
    PB_TREE_KEY FileNameKey = CreateBTreeKeyFromFilename(0, FilenameAttribute);

    if (!FileNameKey)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = NtfsRemoveIndexEntry(DeviceExt, DirectoryMftIndex, L"$I30", 4, FileNameKey->IndexEntry, CaseSensitive);

    DestroyBTreeKey(FileNameKey);

    return Status;
}

/* What a read-only walk of an index is after */
typedef enum _NTFS_INDEX_QUERY_KIND
{
    NtfsIndexFindKey,
    NtfsIndexFindLastKey,
    NtfsIndexVisitRange
} NTFS_INDEX_QUERY_KIND;

typedef struct _NTFS_INDEX_QUERY
{
    NTFS_INDEX_QUERY_KIND Kind;
    PINDEX_ENTRY_ATTRIBUTE SearchEntry;     /* the key, or the low end of the range */
    PINDEX_ENTRY_ATTRIBUTE HighEntry;       /* the high end of the range */
    PNTFS_INDEX_VISITOR Visitor;
    PVOID Context;
    PINDEX_ENTRY_ATTRIBUTE FoundEntry;      /* a copy of the entry found */
} NTFS_INDEX_QUERY, *PNTFS_INDEX_QUERY;

/**
* @name CopyIndexEntry
*
* A pool copy of an index entry without the VCN of its child, which callers don't look at.
*/
static
PINDEX_ENTRY_ATTRIBUTE
CopyIndexEntry(PINDEX_ENTRY_ATTRIBUTE Entry)
{
    PINDEX_ENTRY_ATTRIBUTE Copy;
    USHORT Length = Entry->Length;

    if (BooleanFlagOn(Entry->Flags, NTFS_INDEX_ENTRY_NODE))
        Length -= sizeof(ULONGLONG);

    Copy = ExAllocatePoolWithTag(NonPagedPool, Length, TAG_NTFS);
    if (!Copy)
        return NULL;

    RtlCopyMemory(Copy, Entry, Length);
    Copy->Length = Length;
    Copy->Flags = 0;

    return Copy;
}

/* Reads and validates one 4 KiB (BytesPerIndexRecord) index allocation node at VCN. */
static
NTSTATUS
NtfsReadIndexNodeBuffer(PDEVICE_EXTENSION Vcb,
                        PNTFS_ATTR_CONTEXT IndexAllocationCtx,
                        ULONGLONG Vcn,
                        PINDEX_BUFFER NodeBuffer,
                        ULONG IndexBufferSize)
{
    ULONGLONG Offset;
    ULONG BytesRead;

    if (IndexAllocationCtx == NULL)
        return STATUS_FILE_CORRUPT_ERROR;

    Offset = GetAllocationOffsetFromVCN(Vcb, IndexBufferSize, Vcn);
    BytesRead = ReadAttribute(Vcb, IndexAllocationCtx, Offset, (PCHAR)NodeBuffer, IndexBufferSize);
    if (BytesRead != IndexBufferSize ||
        NodeBuffer->Ntfs.Type != NRH_INDX_TYPE ||
        NodeBuffer->VCN != Vcn)
    {
        return STATUS_FILE_CORRUPT_ERROR;
    }

    return NtfsFixupIndexBuffer(Vcb, IndexAllocationCtx, NodeBuffer, IndexBufferSize);
}

static
NTSTATUS
NtfsFindKeyInIndex(PDEVICE_EXTENSION Vcb,
                   PINDEX_HEADER_ATTRIBUTE RootHeader,
                   ULONG RootLimit,
                   ULONG CollationRule,
                   PNTFS_ATTR_CONTEXT IndexAllocationCtx,
                   PINDEX_ENTRY_ATTRIBUTE SearchEntry,
                   PINDEX_ENTRY_ATTRIBUTE *FoundEntry)
{
    ULONG IndexBufferSize = Vcb->NtfsInfo.BytesPerIndexRecord;
    PINDEX_BUFFER NodeBuffer = NULL;
    PINDEX_HEADER_ATTRIBUTE Header = RootHeader;
    ULONG Limit = RootLimit;
    ULONG Depth;
    NTSTATUS Status = STATUS_OBJECT_NAME_NOT_FOUND;

    for (Depth = 0; Depth < 64; Depth++)
    {
        ULONG Offset = Header->FirstEntryOffset;
        ULONG End = Header->TotalSizeOfEntries;
        PINDEX_ENTRY_ATTRIBUTE Entry;

        if (End > Limit || Offset >= End)
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }

        for (;;)
        {
            Entry = (PINDEX_ENTRY_ATTRIBUTE)((PUCHAR)Header + Offset);
            if (Offset + FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName) > End ||
                Entry->Length < FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName) ||
                Offset + Entry->Length > End)
            {
                Status = STATUS_FILE_CORRUPT_ERROR;
                goto Done;
            }

            if (Entry->Flags & NTFS_INDEX_ENTRY_END)
                break;

            {
                LONG Cmp = CompareIndexEntryKeys(SearchEntry, Entry, CollationRule, FALSE);
                if (Cmp == 0)
                {
                    *FoundEntry = CopyIndexEntry(Entry);
                    Status = (*FoundEntry != NULL) ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
                    goto Done;
                }
                if (Cmp < 0)
                    break;
            }

            Offset += Entry->Length;
            if (Offset >= End)
            {
                Status = STATUS_FILE_CORRUPT_ERROR;
                goto Done;
            }
        }

        if (!(Entry->Flags & NTFS_INDEX_ENTRY_NODE))
        {
            Status = STATUS_OBJECT_NAME_NOT_FOUND;
            break;
        }

        if (NodeBuffer == NULL)
        {
            NodeBuffer = ExAllocatePoolWithTag(NonPagedPool, IndexBufferSize, TAG_NTFS);
            if (NodeBuffer == NULL)
            {
                Status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
        }

        Status = NtfsReadIndexNodeBuffer(Vcb, IndexAllocationCtx, GetIndexEntryVCN(Entry),
                                         NodeBuffer, IndexBufferSize);
        if (!NT_SUCCESS(Status))
            break;

        Header = &NodeBuffer->Header;
        Limit = IndexBufferSize - FIELD_OFFSET(INDEX_BUFFER, Header);
    }

    if (Depth == 64)
        Status = STATUS_FILE_CORRUPT_ERROR;

Done:
    if (NodeBuffer != NULL)
        ExFreePoolWithTag(NodeBuffer, TAG_NTFS);
    return Status;
}

static
NTSTATUS
NtfsFindLastInIndexNode(PDEVICE_EXTENSION Vcb,
                        PINDEX_HEADER_ATTRIBUTE Header,
                        ULONG Limit,
                        PNTFS_ATTR_CONTEXT IndexAllocationCtx,
                        ULONG Depth,
                        PINDEX_ENTRY_ATTRIBUTE *FoundEntry)
{
    ULONG Offset = Header->FirstEntryOffset;
    ULONG End = Header->TotalSizeOfEntries;
    PINDEX_ENTRY_ATTRIBUTE Entry = NULL, LastReal = NULL;
    NTSTATUS Status;

    if (Depth >= 64 || End > Limit || Offset >= End)
        return STATUS_FILE_CORRUPT_ERROR;

    for (;;)
    {
        Entry = (PINDEX_ENTRY_ATTRIBUTE)((PUCHAR)Header + Offset);
        if (Offset + FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName) > End ||
            Entry->Length < FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName) ||
            Offset + Entry->Length > End)
        {
            return STATUS_FILE_CORRUPT_ERROR;
        }

        if (Entry->Flags & NTFS_INDEX_ENTRY_END)
            break;

        LastReal = Entry;
        Offset += Entry->Length;
        if (Offset >= End)
            return STATUS_FILE_CORRUPT_ERROR;
    }

    if (Entry->Flags & NTFS_INDEX_ENTRY_NODE)
    {
        ULONG IndexBufferSize = Vcb->NtfsInfo.BytesPerIndexRecord;
        PINDEX_BUFFER NodeBuffer = ExAllocatePoolWithTag(NonPagedPool, IndexBufferSize, TAG_NTFS);
        if (NodeBuffer == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        Status = NtfsReadIndexNodeBuffer(Vcb, IndexAllocationCtx, GetIndexEntryVCN(Entry),
                                         NodeBuffer, IndexBufferSize);
        if (NT_SUCCESS(Status))
        {
            Status = NtfsFindLastInIndexNode(Vcb, &NodeBuffer->Header,
                                             IndexBufferSize - FIELD_OFFSET(INDEX_BUFFER, Header),
                                             IndexAllocationCtx, Depth + 1, FoundEntry);
        }
        ExFreePoolWithTag(NodeBuffer, TAG_NTFS);
        if (NT_SUCCESS(Status) || Status != STATUS_OBJECT_NAME_NOT_FOUND)
            return Status;
    }

    if (LastReal != NULL)
    {
        *FoundEntry = CopyIndexEntry(LastReal);
        return (*FoundEntry != NULL) ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    }

    return STATUS_OBJECT_NAME_NOT_FOUND;
}

static
NTSTATUS
NtfsVisitRangeInIndexNode(PDEVICE_EXTENSION Vcb,
                          PINDEX_HEADER_ATTRIBUTE Header,
                          ULONG Limit,
                          ULONG CollationRule,
                          PNTFS_ATTR_CONTEXT IndexAllocationCtx,
                          PINDEX_ENTRY_ATTRIBUTE LowEntry,
                          PINDEX_ENTRY_ATTRIBUTE HighEntry,
                          PNTFS_INDEX_VISITOR Visitor,
                          PVOID Context,
                          ULONG Depth,
                          PBOOLEAN Stopped)
{
    ULONG Offset = Header->FirstEntryOffset;
    ULONG End = Header->TotalSizeOfEntries;
    PINDEX_BUFFER NodeBuffer = NULL;
    ULONG IndexBufferSize = Vcb->NtfsInfo.BytesPerIndexRecord;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Depth >= 64 || End > Limit || Offset >= End)
        return STATUS_FILE_CORRUPT_ERROR;

    while (!*Stopped)
    {
        PINDEX_ENTRY_ATTRIBUTE Entry = (PINDEX_ENTRY_ATTRIBUTE)((PUCHAR)Header + Offset);
        BOOLEAN IsEnd;
        LONG CmpLow = 1;

        if (Offset + FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName) > End ||
            Entry->Length < FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName) ||
            Offset + Entry->Length > End)
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }

        IsEnd = BooleanFlagOn(Entry->Flags, NTFS_INDEX_ENTRY_END);
        if (!IsEnd)
            CmpLow = CompareIndexEntryKeys(Entry, LowEntry, CollationRule, FALSE);

        if ((Entry->Flags & NTFS_INDEX_ENTRY_NODE) && (IsEnd || CmpLow >= 0))
        {
            if (NodeBuffer == NULL)
            {
                NodeBuffer = ExAllocatePoolWithTag(NonPagedPool, IndexBufferSize, TAG_NTFS);
                if (NodeBuffer == NULL)
                {
                    Status = STATUS_INSUFFICIENT_RESOURCES;
                    break;
                }
            }

            Status = NtfsReadIndexNodeBuffer(Vcb, IndexAllocationCtx, GetIndexEntryVCN(Entry),
                                             NodeBuffer, IndexBufferSize);
            if (!NT_SUCCESS(Status))
                break;

            Status = NtfsVisitRangeInIndexNode(Vcb, &NodeBuffer->Header,
                                               IndexBufferSize - FIELD_OFFSET(INDEX_BUFFER, Header),
                                               CollationRule, IndexAllocationCtx, LowEntry, HighEntry,
                                               Visitor, Context, Depth + 1, Stopped);
            if (!NT_SUCCESS(Status) || *Stopped)
                break;
        }

        if (IsEnd)
            break;

        if (CompareIndexEntryKeys(Entry, HighEntry, CollationRule, FALSE) > 0)
        {
            *Stopped = TRUE;
            break;
        }

        if (CmpLow >= 0)
        {
            if (!Visitor(Entry, Context))
            {
                *Stopped = TRUE;
                break;
            }
        }

        Offset += Entry->Length;
        if (Offset >= End)
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }
    }

    if (NodeBuffer != NULL)
        ExFreePoolWithTag(NodeBuffer, TAG_NTFS);
    return Status;
}

/**
* @name QueryIndexWorker
*
* Answers a read-only index query directly from $INDEX_ROOT and on-disk index
* buffers without constructing an in-memory B-Tree.
*/
static
NTSTATUS
QueryIndexWorker(PDEVICE_EXTENSION DeviceExt,
                 PFILE_RECORD_HEADER FileRecord,
                 PCWSTR IndexName,
                 ULONG IndexNameLength,
                 PNTFS_INDEX_QUERY Query)
{
    NTSTATUS Status;
    PNTFS_ATTR_CONTEXT IndexRootContext;
    PNTFS_ATTR_CONTEXT IndexAllocationContext = NULL;
    UCHAR StackRoot[1024];
    PINDEX_ROOT_ATTRIBUTE IndexRoot;
    ULONG IndexRootLength;
    ULONG RootHeaderLimit;

    Status = FindAttribute(DeviceExt, FileRecord, AttributeIndexRoot, IndexName, IndexNameLength, &IndexRootContext, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    IndexRootLength = (ULONG)AttributeDataLength(IndexRootContext->pRecord);
    if (IndexRootLength < sizeof(INDEX_ROOT_ATTRIBUTE))
    {
        ReleaseAttributeContext(IndexRootContext);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    if (IndexRootLength <= sizeof(StackRoot))
        IndexRoot = (PINDEX_ROOT_ATTRIBUTE)StackRoot;
    else
    {
        IndexRoot = ExAllocatePoolWithTag(NonPagedPool, IndexRootLength, TAG_NTFS);
        if (!IndexRoot)
        {
            ReleaseAttributeContext(IndexRootContext);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    if (ReadAttribute(DeviceExt, IndexRootContext, 0, (PCHAR)IndexRoot, IndexRootLength) != IndexRootLength)
    {
        Status = STATUS_FILE_CORRUPT_ERROR;
    }
    else
    {
        RootHeaderLimit = IndexRootLength - FIELD_OFFSET(INDEX_ROOT_ATTRIBUTE, Header);
        if (IndexRoot->Header.Flags & INDEX_ROOT_LARGE)
        {
            if (!NT_SUCCESS(FindAttribute(DeviceExt, FileRecord, AttributeIndexAllocation,
                                          IndexName, IndexNameLength, &IndexAllocationContext, NULL)))
            {
                IndexAllocationContext = NULL;
            }
        }

        switch (Query->Kind)
        {
            case NtfsIndexFindKey:
                Status = NtfsFindKeyInIndex(DeviceExt, &IndexRoot->Header, RootHeaderLimit,
                                            IndexRoot->CollationRule, IndexAllocationContext,
                                            Query->SearchEntry, &Query->FoundEntry);
                break;

            case NtfsIndexFindLastKey:
                Status = NtfsFindLastInIndexNode(DeviceExt, &IndexRoot->Header, RootHeaderLimit,
                                                 IndexAllocationContext, 0, &Query->FoundEntry);
                break;

            default:
            {
                BOOLEAN Stopped = FALSE;
                ASSERT(Query->Kind == NtfsIndexVisitRange);
                Status = NtfsVisitRangeInIndexNode(DeviceExt, &IndexRoot->Header, RootHeaderLimit,
                                                   IndexRoot->CollationRule, IndexAllocationContext,
                                                   Query->SearchEntry, Query->HighEntry,
                                                   Query->Visitor, Query->Context, 0, &Stopped);
                break;
            }
        }
    }

    if (IndexAllocationContext != NULL)
        ReleaseAttributeContext(IndexAllocationContext);
    if ((PUCHAR)IndexRoot != StackRoot)
        ExFreePoolWithTag(IndexRoot, TAG_NTFS);
    ReleaseAttributeContext(IndexRootContext);
    return Status;
}

/**
* @name QueryIndex
*
* Answers a query about an index of the file record MftIndex, with the index held still.
*/
static
NTSTATUS
QueryIndex(PDEVICE_EXTENSION DeviceExt,
           ULONGLONG MftIndex,
           PCWSTR IndexName,
           ULONG IndexNameLength,
           PNTFS_INDEX_QUERY Query)
{
    NTSTATUS Status;
    PFILE_RECORD_HEADER FileRecord;

    FileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (!FileRecord)
        return STATUS_INSUFFICIENT_RESOURCES;

    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(&DeviceExt->IndexResource, TRUE);

    Status = ReadFileRecord(DeviceExt, MftIndex, FileRecord);
    if (NT_SUCCESS(Status))
        Status = QueryIndexWorker(DeviceExt, FileRecord, IndexName, IndexNameLength, Query);

    ExReleaseResourceLite(&DeviceExt->IndexResource);
    KeLeaveCriticalRegion();

    ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);

    return Status;
}

/**
* @name NtfsFindIndexEntry
* @implemented
*
* Looks a key up in an index of a file record.
*
* @param MftIndex
* Mft index of the file record holding the index.
*
* @param SearchEntry
* An entry carrying the key to look up, as NtfsAllocateViewIndexEntry() builds it.
*
* @param FoundEntry
* Receives a copy of the matching entry, which the caller frees with ExFreePoolWithTag(TAG_NTFS).
*
* @return
* STATUS_SUCCESS if the key is in the index, STATUS_OBJECT_NAME_NOT_FOUND if it isn't.
*/
NTSTATUS
NtfsFindIndexEntry(PDEVICE_EXTENSION DeviceExt,
                   ULONGLONG MftIndex,
                   PCWSTR IndexName,
                   ULONG IndexNameLength,
                   PINDEX_ENTRY_ATTRIBUTE SearchEntry,
                   PINDEX_ENTRY_ATTRIBUTE *FoundEntry)
{
    NTFS_INDEX_QUERY Query = {NtfsIndexFindKey, SearchEntry, NULL, NULL, NULL, NULL};
    NTSTATUS Status;

    Status = QueryIndex(DeviceExt, MftIndex, IndexName, IndexNameLength, &Query);
    *FoundEntry = Query.FoundEntry;

    return Status;
}

/**
* @name NtfsFindLastIndexEntry
* @implemented
*
* Like NtfsFindIndexEntry(), for the greatest key of the index: STATUS_OBJECT_NAME_NOT_FOUND
* if the index is empty.
*/
NTSTATUS
NtfsFindLastIndexEntry(PDEVICE_EXTENSION DeviceExt,
                       ULONGLONG MftIndex,
                       PCWSTR IndexName,
                       ULONG IndexNameLength,
                       PINDEX_ENTRY_ATTRIBUTE *FoundEntry)
{
    NTFS_INDEX_QUERY Query = {NtfsIndexFindLastKey, NULL, NULL, NULL, NULL, NULL};
    NTSTATUS Status;

    Status = QueryIndex(DeviceExt, MftIndex, IndexName, IndexNameLength, &Query);
    *FoundEntry = Query.FoundEntry;

    return Status;
}

/**
* @name NtfsVisitIndexEntries
* @implemented
*
* Calls Visitor, in key order, for each entry of an index whose key is between the keys of
* LowEntry and HighEntry, inclusive, until it returns FALSE. The index can't change meanwhile.
*/
NTSTATUS
NtfsVisitIndexEntries(PDEVICE_EXTENSION DeviceExt,
                      ULONGLONG MftIndex,
                      PCWSTR IndexName,
                      ULONG IndexNameLength,
                      PINDEX_ENTRY_ATTRIBUTE LowEntry,
                      PINDEX_ENTRY_ATTRIBUTE HighEntry,
                      PNTFS_INDEX_VISITOR Visitor,
                      PVOID Context)
{
    NTFS_INDEX_QUERY Query = {NtfsIndexVisitRange, LowEntry, HighEntry, Visitor, Context, NULL};

    return QueryIndex(DeviceExt, MftIndex, IndexName, IndexNameLength, &Query);
}

/**
* @name FreeMftEntry
* @implemented
*
* Releases an MFT record back to the volume, clearing its bit in the master file table's $Bitmap
* attribute and marking the record itself as no longer in use.
*
* @param DeviceExt
* Points to the target disk's DEVICE_EXTENSION.
*
* @param MftIndex
* Mft index of the record to release.
*
* @return
* STATUS_SUCCESS on success.
* STATUS_OBJECT_NAME_NOT_FOUND if the master file table has no $Bitmap attribute.
* STATUS_INSUFFICIENT_RESOURCES if an allocation fails.
*
* @remarks
* The record's sequence number is incremented before it's written back, so any file reference
* still pointing at the old incarnation can be recognised as stale.
*/
static NTSTATUS
FreeMftEntryInternal(PDEVICE_EXTENSION DeviceExt,
             ULONGLONG MftIndex)
{
    NTSTATUS Status;
    RTL_BITMAP Bitmap;
    ULONGLONG BitmapDataSize;
    ULONGLONG AttrBytesRead;
    PUCHAR BitmapData;
    PUCHAR BitmapBuffer;
    PNTFS_ATTR_CONTEXT BitmapContext;
    LARGE_INTEGER BitmapBits;
    PFILE_RECORD_HEADER FileRecord;

    DPRINT("FreeMftEntry(%p, %I64u)\n", DeviceExt, MftIndex);

    // Mark the record itself as free first, so a bitmap bit is never handed out for a record
    // that still looks in use.
    FileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (!FileRecord)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = ReadFileRecord(DeviceExt, MftIndex, FileRecord);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't read file record %I64u to free it!\n", MftIndex);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
        return Status;
    }

    FileRecord->Flags &= ~FRH_IN_USE;
    FileRecord->SequenceNumber++;

    // Sequence number zero is reserved to mean "no reference"
    if (FileRecord->SequenceNumber == 0)
        FileRecord->SequenceNumber = 1;

    Status = UpdateFileRecord(DeviceExt, MftIndex, FileRecord);
    ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't write file record %I64u while freeing it!\n", MftIndex);
        return Status;
    }

    Status = FindAttribute(DeviceExt, DeviceExt->MasterFileTable, AttributeBitmap, L"", 0, &BitmapContext, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't find $Bitmap attribute of master file table!\n");
        return Status;
    }

    BitmapDataSize = AttributeDataLength(BitmapContext->pRecord);
    if (!NtfsIsMftBitmapValid(DeviceExt, BitmapContext))
    {
        ReleaseAttributeContext(BitmapContext);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    // RtlInitializeBitmap wants a ULONG-aligned pointer and a ULONG-multiple of memory
    BitmapBuffer = ExAllocatePoolWithTag(NonPagedPool, BitmapDataSize + sizeof(ULONG), TAG_NTFS);
    if (!BitmapBuffer)
    {
        ReleaseAttributeContext(BitmapContext);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(BitmapBuffer, BitmapDataSize + sizeof(ULONG));

    BitmapData = (PUCHAR)ALIGN_UP_BY((ULONG_PTR)BitmapBuffer, sizeof(ULONG));

    AttrBytesRead = ReadAttribute(DeviceExt, BitmapContext, 0, (PCHAR)BitmapData, BitmapDataSize);
    if (AttrBytesRead != BitmapDataSize)
    {
        DPRINT1("ERROR: Unable to read $Bitmap attribute of master file table!\n");
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    BitmapBits.QuadPart = AttributeDataLength(DeviceExt->MFTContext->pRecord) /
                          DeviceExt->NtfsInfo.BytesPerFileRecord;
    if (BitmapBits.HighPart != 0)
    {
        DPRINT1("\tFIXME: bitmap sizes beyond 32bits are not yet supported! (Your NTFS volume is too large)\n");
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        return STATUS_NOT_IMPLEMENTED;
    }

    if (MftIndex >= BitmapBits.QuadPart)
    {
        DPRINT1("ERROR: Mft index %I64u is beyond the end of the master file table!\n", MftIndex);
        ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        return STATUS_INVALID_PARAMETER;
    }

    RtlInitializeBitMap(&Bitmap, (PULONG)BitmapData, BitmapBits.LowPart);
    RtlClearBits(&Bitmap, (ULONG)MftIndex, 1);

    Status = NtfsWriteMftBitmapBit(DeviceExt, BitmapContext, BitmapData, BitmapDataSize, MftIndex, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR encountered when writing $Bitmap attribute!\n");
    }

    ExFreePoolWithTag(BitmapBuffer, TAG_NTFS);
    ReleaseAttributeContext(BitmapContext);

    return Status;
}

NTSTATUS
FreeMftEntry(PDEVICE_EXTENSION Vcb, ULONGLONG Index)
{
    NTSTATUS Status;

    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&Vcb->MftAllocationResource, TRUE);
    _SEH2_TRY
    {
        Status = FreeMftEntryInternal(Vcb, Index);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
        ExReleaseResourceLite(&Vcb->MftAllocationResource);
        KeLeaveCriticalRegion();
        _SEH2_YIELD(ExRaiseStatus(Status));
    }
    _SEH2_END;
    ExReleaseResourceLite(&Vcb->MftAllocationResource);
    KeLeaveCriticalRegion();
    return Status;
}

static NTSTATUS NtfsFreeRecordClusters(PDEVICE_EXTENSION DeviceExt, PFILE_RECORD_HEADER FileRecord);

/**
* @name NtfsDeleteFileRecord
* @implemented
*
* Deletes a file or empty directory: releases every cluster its non-resident attributes hold,
* removes each of its names from the parent index, and frees its MFT record.
*
* @param DeviceExt
* Points to the target disk's DEVICE_EXTENSION.
*
* @param MftIndex
* Mft index of the file to delete.
*
* @param CaseSensitive
* Boolean indicating if the function should operate in case-sensitive mode. This will be TRUE
* if an application created the file with the FILE_FLAG_POSIX_SEMANTICS flag.
*
* @return
* STATUS_SUCCESS on success.
*
* @remarks
* Callers must have established that the file may be deleted, in particular that a directory
* is empty. The names leave the index before anything is freed, so a failure there leaves the
* file whole; then the extension records, the clusters of the base record's attributes and
* the record itself are released.
*/
static NTSTATUS
NtfsDeleteFileRecordLocked(PDEVICE_EXTENSION DeviceExt,
                     ULONGLONG MftIndex,
                     BOOLEAN CaseSensitive)
{
    NTSTATUS Status;
    PFILE_RECORD_HEADER FileRecord;
    PFILENAME_ATTRIBUTE *Names = NULL;
    ULONG NameCount = 0, i;

    DPRINT("NtfsDeleteFileRecord(%p, %I64u, %s)\n", DeviceExt, MftIndex, CaseSensitive ? "TRUE" : "FALSE");

    FileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (!FileRecord)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = ReadFileRecord(DeviceExt, MftIndex, FileRecord);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't read file record %I64u to delete it!\n", MftIndex);
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
        return Status;
    }

    // Remove every name this file has from its parent's index before anything is freed, so a
    // failure leaves the file whole instead of an entry pointing at a released record. A file
    // with both a long name and an 8.3 name is indexed twice, a file with several links once
    // per link, and the names can be in extension records.
    Status = NtfsGetFileNames(DeviceExt, FileRecord, &Names, &NameCount);
    for (i = 0; NT_SUCCESS(Status) && i < NameCount; i++)
    {
        Status = NtfsRemoveFilenameFromDirectory(DeviceExt,
                                                 Names[i]->DirectoryFileReferenceNumber & NTFS_MFT_MASK,
                                                 Names[i],
                                                 CaseSensitive);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ERROR: Failed to remove '%.*S' from directory %I64u!\n",
                    Names[i]->NameLength,
                    Names[i]->Name,
                    Names[i]->DirectoryFileReferenceNumber & NTFS_MFT_MASK);
        }
    }

    if (Names != NULL)
        NtfsFreeFileNames(Names, NameCount);

    // Its object ID is free for another file now
    if (NT_SUCCESS(Status))
        Status = NtfsReleaseObjectId(DeviceExt, FileRecord);

    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);
        return Status;
    }

    /* The extension records go with the base record. They are found through the
     * $ATTRIBUTE_LIST, so they go before the list's own clusters do. */
    if (NtfsRecordHasAttributeList(FileRecord))
    {
        Status = NtfsDeleteExtensionRecords(DeviceExt, FileRecord);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ERROR: Failed to free the extension records of file %I64u!\n", MftIndex);
        }
    }

    /* Then the clusters of every non-resident attribute of the base record. That
     * includes a non-resident $ATTRIBUTE_LIST, which FindAttribute() never returns. */
    Status = NtfsFreeRecordClusters(DeviceExt, FileRecord);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to free the clusters of file %I64u!\n", MftIndex);
    }

    ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);

    return FreeMftEntry(DeviceExt, MftIndex);
}

/* One transaction: the names go with the record, committed together (NtfsReleaseIndexExclusive). */
NTSTATUS
NtfsDeleteFileRecord(PDEVICE_EXTENSION DeviceExt,
                     ULONGLONG MftIndex,
                     BOOLEAN CaseSensitive)
{
    NTSTATUS Status;

    KeEnterCriticalRegion();
    NtfsAcquireIndexExclusive(DeviceExt);
    Status = NtfsDeleteFileRecordLocked(DeviceExt, MftIndex, CaseSensitive);
    NtfsReleaseIndexExclusive(DeviceExt);
    KeLeaveCriticalRegion();
    return Status;
}

/**
* @name NtfsGetFileNames
* @implemented
*
* Collects copies of every $FILE_NAME of a file, in its base record and, through its
* $ATTRIBUTE_LIST, its extension records: one per link, plus a DOS name where the file
* has one.
*
* @param Names
* Receives a pool array (TAG_NTFS) of pool copies, freed with NtfsFreeFileNames().
*
* @param Count
* Receives the number of names.
*/
NTSTATUS
NtfsGetFileNames(PDEVICE_EXTENSION DeviceExt,
                 PFILE_RECORD_HEADER BaseRecord,
                 PFILENAME_ATTRIBUTE **Names,
                 PULONG Count)
{
    PNTFS_ATTRIBUTE_LIST_ITEM List = NULL;
    PULONGLONG Indices = NULL;
    PFILE_RECORD_HEADER Record = BaseRecord;
    ULONG ListLength = 0, ExtensionCount = 0, RecordIndex = 0;
    ULONG Capacity = 16;
    NTSTATUS Status = STATUS_SUCCESS;

    *Count = 0;
    *Names = ExAllocatePoolWithTag(NonPagedPool, Capacity * sizeof(PFILENAME_ATTRIBUTE), TAG_NTFS);
    if (*Names == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    if (NtfsRecordHasAttributeList(BaseRecord))
    {
        Status = NtfsReadAttributeList(DeviceExt, BaseRecord, &List, &ListLength);
        if (NT_SUCCESS(Status))
            Status = NtfsGetExtensionRecords(List, ListLength, BaseRecord->MFTRecordNumber, &Indices, &ExtensionCount);
    }

    while (NT_SUCCESS(Status))
    {
        PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Record->AttributeOffset);

        while (Attribute->Type != AttributeEnd && NT_SUCCESS(Status))
        {
            if (Attribute->Type == AttributeFileName && !Attribute->IsNonResident)
            {
                PFILENAME_ATTRIBUTE Copy;

                if (*Count == Capacity)
                {
                    PFILENAME_ATTRIBUTE *Bigger = ExAllocatePoolWithTag(NonPagedPool, 2 * Capacity * sizeof(PFILENAME_ATTRIBUTE), TAG_NTFS);

                    if (Bigger == NULL)
                    {
                        Status = STATUS_INSUFFICIENT_RESOURCES;
                        break;
                    }

                    RtlCopyMemory(Bigger, *Names, Capacity * sizeof(PFILENAME_ATTRIBUTE));
                    ExFreePoolWithTag(*Names, TAG_NTFS);
                    *Names = Bigger;
                    Capacity *= 2;
                }

                Copy = ExAllocatePoolWithTag(NonPagedPool, Attribute->Resident.ValueLength, TAG_NTFS);
                if (Copy == NULL)
                {
                    Status = STATUS_INSUFFICIENT_RESOURCES;
                    break;
                }

                RtlCopyMemory(Copy, (PUCHAR)Attribute + Attribute->Resident.ValueOffset, Attribute->Resident.ValueLength);
                (*Names)[(*Count)++] = Copy;
            }

            Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Attribute + Attribute->Length);
        }

        if (!NT_SUCCESS(Status) || RecordIndex == ExtensionCount)
            break;

        // On to the next extension record
        if (Record == BaseRecord)
        {
            Record = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
            if (Record == NULL)
            {
                Record = BaseRecord;
                Status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
        }

        Status = NtfsReadExtensionRecord(DeviceExt, BaseRecord, Indices[RecordIndex++], Record);
    }

    if (Record != BaseRecord)
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, Record);
    if (Indices != NULL)
        ExFreePoolWithTag(Indices, TAG_NTFS);
    if (List != NULL)
        ExFreePoolWithTag(List, TAG_NTFS);

    if (!NT_SUCCESS(Status))
    {
        NtfsFreeFileNames(*Names, *Count);
        *Names = NULL;
        *Count = 0;
    }

    return Status;
}

VOID
NtfsFreeFileNames(PFILENAME_ATTRIBUTE *Names,
                  ULONG Count)
{
    ULONG i;

    for (i = 0; i < Count; i++)
        ExFreePoolWithTag(Names[i], TAG_NTFS);

    ExFreePoolWithTag(Names, TAG_NTFS);
}

/**
* @name NtfsCountFileNames
*
* Counts a file's $FILE_NAMEs two ways. The record header's hard link count is the
* number of directory entries naming the file: every indexed $FILE_NAME, a DOS name as
* well as the Win32 name it belongs to (each has its own index entry, and chkdsk and
* Windows count both). The links a caller sees (FileStandardInformation.NumberOfLinks,
* "is this the last name") count a Win32 name and its DOS name once.
*
* @param Names
* Receives the number of $FILE_NAMEs, the value the record header holds.
*
* @param Links
* Receives the number of links: the $FILE_NAMEs that are not DOS-only names.
*/
NTSTATUS
NtfsCountFileNames(PDEVICE_EXTENSION DeviceExt,
                   PFILE_RECORD_HEADER BaseRecord,
                   PUSHORT Names,
                   PUSHORT Links)
{
    PFILENAME_ATTRIBUTE *List;
    ULONG Count, i;
    USHORT Dos = 0;
    NTSTATUS Status;

    /* Without an attribute list every name is in the base record */
    if (!NtfsRecordHasAttributeList(BaseRecord))
    {
        PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)BaseRecord + BaseRecord->AttributeOffset);
        ULONG Offset = BaseRecord->AttributeOffset;

        *Names = 0;
        while (Offset + sizeof(ULONG) <= DeviceExt->NtfsInfo.BytesPerFileRecord &&
               Attribute->Type != AttributeEnd && Attribute->Length != 0)
        {
            if (Attribute->Type == AttributeFileName && !Attribute->IsNonResident)
            {
                (*Names)++;
                if (((PFILENAME_ATTRIBUTE)((ULONG_PTR)Attribute + Attribute->Resident.ValueOffset))->NameType ==
                    NTFS_FILE_NAME_DOS)
                {
                    Dos++;
                }
            }
            Offset += Attribute->Length;
            Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)BaseRecord + Offset);
        }
        *Links = *Names - Dos;
        return STATUS_SUCCESS;
    }

    Status = NtfsGetFileNames(DeviceExt, BaseRecord, &List, &Count);
    if (!NT_SUCCESS(Status))
        return Status;
    for (i = 0; i < Count; i++)
    {
        if (List[i]->NameType == NTFS_FILE_NAME_DOS)
            Dos++;
    }
    *Names = (USHORT)Count;
    *Links = (USHORT)(Count - Dos);
    NtfsFreeFileNames(List, Count);
    return STATUS_SUCCESS;
}

/**
* @name NtfsGetLinkCount
*
* The number of links of a file as callers see them, a Win32 name and its DOS name
* counted once. Falls back to the record header for a record whose names can't be read.
*/
USHORT
NtfsGetLinkCount(PDEVICE_EXTENSION DeviceExt,
                 PFILE_RECORD_HEADER BaseRecord)
{
    USHORT Names, Links;

    if (!NT_SUCCESS(NtfsCountFileNames(DeviceExt, BaseRecord, &Names, &Links)) || Names == 0)
        return BaseRecord->LinkCount;
    return Links;
}

/**
* @name NtfsRecountLinks
*
* Sets the hard link count of a base record whose names were just added or removed to
* the number of $FILE_NAMEs it has (see NtfsCountFileNames), before the record is
* written.
*
* @param Links
* Optionally receives the number of links as callers see them.
*/
NTSTATUS
NtfsRecountLinks(PDEVICE_EXTENSION DeviceExt,
                 PFILE_RECORD_HEADER BaseRecord,
                 PUSHORT Links)
{
    USHORT Names, Count;
    NTSTATUS Status;

    Status = NtfsCountFileNames(DeviceExt, BaseRecord, &Names, &Count);
    if (!NT_SUCCESS(Status))
        return Status;
    BaseRecord->LinkCount = Names;
    if (Links != NULL)
        *Links = Count;
    return STATUS_SUCCESS;
}

/* Whether a $FILE_NAME is Name in the directory ParentIndex */
static
BOOLEAN
NtfsFileNameMatches(PDEVICE_EXTENSION DeviceExt,
                    PFILENAME_ATTRIBUTE FileName,
                    ULONGLONG ParentIndex,
                    PCUNICODE_STRING Name)
{
    return ((FileName->DirectoryFileReferenceNumber & NTFS_MFT_MASK) == ParentIndex &&
            FileName->NameLength * sizeof(WCHAR) == Name->Length &&
            NtfsAttributeNamesEqual(DeviceExt, FileName->Name, Name->Buffer, FileName->NameLength));
}

/**
* @name NtfsFindFileNameRecord
*
* Finds the record and attribute offset of a particular link. Release Holder with
* NtfsReleaseAttributeHolder; the base record is borrowed, extension buffers are owned.
*/
static NTSTATUS
NtfsFindFileNameRecordInternal(PDEVICE_EXTENSION DeviceExt,
                       PFILE_RECORD_HEADER BaseRecord,
                       ULONGLONG ParentIndex,
                       PCUNICODE_STRING Name,
                       PFILE_RECORD_HEADER *Holder,
                       PULONG Offset,
                       BOOLEAN ExactCase)
{
    PNTFS_ATTRIBUTE_LIST_ITEM List = NULL;
    PULONGLONG Indices = NULL;
    PFILE_RECORD_HEADER Record = BaseRecord;
    ULONG ListLength = 0, ExtensionCount = 0, RecordIndex = 0;
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN Found = FALSE;

    *Holder = NULL;

    if (NtfsRecordHasAttributeList(BaseRecord))
    {
        Status = NtfsReadAttributeList(DeviceExt, BaseRecord, &List, &ListLength);
        if (NT_SUCCESS(Status))
            Status = NtfsGetExtensionRecords(List, ListLength, BaseRecord->MFTRecordNumber, &Indices, &ExtensionCount);
    }

    while (NT_SUCCESS(Status) && !Found)
    {
        PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Record->AttributeOffset);

        while (Attribute->Type != AttributeEnd)
        {
            if (Attribute->Type == AttributeFileName &&
                NtfsFileNameMatches(DeviceExt,
                                    (PFILENAME_ATTRIBUTE)((ULONG_PTR)Attribute + Attribute->Resident.ValueOffset),
                                    ParentIndex,
                                    Name) &&
                (!ExactCase || RtlCompareMemory((PUCHAR)Attribute + Attribute->Resident.ValueOffset +
                                               FIELD_OFFSET(FILENAME_ATTRIBUTE, Name),
                                              Name->Buffer, Name->Length) == Name->Length))
            {
                *Offset = (ULONG)((PUCHAR)Attribute - (PUCHAR)Record);
                Found = TRUE;
                break;
            }

            Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Attribute + Attribute->Length);
        }

        if (Found || RecordIndex == ExtensionCount)
            break;

        if (Record == BaseRecord)
        {
            Record = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
            if (Record == NULL)
            {
                Record = BaseRecord;
                Status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
        }

        Status = NtfsReadExtensionRecord(DeviceExt, BaseRecord, Indices[RecordIndex++], Record);
    }

    if (NT_SUCCESS(Status) && !Found)
        Status = STATUS_OBJECT_NAME_NOT_FOUND;

    if (NT_SUCCESS(Status))
    {
        *Holder = Record;
        Record = BaseRecord; /* The caller owns an extension buffer on success. */
    }

    if (Record != BaseRecord)
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, Record);
    if (Indices != NULL)
        ExFreePoolWithTag(Indices, TAG_NTFS);
    if (List != NULL)
        ExFreePoolWithTag(List, TAG_NTFS);

    return Status;
}

NTSTATUS
NtfsFindFileNameRecord(PDEVICE_EXTENSION Vcb,
                       PFILE_RECORD_HEADER BaseRecord,
                       ULONGLONG ParentIndex,
                       PCUNICODE_STRING Name,
                       PFILE_RECORD_HEADER *Holder,
                       PULONG Offset)
{
    NTSTATUS Status;

    /* During a case-only rename both spellings can be staged in the list.
     * Prefer the counted exact spelling across all records before folding. */
    Status = NtfsFindFileNameRecordInternal(Vcb, BaseRecord, ParentIndex, Name, Holder, Offset, TRUE);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
        Status = NtfsFindFileNameRecordInternal(Vcb, BaseRecord, ParentIndex, Name, Holder, Offset, FALSE);
    return Status;
}

NTSTATUS
NtfsRemoveFileNameAttribute(PDEVICE_EXTENSION Vcb,
                            PFILE_RECORD_HEADER BaseRecord,
                            ULONGLONG ParentIndex,
                            PCUNICODE_STRING Name)
{
    PFILE_RECORD_HEADER Holder;
    ULONG Offset;
    NTSTATUS Status;

    Status = NtfsFindFileNameRecord(Vcb, BaseRecord, ParentIndex, Name, &Holder, &Offset);
    if (!NT_SUCCESS(Status))
        return Status;
    NtfsRemoveAttribute(Holder, Offset);
    if (Holder != BaseRecord)
    {
        Status = UpdateFileRecord(Vcb, Holder->MFTRecordNumber, Holder);
    }
    /* Base-record names also have list entries. Removing one invalidates
     * its instance entry even when an extension record did not change. */
    if (NT_SUCCESS(Status) && NtfsRecordHasAttributeList(BaseRecord))
        Status = NtfsRebuildAttributeList(Vcb, BaseRecord, NULL, 0);
    NtfsReleaseAttributeHolder(Vcb, BaseRecord, Holder);
    return Status;
}

/**
* @name NtfsUnlinkFileName
* @implemented
*
* Removes one name of a file that has others: the index entry in its directory and the
* $FILE_NAME, and the DOS name paired with it, if it has one. The file, its data and its
* other names stay.
*
* @param DeviceExt
* Points to the target disk's DEVICE_EXTENSION.
*
* @param MftIndex
* MFT index of the file.
*
* @param ParentIndex
* MFT index of the directory holding the name.
*
* @param Name
* The name.
*
* @param CaseSensitive
* TRUE for a POSIX-semantics lookup of the index entry.
*/
static NTSTATUS
NtfsUnlinkFileNameLocked(PDEVICE_EXTENSION DeviceExt,
                   ULONGLONG MftIndex,
                   ULONGLONG ParentIndex,
                   PCUNICODE_STRING Name,
                   BOOLEAN CaseSensitive,
                   PUSHORT LinksLeft)
{
    PFILE_RECORD_HEADER FileRecord;
    PFILENAME_ATTRIBUTE *Names = NULL;
    ULONG Count = 0, i;
    USHORT Links = 0;
    NTSTATUS Status;

    FileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (FileRecord == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = ReadFileRecord(DeviceExt, MftIndex, FileRecord);
    if (NT_SUCCESS(Status))
        Status = NtfsGetFileNames(DeviceExt, FileRecord, &Names, &Count);

    for (i = 0; NT_SUCCESS(Status) && i < Count; i++)
    {
        UNICODE_STRING DosName;
        PFILENAME_ATTRIBUTE PairedDos;
        ULONG DosIndex = Count, j;

        if (!NtfsFileNameMatches(DeviceExt, Names[i], ParentIndex, Name))
            continue;

        PairedDos = NtfsGetDosNameFromRecord(DeviceExt, FileRecord, Names[i]);
        if (Names[i]->NameType == NTFS_FILE_NAME_WIN32 && PairedDos != NULL)
        {
            for (j = 0; j < Count; j++)
            {
                if (Names[j]->NameType == NTFS_FILE_NAME_DOS &&
                    Names[j]->DirectoryFileReferenceNumber == PairedDos->DirectoryFileReferenceNumber &&
                    Names[j]->NameLength == PairedDos->NameLength &&
                    RtlEqualMemory(Names[j]->Name, PairedDos->Name, PairedDos->NameLength * sizeof(WCHAR)))
                {
                    DosIndex = j;
                    break;
                }
            }
        }
        Status = NtfsRemoveFilenameFromDirectory(DeviceExt, ParentIndex, Names[i], CaseSensitive);
        if (NT_SUCCESS(Status))
            Status = NtfsRemoveFileNameAttribute(DeviceExt, FileRecord, ParentIndex, Name);

        /* A Win32 name with an 8.3 name of its own counts as one link with it */
        if (NT_SUCCESS(Status) && DosIndex != Count)
        {
            DosName.Buffer = Names[DosIndex]->Name;
            DosName.Length = DosName.MaximumLength = Names[DosIndex]->NameLength * sizeof(WCHAR);
            Status = NtfsRemoveFilenameFromDirectory(DeviceExt, ParentIndex, Names[DosIndex], CaseSensitive);
            if (NT_SUCCESS(Status))
                Status = NtfsRemoveFileNameAttribute(DeviceExt, FileRecord, ParentIndex, &DosName);
        }

        if (NT_SUCCESS(Status))
            Status = NtfsRecountLinks(DeviceExt, FileRecord, &Links);

        /* A file whose last name went keeps its record until its last handle
         * is closed (NtfsDeferFileDeletion) */
        if (NT_SUCCESS(Status) && Links != 0)
            Status = NtfsKeepFileNameInBase(DeviceExt, FileRecord);

        if (NT_SUCCESS(Status))
            Status = UpdateFileRecord(DeviceExt, MftIndex, FileRecord);
        if (NT_SUCCESS(Status) && LinksLeft != NULL)
            *LinksLeft = Links;
        break;
    }

    if (NT_SUCCESS(Status) && i == Count)
        Status = STATUS_OBJECT_NAME_NOT_FOUND;

    if (Names != NULL)
        NtfsFreeFileNames(Names, Count);
    ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);

    return Status;
}

/* One transaction: the names change together, committed together (NtfsReleaseIndexExclusive). */
NTSTATUS
NtfsUnlinkFileName(PDEVICE_EXTENSION DeviceExt,
                   ULONGLONG MftIndex,
                   ULONGLONG ParentIndex,
                   PCUNICODE_STRING Name,
                   BOOLEAN CaseSensitive,
                   PUSHORT LinksLeft)
{
    NTSTATUS Status;

    KeEnterCriticalRegion();
    NtfsAcquireIndexExclusive(DeviceExt);
    Status = NtfsUnlinkFileNameLocked(DeviceExt, MftIndex, ParentIndex, Name, CaseSensitive, LinksLeft);
    NtfsReleaseIndexExclusive(DeviceExt);
    KeLeaveCriticalRegion();
    return Status;
}

/* Finds $Extend\$Deleted, the directory of the files that lost their last name
 * while they were open. */
static
NTSTATUS
NtfsFindDeletedDirectory(PDEVICE_EXTENSION Vcb,
                         PULONGLONG MftIndex)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"$Deleted");
    ULONG FirstEntry = 0;
    NTSTATUS Status;

    Status = NtfsFindMftRecord(Vcb, NTFS_FILE_EXTEND, &Name, &FirstEntry, FALSE, FALSE, MftIndex, NULL);
    if (Status == STATUS_OBJECT_PATH_NOT_FOUND)
        Status = STATUS_OBJECT_NAME_NOT_FOUND;

    return Status;
}

/* Creates $Extend\$Deleted, with $Extend's descriptor */
static
NTSTATUS
NtfsCreateDeletedDirectory(PDEVICE_EXTENSION Vcb,
                           PFILE_RECORD_HEADER Scratch,
                           PULONGLONG MftIndex)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"$Deleted");
    PSTANDARD_INFORMATION StdInfo;
    ULONGLONG Reference;
    ULONG SecurityId = 0;
    NTSTATUS Status;

    Status = ReadFileRecord(Vcb, NTFS_FILE_EXTEND, Scratch);
    if (!NT_SUCCESS(Status))
        return Status;

    StdInfo = GetStandardInformationFromRecord(Vcb, Scratch);
    if (StdInfo != NULL && NtfsHasNtfs3StandardInformation(Vcb, Scratch))
        SecurityId = StdInfo->SecurityId;

    Status = NtfsCreateFileRecord(Vcb,
                                  NTFS_FILE_EXTEND | ((ULONGLONG)Scratch->SequenceNumber << 48),
                                  &Name,
                                  FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM,
                                  TRUE, SecurityId, FALSE, TRUE, &Reference);
    if (NT_SUCCESS(Status))
        *MftIndex = Reference & NTFS_MFT_MASK;

    return Status;
}

/**
* @name NtfsParkDeletedFile
* @implemented
*
* Gives a file that lost its last name while it's open a name in $Extend\$Deleted, as
* Windows does. The file goes with its last handle (NtfsDeferFileDeletion); if the volume
* goes first, NtfsEmptyDeletedDirectory finds it there at the next mount. Without a name
* it would keep its record and its clusters until chkdsk finds it.
*
* @param MftIndex
* MFT index of the file, whose record has no $FILE_NAME.
*
* @remarks
* The caller holds DirResource and, across this and the removal of the last name,
* IndexResource exclusively: they are one transaction. A failure leaves the file without a
* name, which only matters if the volume goes before the last handle.
*/
NTSTATUS
NtfsParkDeletedFile(PDEVICE_EXTENSION Vcb,
                    ULONGLONG MftIndex)
{
    static const WCHAR Digits[] = L"0123456789ABCDEF";
    UCHAR ValueBuffer[FIELD_OFFSET(FILENAME_ATTRIBUTE, Name) + 24 * sizeof(WCHAR)];
    PFILENAME_ATTRIBUTE Value = (PFILENAME_ATTRIBUTE)ValueBuffer;
    PFILE_RECORD_HEADER FileRecord;
    PSTANDARD_INFORMATION StdInfo;
    PNTFS_ATTR_RECORD Attribute;
    ULONGLONG DirIndex, Reference;
    LARGE_INTEGER Now;
    UNICODE_STRING Name;
    ULONG i;
    NTSTATUS Status;

    ASSERT(ExIsResourceAcquiredExclusiveLite(&Vcb->IndexResource));

    /* NTFS before 3.0 has no $Extend */
    if (Vcb->NtfsInfo.MajorVersion < 3)
        return STATUS_VOLUME_NOT_UPGRADED;

    FileRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (FileRecord == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = NtfsFindDeletedDirectory(Vcb, &DirIndex);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
        Status = NtfsCreateDeletedDirectory(Vcb, FileRecord, &DirIndex);
    if (NT_SUCCESS(Status))
        Status = ReadFileRecord(Vcb, DirIndex, FileRecord);
    if (NT_SUCCESS(Status) && !(FileRecord->Flags & FRH_DIRECTORY))
        Status = STATUS_NOT_A_DIRECTORY;
    if (!NT_SUCCESS(Status))
        goto Quit;

    RtlZeroMemory(ValueBuffer, sizeof(ValueBuffer));
    Value->DirectoryFileReferenceNumber = DirIndex | ((ULONGLONG)FileRecord->SequenceNumber << 48);

    Status = ReadFileRecord(Vcb, MftIndex, FileRecord);
    if (!NT_SUCCESS(Status))
        goto Quit;
    StdInfo = GetStandardInformationFromRecord(Vcb, FileRecord);
    if (StdInfo == NULL)
    {
        Status = STATUS_FILE_CORRUPT_ERROR;
        goto Quit;
    }

    /* The name is the file reference, unique among the files there are, and the time */
    Reference = MftIndex | ((ULONGLONG)FileRecord->SequenceNumber << 48);
    KeQuerySystemTime(&Now);
    for (i = 0; i < 16; i++)
        Value->Name[i] = Digits[(Reference >> (60 - 4 * i)) & 0xF];
    for (i = 0; i < 8; i++)
        Value->Name[16 + i] = Digits[(Now.LowPart >> (28 - 4 * i)) & 0xF];
    Value->NameLength = 24;
    Value->NameType = NTFS_FILE_NAME_POSIX;
    Value->CreationTime = StdInfo->CreationTime;
    Value->ChangeTime = StdInfo->ChangeTime;
    Value->LastWriteTime = StdInfo->LastWriteTime;
    Value->LastAccessTime = StdInfo->LastAccessTime;
    Value->FileAttributes = StdInfo->FileAttribute;

    Attribute = NtfsBuildFileNameAttribute(Value, sizeof(ValueBuffer));
    if (Attribute == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Quit;
    }
    Status = NtfsAddAttributeToFile(Vcb, FileRecord, Attribute);
    ExFreePoolWithTag(Attribute, TAG_NTFS);
    if (NT_SUCCESS(Status))
        Status = NtfsRecountLinks(Vcb, FileRecord, NULL);
    if (NT_SUCCESS(Status))
        Status = UpdateFileRecord(Vcb, MftIndex, FileRecord);
    if (!NT_SUCCESS(Status))
        goto Quit;

    Status = NtfsAddFilenameToDirectory(Vcb, DirIndex, Reference, Value, TRUE);
    if (!NT_SUCCESS(Status))
    {
        Name.Buffer = Value->Name;
        Name.Length = Name.MaximumLength = 24 * sizeof(WCHAR);
        if (!NT_SUCCESS(ReadFileRecord(Vcb, MftIndex, FileRecord)) ||
            !NT_SUCCESS(NtfsRemoveFileNameAttribute(Vcb, FileRecord, DirIndex, &Name)) ||
            !NT_SUCCESS(NtfsRecountLinks(Vcb, FileRecord, NULL)) ||
            !NT_SUCCESS(UpdateFileRecord(Vcb, MftIndex, FileRecord)))
        {
            NtfsMarkVolumeCorrupt(Vcb);
        }
    }

Quit:
    if (!NT_SUCCESS(Status))
        DPRINT1("Deleted file %I64u stays without a name: %lx\n", MftIndex, Status);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);
    return Status;
}

/* Whether every name of a file is in the directory DirIndex */
static
BOOLEAN
NtfsIsFileOnlyIn(PDEVICE_EXTENSION Vcb,
                 ULONGLONG MftIndex,
                 ULONGLONG DirIndex)
{
    PFILE_RECORD_HEADER FileRecord;
    PFILENAME_ATTRIBUTE *Names;
    ULONG Count, i;
    BOOLEAN Result = FALSE;
    NTSTATUS Status;

    FileRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (FileRecord == NULL)
        return FALSE;

    Status = ReadFileRecord(Vcb, MftIndex, FileRecord);
    if (NT_SUCCESS(Status) && (FileRecord->Flags & FRH_DIRECTORY))
        Status = NtfsIsDirectoryEmpty(Vcb, MftIndex, &Result);
    else
        Result = TRUE;
    if (NT_SUCCESS(Status) && Result)
        Status = NtfsGetFileNames(Vcb, FileRecord, &Names, &Count);
    if (NT_SUCCESS(Status) && Result)
    {
        Result = (Count != 0);
        for (i = 0; i < Count; i++)
        {
            if ((Names[i]->DirectoryFileReferenceNumber & NTFS_MFT_MASK) != DirIndex)
                Result = FALSE;
        }
        NtfsFreeFileNames(Names, Count);
    }
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);

    return NT_SUCCESS(Status) && Result;
}

/**
* @name NtfsEmptyDeletedDirectory
* @implemented
*
* Deletes the files a previous mount left in $Extend\$Deleted: they were open, and the
* volume went away before their last handle did. Called at mount, before the volume can be
* opened.
*/
VOID
NtfsEmptyDeletedDirectory(PDEVICE_EXTENSION Vcb)
{
    UNICODE_STRING Pattern = RTL_CONSTANT_STRING(L"*");
    NTFS_LOG_REQUEST LogRequest;
    ULONGLONG DirIndex, MftIndex;
    ULONG Kept = 0, Deleted = 0, Entry;
    NTSTATUS Status;

    if ((Vcb->Flags & VCB_VOLUME_READ_ONLY) || !NtfsGlobalData->EnableWriteSupport ||
        Vcb->NtfsInfo.MajorVersion < 3 ||
        !NT_SUCCESS(NtfsFindDeletedDirectory(Vcb, &DirIndex)))
    {
        return;
    }

    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&Vcb->DirResource, TRUE);
    for (;;)
    {
        Entry = Kept;
        Status = NtfsFindMftRecord(Vcb, DirIndex, &Pattern, &Entry, TRUE, FALSE, &MftIndex, NULL);
        if (!NT_SUCCESS(Status))
            break;

        /* A damaged entry may lead to a file that is still in use */
        if (!NtfsIsFileOnlyIn(Vcb, MftIndex, DirIndex))
        {
            Kept = Entry + 1;
            continue;
        }

        NtfsLfsBeginRequest(Vcb->LfsWriter, &LogRequest);
        Status = NtfsDeleteFileRecord(Vcb, MftIndex, TRUE);
        NtfsLfsEndRequest(Vcb->LfsWriter, &LogRequest, FALSE);
        if (!NT_SUCCESS(Status))
        {
            NtfsMarkVolumeCorrupt(Vcb);
            break;
        }
        Deleted++;
    }
    if (Deleted != 0)
    {
        DPRINT1("Deleted %lu files that were open when the volume went away\n", Deleted);
        if (Vcb->QuotaTracking)
            NtfsInvalidateQuota(Vcb);
    }
    ExReleaseResourceLite(&Vcb->DirResource);
    KeLeaveCriticalRegion();
}

/**
* @name NtfsDeleteFileLink
* @implemented
*
* Deletes the name a file was opened by: only that name while the file has others, the
* whole file with its last one.
*
* @param LinksLeft
* Receives the number of links the file has left.
*/
NTSTATUS
NtfsDeleteFileLink(PDEVICE_EXTENSION DeviceExt,
                   ULONGLONG MftIndex,
                   ULONGLONG ParentIndex,
                   PCUNICODE_STRING Name,
                   BOOLEAN CaseSensitive,
                   PUSHORT LinksLeft)
{
    PFILE_RECORD_HEADER FileRecord;
    USHORT LinkCount = 0;
    NTSTATUS Status;

    *LinksLeft = 0;

    FileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (FileRecord == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = ReadFileRecord(DeviceExt, MftIndex, FileRecord);
    if (NT_SUCCESS(Status))
        LinkCount = NtfsGetLinkCount(DeviceExt, FileRecord);
    ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);

    if (!NT_SUCCESS(Status))
        return Status;

    if (LinkCount <= 1)
        return NtfsDeleteFileRecord(DeviceExt, MftIndex, CaseSensitive);

    Status = NtfsUnlinkFileName(DeviceExt, MftIndex, ParentIndex, Name, CaseSensitive, LinksLeft);

    return Status;
}

/**
* @name NtfsFreeRecordClusters
*
* Gives back the clusters of every non-resident attribute a file record holds.
*/
static
NTSTATUS
NtfsFreeRecordClusters(PDEVICE_EXTENSION DeviceExt,
                       PFILE_RECORD_HEADER FileRecord)
{
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + FileRecord->AttributeOffset);
    ULONG AttributeOffset = FileRecord->AttributeOffset;
    NTSTATUS Status = STATUS_SUCCESS;

    while (Attribute->Type != AttributeEnd)
    {
        if (Attribute->IsNonResident && Attribute->NonResident.HighestVCN != (ULONGLONG)-1)
        {
            PNTFS_ATTR_CONTEXT AttributeContext = PrepareAttributeContext(Attribute);

            if (AttributeContext == NULL)
                return STATUS_INSUFFICIENT_RESOURCES;

            AttributeContext->FileMFTIndex = FileRecord->MFTRecordNumber;
            Status = FreeClusters(DeviceExt,
                                  AttributeContext,
                                  AttributeOffset,
                                  FileRecord,
                                  (ULONG)(Attribute->NonResident.HighestVCN - Attribute->NonResident.LowestVCN + 1));
            ReleaseAttributeContext(AttributeContext);
            if (!NT_SUCCESS(Status))
                return Status;
        }

        AttributeOffset += Attribute->Length;
        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + AttributeOffset);
    }

    return Status;
}

/**
* @name NtfsDeleteExtensionRecords
*
* Frees the extension records of a file being deleted, and the clusters of the attributes
* they hold.
*/
NTSTATUS
NtfsDeleteExtensionRecords(PDEVICE_EXTENSION DeviceExt,
                           PFILE_RECORD_HEADER BaseRecord)
{
    PNTFS_ATTRIBUTE_LIST_ITEM List;
    PULONGLONG Indices = NULL;
    PFILE_RECORD_HEADER Extension;
    ULONG ListLength, Count = 0, i;
    NTSTATUS Status;

    Status = NtfsReadAttributeList(DeviceExt, BaseRecord, &List, &ListLength);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtfsGetExtensionRecords(List, ListLength, BaseRecord->MFTRecordNumber, &Indices, &Count);
    ExFreePoolWithTag(List, TAG_NTFS);

    Extension = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (Extension == NULL)
        Status = STATUS_INSUFFICIENT_RESOURCES;

    for (i = 0; NT_SUCCESS(Status) && i < Count; i++)
    {
        Status = NtfsReadExtensionRecord(DeviceExt, BaseRecord, Indices[i], Extension);
        if (NT_SUCCESS(Status))
            Status = NtfsFreeRecordClusters(DeviceExt, Extension);
        if (NT_SUCCESS(Status))
            Status = FreeMftEntry(DeviceExt, Indices[i]);
    }

    if (Extension != NULL)
        ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, Extension);
    if (Indices != NULL)
        ExFreePoolWithTag(Indices, TAG_NTFS);

    return Status;
}

/**
* @name NtfsDeleteAttributeFromFile
* @implemented
*
* Takes an attribute out of a file, wherever it lives: its clusters go back to the volume,
* and an extension record that held it leaves the $ATTRIBUTE_LIST if it's empty now.
*
* @param DeviceExt
* Points to the target disk's DEVICE_EXTENSION.
*
* @param BaseRecord
* The file's base record, in memory. The caller writes it back afterwards.
*
* @return
* STATUS_SUCCESS, STATUS_OBJECT_NAME_NOT_FOUND if the file has no such attribute, or an
* allocation or I/O error.
*/
NTSTATUS
NtfsDeleteAttributeFromFile(PDEVICE_EXTENSION DeviceExt,
                            PFILE_RECORD_HEADER BaseRecord,
                            ULONG Type,
                            PCWSTR Name,
                            ULONG NameLength)
{
    PFILE_RECORD_HEADER Holder = NULL;
    PNTFS_ATTR_CONTEXT AttrContext;
    ULONG AttrOffset;
    NTSTATUS Status;

    Status = FindAttribute(DeviceExt, BaseRecord, Type, Name, NameLength, &AttrContext, &AttrOffset);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtfsReadAttributeHolder(DeviceExt, AttrContext, BaseRecord, &Holder);

    // Give back the attribute's clusters first
    if (NT_SUCCESS(Status) &&
        AttrContext->pRecord->IsNonResident &&
        AttrContext->pRecord->NonResident.HighestVCN != (ULONGLONG)-1)
    {
        ULONGLONG ClusterCount = AttrContext->pRecord->NonResident.HighestVCN + 1;

        Status = NtfsFreeAttributeClusters(DeviceExt, AttrContext, AttrOffset, Holder, BaseRecord, (ULONG)ClusterCount);

        /* Freeing the extents of a split attribute can move its first one out of the base */
        if (NT_SUCCESS(Status) && (AttrContext->FileMFTIndex & NTFS_MFT_MASK) != Holder->MFTRecordNumber)
        {
            NtfsReleaseAttributeHolder(DeviceExt, BaseRecord, Holder);
            Holder = NULL;
            Status = NtfsResolveAttributeHolder(DeviceExt, AttrContext, BaseRecord, &Holder, &AttrOffset);
        }
    }

    if (NT_SUCCESS(Status))
        NtfsRemoveAttribute(Holder, AttrOffset);

    /* An extension record is written here */
    if (NT_SUCCESS(Status) && Holder != BaseRecord)
        Status = UpdateFileRecord(DeviceExt, AttrContext->FileMFTIndex & NTFS_MFT_MASK, Holder);

    /* The list names the attributes of the base record too, and it must not keep this one */
    if (NT_SUCCESS(Status) && NtfsRecordHasAttributeList(BaseRecord))
        Status = NtfsRebuildAttributeList(DeviceExt, BaseRecord, NULL, 0);

    ReleaseAttributeContext(AttrContext);
    NtfsReleaseAttributeHolder(DeviceExt, BaseRecord, Holder);

    return Status;
}

/**
* @name NtfsSetAttributeValue
* @implemented
*
* Gives a file an attribute with the given value, replacing the one it has: resident while
* the records have room, in clusters otherwise.
*
* @param BaseRecord
* The file's base record, in memory. Written back.
*/
NTSTATUS
NtfsSetAttributeValue(PDEVICE_EXTENSION DeviceExt,
                      PFILE_RECORD_HEADER BaseRecord,
                      ULONG Type,
                      PCWSTR Name,
                      USHORT NameLength,
                      const VOID *Value,
                      ULONG ValueLength)
{
    PFILE_RECORD_HEADER Holder;
    PNTFS_ATTR_CONTEXT AttrContext;
    ULONG AttrOffset, Written;
    LARGE_INTEGER Size;
    NTSTATUS Status;

    Status = NtfsDeleteAttributeFromFile(DeviceExt, BaseRecord, Type, Name, NameLength);
    if (!NT_SUCCESS(Status) && Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return Status;

    Status = NtfsAddResidentAttributeToFile(DeviceExt, BaseRecord, Type, Name, NameLength, Value, ValueLength);
    if (NT_SUCCESS(Status) || Status != STATUS_DISK_FULL)
    {
        if (NT_SUCCESS(Status))
            Status = UpdateFileRecord(DeviceExt, BaseRecord->MFTRecordNumber, BaseRecord);
        return Status;
    }

    /* Too big for a record: add it empty, then size it, which moves it to clusters */
    Status = NtfsAddResidentAttributeToFile(DeviceExt, BaseRecord, Type, Name, NameLength, NULL, 0);
    if (NT_SUCCESS(Status))
        Status = UpdateFileRecord(DeviceExt, BaseRecord->MFTRecordNumber, BaseRecord);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = FindAttribute(DeviceExt, BaseRecord, Type, Name, NameLength, &AttrContext, &AttrOffset);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtfsReadAttributeHolder(DeviceExt, AttrContext, BaseRecord, &Holder);
    if (NT_SUCCESS(Status))
    {
        Size.QuadPart = ValueLength;
        Status = SetResidentAttributeDataLength(DeviceExt, AttrContext, AttrOffset, Holder, &Size);

        /* The new size is only in memory until now, also if the value moved to clusters */
        if (NT_SUCCESS(Status))
            Status = NtfsCommitAttributeContext(DeviceExt, AttrContext, Holder);
        if (NT_SUCCESS(Status))
            Status = WriteAttribute(DeviceExt, AttrContext, 0, (PUCHAR)Value, ValueLength, &Written, Holder);

        NtfsReleaseAttributeHolder(DeviceExt, BaseRecord, Holder);
    }

    ReleaseAttributeContext(AttrContext);

    return Status;
}

/**
* @name NtfsDeleteStream
* @implemented
*
* Deletes a named data stream, leaving the file and its other streams alone.
*
* @param DeviceExt
* Points to the target disk's DEVICE_EXTENSION.
*
* @param MftIndex
* MFT index of the file the stream belongs to.
*
* @param StreamName
* Name of the stream, NUL-terminated.
*
* @return
* STATUS_SUCCESS, STATUS_OBJECT_NAME_NOT_FOUND if the file has no such stream, or an
* allocation or I/O error.
*/
NTSTATUS
NtfsDeleteStream(PDEVICE_EXTENSION DeviceExt,
                 ULONGLONG MftIndex,
                 PCWSTR StreamName)
{
    PFILE_RECORD_HEADER FileRecord;
    NTSTATUS Status;

    ASSERT(StreamName[0] != UNICODE_NULL);

    FileRecord = ExAllocateFromNPagedLookasideList(&DeviceExt->FileRecLookasideList);
    if (FileRecord == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = ReadFileRecord(DeviceExt, MftIndex, FileRecord);
    if (NT_SUCCESS(Status))
        Status = NtfsDeleteAttributeFromFile(DeviceExt, FileRecord, AttributeData, StreamName, wcslen(StreamName));
    if (NT_SUCCESS(Status))
        Status = UpdateFileRecord(DeviceExt, MftIndex, FileRecord);

    ExFreeToNPagedLookasideList(&DeviceExt->FileRecLookasideList, FileRecord);

    return Status;
}

NTSTATUS
AddFixupArray(PDEVICE_EXTENSION Vcb,
              PNTFS_RECORD_HEADER Record)
{
    USHORT *pShortToFixUp;
    ULONG ArrayEntryCount = Record->UsaCount - 1;
    ULONG Offset = Vcb->NtfsInfo.BytesPerSector - 2;
    ULONG i;

    PFIXUP_ARRAY fixupArray = (PFIXUP_ARRAY)((UCHAR*)Record + Record->UsaOffset);

    DPRINT("AddFixupArray(%p, %p)\n fixupArray->USN: %u, ArrayEntryCount: %u\n", Vcb, Record, fixupArray->USN, ArrayEntryCount);

    fixupArray->USN++;

    for (i = 0; i < ArrayEntryCount; i++)
    {
        DPRINT("USN: %u\tOffset: %u\n", fixupArray->USN, Offset);

        pShortToFixUp = (USHORT*)((PCHAR)Record + Offset);
        fixupArray->Array[i] = *pShortToFixUp;
        *pShortToFixUp = fixupArray->USN;
        Offset += Vcb->NtfsInfo.BytesPerSector;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
ReadLCN(PDEVICE_EXTENSION Vcb,
        ULONGLONG lcn,
        ULONG count,
        PVOID buffer)
{
    LARGE_INTEGER DiskSector;

    DiskSector.QuadPart = lcn;

    return NtfsReadSectors(Vcb->StorageDevice,
                           DiskSector.u.LowPart * Vcb->NtfsInfo.SectorsPerCluster,
                           count * Vcb->NtfsInfo.SectorsPerCluster,
                           Vcb->NtfsInfo.BytesPerSector,
                           buffer,
                           FALSE);
}


BOOLEAN
CompareFileName(PDEVICE_EXTENSION Vcb,
                PUNICODE_STRING FileName,
                PINDEX_ENTRY_ATTRIBUTE IndexEntry,
                BOOLEAN DirSearch,
                BOOLEAN CaseSensitive)
{
    BOOLEAN Ret, Alloc = FALSE;
    UNICODE_STRING EntryName;

    EntryName.Buffer = IndexEntry->FileName.Name;
    EntryName.Length =
    EntryName.MaximumLength = IndexEntry->FileName.NameLength * sizeof(WCHAR);

    if (DirSearch)
    {
        UNICODE_STRING IntFileName;
        if (!CaseSensitive)
        {
            if (!NT_SUCCESS(RtlUpcaseUnicodeString(&IntFileName, FileName, TRUE)))
                return FALSE;
            Alloc = TRUE;
        }
        else
        {
            IntFileName = *FileName;
        }

        /* With a real upcase table the matcher folds both sides through it,
         * which is what NTFS means by case-insensitive. */
        Ret = FsRtlIsNameInExpression(&IntFileName, &EntryName, !CaseSensitive,
                                      Vcb ? Vcb->UpCaseTable : NULL);

        /* Enumerate each long name once, but accept its DOS alias too. The
         * DOS index entries themselves are not returned as extra files. */
        if (!Ret && Vcb && IndexEntry->FileName.NameType == NTFS_FILE_NAME_WIN32)
        {
            PFILE_RECORD_HEADER Record = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
            if (Record)
            {
                if (NT_SUCCESS(ReadFileRecord(Vcb, IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK,
                                              Record)))
                {
                    PFILENAME_ATTRIBUTE Dos = NtfsGetDosNameFromRecord(Vcb, Record, &IndexEntry->FileName);
                    if (Dos)
                    {
                        UNICODE_STRING Alias;
                        Alias.Buffer = Dos->Name;
                        Alias.Length = Alias.MaximumLength = Dos->NameLength * sizeof(WCHAR);
                        Ret = FsRtlIsNameInExpression(&IntFileName, &Alias, !CaseSensitive, Vcb->UpCaseTable);
                    }
                }
                ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Record);
            }
        }

        if (Alloc)
        {
            RtlFreeUnicodeString(&IntFileName);
        }

        return Ret;
    }
    else
    {
        return (RtlCompareUnicodeString(FileName, &EntryName, !CaseSensitive) == 0);
    }
}

/**
* @name UpdateMftMirror
* @implemented
*
* Backs-up the first ~4 master file table entries to the $MFTMirr file.
*
* @param Vcb
* Pointer to an NTFS_VCB for the volume whose Mft mirror is being updated.
*
* @return

* STATUS_SUCCESS on success.
* STATUS_INSUFFICIENT_RESOURCES if an allocation failed.
* STATUS_UNSUCCESSFUL if we couldn't read the master file table.
*
* @remarks
* NTFS maintains up-to-date copies of the first several mft entries in the $MFTMirr file. Usually, the first 4 file
* records from the mft are stored. The exact number of entries is determined by the size of $MFTMirr's $DATA.
* If $MFTMirr is not up-to-date, chkdsk will reject every change it can find prior to when $MFTMirr was last updated.
* Therefore, it's recommended to call this function if the volume changes considerably. For instance, IncreaseMftSize()
* relies on this function to keep chkdsk from deleting the mft entries it creates. Note that under most instances, creating
* or deleting a file will not affect the first ~four mft entries, and so will not require updating the mft mirror.
*/
NTSTATUS
UpdateMftMirror(PNTFS_VCB Vcb)
{
    PFILE_RECORD_HEADER MirrorFileRecord;
    PNTFS_ATTR_CONTEXT MirrDataContext;
    PNTFS_ATTR_CONTEXT MftDataContext;
    PCHAR DataBuffer;
    ULONGLONG DataLength;
    NTSTATUS Status;
    ULONG BytesRead;
    ULONG LengthWritten;

    // Allocate memory for the Mft mirror file record
    MirrorFileRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (!MirrorFileRecord)
    {
        DPRINT1("Error: Failed to allocate memory for $MFTMirr!\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // Read the Mft Mirror file record
    Status = ReadFileRecord(Vcb, NTFS_FILE_MFTMIRR, MirrorFileRecord);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to read $MFTMirr!\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MirrorFileRecord);
        return Status;
    }

    // Find the $DATA attribute of $MFTMirr
    Status = FindAttribute(Vcb, MirrorFileRecord, AttributeData, L"", 0, &MirrDataContext, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't find $DATA attribute!\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MirrorFileRecord);
        return Status;
    }

    // Find the $DATA attribute of $MFT
    Status = FindAttribute(Vcb, Vcb->MasterFileTable, AttributeData, L"", 0, &MftDataContext, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Couldn't find $DATA attribute!\n");
        ReleaseAttributeContext(MirrDataContext);
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MirrorFileRecord);
        return Status;
    }

    // Get the size of the mirror's $DATA attribute
    DataLength = AttributeDataLength(MirrDataContext->pRecord);

    ASSERT(DataLength % Vcb->NtfsInfo.BytesPerFileRecord == 0);

    // Create buffer for the mirror's $DATA attribute
    DataBuffer = ExAllocatePoolWithTag(NonPagedPool, DataLength, TAG_NTFS);
    if (!DataBuffer)
    {
        DPRINT1("Error: Couldn't allocate memory for $DATA buffer!\n");
        ReleaseAttributeContext(MftDataContext);
        ReleaseAttributeContext(MirrDataContext);
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MirrorFileRecord);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    ASSERT(DataLength < ULONG_MAX);

    // Back up the first several entries of the Mft's $DATA Attribute
    BytesRead = ReadAttribute(Vcb, MftDataContext, 0, DataBuffer, (ULONG)DataLength);
    if (BytesRead != (ULONG)DataLength)
    {
        DPRINT1("Error: Failed to read $DATA for $MFTMirr!\n");
        ReleaseAttributeContext(MftDataContext);
        ReleaseAttributeContext(MirrDataContext);
        ExFreePoolWithTag(DataBuffer, TAG_NTFS);
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MirrorFileRecord);
        return STATUS_UNSUCCESSFUL;
    }

    // Write the mirror's $DATA attribute
    Status = WriteAttribute(Vcb,
                             MirrDataContext,
                             0,
                             (PUCHAR)DataBuffer,
                             DataLength,
                             &LengthWritten,
                             MirrorFileRecord);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ERROR: Failed to write $DATA attribute of $MFTMirr!\n");
    }

    // Cleanup
    ReleaseAttributeContext(MftDataContext);
    ReleaseAttributeContext(MirrDataContext);
    ExFreePoolWithTag(DataBuffer, TAG_NTFS);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MirrorFileRecord);

    return Status;
}

#if 0
static
VOID
DumpIndexEntry(PINDEX_ENTRY_ATTRIBUTE IndexEntry)
{
    DPRINT1("Entry: %p\n", IndexEntry);
    DPRINT1("\tData.Directory.IndexedFile: %I64x\n", IndexEntry->Data.Directory.IndexedFile);
    DPRINT1("\tLength: %u\n", IndexEntry->Length);
    DPRINT1("\tKeyLength: %u\n", IndexEntry->KeyLength);
    DPRINT1("\tFlags: %x\n", IndexEntry->Flags);
    DPRINT1("\tReserved: %x\n", IndexEntry->Reserved);
    DPRINT1("\t\tDirectoryFileReferenceNumber: %I64x\n", IndexEntry->FileName.DirectoryFileReferenceNumber);
    DPRINT1("\t\tCreationTime: %I64u\n", IndexEntry->FileName.CreationTime);
    DPRINT1("\t\tChangeTime: %I64u\n", IndexEntry->FileName.ChangeTime);
    DPRINT1("\t\tLastWriteTime: %I64u\n", IndexEntry->FileName.LastWriteTime);
    DPRINT1("\t\tLastAccessTime: %I64u\n", IndexEntry->FileName.LastAccessTime);
    DPRINT1("\t\tAllocatedSize: %I64u\n", IndexEntry->FileName.AllocatedSize);
    DPRINT1("\t\tDataSize: %I64u\n", IndexEntry->FileName.DataSize);
    DPRINT1("\t\tFileAttributes: %x\n", IndexEntry->FileName.FileAttributes);
    DPRINT1("\t\tNameLength: %u\n", IndexEntry->FileName.NameLength);
    DPRINT1("\t\tNameType: %x\n", IndexEntry->FileName.NameType);
    DPRINT1("\t\tName: %.*S\n", IndexEntry->FileName.NameLength, IndexEntry->FileName.Name);
}
#endif

/* Exact lookups accept either namespace, but never expose system files. */
static
BOOLEAN
IsLookupMatch(PINDEX_ENTRY_ATTRIBUTE IndexEntry)
{
    return (IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK) >= NTFS_FILE_FIRST_USER_FILE;
}

/* Exact-name lookups follow the $I30 B-tree by collation instead of visiting
 * every node: an entry's sub-node holds the keys that sort before it, the END
 * entry's sub-node those that sort after every real entry. Returns the entry
 * holding FileName (*Found = TRUE), or else the first entry that sorts after
 * it, whose sub-node is the only place left that can hold the name. */
static
PINDEX_ENTRY_ATTRIBUTE
SeekIndexEntry(PUNICODE_STRING FileName,
               PINDEX_ENTRY_ATTRIBUTE FirstEntry,
               PINDEX_ENTRY_ATTRIBUTE LastEntry,
               BOOLEAN CaseSensitive,
               PBOOLEAN Found)
{
    PINDEX_ENTRY_ATTRIBUTE IndexEntry;
    UNICODE_STRING EntryName;
    LONG Comparison;

    *Found = FALSE;

    for (IndexEntry = FirstEntry;
         !(IndexEntry->Flags & NTFS_INDEX_ENTRY_END);
         IndexEntry = (PINDEX_ENTRY_ATTRIBUTE)((PCHAR)IndexEntry + IndexEntry->Length))
    {
        ASSERT(IndexEntry < LastEntry);
        ASSERT(IndexEntry->Length >= sizeof(INDEX_ENTRY_ATTRIBUTE));

        EntryName.Buffer = IndexEntry->FileName.Name;
        EntryName.Length = EntryName.MaximumLength = IndexEntry->FileName.NameLength * sizeof(WCHAR);

        Comparison = CollateFileNames(FileName, &EntryName, CaseSensitive);
        if (Comparison < 0)
            break;

        if (Comparison == 0 && IsLookupMatch(IndexEntry))
        {
            *Found = TRUE;
            break;
        }
    }

    return IndexEntry;
}

/* Copies the $FILE_NAME key of a matched index entry for a caller that wants the name it
 * matched, which for a file with several links is that link's own name */
static
VOID
NtfsCopyFoundName(PINDEX_ENTRY_ATTRIBUTE IndexEntry,
                  PFILENAME_ATTRIBUTE OutFoundName)
{
    if (OutFoundName == NULL)
        return;

    ASSERT(IndexEntry->KeyLength <= NTFS_FOUND_NAME_SIZE);
    RtlCopyMemory(OutFoundName, &IndexEntry->FileName, min(IndexEntry->KeyLength, NTFS_FOUND_NAME_SIZE));
}

/* TRUE when a directory scan that resumes after ResumeAfter has already gone
 * past IndexEntry: its key collates at or before the last name returned. The
 * index is in this order (CollateFileNames, case variants ordered among
 * themselves), so everything in the entry's sub-node, which sorts before the
 * entry, has been gone past as well. */
static
BOOLEAN
NtfsIndexEntryIsBeforeResume(PINDEX_ENTRY_ATTRIBUTE IndexEntry,
                             PUNICODE_STRING ResumeAfter)
{
    UNICODE_STRING EntryName;

    if (ResumeAfter == NULL || (IndexEntry->Flags & NTFS_INDEX_ENTRY_END))
        return FALSE;

    EntryName.Buffer = IndexEntry->FileName.Name;
    EntryName.Length = EntryName.MaximumLength = IndexEntry->FileName.NameLength * sizeof(WCHAR);

    return CollateFileNames(&EntryName, ResumeAfter, TRUE) <= 0;
}

/* The index nodes from the root down to the one being read */
typedef struct _NTFS_INDEX_PATH
{
    const struct _NTFS_INDEX_PATH *Parent;
    ULONGLONG Vcn;
} NTFS_INDEX_PATH, *PNTFS_INDEX_PATH;

/**
* @name NtfsEnterIndexNode
*
* Whether the index node at Path->Vcn can be read: the bitmap of the index has it in use, and
* it isn't one of its own ancestors, which it would lead back to for ever.
*/
static
BOOLEAN
NtfsEnterIndexNode(PDEVICE_EXTENSION Vcb,
                   PRTL_BITMAP Bitmap,
                   ULONG IndexBlockSize,
                   const NTFS_INDEX_PATH *Path)
{
    const NTFS_INDEX_PATH *Ancestor;
    ULONGLONG NodeNumber;
    ULONG Depth = 0;

    // Calculate node number as VCN / Clusters per index record. An index record smaller than
    // a cluster is addressed in sectors, matching GetAllocationOffsetFromVCN().
    if (IndexBlockSize < Vcb->NtfsInfo.BytesPerCluster)
        NodeNumber = Path->Vcn / (IndexBlockSize / Vcb->NtfsInfo.BytesPerSector);
    else
        NodeNumber = Path->Vcn / (IndexBlockSize / Vcb->NtfsInfo.BytesPerCluster);

    /* RtlCheckBit() doesn't look at the size of the bitmap */
    if (NodeNumber >= Bitmap->SizeOfBitMap || !RtlCheckBit(Bitmap, (ULONG)NodeNumber))
    {
        DPRINT1("File system corruption detected, node with VCN %I64u is marked as deleted.\n", Path->Vcn);
        return FALSE;
    }

    for (Ancestor = Path->Parent; Ancestor != NULL; Ancestor = Ancestor->Parent)
    {
        if (Ancestor->Vcn == Path->Vcn || ++Depth >= NTFS_MAX_INDEX_DEPTH)
        {
            DPRINT1("File system corruption detected, node with VCN %I64u is beneath itself.\n", Path->Vcn);
            return FALSE;
        }
    }

    return TRUE;
}

static
NTSTATUS
BrowseSubNodeIndexEntries(PNTFS_VCB Vcb,
                          PFILE_RECORD_HEADER MftRecord,
                          ULONG IndexBlockSize,
                          PUNICODE_STRING FileName,
                          PNTFS_ATTR_CONTEXT IndexAllocationContext,
                          PRTL_BITMAP Bitmap,
                          const NTFS_INDEX_PATH *Parent,
                          ULONGLONG VCN,
                          PUNICODE_STRING ResumeAfter,
                          PULONG StartEntry,
                          PULONG CurrentEntry,
                          BOOLEAN DirSearch,
                          BOOLEAN CaseSensitive,
                          ULONGLONG *OutMFTIndex,
                          PFILENAME_ATTRIBUTE OutFoundName)
{
    PINDEX_BUFFER IndexRecord;
    ULONGLONG Offset;
    ULONG BytesRead;
    PINDEX_ENTRY_ATTRIBUTE FirstEntry;
    PINDEX_ENTRY_ATTRIBUTE LastEntry;
    PINDEX_ENTRY_ATTRIBUTE IndexEntry;
    NTFS_INDEX_PATH Path = { Parent, VCN };
    NTSTATUS Status;

    DPRINT("BrowseSubNodeIndexEntries(%p, %p, %lu, %wZ, %p, %p, %I64d, %lu, %lu, %s, %s, %p)\n",
           Vcb,
           MftRecord,
           IndexBlockSize,
           FileName,
           IndexAllocationContext,
           Bitmap,
           VCN,
           *StartEntry,
           *CurrentEntry,
           "FALSE",
           DirSearch ? "TRUE" : "FALSE",
           CaseSensitive ? "TRUE" : "FALSE",
           OutMFTIndex);

    if (!NtfsEnterIndexNode(Vcb, Bitmap, IndexBlockSize, &Path))
        return STATUS_DATA_ERROR;

    // Allocate memory for the index record
    IndexRecord = ExAllocatePoolWithTag(NonPagedPool, IndexBlockSize, TAG_NTFS);
    if (!IndexRecord)
    {
        DPRINT1("Unable to allocate memory for index record!\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // Calculate offset of index record, using the same helper the write path does
    Offset = GetAllocationOffsetFromVCN(Vcb, IndexBlockSize, VCN);

    // Read the index record
    BytesRead = ReadAttribute(Vcb, IndexAllocationContext, Offset, (PCHAR)IndexRecord, IndexBlockSize);
    if (BytesRead != IndexBlockSize)
    {
        DPRINT1("Unable to read index record!\n");
        ExFreePoolWithTag(IndexRecord, TAG_NTFS);
        return STATUS_UNSUCCESSFUL;
    }

    if (IndexRecord->Ntfs.Type != NRH_INDX_TYPE)
    {
        DPRINT1("File system corruption detected, no index record at VCN %I64u of MFT record %I64u "
                "(offset 0x%I64x, block size %lu, cluster %lu, index record %lu, signature 0x%08lx)\n",
                VCN,
                MftRecord->MFTRecordNumber & NTFS_MFT_MASK,
                Offset,
                IndexBlockSize,
                Vcb->NtfsInfo.BytesPerCluster,
                Vcb->NtfsInfo.BytesPerIndexRecord,
                IndexRecord->Ntfs.Type);
        ExFreePoolWithTag(IndexRecord, TAG_NTFS);
        return STATUS_DATA_ERROR;
    }

    // Apply the fixup array to the index record
    Status = NtfsFixupIndexBuffer(Vcb, IndexAllocationContext, (PINDEX_BUFFER)IndexRecord, IndexBlockSize);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(IndexRecord, TAG_NTFS);
        DPRINT1("Failed to apply fixup array!\n");
        return Status;
    }

    ASSERT(IndexRecord->Header.AllocatedSize + FIELD_OFFSET(INDEX_BUFFER, Header) == IndexBlockSize);
    FirstEntry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&IndexRecord->Header + IndexRecord->Header.FirstEntryOffset);
    LastEntry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&IndexRecord->Header + IndexRecord->Header.TotalSizeOfEntries);
    ASSERT(LastEntry <= (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)IndexRecord + IndexBlockSize));

    if (!DirSearch)
    {
        BOOLEAN Found;

        IndexEntry = SeekIndexEntry(FileName, FirstEntry, LastEntry, CaseSensitive, &Found);
        if (Found)
        {
            *OutMFTIndex = (IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK);
            NtfsCopyFoundName(IndexEntry, OutFoundName);
            Status = STATUS_SUCCESS;
        }
        else if (IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE)
        {
            Status = BrowseSubNodeIndexEntries(Vcb,
                                               MftRecord,
                                               IndexBlockSize,
                                               FileName,
                                               IndexAllocationContext,
                                               Bitmap,
                                               &Path,
                                               GetIndexEntryVCN(IndexEntry),
                                               ResumeAfter,
                                               StartEntry,
                                               CurrentEntry,
                                               DirSearch,
                                               CaseSensitive,
                                               OutMFTIndex,
                                               OutFoundName);
        }
        else
        {
            Status = STATUS_OBJECT_PATH_NOT_FOUND;
        }

        ExFreePoolWithTag(IndexRecord, TAG_NTFS);
        return Status;
    }

    // Loop through all Index Entries of index, starting with FirstEntry
    IndexEntry = FirstEntry;
    while (IndexEntry <= LastEntry)
    {
        BOOLEAN Passed = NtfsIndexEntryIsBeforeResume(IndexEntry, ResumeAfter);

        // Does IndexEntry have a sub-node? A scan resuming past the entry is past its sub-node too.
        if ((IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE) && !Passed)
        {
            if (!(IndexRecord->Header.Flags & INDEX_NODE_LARGE) || !IndexAllocationContext)
            {
                DPRINT1("Filesystem corruption detected!\n");
            }
            else
            {
                Status = BrowseSubNodeIndexEntries(Vcb,
                                                   MftRecord,
                                                   IndexBlockSize,
                                                   FileName,
                                                   IndexAllocationContext,
                                                   Bitmap,
                                                   &Path,
                                                   GetIndexEntryVCN(IndexEntry),
                                                   ResumeAfter,
                                                   StartEntry,
                                                   CurrentEntry,
                                                   DirSearch,
                                                   CaseSensitive,
                                                   OutMFTIndex,
                                                   OutFoundName);
                if (NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(IndexRecord, TAG_NTFS);
                    return Status;
                }
            }
        }

        // Are we done?
        if (IndexEntry->Flags & NTFS_INDEX_ENTRY_END)
            break;

        // If we've found a file whose index is greater than or equal to StartEntry that matches the search criteria
        if ((IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK) >= NTFS_FILE_FIRST_USER_FILE &&
            *CurrentEntry >= *StartEntry &&
            !Passed &&
            (!DirSearch || IndexEntry->FileName.NameType != NTFS_FILE_NAME_DOS) &&
            CompareFileName(Vcb, FileName, IndexEntry, DirSearch, CaseSensitive))
        {
            *StartEntry = *CurrentEntry;
            *OutMFTIndex = (IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK);
            NtfsCopyFoundName(IndexEntry, OutFoundName);
            ExFreePoolWithTag(IndexRecord, TAG_NTFS);
            return STATUS_SUCCESS;
        }

        // Advance to the next index entry
        (*CurrentEntry) += 1;
        ASSERT(IndexEntry->Length >= sizeof(INDEX_ENTRY_ATTRIBUTE));
        IndexEntry = (PINDEX_ENTRY_ATTRIBUTE)((PCHAR)IndexEntry + IndexEntry->Length);
    }

    ExFreePoolWithTag(IndexRecord, TAG_NTFS);

    return STATUS_OBJECT_PATH_NOT_FOUND;
}

NTSTATUS
BrowseIndexEntries(PDEVICE_EXTENSION Vcb,
                   PFILE_RECORD_HEADER MftRecord,
                   PINDEX_ROOT_ATTRIBUTE IndexRecord,
                   ULONG IndexBlockSize,
                   PINDEX_ENTRY_ATTRIBUTE FirstEntry,
                   PINDEX_ENTRY_ATTRIBUTE LastEntry,
                   PUNICODE_STRING FileName,
                   PUNICODE_STRING ResumeAfter,
                   PULONG StartEntry,
                   PULONG CurrentEntry,
                   BOOLEAN DirSearch,
                   BOOLEAN CaseSensitive,
                   ULONGLONG *OutMFTIndex,
                   PFILENAME_ATTRIBUTE OutFoundName)
{
    NTSTATUS Status;
    PINDEX_ENTRY_ATTRIBUTE IndexEntry;
    PNTFS_ATTR_CONTEXT IndexAllocationContext;
    PNTFS_ATTR_CONTEXT BitmapContext;
    PCHAR *BitmapMem;
    ULONG *BitmapPtr;
    RTL_BITMAP  Bitmap;

    DPRINT("BrowseIndexEntries(%p, %p, %p, %lu, %p, %p, %wZ, %lu, %lu, %s, %s, %p)\n",
           Vcb,
           MftRecord,
           IndexRecord,
           IndexBlockSize,
           FirstEntry,
           LastEntry,
           FileName,
           *StartEntry,
           *CurrentEntry,
           DirSearch ? "TRUE" : "FALSE",
           CaseSensitive ? "TRUE" : "FALSE",
           OutMFTIndex);

    /* For exact lookup (!DirSearch), check the resident $INDEX_ROOT first
     * before allocating/reading $INDEX_ALLOCATION or $BITMAP. */
    if (!DirSearch)
    {
        BOOLEAN Found;

        ASSERT(*StartEntry == 0);
        IndexEntry = SeekIndexEntry(FileName, FirstEntry, LastEntry, CaseSensitive, &Found);
        if (Found)
        {
            *OutMFTIndex = (IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK);
            NtfsCopyFoundName(IndexEntry, OutFoundName);
            return STATUS_SUCCESS;
        }
        if (!(IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE))
            return STATUS_OBJECT_PATH_NOT_FOUND;

        /* Descend iteratively using a single reusable index buffer */
        Status = FindAttribute(Vcb, MftRecord, AttributeIndexAllocation, L"$I30", 4, &IndexAllocationContext, NULL);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Filesystem corruption detected, index root points at a sub-node but there is no $INDEX_ALLOCATION!\n");
            return STATUS_OBJECT_PATH_NOT_FOUND;
        }

        Status = FindAttribute(Vcb, MftRecord, AttributeBitmap, L"$I30", 4, &BitmapContext, NULL);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Potential file system corruption detected!\n");
            ReleaseAttributeContext(IndexAllocationContext);
            return Status;
        }

        {
            ULONGLONG BitmapLength = AttributeDataLength(BitmapContext->pRecord);
            PINDEX_BUFFER SubRecord;
            ULONGLONG Vcn = GetIndexEntryVCN(IndexEntry);
            ULONG Depth;

            BitmapMem = ExAllocatePoolWithTag(NonPagedPool, BitmapLength + sizeof(ULONG), TAG_NTFS);
            if (!BitmapMem)
            {
                ReleaseAttributeContext(BitmapContext);
                ReleaseAttributeContext(IndexAllocationContext);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            RtlZeroMemory(BitmapMem, BitmapLength + sizeof(ULONG));
            BitmapPtr = (PULONG)ALIGN_UP_BY((ULONG_PTR)BitmapMem, sizeof(ULONG));
            if (ReadAttribute(Vcb, BitmapContext, 0, (PCHAR)BitmapPtr, (ULONG)BitmapLength) != BitmapLength)
            {
                ExFreePoolWithTag(BitmapMem, TAG_NTFS);
                ReleaseAttributeContext(BitmapContext);
                ReleaseAttributeContext(IndexAllocationContext);
                return STATUS_UNEXPECTED_IO_ERROR;
            }
            RtlInitializeBitMap(&Bitmap, BitmapPtr, (ULONG)(BitmapLength * 8));

            SubRecord = ExAllocatePoolWithTag(NonPagedPool, IndexBlockSize, TAG_NTFS);
            if (!SubRecord)
            {
                ExFreePoolWithTag(BitmapMem, TAG_NTFS);
                ReleaseAttributeContext(BitmapContext);
                ReleaseAttributeContext(IndexAllocationContext);
                return STATUS_INSUFFICIENT_RESOURCES;
            }

            Status = STATUS_OBJECT_PATH_NOT_FOUND;
            for (Depth = 0; Depth < NTFS_MAX_INDEX_DEPTH; Depth++)
            {
                NTFS_INDEX_PATH Path = { NULL, Vcn };
                ULONGLONG Offset;
                PINDEX_ENTRY_ATTRIBUTE SubFirst, SubLast;

                if (!NtfsEnterIndexNode(Vcb, &Bitmap, IndexBlockSize, &Path))
                {
                    Status = STATUS_DATA_ERROR;
                    break;
                }

                Offset = GetAllocationOffsetFromVCN(Vcb, IndexBlockSize, Vcn);
                if (ReadAttribute(Vcb, IndexAllocationContext, Offset, (PCHAR)SubRecord, IndexBlockSize) != IndexBlockSize)
                {
                    Status = STATUS_UNSUCCESSFUL;
                    break;
                }
                if (SubRecord->Ntfs.Type != NRH_INDX_TYPE)
                {
                    Status = STATUS_DATA_ERROR;
                    break;
                }
                Status = NtfsFixupIndexBuffer(Vcb, IndexAllocationContext, SubRecord, IndexBlockSize);
                if (!NT_SUCCESS(Status))
                    break;

                ASSERT(SubRecord->Header.AllocatedSize + FIELD_OFFSET(INDEX_BUFFER, Header) == IndexBlockSize);
                SubFirst = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&SubRecord->Header + SubRecord->Header.FirstEntryOffset);
                SubLast = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&SubRecord->Header + SubRecord->Header.TotalSizeOfEntries);
                ASSERT(SubLast <= (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)SubRecord + IndexBlockSize));

                IndexEntry = SeekIndexEntry(FileName, SubFirst, SubLast, CaseSensitive, &Found);
                if (Found)
                {
                    *OutMFTIndex = (IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK);
                    NtfsCopyFoundName(IndexEntry, OutFoundName);
                    Status = STATUS_SUCCESS;
                    break;
                }
                if (!(IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE))
                {
                    Status = STATUS_OBJECT_PATH_NOT_FOUND;
                    break;
                }
                Vcn = GetIndexEntryVCN(IndexEntry);
            }

            ExFreePoolWithTag(SubRecord, TAG_NTFS);
            ExFreePoolWithTag(BitmapMem, TAG_NTFS);
            ReleaseAttributeContext(BitmapContext);
            ReleaseAttributeContext(IndexAllocationContext);
            return Status;
        }
    }

    // Find the $I30 index allocation, if there is one
    Status = FindAttribute(Vcb, MftRecord, AttributeIndexAllocation, L"$I30", 4, &IndexAllocationContext, NULL);
    if (NT_SUCCESS(Status))
    {
        ULONGLONG BitmapLength;
        // Find the bitmap attribute for the index
        Status = FindAttribute(Vcb, MftRecord, AttributeBitmap, L"$I30", 4, &BitmapContext, NULL);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Potential file system corruption detected!\n");
            ReleaseAttributeContext(IndexAllocationContext);
            return Status;
        }

        // Get the length of the bitmap attribute
        BitmapLength = AttributeDataLength(BitmapContext->pRecord);

        // Allocate memory for the bitmap, including some padding; RtlInitializeBitmap() wants a pointer
        // that's ULONG-aligned, and it wants the size of the memory allocated for it to be a ULONG-multiple.
        BitmapMem = ExAllocatePoolWithTag(NonPagedPool, BitmapLength + sizeof(ULONG), TAG_NTFS);
        if (!BitmapMem)
        {
            DPRINT1("Error: failed to allocate bitmap!");
            ReleaseAttributeContext(BitmapContext);
            ReleaseAttributeContext(IndexAllocationContext);
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        RtlZeroMemory(BitmapMem, BitmapLength + sizeof(ULONG));

        // RtlInitializeBitmap() wants a pointer that's ULONG-aligned.
        BitmapPtr = (PULONG)ALIGN_UP_BY((ULONG_PTR)BitmapMem, sizeof(ULONG));

        // Read the existing bitmap data
        // ReadAttribute returns the bytes it read
        if (ReadAttribute(Vcb, BitmapContext, 0, (PCHAR)BitmapPtr, (ULONG)BitmapLength) != BitmapLength)
        {
            Status = STATUS_UNEXPECTED_IO_ERROR;
            DPRINT1("ERROR: Failed to read bitmap attribute!\n");
            ExFreePoolWithTag(BitmapMem, TAG_NTFS);
            ReleaseAttributeContext(BitmapContext);
            ReleaseAttributeContext(IndexAllocationContext);
            return Status;
        }

        // Initialize bitmap
        RtlInitializeBitMap(&Bitmap, BitmapPtr, BitmapLength * 8);
    }
    else
    {
        // Couldn't find an index allocation
        IndexAllocationContext = NULL;
    }

    if (!DirSearch)
    {
        BOOLEAN Found;

        // Exact lookups always start from the first entry
        ASSERT(*StartEntry == 0);

        IndexEntry = SeekIndexEntry(FileName, FirstEntry, LastEntry, CaseSensitive, &Found);
        if (Found)
        {
            *OutMFTIndex = (IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK);
            NtfsCopyFoundName(IndexEntry, OutFoundName);
            Status = STATUS_SUCCESS;
        }
        else if ((IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE) && IndexAllocationContext)
        {
            Status = BrowseSubNodeIndexEntries(Vcb,
                                               MftRecord,
                                               IndexBlockSize,
                                               FileName,
                                               IndexAllocationContext,
                                               &Bitmap,
                                               NULL,
                                               GetIndexEntryVCN(IndexEntry),
                                               ResumeAfter,
                                               StartEntry,
                                               CurrentEntry,
                                               DirSearch,
                                               CaseSensitive,
                                               OutMFTIndex,
                                               OutFoundName);
        }
        else
        {
            if (IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE)
                DPRINT1("Filesystem corruption detected, index root points at a sub-node but there is no $INDEX_ALLOCATION!\n");
            Status = STATUS_OBJECT_PATH_NOT_FOUND;
        }

        if (IndexAllocationContext)
        {
            ExFreePoolWithTag(BitmapMem, TAG_NTFS);
            ReleaseAttributeContext(BitmapContext);
            ReleaseAttributeContext(IndexAllocationContext);
        }
        return Status;
    }


    // Loop through all Index Entries of index, starting with FirstEntry
    IndexEntry = FirstEntry;
    while (IndexEntry <= LastEntry)
    {
        BOOLEAN Passed = NtfsIndexEntryIsBeforeResume(IndexEntry, ResumeAfter);

        // Does IndexEntry have a sub-node? A scan resuming past the entry is past its sub-node too.
        if ((IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE) && !Passed)
        {
            if (!(IndexRecord->Header.Flags & INDEX_ROOT_LARGE) || !IndexAllocationContext)
            {
                DPRINT1("Filesystem corruption detected!\n");
            }
            else
            {
                Status = BrowseSubNodeIndexEntries(Vcb,
                                                   MftRecord,
                                                   IndexBlockSize,
                                                   FileName,
                                                   IndexAllocationContext,
                                                   &Bitmap,
                                                   NULL,
                                                   GetIndexEntryVCN(IndexEntry),
                                                   ResumeAfter,
                                                   StartEntry,
                                                   CurrentEntry,
                                                   DirSearch,
                                                   CaseSensitive,
                                                   OutMFTIndex,
                                               OutFoundName);

                /* Anything other than "not in this subtree" means we gave up on
                 * a subtree that may well have held the entry */
                if (!NT_SUCCESS(Status) && Status != STATUS_OBJECT_PATH_NOT_FOUND)
                {
                    DPRINT1("Sub-node at VCN %I64u abandoned while looking for '%wZ' (Status %lx)\n",
                            GetIndexEntryVCN(IndexEntry), FileName, Status);
                }

                if (NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(BitmapMem, TAG_NTFS);
                    ReleaseAttributeContext(BitmapContext);
                    ReleaseAttributeContext(IndexAllocationContext);
                    return Status;
                }
            }
        }

        // Are we done?
        if (IndexEntry->Flags & NTFS_INDEX_ENTRY_END)
            break;

        // If we've found a file whose index is greater than or equal to StartEntry that matches the search criteria
        if ((IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK) >= NTFS_FILE_FIRST_USER_FILE &&
            *CurrentEntry >= *StartEntry &&
            !Passed &&
            (!DirSearch || IndexEntry->FileName.NameType != NTFS_FILE_NAME_DOS) &&
            CompareFileName(Vcb, FileName, IndexEntry, DirSearch, CaseSensitive))
        {
            *StartEntry = *CurrentEntry;
            *OutMFTIndex = (IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK);
            NtfsCopyFoundName(IndexEntry, OutFoundName);
            if (IndexAllocationContext)
            {
                ExFreePoolWithTag(BitmapMem, TAG_NTFS);
                ReleaseAttributeContext(BitmapContext);
                ReleaseAttributeContext(IndexAllocationContext);
            }
            return STATUS_SUCCESS;
        }

        // Advance to the next index entry
        (*CurrentEntry) += 1;
        ASSERT(IndexEntry->Length >= sizeof(INDEX_ENTRY_ATTRIBUTE));
        IndexEntry = (PINDEX_ENTRY_ATTRIBUTE)((PCHAR)IndexEntry + IndexEntry->Length);
    }

    if (IndexAllocationContext)
    {
        DPRINT("'%wZ' not found after scanning %lu entries of MFT record %I64u "
               "(index allocation present)\n",
               FileName, *CurrentEntry, MftRecord->MFTRecordNumber & NTFS_MFT_MASK);

        ExFreePoolWithTag(BitmapMem, TAG_NTFS);
        ReleaseAttributeContext(BitmapContext);
        ReleaseAttributeContext(IndexAllocationContext);
    }

    return STATUS_OBJECT_PATH_NOT_FOUND;
}

/* Looks FileName up in the $I30 index of MFTIndex. A DirSearch takes FileName as
 * a pattern and returns the first match at or after ordinal *FirstEntry, or, when
 * ResumeAfter is given, the first match collating after that name. */
static
NTSTATUS
NtfsSearchDirectoryIndexLocked(PDEVICE_EXTENSION Vcb,
                         ULONGLONG MFTIndex,
                         PUNICODE_STRING FileName,
                         PUNICODE_STRING ResumeAfter,
                         PULONG FirstEntry,
                         BOOLEAN DirSearch,
                         BOOLEAN CaseSensitive,
                         ULONGLONG *OutMFTIndex,
                         PFILENAME_ATTRIBUTE OutFoundName)
{
    PFILE_RECORD_HEADER MftRecord;
    PNTFS_ATTR_CONTEXT IndexRootCtx;
    PINDEX_ROOT_ATTRIBUTE IndexRoot;
    PINDEX_ENTRY_ATTRIBUTE IndexEntry, IndexEntryEnd;
    NTSTATUS Status;
    ULONG CurrentEntry = 0;

    DPRINT("NtfsFindMftRecord(%p, %I64d, %wZ, %lu, %s, %s, %p)\n",
           Vcb,
           MFTIndex,
           FileName,
           *FirstEntry,
           DirSearch ? "TRUE" : "FALSE",
           CaseSensitive ? "TRUE" : "FALSE",
           OutMFTIndex);

    MftRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (MftRecord == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = ReadFileRecord(Vcb, MFTIndex, MftRecord);
    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MftRecord);
        return Status;
    }

    ASSERT(MftRecord->Ntfs.Type == NRH_FILE_TYPE);
    Status = FindAttribute(Vcb, MftRecord, AttributeIndexRoot, L"$I30", 4, &IndexRootCtx, NULL);
    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MftRecord);
        return Status;
    }

    /* Index root is always resident; point directly into its attribute value
     * instead of allocating a 4 KiB NonPagedPool copy on every lookup. */
    ASSERT(!IndexRootCtx->pRecord->IsNonResident);
    IndexRoot = (PINDEX_ROOT_ATTRIBUTE)((PUCHAR)IndexRootCtx->pRecord + IndexRootCtx->pRecord->Resident.ValueOffset);
    IndexEntry = (PINDEX_ENTRY_ATTRIBUTE)((PCHAR)&IndexRoot->Header + IndexRoot->Header.FirstEntryOffset);
    /* TotalSizeOfEntries is measured from the index header, not from the
     * start of the attribute, and FirstEntryOffset above already is. */
    IndexEntryEnd = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&IndexRoot->Header + IndexRoot->Header.TotalSizeOfEntries);

    DPRINT("IndexRecordSize: %x IndexBlockSize: %x\n", Vcb->NtfsInfo.BytesPerIndexRecord, IndexRoot->SizeOfEntry);

    Status = BrowseIndexEntries(Vcb,
                                MftRecord,
                                IndexRoot,
                                IndexRoot->SizeOfEntry,
                                IndexEntry,
                                IndexEntryEnd,
                                FileName,
                                ResumeAfter,
                                FirstEntry,
                                &CurrentEntry,
                                DirSearch,
                                CaseSensitive,
                                OutMFTIndex,
                                OutFoundName);

    ReleaseAttributeContext(IndexRootCtx);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, MftRecord);

    return Status;
}

/* The index is read under IndexResource, shared: whoever changes a directory's
 * index holds it exclusively, and an index buffer read while it is being
 * written back has sectors of both versions, whose update sequence numbers
 * do not match. */
static
NTSTATUS
NtfsSearchDirectoryIndex(PDEVICE_EXTENSION Vcb,
                         ULONGLONG MFTIndex,
                         PUNICODE_STRING FileName,
                         PUNICODE_STRING ResumeAfter,
                         PULONG FirstEntry,
                         BOOLEAN DirSearch,
                         BOOLEAN CaseSensitive,
                         ULONGLONG *OutMFTIndex,
                         PFILENAME_ATTRIBUTE OutFoundName)
{
    NTSTATUS Status;

    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(&Vcb->IndexResource, TRUE);
    _SEH2_TRY
    {
        Status = NtfsSearchDirectoryIndexLocked(Vcb, MFTIndex, FileName, ResumeAfter, FirstEntry,
                                                DirSearch, CaseSensitive, OutMFTIndex, OutFoundName);
    }
    _SEH2_FINALLY
    {
        ExReleaseResourceLite(&Vcb->IndexResource);
        KeLeaveCriticalRegion();
    }
    _SEH2_END;
    return Status;
}

NTSTATUS
NtfsFindMftRecord(PDEVICE_EXTENSION Vcb,
                  ULONGLONG MFTIndex,
                  PUNICODE_STRING FileName,
                  PULONG FirstEntry,
                  BOOLEAN DirSearch,
                  BOOLEAN CaseSensitive,
                  ULONGLONG *OutMFTIndex,
                  PFILENAME_ATTRIBUTE OutFoundName)
{
    return NtfsSearchDirectoryIndex(Vcb, MFTIndex, FileName, NULL, FirstEntry, DirSearch,
                                    CaseSensitive, OutMFTIndex, OutFoundName);
}

NTSTATUS
NtfsLookupFileAt(PDEVICE_EXTENSION Vcb,
                 PUNICODE_STRING PathName,
                 BOOLEAN CaseSensitive,
                 PFILE_RECORD_HEADER *FileRecord,
                 PULONGLONG MFTIndex,
                 ULONGLONG CurrentMFTIndex)
{
    UNICODE_STRING Current, Remaining;
    NTSTATUS Status;
    ULONG FirstEntry = 0;

    DPRINT("NtfsLookupFileAt(%p, %wZ, %s, %p, %p, %I64x)\n",
           Vcb,
           PathName,
           CaseSensitive ? "TRUE" : "FALSE",
           FileRecord,
           MFTIndex,
           CurrentMFTIndex);

    FsRtlDissectName(*PathName, &Current, &Remaining);

    while (Current.Length != 0)
    {
        DPRINT("Current: %wZ\n", &Current);

        Status = NtfsFindMftRecord(Vcb, CurrentMFTIndex, &Current, &FirstEntry, FALSE, CaseSensitive, &CurrentMFTIndex, NULL);
        if (!NT_SUCCESS(Status))
        {
            /* The index walk reports a miss as a missing path. A missing last
             * component is a missing name (MS-FSA 2.1.5.1). */
            if (Status == STATUS_OBJECT_PATH_NOT_FOUND && Remaining.Length == 0)
                Status = STATUS_OBJECT_NAME_NOT_FOUND;

            return Status;
        }

        if (Remaining.Length == 0)
            break;

        /* Split what is left of the path, not the component we just resolved */
        FsRtlDissectName(Remaining, &Current, &Remaining);
    }

    *FileRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (*FileRecord == NULL)
    {
        DPRINT("NtfsLookupFileAt: Can't allocate MFT record\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = ReadFileRecord(Vcb, CurrentMFTIndex, *FileRecord);
    if (!NT_SUCCESS(Status))
    {
        DPRINT("NtfsLookupFileAt: Can't read MFT record\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, *FileRecord);
        return Status;
    }

    /* The index names base records of files that exist */
    if (!((*FileRecord)->Flags & FRH_IN_USE) || (*FileRecord)->BaseFileRecord != 0)
    {
        DPRINT1("An index entry leads to file record %I64u, which holds no file\n", CurrentMFTIndex);
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, *FileRecord);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    *MFTIndex = CurrentMFTIndex;

    return STATUS_SUCCESS;
}

NTSTATUS
NtfsLookupFile(PDEVICE_EXTENSION Vcb,
               PUNICODE_STRING PathName,
               BOOLEAN CaseSensitive,
               PFILE_RECORD_HEADER *FileRecord,
               PULONGLONG MFTIndex)
{
    return NtfsLookupFileAt(Vcb, PathName, CaseSensitive, FileRecord, MFTIndex, NTFS_FILE_ROOT);
}

void
NtfsDumpData(ULONG_PTR Buffer, ULONG Length)
{
    ULONG i, j;

    // dump binary data, 8 bytes at a time
    for (i = 0; i < Length; i += 8)
    {
        // display current offset, in hex
        DbgPrint("\t%03x\t", i);

        // display hex value of each of the next 8 bytes
        for (j = 0; j < 8; j++)
            DbgPrint("%02x ", *(PUCHAR)(Buffer + i + j));
        DbgPrint("\n");
    }
}

/**
* @name NtfsDumpFileRecord
* @implemented
*
* Provides diagnostic information about a file record. Prints a hex dump
* of the entire record (based on the size reported by FileRecord->ByesInUse),
* then prints a dump of each attribute.
*
* @param Vcb
* Pointer to a DEVICE_EXTENSION describing the volume.
*
* @param FileRecord
* Pointer to the file record to be analyzed.
*
* @remarks
* FileRecord must be a complete file record at least FileRecord->BytesAllocated
* in size, and not just the header.
*
*/
VOID
NtfsDumpFileRecord(PDEVICE_EXTENSION Vcb,
                   PFILE_RECORD_HEADER FileRecord)
{
    ULONG i, j;

    // dump binary data, 8 bytes at a time
    for (i = 0; i < FileRecord->BytesInUse; i += 8)
    {
        // display current offset, in hex
        DbgPrint("\t%03x\t", i);

        // display hex value of each of the next 8 bytes
        for (j = 0; j < 8; j++)
            DbgPrint("%02x ", *(PUCHAR)((ULONG_PTR)FileRecord + i + j));
        DbgPrint("\n");
    }

    NtfsDumpFileAttributes(Vcb, FileRecord);
}

static
NTSTATUS
NtfsDirEnumSubNode(PNTFS_DIR_ENUM_CTX EnumCtx,
                   const NTFS_INDEX_PATH *Parent,
                   ULONGLONG VCN,
                   ULONG Depth,
                   PUNICODE_STRING FileName,
                   PUNICODE_STRING ResumeAfter,
                   PULONG StartEntry,
                   PULONG CurrentEntry,
                   BOOLEAN CaseSensitive,
                   ULONGLONG *OutMFTIndex,
                   PFILENAME_ATTRIBUTE OutFoundName)
{
    PDEVICE_EXTENSION Vcb = EnumCtx->Vcb;
    ULONG IndexBlockSize = EnumCtx->IndexBlockSize;
    PINDEX_BUFFER IndexRecord;
    BOOLEAN Allocated = FALSE;
    PINDEX_ENTRY_ATTRIBUTE FirstEntry, LastEntry, IndexEntry;
    NTFS_INDEX_PATH Path = { Parent, VCN };
    NTSTATUS Status;

    if (Depth < NTFS_DIR_ENUM_CACHE_DEPTH &&
        EnumCtx->CachedValid[Depth] &&
        EnumCtx->CachedVcns[Depth] == VCN)
    {
        IndexRecord = EnumCtx->CachedBlocks[Depth];
    }
    else
    {
        ULONGLONG Offset;

        if (!NtfsEnterIndexNode(Vcb, &EnumCtx->Bitmap, IndexBlockSize, &Path))
            return STATUS_DATA_ERROR;

        if (Depth < NTFS_DIR_ENUM_CACHE_DEPTH)
        {
            if (EnumCtx->CachedBlocks[Depth] == NULL)
            {
                EnumCtx->CachedBlocks[Depth] = ExAllocatePoolWithTag(NonPagedPool, IndexBlockSize, TAG_NTFS);
                if (EnumCtx->CachedBlocks[Depth] == NULL)
                    return STATUS_INSUFFICIENT_RESOURCES;
            }
            IndexRecord = EnumCtx->CachedBlocks[Depth];
            EnumCtx->CachedValid[Depth] = FALSE;
        }
        else
        {
            IndexRecord = ExAllocatePoolWithTag(NonPagedPool, IndexBlockSize, TAG_NTFS);
            if (IndexRecord == NULL)
                return STATUS_INSUFFICIENT_RESOURCES;
            Allocated = TRUE;
        }

        Offset = GetAllocationOffsetFromVCN(Vcb, IndexBlockSize, VCN);
        if (ReadAttribute(Vcb, EnumCtx->IndexAllocationCtx, Offset, (PCHAR)IndexRecord, IndexBlockSize) != IndexBlockSize)
        {
            if (Allocated)
                ExFreePoolWithTag(IndexRecord, TAG_NTFS);
            return STATUS_UNSUCCESSFUL;
        }
        if (IndexRecord->Ntfs.Type != NRH_INDX_TYPE)
        {
            if (Allocated)
                ExFreePoolWithTag(IndexRecord, TAG_NTFS);
            return STATUS_DATA_ERROR;
        }
        Status = NtfsFixupIndexBuffer(Vcb, EnumCtx->IndexAllocationCtx, (PINDEX_BUFFER)IndexRecord, IndexBlockSize);
        if (!NT_SUCCESS(Status))
        {
            if (Allocated)
                ExFreePoolWithTag(IndexRecord, TAG_NTFS);
            return Status;
        }

        if (!Allocated)
        {
            EnumCtx->CachedVcns[Depth] = VCN;
            EnumCtx->CachedValid[Depth] = TRUE;
        }
    }

    ASSERT(IndexRecord->Header.AllocatedSize + FIELD_OFFSET(INDEX_BUFFER, Header) == IndexBlockSize);
    FirstEntry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&IndexRecord->Header + IndexRecord->Header.FirstEntryOffset);
    LastEntry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&IndexRecord->Header + IndexRecord->Header.TotalSizeOfEntries);
    ASSERT(LastEntry <= (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)IndexRecord + IndexBlockSize));

    IndexEntry = FirstEntry;
    while (IndexEntry <= LastEntry)
    {
        BOOLEAN Passed = NtfsIndexEntryIsBeforeResume(IndexEntry, ResumeAfter);

        if ((IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE) && !Passed)
        {
            if (!(IndexRecord->Header.Flags & INDEX_NODE_LARGE) || !EnumCtx->IndexAllocationCtx)
            {
                DPRINT1("Filesystem corruption detected!\n");
            }
            else
            {
                Status = NtfsDirEnumSubNode(EnumCtx,
                                            &Path,
                                            GetIndexEntryVCN(IndexEntry),
                                            Depth + 1,
                                            FileName,
                                            ResumeAfter,
                                            StartEntry,
                                            CurrentEntry,
                                            CaseSensitive,
                                            OutMFTIndex,
                                            OutFoundName);
                if (NT_SUCCESS(Status))
                {
                    if (Allocated)
                        ExFreePoolWithTag(IndexRecord, TAG_NTFS);
                    return Status;
                }
            }
        }

        if (IndexEntry->Flags & NTFS_INDEX_ENTRY_END)
            break;

        if ((IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK) >= NTFS_FILE_FIRST_USER_FILE &&
            *CurrentEntry >= *StartEntry &&
            !Passed &&
            IndexEntry->FileName.NameType != NTFS_FILE_NAME_DOS &&
            CompareFileName(Vcb, FileName, IndexEntry, TRUE, CaseSensitive))
        {
            *StartEntry = *CurrentEntry;
            *OutMFTIndex = (IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK);
            NtfsCopyFoundName(IndexEntry, OutFoundName);
            if (Allocated)
                ExFreePoolWithTag(IndexRecord, TAG_NTFS);
            return STATUS_SUCCESS;
        }

        (*CurrentEntry) += 1;
        ASSERT(IndexEntry->Length >= sizeof(INDEX_ENTRY_ATTRIBUTE));
        IndexEntry = (PINDEX_ENTRY_ATTRIBUTE)((PCHAR)IndexEntry + IndexEntry->Length);
    }

    if (Allocated)
        ExFreePoolWithTag(IndexRecord, TAG_NTFS);
    return STATUS_OBJECT_PATH_NOT_FOUND;
}

NTSTATUS
NtfsBeginDirEnum(PDEVICE_EXTENSION Vcb,
                 ULONGLONG DirMftIndex,
                 PNTFS_DIR_ENUM_CTX EnumCtx)
{
    NTSTATUS Status;

    RtlZeroMemory(EnumCtx, sizeof(*EnumCtx));
    EnumCtx->Vcb = Vcb;

    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(&Vcb->IndexResource, TRUE);
    EnumCtx->IndexLockHeld = TRUE;

    EnumCtx->DirRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    EnumCtx->ChildRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (EnumCtx->DirRecord == NULL || EnumCtx->ChildRecord == NULL)
    {
        NtfsEndDirEnum(EnumCtx);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = ReadFileRecord(Vcb, DirMftIndex, EnumCtx->DirRecord);
    if (!NT_SUCCESS(Status))
    {
        NtfsEndDirEnum(EnumCtx);
        return Status;
    }

    ASSERT(EnumCtx->DirRecord->Ntfs.Type == NRH_FILE_TYPE);
    Status = FindAttribute(Vcb, EnumCtx->DirRecord, AttributeIndexRoot, L"$I30", 4, &EnumCtx->IndexRootCtx, NULL);
    if (!NT_SUCCESS(Status))
    {
        NtfsEndDirEnum(EnumCtx);
        return Status;
    }

    ASSERT(!EnumCtx->IndexRootCtx->pRecord->IsNonResident);
    EnumCtx->IndexRoot = (PINDEX_ROOT_ATTRIBUTE)((PUCHAR)EnumCtx->IndexRootCtx->pRecord +
                                                 EnumCtx->IndexRootCtx->pRecord->Resident.ValueOffset);
    EnumCtx->IndexBlockSize = EnumCtx->IndexRoot->SizeOfEntry;
    EnumCtx->RootFirstEntry = (PINDEX_ENTRY_ATTRIBUTE)((PCHAR)&EnumCtx->IndexRoot->Header +
                                                       EnumCtx->IndexRoot->Header.FirstEntryOffset);
    EnumCtx->RootLastEntry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)&EnumCtx->IndexRoot->Header +
                                                      EnumCtx->IndexRoot->Header.TotalSizeOfEntries);

    Status = FindAttribute(Vcb, EnumCtx->DirRecord, AttributeIndexAllocation, L"$I30", 4,
                           &EnumCtx->IndexAllocationCtx, NULL);
    if (NT_SUCCESS(Status))
    {
        ULONGLONG BitmapLength;
        PULONG BitmapPtr;

        Status = FindAttribute(Vcb, EnumCtx->DirRecord, AttributeBitmap, L"$I30", 4,
                               &EnumCtx->BitmapCtx, NULL);
        if (!NT_SUCCESS(Status))
        {
            NtfsEndDirEnum(EnumCtx);
            return Status;
        }

        BitmapLength = AttributeDataLength(EnumCtx->BitmapCtx->pRecord);
        EnumCtx->BitmapMem = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)(BitmapLength + sizeof(ULONG)), TAG_NTFS);
        if (EnumCtx->BitmapMem == NULL)
        {
            NtfsEndDirEnum(EnumCtx);
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        RtlZeroMemory(EnumCtx->BitmapMem, (SIZE_T)(BitmapLength + sizeof(ULONG)));
        BitmapPtr = (PULONG)ALIGN_UP_BY((ULONG_PTR)EnumCtx->BitmapMem, sizeof(ULONG));
        if (ReadAttribute(Vcb, EnumCtx->BitmapCtx, 0, (PCHAR)BitmapPtr, (ULONG)BitmapLength) != BitmapLength)
        {
            NtfsEndDirEnum(EnumCtx);
            return STATUS_UNEXPECTED_IO_ERROR;
        }

        RtlInitializeBitMap(&EnumCtx->Bitmap, BitmapPtr, (ULONG)(BitmapLength * 8));
    }

    return STATUS_SUCCESS;
}

NTSTATUS
NtfsNextDirEnum(PNTFS_DIR_ENUM_CTX EnumCtx,
                PUNICODE_STRING SearchPattern,
                PUNICODE_STRING ResumeAfter,
                PULONG FirstEntry,
                BOOLEAN CaseSensitive,
                PFILE_RECORD_HEADER *OutFileRecord,
                PULONGLONG OutMftIndex,
                PFILENAME_ATTRIBUTE OutFoundName)
{
    PDEVICE_EXTENSION Vcb = EnumCtx->Vcb;
    PINDEX_ENTRY_ATTRIBUTE IndexEntry = EnumCtx->RootFirstEntry;
    PINDEX_ENTRY_ATTRIBUTE LastEntry = EnumCtx->RootLastEntry;
    ULONG CurrentEntry = 0;
    ULONGLONG FoundMftIndex = 0;
    NTSTATUS Status = STATUS_OBJECT_PATH_NOT_FOUND;

    ASSERT(ResumeAfter == NULL || *FirstEntry == 0);

    while (IndexEntry <= LastEntry)
    {
        BOOLEAN Passed = NtfsIndexEntryIsBeforeResume(IndexEntry, ResumeAfter);

        if ((IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE) && !Passed)
        {
            if ((EnumCtx->IndexRoot->Header.Flags & INDEX_ROOT_LARGE) && EnumCtx->IndexAllocationCtx)
            {
                Status = NtfsDirEnumSubNode(EnumCtx,
                                            NULL,
                                            GetIndexEntryVCN(IndexEntry),
                                            0,
                                            SearchPattern,
                                            ResumeAfter,
                                            FirstEntry,
                                            &CurrentEntry,
                                            CaseSensitive,
                                            &FoundMftIndex,
                                            OutFoundName);
                if (NT_SUCCESS(Status))
                    break;
            }
        }

        if (IndexEntry->Flags & NTFS_INDEX_ENTRY_END)
            break;

        if ((IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK) >= NTFS_FILE_FIRST_USER_FILE &&
            CurrentEntry >= *FirstEntry &&
            !Passed &&
            IndexEntry->FileName.NameType != NTFS_FILE_NAME_DOS &&
            CompareFileName(Vcb, SearchPattern, IndexEntry, TRUE, CaseSensitive))
        {
            *FirstEntry = CurrentEntry;
            FoundMftIndex = (IndexEntry->Data.Directory.IndexedFile & NTFS_MFT_MASK);
            NtfsCopyFoundName(IndexEntry, OutFoundName);
            Status = STATUS_SUCCESS;
            break;
        }

        CurrentEntry += 1;
        ASSERT(IndexEntry->Length >= sizeof(INDEX_ENTRY_ATTRIBUTE));
        IndexEntry = (PINDEX_ENTRY_ATTRIBUTE)((PCHAR)IndexEntry + IndexEntry->Length);
    }

    if (!NT_SUCCESS(Status))
        return Status;

    /* A file whose record is damaged is still listed, by what its index entry says */
    Status = ReadFileRecord(Vcb, FoundMftIndex, EnumCtx->ChildRecord);
    if (Status == STATUS_INSUFFICIENT_RESOURCES)
        return Status;

    if (NT_SUCCESS(Status) &&
        (EnumCtx->ChildRecord->Flags & FRH_IN_USE) &&
        EnumCtx->ChildRecord->BaseFileRecord == 0)
    {
        *OutFileRecord = EnumCtx->ChildRecord;
    }
    else
    {
        *OutFileRecord = NULL;
    }
    *OutMftIndex = FoundMftIndex;
    return STATUS_SUCCESS;
}

VOID
NtfsEndDirEnum(PNTFS_DIR_ENUM_CTX EnumCtx)
{
    ULONG i;

    for (i = 0; i < NTFS_DIR_ENUM_CACHE_DEPTH; i++)
    {
        if (EnumCtx->CachedBlocks[i] != NULL)
        {
            ExFreePoolWithTag(EnumCtx->CachedBlocks[i], TAG_NTFS);
            EnumCtx->CachedBlocks[i] = NULL;
            EnumCtx->CachedValid[i] = FALSE;
        }
    }

    if (EnumCtx->BitmapMem != NULL)
    {
        ExFreePoolWithTag(EnumCtx->BitmapMem, TAG_NTFS);
        EnumCtx->BitmapMem = NULL;
    }
    if (EnumCtx->BitmapCtx != NULL)
    {
        ReleaseAttributeContext(EnumCtx->BitmapCtx);
        EnumCtx->BitmapCtx = NULL;
    }
    if (EnumCtx->IndexAllocationCtx != NULL)
    {
        ReleaseAttributeContext(EnumCtx->IndexAllocationCtx);
        EnumCtx->IndexAllocationCtx = NULL;
    }
    if (EnumCtx->IndexRootCtx != NULL)
    {
        ReleaseAttributeContext(EnumCtx->IndexRootCtx);
        EnumCtx->IndexRootCtx = NULL;
    }
    if (EnumCtx->ChildRecord != NULL)
    {
        ExFreeToNPagedLookasideList(&EnumCtx->Vcb->FileRecLookasideList, EnumCtx->ChildRecord);
        EnumCtx->ChildRecord = NULL;
    }
    if (EnumCtx->DirRecord != NULL)
    {
        ExFreeToNPagedLookasideList(&EnumCtx->Vcb->FileRecLookasideList, EnumCtx->DirRecord);
        EnumCtx->DirRecord = NULL;
    }
    if (EnumCtx->IndexLockHeld)
    {
        ExReleaseResourceLite(&EnumCtx->Vcb->IndexResource);
        KeLeaveCriticalRegion();
        EnumCtx->IndexLockHeld = FALSE;
    }
}

/**
* @name NtfsFindFileAfter
*
* Finds the next entry of directory CurrentMFTIndex that matches SearchPattern and
* reads its file record. With ResumeAfter, the entry is the first match whose name
* collates after ResumeAfter, the last name the scan returned: like Windows NTFS, a
* scan resumes by name, so entries removed from the index meanwhile, and the nodes
* that merge or shrink with them, never make it skip one that is still there.
* Without ResumeAfter, it is the first match at or after ordinal *FirstEntry.
*/
NTSTATUS
NtfsFindFileAfter(PDEVICE_EXTENSION Vcb,
                  PUNICODE_STRING SearchPattern,
                  PUNICODE_STRING ResumeAfter,
                  PULONG FirstEntry,
                  PFILE_RECORD_HEADER *FileRecord,
                  PULONGLONG MFTIndex,
                  ULONGLONG CurrentMFTIndex,
                  BOOLEAN CaseSensitive,
                  PFILENAME_ATTRIBUTE OutFoundName)
{
    NTSTATUS Status;

    DPRINT("NtfsFindFileAfter(%p, %wZ, %wZ, %lu, %p, %p, %I64x, %s)\n",
           Vcb,
           SearchPattern,
           ResumeAfter,
           *FirstEntry,
           FileRecord,
           MFTIndex,
           CurrentMFTIndex,
           (CaseSensitive ? "TRUE" : "FALSE"));

    /* Only an ordinal scan has a meaningful starting ordinal */
    ASSERT(ResumeAfter == NULL || *FirstEntry == 0);

    Status = NtfsSearchDirectoryIndex(Vcb, CurrentMFTIndex, SearchPattern, ResumeAfter, FirstEntry,
                                      TRUE, CaseSensitive, &CurrentMFTIndex, OutFoundName);
    if (!NT_SUCCESS(Status))
    {
        DPRINT("NtfsFindFileAt: NtfsFindMftRecord() failed with status 0x%08lx\n", Status);
        return Status;
    }

    *FileRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (*FileRecord == NULL)
    {
        DPRINT("NtfsFindFileAt: Can't allocate MFT record\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = ReadFileRecord(Vcb, CurrentMFTIndex, *FileRecord);
    if (!NT_SUCCESS(Status))
    {
        DPRINT("NtfsFindFileAt: Can't read MFT record\n");
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, *FileRecord);
        return Status;
    }

    *MFTIndex = CurrentMFTIndex;

    return STATUS_SUCCESS;
}

NTSTATUS
NtfsFindFileAt(PDEVICE_EXTENSION Vcb,
               PUNICODE_STRING SearchPattern,
               PULONG FirstEntry,
               PFILE_RECORD_HEADER *FileRecord,
               PULONGLONG MFTIndex,
               ULONGLONG CurrentMFTIndex,
               BOOLEAN CaseSensitive,
               PFILENAME_ATTRIBUTE OutFoundName)
{
    return NtfsFindFileAfter(Vcb, SearchPattern, NULL, FirstEntry, FileRecord, MFTIndex,
                             CurrentMFTIndex, CaseSensitive, OutFoundName);
}


static
NTSTATUS
NtfsIndexEntriesAreEmpty(
    _In_ PDEVICE_EXTENSION Vcb,
    _In_ PNTFS_ATTR_CONTEXT IndexAllocationContext,
    _In_ ULONG IndexBlockSize,
    _In_ PINDEX_HEADER_ATTRIBUTE Header,
    _In_ ULONG Depth,
    _Out_ PBOOLEAN Empty);

/**
* @name NtfsIndexNodeIsEmpty
*
* Reads the index node at Vcn and reports whether its subtree holds any entry.
*/
static
NTSTATUS
NtfsIndexNodeIsEmpty(
    _In_ PDEVICE_EXTENSION Vcb,
    _In_ PNTFS_ATTR_CONTEXT IndexAllocationContext,
    _In_ ULONG IndexBlockSize,
    _In_ ULONGLONG Vcn,
    _In_ ULONG Depth,
    _Out_ PBOOLEAN Empty)
{
    PINDEX_BUFFER IndexBuffer;
    ULONG BytesRead;
    NTSTATUS Status;

    if (IndexAllocationContext == NULL || Depth >= NTFS_MAX_INDEX_DEPTH)
        return STATUS_FILE_CORRUPT_ERROR;

    IndexBuffer = ExAllocatePoolWithTag(NonPagedPool, IndexBlockSize, TAG_NTFS);
    if (IndexBuffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    BytesRead = ReadAttribute(Vcb,
                              IndexAllocationContext,
                              GetAllocationOffsetFromVCN(Vcb, IndexBlockSize, Vcn),
                              (PCHAR)IndexBuffer,
                              IndexBlockSize);
    if (BytesRead != IndexBlockSize || IndexBuffer->Ntfs.Type != NRH_INDX_TYPE)
    {
        DPRINT1("Unable to read index node at VCN %I64u\n", Vcn);
        ExFreePoolWithTag(IndexBuffer, TAG_NTFS);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    Status = NtfsFixupIndexBuffer(Vcb, IndexAllocationContext, IndexBuffer, IndexBlockSize);
    if (NT_SUCCESS(Status) &&
        FIELD_OFFSET(INDEX_BUFFER, Header) + IndexBuffer->Header.TotalSizeOfEntries > IndexBlockSize)
    {
        Status = STATUS_FILE_CORRUPT_ERROR;
    }

    if (NT_SUCCESS(Status))
    {
        Status = NtfsIndexEntriesAreEmpty(Vcb,
                                          IndexAllocationContext,
                                          IndexBlockSize,
                                          &IndexBuffer->Header,
                                          Depth + 1,
                                          Empty);
    }

    ExFreePoolWithTag(IndexBuffer, TAG_NTFS);
    return Status;
}

/**
* @name NtfsIndexEntriesAreEmpty
*
* Checks the entries under Header. Entries are sorted with the terminator last,
* so the first one decides: anything but the terminator is a child, and a
* terminator that points down only leads to more entries to check.
*/
static
NTSTATUS
NtfsIndexEntriesAreEmpty(
    _In_ PDEVICE_EXTENSION Vcb,
    _In_ PNTFS_ATTR_CONTEXT IndexAllocationContext,
    _In_ ULONG IndexBlockSize,
    _In_ PINDEX_HEADER_ATTRIBUTE Header,
    _In_ ULONG Depth,
    _Out_ PBOOLEAN Empty)
{
    PINDEX_ENTRY_ATTRIBUTE IndexEntry;

    /* A terminator has no key, so only the fixed header is guaranteed */
    if (Header->FirstEntryOffset + FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName) > Header->TotalSizeOfEntries)
        return STATUS_FILE_CORRUPT_ERROR;

    IndexEntry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)Header + Header->FirstEntryOffset);

    if (Header->FirstEntryOffset + IndexEntry->Length > Header->TotalSizeOfEntries)
        return STATUS_FILE_CORRUPT_ERROR;

    if (!(IndexEntry->Flags & NTFS_INDEX_ENTRY_END))
    {
        *Empty = FALSE;
        return STATUS_SUCCESS;
    }

    if (IndexEntry->Flags & NTFS_INDEX_ENTRY_NODE)
    {
        /* The child's VCN sits in the last 8 bytes of the entry */
        if (IndexEntry->Length < FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName) + sizeof(ULONGLONG))
            return STATUS_FILE_CORRUPT_ERROR;

        return NtfsIndexNodeIsEmpty(Vcb,
                                    IndexAllocationContext,
                                    IndexBlockSize,
                                    GetIndexEntryVCN(IndexEntry),
                                    Depth,
                                    Empty);
    }

    *Empty = TRUE;
    return STATUS_SUCCESS;
}

/**
* @name NtfsIsDirectoryEmpty
* @implemented
*
* Decides whether a directory may be deleted. Unlike a name lookup, a sub-node
* that can't be read is an error here rather than a miss, since it may hold children.
*
* @param Vcb
* Volume holding the directory.
*
* @param MftIndex
* MFT record of the directory.
*
* @param Empty
* Receives TRUE if the index holds no entries.
*
* @return
* STATUS_SUCCESS if Empty was set, or an error if the index couldn't be fully read.
*/
NTSTATUS
NtfsIsDirectoryEmpty(
    _In_ PDEVICE_EXTENSION Vcb,
    _In_ ULONGLONG MftIndex,
    _Out_ PBOOLEAN Empty)
{
    PFILE_RECORD_HEADER FileRecord;
    PNTFS_ATTR_CONTEXT IndexRootContext = NULL;
    PNTFS_ATTR_CONTEXT IndexAllocationContext = NULL;
    PINDEX_ROOT_ATTRIBUTE IndexRoot = NULL;
    ULONG IndexRootLength;
    NTSTATUS Status;

    *Empty = FALSE;

    FileRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (FileRecord == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = ReadFileRecord(Vcb, MftIndex, FileRecord);
    if (!NT_SUCCESS(Status))
        goto Quit;

    Status = FindAttribute(Vcb, FileRecord, AttributeIndexRoot, L"$I30", 4, &IndexRootContext, NULL);
    if (!NT_SUCCESS(Status))
        goto Quit;

    IndexRootLength = (ULONG)AttributeDataLength(IndexRootContext->pRecord);
    if (IndexRootLength < sizeof(*IndexRoot))
    {
        Status = STATUS_FILE_CORRUPT_ERROR;
        goto Quit;
    }

    IndexRoot = ExAllocatePoolWithTag(NonPagedPool, IndexRootLength, TAG_NTFS);
    if (IndexRoot == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Quit;
    }

    if (ReadAttribute(Vcb, IndexRootContext, 0, (PCHAR)IndexRoot, IndexRootLength) != IndexRootLength)
    {
        Status = STATUS_FILE_CORRUPT_ERROR;
        goto Quit;
    }

    if (FIELD_OFFSET(INDEX_ROOT_ATTRIBUTE, Header) + IndexRoot->Header.TotalSizeOfEntries > IndexRootLength)
    {
        Status = STATUS_FILE_CORRUPT_ERROR;
        goto Quit;
    }

    /* Only a root that points down needs the allocation */
    if (IndexRoot->Header.Flags & INDEX_ROOT_LARGE)
    {
        Status = FindAttribute(Vcb, FileRecord, AttributeIndexAllocation, L"$I30", 4, &IndexAllocationContext, NULL);
        if (!NT_SUCCESS(Status))
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
            goto Quit;
        }
    }

    Status = NtfsIndexEntriesAreEmpty(Vcb,
                                      IndexAllocationContext,
                                      IndexRoot->SizeOfEntry,
                                      &IndexRoot->Header,
                                      0,
                                      Empty);

Quit:
    if (IndexRoot != NULL)
        ExFreePoolWithTag(IndexRoot, TAG_NTFS);
    if (IndexAllocationContext != NULL)
        ReleaseAttributeContext(IndexAllocationContext);
    if (IndexRootContext != NULL)
        ReleaseAttributeContext(IndexRootContext);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, FileRecord);

    return Status;
}

/* EOF */
