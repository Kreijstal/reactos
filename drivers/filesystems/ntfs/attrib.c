/*
 *  ReactOS kernel
 *  Copyright (C) 2002,2003 ReactOS Team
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
 * FILE:             drivers/filesystem/ntfs/attrib.c
 * PURPOSE:          NTFS filesystem driver
 * PROGRAMMERS:      Eric Kohl
 *                   Valentin Verkhovsky
 *                   Hervé Poussineau (hpoussin@reactos.org)
 *                   Pierre Schweitzer (pierre@reactos.org)
 */

/* INCLUDES *****************************************************************/

#include "ntfs.h"
#include "lfswrite.h"
#include "sparse.h"
#include <ntintsafe.h>

#define NDEBUG
#include <debug.h>

/* Set to 1 to dump each data run list as it is encoded. Uses DbgPrint, so it
 * prints whatever NDEBUG is set to. */
#define NTFS_DUMP_DATA_RUNS 0

/* FUNCTIONS ****************************************************************/

/**
* @name AddBitmap
* @implemented
*
* Adds the empty $BITMAP of an index (8 bytes of zeros) to a file record, where its type and
* name sort it.
*
* @param Vcb
* Pointer to an NTFS_VCB for the destination volume.
*
* @param FileRecord
* Pointer to a complete file record to add the attribute to. The caller writes it back.
*
* @param Name
* Name of the index, NameLength characters long. Most often L"$I30".
*
* @return
* STATUS_SUCCESS, or STATUS_DISK_FULL if the record has no room for it.
*/
NTSTATUS
AddBitmap(PNTFS_VCB Vcb,
          PFILE_RECORD_HEADER FileRecord,
          PCWSTR Name,
          USHORT NameLength)
{
    ULONG ResidentHeaderLength = FIELD_OFFSET(NTFS_ATTR_RECORD, Resident.Reserved) + sizeof(UCHAR);
    ULONG NameOffset = ResidentHeaderLength;
    ULONG ValueOffset = ALIGN_UP_BY(NameOffset + (sizeof(WCHAR) * NameLength), VALUE_OFFSET_ALIGNMENT);
    // We'll start out with 8 bytes of bitmap data
    ULONG ValueLength = 8;
    ULONG AttributeLength = ALIGN_UP_BY(ValueOffset + ValueLength, ATTR_RECORD_ALIGNMENT);
    UCHAR Buffer[0x80];
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)Buffer;

    ASSERT(AttributeLength <= sizeof(Buffer));

    RtlZeroMemory(Attribute, AttributeLength);
    Attribute->Type = AttributeBitmap;
    Attribute->Length = AttributeLength;
    Attribute->NameLength = NameLength;
    Attribute->NameOffset = NameOffset;
    Attribute->Resident.ValueLength = ValueLength;
    Attribute->Resident.ValueOffset = ValueOffset;
    RtlCopyMemory((PCHAR)((ULONG_PTR)Attribute + NameOffset), Name, NameLength * sizeof(WCHAR));

    return NtfsAddAttributeToFile(Vcb, FileRecord, Attribute);
}

/**
* @name AddData
* @implemented
*
* Adds a $DATA attribute to a given FileRecord.
*
* @param FileRecord
* Pointer to a complete file record to add the attribute to. Caller is responsible for
* ensuring FileRecord is large enough to contain $DATA.
*
* @param AttributeAddress
* Pointer to the region of memory that will receive the $DATA attribute.
* This address must reside within FileRecord. Must be aligned to an 8-byte boundary (relative to FileRecord).
*
* @return
* STATUS_SUCCESS on success. STATUS_NOT_IMPLEMENTED if target address isn't at the end
* of the given file record.
*
* @remarks
* Only adding the attribute to the end of the file record is supported; AttributeAddress must
* be of type AttributeEnd.
* As it's implemented, this function is only intended to assist in creating new file records. It
* could be made more general-purpose by considering file records with an $ATTRIBUTE_LIST.
* It's the caller's responsibility to ensure the given file record has enough memory allocated
* for the attribute.
*/
NTSTATUS
AddData(PFILE_RECORD_HEADER FileRecord,
        PNTFS_ATTR_RECORD AttributeAddress)
{
    ULONG ResidentHeaderLength = FIELD_OFFSET(NTFS_ATTR_RECORD, Resident.Reserved) + sizeof(UCHAR);
    ULONG FileRecordEnd = AttributeAddress->Length;

    if (AttributeAddress->Type != AttributeEnd)
    {
        DPRINT1("FIXME: Can only add $DATA attribute to the end of a file record.\n");
        return STATUS_NOT_IMPLEMENTED;
    }

    AttributeAddress->Type = AttributeData;
    AttributeAddress->Length = ResidentHeaderLength;
    AttributeAddress->Length = ALIGN_UP_BY(AttributeAddress->Length, ATTR_RECORD_ALIGNMENT);
    AttributeAddress->Resident.ValueLength = 0;
    AttributeAddress->Resident.ValueOffset = ResidentHeaderLength;

    // for unnamed $DATA attributes, NameOffset equals header length
    AttributeAddress->NameOffset = ResidentHeaderLength;
    AttributeAddress->Instance = FileRecord->NextAttributeNumber++;

    // move the attribute-end and file-record-end markers to the end of the file record
    AttributeAddress = (PNTFS_ATTR_RECORD)((ULONG_PTR)AttributeAddress + AttributeAddress->Length);
    SetFileRecordEnd(FileRecord, AttributeAddress, FileRecordEnd);

    return STATUS_SUCCESS;
}

/**
* @name NtfsCompareAttributeOrder
*
* Orders attributes the way NTFS keeps them in a file record: by type code, then by
* name, compared without regard to case.
*
* @return
* Less than, equal to or greater than 0 as the first attribute sorts before, with or after
* the second.
*/
static
LONG
NtfsCompareAttributeOrder(
    _In_ PNTFS_VCB Vcb,
    _In_ ULONG Type1,
    _In_ PCWSTR Name1,
    _In_ ULONG NameLength1,
    _In_ ULONG Type2,
    _In_ PCWSTR Name2,
    _In_ ULONG NameLength2)
{
    ULONG i;

    if (Type1 != Type2)
        return (Type1 < Type2) ? -1 : 1;

    for (i = 0; i < min(NameLength1, NameLength2); i++)
    {
        WCHAR Char1 = NtfsUpcaseChar(Vcb, Name1[i]);
        WCHAR Char2 = NtfsUpcaseChar(Vcb, Name2[i]);

        if (Char1 != Char2)
            return (Char1 < Char2) ? -1 : 1;
    }

    if (NameLength1 != NameLength2)
        return (NameLength1 < NameLength2) ? -1 : 1;

    return 0;
}

/**
* @name NtfsInsertAttributeRecord
* @implemented
*
* Copies an attribute record into a file record, where its type and name sort it, and
* gives it the record's next instance number.
*
* @param Vcb
* Pointer to the NTFS_VCB of the volume.
*
* @param FileRecord
* The complete file record. Modified in place; the caller writes it back.
*
* @param Attribute
* The attribute to insert, its Length set.
*
* @param Instance
* Optionally receives the instance number the attribute got.
*
* @return
* STATUS_SUCCESS, STATUS_OBJECT_NAME_COLLISION if the record already has an attribute of
* that type and name (more than one $FILE_NAME is allowed: one per link), or STATUS_DISK_FULL
* if the record has no room for it.
*/
NTSTATUS
NtfsInsertAttributeRecord(PNTFS_VCB Vcb,
                          PFILE_RECORD_HEADER FileRecord,
                          PNTFS_ATTR_RECORD Attribute,
                          PUSHORT Instance)
{
    PNTFS_ATTR_RECORD Current;
    PNTFS_ATTR_RECORD InsertPoint = NULL;
    ULONG InsertOffset;

    ASSERT(Attribute->Length % ATTR_RECORD_ALIGNMENT == 0);

    Current = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + FileRecord->AttributeOffset);
    while (Current->Type != AttributeEnd)
    {
        LONG Order;

        ASSERT((ULONG_PTR)Current + Current->Length <= (ULONG_PTR)FileRecord + FileRecord->BytesInUse);

        Order = NtfsCompareAttributeOrder(Vcb,
                                          Attribute->Type,
                                          (PCWSTR)((ULONG_PTR)Attribute + Attribute->NameOffset),
                                          Attribute->NameLength,
                                          Current->Type,
                                          (PCWSTR)((ULONG_PTR)Current + Current->NameOffset),
                                          Current->NameLength);
        if (Order == 0 && Attribute->Type != AttributeFileName)
            return STATUS_OBJECT_NAME_COLLISION;

        if (Order < 0 && InsertPoint == NULL)
            InsertPoint = Current;

        Current = (PNTFS_ATTR_RECORD)((ULONG_PTR)Current + Current->Length);
    }

    if (InsertPoint == NULL)
        InsertPoint = Current;

    if (Vcb->NtfsInfo.BytesPerFileRecord - FileRecord->BytesInUse < Attribute->Length)
        return STATUS_DISK_FULL;

    // Make room: everything from the insertion point on, end markers included, moves back
    InsertOffset = (ULONG)((ULONG_PTR)InsertPoint - (ULONG_PTR)FileRecord);
    RtlMoveMemory((PUCHAR)InsertPoint + Attribute->Length, InsertPoint, FileRecord->BytesInUse - InsertOffset);
    FileRecord->BytesInUse += Attribute->Length;

    RtlCopyMemory(InsertPoint, Attribute, Attribute->Length);
    InsertPoint->Instance = FileRecord->NextAttributeNumber++;

    if (Instance != NULL)
        *Instance = InsertPoint->Instance;

    return STATUS_SUCCESS;
}

/**
* @name NtfsBuildResidentAttribute
*
* Builds a resident attribute record in a pool buffer the caller frees.
*/
static
PNTFS_ATTR_RECORD
NtfsBuildResidentAttribute(ULONG Type,
                           PCWSTR Name,
                           USHORT NameLength,
                           const VOID *Data,
                           ULONG DataLength)
{
    ULONG ResidentHeaderLength = FIELD_OFFSET(NTFS_ATTR_RECORD, Resident.Reserved) + sizeof(UCHAR);
    ULONG ValueOffset = ALIGN_UP_BY(ResidentHeaderLength + NameLength * sizeof(WCHAR), ATTR_RECORD_ALIGNMENT);
    ULONG AttributeLength = ALIGN_UP_BY(ValueOffset + DataLength, ATTR_RECORD_ALIGNMENT);
    PNTFS_ATTR_RECORD Attribute;

    ASSERT(NameLength <= NTFS_MAX_NAME_LENGTH);

    Attribute = ExAllocatePoolWithTag(NonPagedPool, AttributeLength, TAG_NTFS);
    if (Attribute == NULL)
        return NULL;

    RtlZeroMemory(Attribute, AttributeLength);
    Attribute->Type = Type;
    Attribute->Length = AttributeLength;
    Attribute->NameLength = (UCHAR)NameLength;
    Attribute->NameOffset = (USHORT)ResidentHeaderLength;
    Attribute->Resident.ValueLength = DataLength;
    Attribute->Resident.ValueOffset = (USHORT)ValueOffset;
    RtlCopyMemory((PUCHAR)Attribute + ResidentHeaderLength, Name, NameLength * sizeof(WCHAR));
    if (DataLength != 0)
        RtlCopyMemory((PUCHAR)Attribute + ValueOffset, Data, DataLength);

    return Attribute;
}

/**
* @name NtfsBuildFileNameAttribute
*
* Builds the resident, indexed $FILE_NAME attribute holding Value, in a pool buffer the
* caller frees.
*/
PNTFS_ATTR_RECORD
NtfsBuildFileNameAttribute(PFILENAME_ATTRIBUTE Value,
                           ULONG ValueLength)
{
    PNTFS_ATTR_RECORD Attribute = NtfsBuildResidentAttribute(AttributeFileName, NULL, 0, Value, ValueLength);

    if (Attribute != NULL)
        Attribute->Resident.Flags = RA_INDEXED;

    return Attribute;
}

/**
* @name AddResidentAttribute
* @implemented
*
* Adds a resident attribute to a file record, where its type and name sort it.
*
* @param Vcb
* Pointer to the NTFS_VCB of the volume.
*
* @param FileRecord
* The complete file record. Modified in place; the caller writes it back.
*
* @param Type
* The attribute type code.
*
* @param Name
* The attribute's name, or NULL when NameLength is 0.
*
* @param NameLength
* Number of WCHARs in Name, at most 255.
*
* @param Data
* The value, or NULL when DataLength is 0.
*
* @param DataLength
* Size of the value in bytes.
*
* @return
* STATUS_SUCCESS, STATUS_OBJECT_NAME_COLLISION if an attribute of that type and name is
* already there, STATUS_DISK_FULL if the record has no room for it.
*
* @remarks
* Only this record changes. For a file with an $ATTRIBUTE_LIST, NtfsAddAttributeToFile()
* keeps the list in step.
*/
NTSTATUS
AddResidentAttribute(PNTFS_VCB Vcb,
                     PFILE_RECORD_HEADER FileRecord,
                     ULONG Type,
                     PCWSTR Name,
                     USHORT NameLength,
                     const VOID *Data,
                     ULONG DataLength)
{
    PNTFS_ATTR_RECORD Attribute;
    NTSTATUS Status;

    Attribute = NtfsBuildResidentAttribute(Type, Name, NameLength, Data, DataLength);
    if (Attribute == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = NtfsInsertAttributeRecord(Vcb, FileRecord, Attribute, NULL);

    ExFreePoolWithTag(Attribute, TAG_NTFS);

    return Status;
}

/**
* @name NtfsRemoveAttribute
* @implemented
*
* Takes the attribute at AttrOffset out of a file record. A non-resident attribute's
* clusters must already have been freed.
*/
VOID
NtfsRemoveAttribute(PFILE_RECORD_HEADER FileRecord,
                    ULONG AttrOffset)
{
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + AttrOffset);
    ULONG Length = Attribute->Length;

    ASSERT(Attribute->Type != AttributeEnd);
    ASSERT(AttrOffset + Length < FileRecord->BytesInUse);

    RtlMoveMemory(Attribute,
                  (PUCHAR)Attribute + Length,
                  FileRecord->BytesInUse - AttrOffset - Length);
    FileRecord->BytesInUse -= Length;
}

/*
 * $ATTRIBUTE_LIST
 *
 * A file whose attributes don't fit its base record keeps some of them in extension
 * records, file records whose BaseFileRecord points back at the base. The base then holds an
 * $ATTRIBUTE_LIST: one entry per attribute of the file, wherever it lives, sorted by type,
 * name and starting VCN. Lookups follow it (FindAttribute); this keeps it up to date.
 *
 * The list is rebuilt from the records whenever an attribute enters or leaves an extension
 * record, rather than edited in place, so it can't drift from what the records hold.
 */

/* An entry's fixed part; the name follows it */
#define NTFS_LIST_ENTRY_NAME_OFFSET     0x1A

/* A non-resident attribute header without a name, aligned */
#define NTFS_NONRESIDENT_HEADER_LENGTH  0x48

static
ULONG
NtfsListEntryLength(UCHAR NameLength)
{
    return ALIGN_UP_BY(NTFS_LIST_ENTRY_NAME_OFFSET + NameLength * sizeof(WCHAR), ATTR_RECORD_ALIGNMENT);
}

/* The file reference of a record: its index and sequence number */
static
ULONGLONG
NtfsRecordReference(PFILE_RECORD_HEADER Record)
{
    return Record->MFTRecordNumber | ((ULONGLONG)Record->SequenceNumber << 48);
}

/**
* @name NtfsFindAttributeListRecord
*
* Finds the $ATTRIBUTE_LIST of a base record. FindAttribute() can't: the attribute walk it
* uses steps over the list, reading it in.
*
* @return
* The offset of the attribute in Record, or 0 when the record has none.
*/
static
ULONG
NtfsFindAttributeListRecord(PFILE_RECORD_HEADER Record)
{
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Record->AttributeOffset);

    while (Attribute->Type != AttributeEnd && Attribute->Type <= AttributeAttributeList)
    {
        if (Attribute->Type == AttributeAttributeList)
            return (ULONG)((ULONG_PTR)Attribute - (ULONG_PTR)Record);

        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Attribute + Attribute->Length);
    }

    return 0;
}

/**
* @name NtfsRecordHasAttributeList
*
* Whether a base record carries an $ATTRIBUTE_LIST.
*/
BOOLEAN
NtfsRecordHasAttributeList(PFILE_RECORD_HEADER Record)
{
    return NtfsFindAttributeListRecord(Record) != 0;
}

/**
* @name NtfsGetAttributeListContext
*
* Makes an attribute context for the $ATTRIBUTE_LIST of a base record.
*
* @return
* STATUS_SUCCESS, STATUS_OBJECT_NAME_NOT_FOUND if the record has no list, or
* STATUS_INSUFFICIENT_RESOURCES.
*/
static
NTSTATUS
NtfsGetAttributeListContext(PFILE_RECORD_HEADER BaseRecord,
                            PNTFS_ATTR_CONTEXT *ListContext,
                            PULONG ListOffset)
{
    *ListOffset = NtfsFindAttributeListRecord(BaseRecord);
    if (*ListOffset == 0)
        return STATUS_OBJECT_NAME_NOT_FOUND;

    *ListContext = PrepareAttributeContext((PNTFS_ATTR_RECORD)((ULONG_PTR)BaseRecord + *ListOffset));
    if (*ListContext == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    (*ListContext)->FileMFTIndex = BaseRecord->MFTRecordNumber;

    return STATUS_SUCCESS;
}

/**
* @name NtfsReadAttributeList
*
* Reads the value of a base record's $ATTRIBUTE_LIST into a pool buffer the caller frees.
*
* @return
* STATUS_SUCCESS, STATUS_OBJECT_NAME_NOT_FOUND if the record has no list, or an error.
*/
NTSTATUS
NtfsReadAttributeList(PNTFS_VCB Vcb,
                      PFILE_RECORD_HEADER BaseRecord,
                      PNTFS_ATTRIBUTE_LIST_ITEM *List,
                      PULONG Length)
{
    PNTFS_ATTR_CONTEXT ListContext;
    ULONGLONG ListLength;
    ULONG ListOffset;
    NTSTATUS Status;

    *List = NULL;
    *Length = 0;

    Status = NtfsGetAttributeListContext(BaseRecord, &ListContext, &ListOffset);
    if (!NT_SUCCESS(Status))
        return Status;

    ListLength = AttributeDataLength(ListContext->pRecord);
    if (ListLength > MAXULONG)
    {
        ReleaseAttributeContext(ListContext);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    /* An empty list still gets a buffer, so the caller can always free it */
    *List = ExAllocatePoolWithTag(NonPagedPool, max((ULONG)ListLength, sizeof(ULONG)), TAG_NTFS);
    if (*List == NULL)
    {
        ReleaseAttributeContext(ListContext);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (ReadAttribute(Vcb, ListContext, 0, (PCHAR)*List, (ULONG)ListLength) != ListLength)
    {
        ExFreePoolWithTag(*List, TAG_NTFS);
        *List = NULL;
        ReleaseAttributeContext(ListContext);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    ReleaseAttributeContext(ListContext);
    *Length = (ULONG)ListLength;

    return STATUS_SUCCESS;
}

/**
* @name NtfsGetExtensionRecords
*
* Collects, without duplicates, the MFT indices of the extension records a list names.
*
* @param Indices
* Receives a pool array (TAG_NTFS) of at least one element, which the caller frees.
*/
NTSTATUS
NtfsGetExtensionRecords(PNTFS_ATTRIBUTE_LIST_ITEM List,
                        ULONG Length,
                        ULONGLONG BaseIndex,
                        PULONGLONG *Indices,
                        PULONG Count)
{
    PNTFS_ATTRIBUTE_LIST_ITEM Item;
    ULONG Offset, i;

    *Count = 0;

    /* Every entry is at least NTFS_LIST_ENTRY_NAME_OFFSET long, so this bounds the count */
    *Indices = ExAllocatePoolWithTag(NonPagedPool,
                                     (Length / NTFS_LIST_ENTRY_NAME_OFFSET + 1) * sizeof(ULONGLONG),
                                     TAG_NTFS);
    if (*Indices == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    for (Offset = 0; Offset + NTFS_LIST_ENTRY_NAME_OFFSET <= Length; Offset += Item->Length)
    {
        ULONGLONG Index;

        Item = (PNTFS_ATTRIBUTE_LIST_ITEM)((ULONG_PTR)List + Offset);
        if (Item->Length < NTFS_LIST_ENTRY_NAME_OFFSET || Offset + Item->Length > Length)
            return STATUS_FILE_CORRUPT_ERROR;

        Index = Item->MFTIndex & NTFS_MFT_MASK;
        if (Index == BaseIndex)
            continue;

        for (i = 0; i < *Count && (*Indices)[i] != Index; i++)
            ;
        if (i == *Count)
            (*Indices)[(*Count)++] = Index;
    }

    return STATUS_SUCCESS;
}

/**
* @name NtfsAppendListEntries
*
* Describes every attribute of Record in list entries at Buffer + *Used, but the
* $ATTRIBUTE_LIST itself. With Buffer NULL, only counts the bytes they take.
*/
static
VOID
NtfsAppendListEntries(PFILE_RECORD_HEADER Record,
                      PUCHAR Buffer,
                      PULONG Used)
{
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Record->AttributeOffset);
    ULONGLONG Reference = NtfsRecordReference(Record);

    while (Attribute->Type != AttributeEnd)
    {
        if (Attribute->Type != AttributeAttributeList)
        {
            ULONG EntryLength = NtfsListEntryLength(Attribute->NameLength);

            if (Buffer != NULL)
            {
                PNTFS_ATTRIBUTE_LIST_ITEM Item = (PNTFS_ATTRIBUTE_LIST_ITEM)(Buffer + *Used);

                RtlZeroMemory(Item, EntryLength);
                Item->Type = Attribute->Type;
                Item->Length = (USHORT)EntryLength;
                Item->NameLength = Attribute->NameLength;
                Item->NameOffset = NTFS_LIST_ENTRY_NAME_OFFSET;
                Item->StartingVCN = Attribute->IsNonResident ? Attribute->NonResident.LowestVCN : 0;
                Item->MFTIndex = Reference;
                Item->Instance = Attribute->Instance;
                RtlCopyMemory((PUCHAR)Item + NTFS_LIST_ENTRY_NAME_OFFSET,
                              (PUCHAR)Attribute + Attribute->NameOffset,
                              Attribute->NameLength * sizeof(WCHAR));
            }

            *Used += EntryLength;
        }

        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Attribute + Attribute->Length);
    }
}

/* Orders list entries by type, name and starting VCN */
static
LONG
NtfsCompareListEntries(PNTFS_VCB Vcb,
                       PNTFS_ATTRIBUTE_LIST_ITEM Item1,
                       PNTFS_ATTRIBUTE_LIST_ITEM Item2)
{
    LONG Order = NtfsCompareAttributeOrder(Vcb,
                                           Item1->Type,
                                           (PCWSTR)((ULONG_PTR)Item1 + Item1->NameOffset),
                                           Item1->NameLength,
                                           Item2->Type,
                                           (PCWSTR)((ULONG_PTR)Item2 + Item2->NameOffset),
                                           Item2->NameLength);
    if (Order != 0)
        return Order;

    if (Item1->StartingVCN != Item2->StartingVCN)
        return (Item1->StartingVCN < Item2->StartingVCN) ? -1 : 1;

    return 0;
}

/**
* @name NtfsSortListEntries
*
* Sorts the entries of a list value in place. Lists are short; an insertion sort through a
* scratch copy does.
*/
static
NTSTATUS
NtfsSortListEntries(PNTFS_VCB Vcb,
                    PUCHAR List,
                    ULONG Length)
{
    PUCHAR Sorted;
    ULONG Offset, SortedLength = 0;

    Sorted = ExAllocatePoolWithTag(NonPagedPool, Length, TAG_NTFS);
    if (Sorted == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    for (Offset = 0; Offset < Length; )
    {
        PNTFS_ATTRIBUTE_LIST_ITEM Item = (PNTFS_ATTRIBUTE_LIST_ITEM)(List + Offset);
        ULONG Position = 0;

        // Find where it goes among the ones already sorted
        while (Position < SortedLength &&
               NtfsCompareListEntries(Vcb, (PNTFS_ATTRIBUTE_LIST_ITEM)(Sorted + Position), Item) <= 0)
        {
            Position += ((PNTFS_ATTRIBUTE_LIST_ITEM)(Sorted + Position))->Length;
        }

        RtlMoveMemory(Sorted + Position + Item->Length, Sorted + Position, SortedLength - Position);
        RtlCopyMemory(Sorted + Position, Item, Item->Length);
        SortedLength += Item->Length;
        Offset += Item->Length;
    }

    RtlCopyMemory(List, Sorted, Length);
    ExFreePoolWithTag(Sorted, TAG_NTFS);

    return STATUS_SUCCESS;
}

/**
* @name NtfsWriteAttributeList
*
* Makes List the value of the base record's $ATTRIBUTE_LIST, adding the attribute if the
* record has none. A list that outgrows the record moves to clusters.
*
* @remarks
* BaseRecord is written back when the list is resident or changes residency; otherwise the
* caller writes it.
*/
static
NTSTATUS
NtfsWriteAttributeList(PNTFS_VCB Vcb,
                       PFILE_RECORD_HEADER BaseRecord,
                       PUCHAR List,
                       ULONG Length)
{
    PNTFS_ATTR_CONTEXT ListContext;
    ULONG ListOffset;
    LARGE_INTEGER NewLength;
    ULONG Written;
    NTSTATUS Status;

    /* A new list starts empty and is grown like an existing one, which moves it to
     * clusters when the record can't hold it */
    Status = NtfsGetAttributeListContext(BaseRecord, &ListContext, &ListOffset);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
    {
        Status = AddResidentAttribute(Vcb, BaseRecord, AttributeAttributeList, NULL, 0, NULL, 0);
        if (NT_SUCCESS(Status))
            Status = NtfsGetAttributeListContext(BaseRecord, &ListContext, &ListOffset);
    }

    if (!NT_SUCCESS(Status))
        return Status;

    NewLength.QuadPart = Length;
    if (ListContext->pRecord->IsNonResident)
        Status = SetNonResidentAttributeDataLength(Vcb, ListContext, ListOffset, BaseRecord, &NewLength);
    else
        Status = SetResidentAttributeDataLength(Vcb, ListContext, ListOffset, BaseRecord, &NewLength);

    if (NT_SUCCESS(Status) && Length != 0)
    {
        PNTFS_ATTR_RECORD ListAttribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)BaseRecord + ListOffset);

        /* WriteAttribute() looks a resident attribute up by type, which can't find the list */
        if (!ListAttribute->IsNonResident)
            RtlCopyMemory((PUCHAR)ListAttribute + ListAttribute->Resident.ValueOffset, List, Length);
        else
            Status = WriteAttribute(Vcb, ListContext, 0, List, Length, &Written, BaseRecord);
    }

    ReleaseAttributeContext(ListContext);

    return Status;
}

/**
* @name NtfsRebuildAttributeList
* @implemented
*
* Rewrites a file's $ATTRIBUTE_LIST from the attributes its records hold.
*
* @param Vcb
* Pointer to the NTFS_VCB of the volume.
*
* @param BaseRecord
* The file's base record, in memory. The caller writes it back afterwards.
*
* @param NewIndices
* Extension records the current list doesn't name yet, or NULL.
*
* @param NewCount
* Number of entries in NewIndices.
*
* @return
* STATUS_SUCCESS, or an allocation or I/O error.
*
* @remarks
* An extension record left without attributes goes back to the MFT and out of the list.
*/
static
NTSTATUS
NtfsRebuildAttributeListOnce(PNTFS_VCB Vcb,
                             PFILE_RECORD_HEADER BaseRecord,
                             PULONGLONG NewIndices,
                             ULONG NewCount)
{
    PNTFS_ATTRIBUTE_LIST_ITEM OldList = NULL;
    ULONG OldLength = 0;
    PULONGLONG Indices = NULL;
    PFILE_RECORD_HEADER *Records = NULL;
    ULONG Count = 0, i, j;
    PUCHAR List = NULL;
    ULONG ListLength = 0;
    NTSTATUS Status;

    // The extension records the list names now, and the new ones
    Status = NtfsReadAttributeList(Vcb, BaseRecord, &OldList, &OldLength);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
        Status = STATUS_SUCCESS;

    if (NT_SUCCESS(Status))
    {
        Indices = ExAllocatePoolWithTag(NonPagedPool,
                                        (OldLength / NTFS_LIST_ENTRY_NAME_OFFSET + NewCount + 1) * sizeof(ULONGLONG),
                                        TAG_NTFS);
        if (Indices == NULL)
            Status = STATUS_INSUFFICIENT_RESOURCES;
    }

    if (NT_SUCCESS(Status) && OldList != NULL)
    {
        PULONGLONG Named;
        ULONG NamedCount;

        Status = NtfsGetExtensionRecords(OldList, OldLength, BaseRecord->MFTRecordNumber, &Named, &NamedCount);
        if (NT_SUCCESS(Status))
        {
            RtlCopyMemory(Indices, Named, NamedCount * sizeof(ULONGLONG));
            Count = NamedCount;
        }
        if (Named != NULL)
            ExFreePoolWithTag(Named, TAG_NTFS);
    }

    for (i = 0; NT_SUCCESS(Status) && i < NewCount; i++)
    {
        for (j = 0; j < Count && Indices[j] != NewIndices[i]; j++)
            ;
        if (j == Count)
            Indices[Count++] = NewIndices[i];
    }

    if (NT_SUCCESS(Status))
    {
        Records = ExAllocatePoolWithTag(NonPagedPool, (Count + 1) * sizeof(PFILE_RECORD_HEADER), TAG_NTFS);
        if (Records == NULL)
            Status = STATUS_INSUFFICIENT_RESOURCES;
        else
            RtlZeroMemory(Records, (Count + 1) * sizeof(PFILE_RECORD_HEADER));
    }

    // Read them, giving back the ones that are empty now
    for (i = 0, j = 0; NT_SUCCESS(Status) && i < Count; i++)
    {
        PFILE_RECORD_HEADER Record = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);

        if (Record == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }

        Status = NtfsReadExtensionRecord(Vcb, BaseRecord, Indices[i], Record);
        if (NT_SUCCESS(Status) &&
            ((PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Record->AttributeOffset))->Type == AttributeEnd)
        {
            ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Record);
            Status = FreeMftEntry(Vcb, Indices[i]);
            continue;
        }

        if (!NT_SUCCESS(Status))
        {
            ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Record);
            break;
        }

        Records[j++] = Record;
    }
    Count = j;

    // Describe every attribute of every record, in order
    if (NT_SUCCESS(Status))
    {
        NtfsAppendListEntries(BaseRecord, NULL, &ListLength);
        for (i = 0; i < Count; i++)
            NtfsAppendListEntries(Records[i], NULL, &ListLength);

        List = ExAllocatePoolWithTag(NonPagedPool, max(ListLength, sizeof(ULONG)), TAG_NTFS);
        if (List == NULL)
            Status = STATUS_INSUFFICIENT_RESOURCES;
    }

    if (NT_SUCCESS(Status))
    {
        ListLength = 0;
        NtfsAppendListEntries(BaseRecord, List, &ListLength);
        for (i = 0; i < Count; i++)
            NtfsAppendListEntries(Records[i], List, &ListLength);

        Status = NtfsSortListEntries(Vcb, List, ListLength);
    }

    if (NT_SUCCESS(Status))
        Status = NtfsWriteAttributeList(Vcb, BaseRecord, List, ListLength);

    if (List != NULL)
        ExFreePoolWithTag(List, TAG_NTFS);
    if (Records != NULL)
    {
        for (i = 0; Records[i] != NULL; i++)
            ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Records[i]);
        ExFreePoolWithTag(Records, TAG_NTFS);
    }
    if (Indices != NULL)
        ExFreePoolWithTag(Indices, TAG_NTFS);
    if (OldList != NULL)
        ExFreePoolWithTag(OldList, TAG_NTFS);

    return Status;
}

static
NTSTATUS
NtfsMoveAttributesOutOfBase(PNTFS_VCB Vcb,
                            PFILE_RECORD_HEADER BaseRecord,
                            ULONG BytesNeeded,
                            PULONGLONG Indices,
                            ULONG MaxIndices,
                            PULONG Count);

NTSTATUS
NtfsRebuildAttributeList(PNTFS_VCB Vcb,
                         PFILE_RECORD_HEADER BaseRecord,
                         PULONGLONG NewIndices,
                         ULONG NewCount)
{
    ULONGLONG Indices[16];
    ULONG Count, Moved, i;
    NTSTATUS Status;

    Status = NtfsRebuildAttributeListOnce(Vcb, BaseRecord, NewIndices, NewCount);
    if (Status != STATUS_DISK_FULL)
        return Status;

    /* The list grew past what the base record holds and has no room to move to clusters
     * either: make room by moving attributes out, and build it again */
    if (NewCount > RTL_NUMBER_OF(Indices) / 2)
        return Status;

    for (i = 0; i < NewCount; i++)
        Indices[i] = NewIndices[i];
    Count = NewCount;

    Status = NtfsMoveAttributesOutOfBase(Vcb,
                                         BaseRecord,
                                         2 * NTFS_NONRESIDENT_HEADER_LENGTH,
                                         Indices + Count,
                                         RTL_NUMBER_OF(Indices) - Count,
                                         &Moved);
    if (Status == STATUS_DISK_FULL &&
        Vcb->NtfsInfo.BytesPerFileRecord - BaseRecord->BytesInUse >= NTFS_NONRESIDENT_HEADER_LENGTH)
    {
        Status = STATUS_SUCCESS;
    }

    if (NT_SUCCESS(Status))
        Status = NtfsRebuildAttributeListOnce(Vcb, BaseRecord, Indices, Count + Moved);

    return Status;
}

/**
* @name NtfsCreateExtensionRecord
*
* Makes a new, empty extension record of the file BaseRecord is the base record of, and
* writes it to the MFT.
*
* @param Record
* Receives the record, from the file record lookaside list.
*
* @param Index
* Receives its MFT index.
*/
static
NTSTATUS
NtfsCreateExtensionRecord(PNTFS_VCB Vcb,
                          PFILE_RECORD_HEADER BaseRecord,
                          PFILE_RECORD_HEADER *Record,
                          PULONGLONG Index)
{
    NTSTATUS Status;

    *Record = NtfsCreateEmptyFileRecord(Vcb);
    if (*Record == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    (*Record)->BaseFileRecord = NtfsRecordReference(BaseRecord);

    Status = AddNewMftEntry(*Record, Vcb, Index, TRUE);
    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, *Record);
        *Record = NULL;
    }

    return Status;
}

/* What stays in the base record: $STANDARD_INFORMATION, the $ATTRIBUTE_LIST, and one
 * $FILE_NAME, which the code that reads a file's record without its list expects there.
 * Further names, one per link, may leave it. */
static
BOOLEAN
NtfsAttributeCanLeaveBaseRecord(ULONG Type,
                                ULONG FileNameCount)
{
    if (Type == AttributeFileName)
        return FileNameCount > 1;

    return (Type != AttributeStandardInformation &&
            Type != AttributeAttributeList);
}

/**
* @name NtfsMoveAttributesOutOfBase
*
* Moves a base record's largest movable attributes into new extension records until the
* base has BytesNeeded bytes free.
*
* @param Indices
* Receives the MFT indices of the extension records made, Count of them.
*
* @return
* STATUS_SUCCESS once the room is there, STATUS_DISK_FULL when nothing is left to move
* first, or an allocation or I/O error.
*
* @remarks
* The extension records are written; the base record is only changed in memory.
*/
static
NTSTATUS
NtfsMoveAttributesOutOfBase(PNTFS_VCB Vcb,
                            PFILE_RECORD_HEADER BaseRecord,
                            ULONG BytesNeeded,
                            PULONGLONG Indices,
                            ULONG MaxIndices,
                            PULONG Count)
{
    PFILE_RECORD_HEADER Extension = NULL;
    NTSTATUS Status = STATUS_SUCCESS;

    *Count = 0;

    while (Vcb->NtfsInfo.BytesPerFileRecord - BaseRecord->BytesInUse < BytesNeeded)
    {
        PNTFS_ATTR_RECORD Attribute;
        ULONG Offset = BaseRecord->AttributeOffset;
        ULONG BestOffset = 0, BestLength = 0;
        ULONG FileNameCount = 0;

        for (Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)BaseRecord + BaseRecord->AttributeOffset);
             Attribute->Type != AttributeEnd;
             Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Attribute + Attribute->Length))
        {
            if (Attribute->Type == AttributeFileName)
                FileNameCount++;
        }

        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)BaseRecord + BaseRecord->AttributeOffset);
        while (Attribute->Type != AttributeEnd)
        {
            if (NtfsAttributeCanLeaveBaseRecord(Attribute->Type, FileNameCount) && Attribute->Length > BestLength)
            {
                BestLength = Attribute->Length;
                BestOffset = Offset;
            }

            Offset += Attribute->Length;
            Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Attribute + Attribute->Length);
        }

        if (BestLength == 0)
        {
            Status = STATUS_DISK_FULL;
            break;
        }

        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)BaseRecord + BestOffset);

        // A full extension record is done with; the next attribute starts another
        if (Extension != NULL &&
            Vcb->NtfsInfo.BytesPerFileRecord - Extension->BytesInUse < Attribute->Length)
        {
            Status = UpdateFileRecord(Vcb, Indices[*Count - 1], Extension);
            ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Extension);
            Extension = NULL;
            if (!NT_SUCCESS(Status))
                break;
        }

        if (Extension == NULL)
        {
            if (*Count == MaxIndices)
            {
                Status = STATUS_DISK_FULL;
                break;
            }

            Status = NtfsCreateExtensionRecord(Vcb, BaseRecord, &Extension, &Indices[*Count]);
            if (!NT_SUCCESS(Status))
                break;
            (*Count)++;
        }

        Status = NtfsInsertAttributeRecord(Vcb, Extension, Attribute, NULL);
        if (!NT_SUCCESS(Status))
            break;

        NtfsRemoveAttribute(BaseRecord, BestOffset);
    }

    if (Extension != NULL)
    {
        NTSTATUS WriteStatus = UpdateFileRecord(Vcb, Indices[*Count - 1], Extension);

        if (NT_SUCCESS(Status))
            Status = WriteStatus;
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Extension);
    }

    return Status;
}

/**
* @name NtfsCreateAttributeList
*
* Gives a full base record an $ATTRIBUTE_LIST: moves its largest attributes out into
* extension records until the list fits resident, or at least as a non-resident header,
* then adds the list.
*/
static
NTSTATUS
NtfsCreateAttributeList(PNTFS_VCB Vcb,
                        PFILE_RECORD_HEADER BaseRecord)
{
    ULONG ResidentHeaderLength = FIELD_OFFSET(NTFS_ATTR_RECORD, Resident.Reserved) + sizeof(UCHAR);
    ULONGLONG Indices[8];
    ULONG Count = 0;
    ULONG Needed = 0;
    NTSTATUS Status;

    // The list describes every attribute, the moved ones too, so its size is known now
    NtfsAppendListEntries(BaseRecord, NULL, &Needed);
    Needed = ALIGN_UP_BY(ResidentHeaderLength + Needed, ATTR_RECORD_ALIGNMENT);

    Status = NtfsMoveAttributesOutOfBase(Vcb, BaseRecord, Needed, Indices, RTL_NUMBER_OF(Indices), &Count);

    /* With nothing left to move the list can still go to clusters */
    if (Status == STATUS_DISK_FULL &&
        Vcb->NtfsInfo.BytesPerFileRecord - BaseRecord->BytesInUse >= NTFS_NONRESIDENT_HEADER_LENGTH)
    {
        Status = STATUS_SUCCESS;
    }

    if (NT_SUCCESS(Status))
        Status = NtfsRebuildAttributeList(Vcb, BaseRecord, Indices, Count);

    return Status;
}

/**
* @name NtfsKeepFileNameInBase
* @implemented
*
* Brings a $FILE_NAME back into a base record that lost its last one while the file still
* has names in extension records: code that reads a file's record without its list finds
* the file's name and duplicated information in the base.
*
* @remarks
* The base record is changed in memory; the caller writes it back.
*/
NTSTATUS
NtfsKeepFileNameInBase(PNTFS_VCB Vcb,
                       PFILE_RECORD_HEADER BaseRecord)
{
    PNTFS_ATTRIBUTE_LIST_ITEM List;
    PULONGLONG Indices = NULL;
    PFILE_RECORD_HEADER Extension = NULL;
    PNTFS_ATTR_RECORD Attribute;
    ULONG ListLength, Count = 0, i;
    NTSTATUS Status;

    for (Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)BaseRecord + BaseRecord->AttributeOffset);
         Attribute->Type != AttributeEnd;
         Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Attribute + Attribute->Length))
    {
        if (Attribute->Type == AttributeFileName)
            return STATUS_SUCCESS;
    }

    if (!NtfsRecordHasAttributeList(BaseRecord))
        return STATUS_SUCCESS;

    Status = NtfsReadAttributeList(Vcb, BaseRecord, &List, &ListLength);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtfsGetExtensionRecords(List, ListLength, BaseRecord->MFTRecordNumber, &Indices, &Count);
    ExFreePoolWithTag(List, TAG_NTFS);

    if (NT_SUCCESS(Status))
    {
        Extension = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
        if (Extension == NULL)
            Status = STATUS_INSUFFICIENT_RESOURCES;
    }

    for (i = 0; NT_SUCCESS(Status) && i < Count; i++)
    {
        Status = NtfsReadExtensionRecord(Vcb, BaseRecord, Indices[i], Extension);
        if (!NT_SUCCESS(Status))
            break;

        for (Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Extension + Extension->AttributeOffset);
             Attribute->Type != AttributeEnd && Attribute->Type != AttributeFileName;
             Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Attribute + Attribute->Length))
            ;

        if (Attribute->Type != AttributeFileName)
            continue;

        Status = NtfsInsertAttributeRecord(Vcb, BaseRecord, Attribute, NULL);
        if (Status == STATUS_DISK_FULL)
        {
            ULONGLONG Moved[4];
            ULONG MovedCount;

            /* Something else makes way for it */
            Status = NtfsMoveAttributesOutOfBase(Vcb, BaseRecord, Attribute->Length, Moved, RTL_NUMBER_OF(Moved), &MovedCount);
            if (NT_SUCCESS(Status))
                Status = NtfsInsertAttributeRecord(Vcb, BaseRecord, Attribute, NULL);
            if (NT_SUCCESS(Status))
                Status = NtfsRebuildAttributeList(Vcb, BaseRecord, Moved, MovedCount);
        }

        if (NT_SUCCESS(Status))
        {
            NtfsRemoveAttribute(Extension, (ULONG)((ULONG_PTR)Attribute - (ULONG_PTR)Extension));
            Status = UpdateFileRecord(Vcb, Indices[i], Extension);
        }

        if (NT_SUCCESS(Status))
            Status = NtfsRebuildAttributeList(Vcb, BaseRecord, NULL, 0);
        break;
    }

    if (Extension != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Extension);
    if (Indices != NULL)
        ExFreePoolWithTag(Indices, TAG_NTFS);

    return Status;
}

/**
* @name NtfsAddAttributeToFile
* @implemented
*
* Adds an attribute to a file. It goes into the base record while that has room; after
* that, into an extension record through the file's $ATTRIBUTE_LIST, which this creates
* if the file has none.
*
* @param Vcb
* Pointer to the NTFS_VCB of the volume.
*
* @param BaseRecord
* The file's base record, in memory. The caller writes it back afterwards.
*
* @param Attribute
* The attribute to add, a complete attribute record.
*
* @return
* STATUS_SUCCESS, STATUS_OBJECT_NAME_COLLISION if the base record already has it,
* STATUS_DISK_FULL if no record can take it, or an allocation or I/O error.
*/
NTSTATUS
NtfsAddAttributeToFile(PNTFS_VCB Vcb,
                       PFILE_RECORD_HEADER BaseRecord,
                       PNTFS_ATTR_RECORD Attribute)
{
    PNTFS_ATTRIBUTE_LIST_ITEM List;
    PULONGLONG Indices = NULL;
    PFILE_RECORD_HEADER Extension;
    ULONG ListLength, Count = 0, i;
    ULONGLONG ExtensionIndex = 0;
    ULONG Needed;
    BOOLEAN Created = FALSE;
    NTSTATUS Status;

    if (!NtfsRecordHasAttributeList(BaseRecord))
    {
        Status = NtfsInsertAttributeRecord(Vcb, BaseRecord, Attribute, NULL);
        if (Status != STATUS_DISK_FULL)
            return Status;

        Status = NtfsCreateAttributeList(Vcb, BaseRecord);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    /* Find an extension record with room for it, or make one. The room has to hold the
     * attribute once it's non-resident too: a resident value that outgrows the record
     * moves its value to clusters, and must not be stuck because the header can't. */
    Needed = max(Attribute->Length,
                 ALIGN_UP_BY(0x48 + Attribute->NameLength * sizeof(WCHAR), ATTR_RECORD_ALIGNMENT));

    Status = NtfsReadAttributeList(Vcb, BaseRecord, &List, &ListLength);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtfsGetExtensionRecords(List, ListLength, BaseRecord->MFTRecordNumber, &Indices, &Count);
    ExFreePoolWithTag(List, TAG_NTFS);

    Extension = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (Extension == NULL)
        Status = STATUS_INSUFFICIENT_RESOURCES;

    for (i = 0; NT_SUCCESS(Status) && i < Count; i++)
    {
        Status = NtfsReadExtensionRecord(Vcb, BaseRecord, Indices[i], Extension);
        if (NT_SUCCESS(Status) &&
            Vcb->NtfsInfo.BytesPerFileRecord - Extension->BytesInUse >= Needed)
        {
            ExtensionIndex = Indices[i];
            break;
        }
    }

    if (NT_SUCCESS(Status) && ExtensionIndex == 0)
    {
        if (Extension != NULL)
            ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Extension);
        Status = NtfsCreateExtensionRecord(Vcb, BaseRecord, &Extension, &ExtensionIndex);
        Created = NT_SUCCESS(Status);
    }

    if (NT_SUCCESS(Status))
        Status = NtfsInsertAttributeRecord(Vcb, Extension, Attribute, NULL);

    if (NT_SUCCESS(Status))
        Status = UpdateFileRecord(Vcb, ExtensionIndex, Extension);

    /* The attribute doesn't even fit in an empty record: nothing refers to the new one */
    if (!NT_SUCCESS(Status) && Created)
        FreeMftEntry(Vcb, ExtensionIndex);

    if (NT_SUCCESS(Status))
        Status = NtfsRebuildAttributeList(Vcb, BaseRecord, &ExtensionIndex, 1);

    if (Extension != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Extension);
    if (Indices != NULL)
        ExFreePoolWithTag(Indices, TAG_NTFS);

    return Status;
}

/**
* @name NtfsAddResidentAttributeToFile
* @implemented
*
* NtfsAddAttributeToFile() for an attribute described by its parts, resident.
*/
NTSTATUS
NtfsAddResidentAttributeToFile(PNTFS_VCB Vcb,
                               PFILE_RECORD_HEADER BaseRecord,
                               ULONG Type,
                               PCWSTR Name,
                               USHORT NameLength,
                               const VOID *Data,
                               ULONG DataLength)
{
    PNTFS_ATTR_RECORD Attribute;
    NTSTATUS Status;

    Attribute = NtfsBuildResidentAttribute(Type, Name, NameLength, Data, DataLength);
    if (Attribute == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = NtfsAddAttributeToFile(Vcb, BaseRecord, Attribute);

    ExFreePoolWithTag(Attribute, TAG_NTFS);

    return Status;
}

/**
* @name NtfsReadAttributeHolder
*
* A lookup through the $ATTRIBUTE_LIST finds an attribute in an extension record: its
* context and offset describe that record, not the base record that was searched. Anything
* that changes the attribute has to change that record. This returns it: BaseRecord itself
* when the attribute is there, otherwise the extension record, read into a buffer the
* caller gives back with NtfsReleaseAttributeHolder().
*/
NTSTATUS
NtfsReadAttributeHolder(PNTFS_VCB Vcb,
                        PNTFS_ATTR_CONTEXT AttrContext,
                        PFILE_RECORD_HEADER BaseRecord,
                        PFILE_RECORD_HEADER *Holder)
{
    NTSTATUS Status;

    if ((AttrContext->FileMFTIndex & NTFS_MFT_MASK) == BaseRecord->MFTRecordNumber)
    {
        *Holder = BaseRecord;
        return STATUS_SUCCESS;
    }

    *Holder = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (*Holder == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = ReadFileRecord(Vcb, AttrContext->FileMFTIndex & NTFS_MFT_MASK, *Holder);
    if (!NT_SUCCESS(Status))
    {
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, *Holder);
        *Holder = NULL;
    }

    return Status;
}

NTSTATUS
NtfsResolveAttributeHolder(PNTFS_VCB Vcb,
                           PNTFS_ATTR_CONTEXT Context,
                           PFILE_RECORD_HEADER Record,
                           PFILE_RECORD_HEADER *Holder,
                           PULONG Offset)
{
    PNTFS_ATTR_RECORD Attribute;
    NTSTATUS Status = NtfsReadAttributeHolder(Vcb, Context, Record, Holder);

    if (!NT_SUCCESS(Status))
        return Status;
    for (*Offset = (*Holder)->AttributeOffset; ; *Offset += Attribute->Length)
    {
        Attribute = (PNTFS_ATTR_RECORD)((PUCHAR)*Holder + *Offset);
        ASSERT(Attribute->Type != AttributeEnd);
        if (Attribute->Type == Context->pRecord->Type && Attribute->Instance == Context->pRecord->Instance)
            break;
    }
    return STATUS_SUCCESS;
}

VOID
NtfsReleaseAttributeHolder(PNTFS_VCB Vcb,
                           PFILE_RECORD_HEADER BaseRecord,
                           PFILE_RECORD_HEADER Holder)
{
    if (Holder != NULL && Holder != BaseRecord)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Holder);
}

/* A colon starts a stream name (MS-FSA 2.1.5.1), so no file or directory
 * name ever contains one. */
BOOLEAN
NtfsNameHasStreamPart(PCUNICODE_STRING Name)
{
    USHORT i;

    for (i = 0; i < Name->Length / sizeof(WCHAR); i++)
    {
        if (Name->Buffer[i] == L':')
            return TRUE;
    }

    return FALSE;
}

/**
* @name AddFileName
* @implemented
*
* Adds a $FILE_NAME attribute to a given FileRecord.
*
* @param FileRecord
* Pointer to a complete file record to add the attribute to. Caller is responsible for
* ensuring FileRecord is large enough to contain $FILE_NAME.
*
* @param AttributeAddress
* Pointer to the region of memory that will receive the $FILE_NAME attribute.
* This address must reside within FileRecord. Must be aligned to an 8-byte boundary (relative to FileRecord).
*
* @param ParentReference
* File reference (MFT index and sequence number) of the directory the name is in.
*
* @param Name
* The name, a single path component.
*
* @param CaseSensitive
* Boolean indicating if the function should operate in case-sensitive mode. This will be TRUE
* if an application opened the file with the FILE_FLAG_POSIX_SEMANTICS flag.
*
* @param FileAttributes
* The attributes $STANDARD_INFORMATION was given, duplicated here as directory listings
* report them from the index entry.
*
* @return
* STATUS_SUCCESS on success. STATUS_NOT_IMPLEMENTED if target address isn't at the end
* of the given file record.
*
* @remarks
* Only adding the attribute to the end of the file record is supported; AttributeAddress must
* be of type AttributeEnd.
* As it's implemented, this function is only intended to assist in creating new file records. It
* could be made more general-purpose by considering file records with an $ATTRIBUTE_LIST.
* It's the caller's responsibility to ensure the given file record has enough memory allocated
* for the attribute.
*/
NTSTATUS
AddFileName(PFILE_RECORD_HEADER FileRecord,
            PNTFS_ATTR_RECORD AttributeAddress,
            ULONGLONG ParentReference,
            PCUNICODE_STRING Name,
            BOOLEAN CaseSensitive,
            ULONG FileAttributes)
{
    ULONG ResidentHeaderLength = FIELD_OFFSET(NTFS_ATTR_RECORD, Resident.Reserved) + sizeof(UCHAR);
    PFILENAME_ATTRIBUTE FileNameAttribute;
    LARGE_INTEGER SystemTime;
    ULONG FileRecordEnd = AttributeAddress->Length;

    ASSERT(Name->Length != 0 && Name->Length <= NTFS_MAX_NAME_LENGTH * sizeof(WCHAR));
    ASSERT(!NtfsNameHasStreamPart(Name));

    if (AttributeAddress->Type != AttributeEnd)
    {
        DPRINT1("FIXME: Can only add $FILE_NAME attribute to the end of a file record.\n");
        return STATUS_NOT_IMPLEMENTED;
    }

    AttributeAddress->Type = AttributeFileName;
    AttributeAddress->Instance = FileRecord->NextAttributeNumber++;

    FileNameAttribute = (PFILENAME_ATTRIBUTE)((LONG_PTR)AttributeAddress + ResidentHeaderLength);

    // set timestamps
    KeQuerySystemTime(&SystemTime);
    FileNameAttribute->CreationTime = SystemTime.QuadPart;
    FileNameAttribute->ChangeTime = SystemTime.QuadPart;
    FileNameAttribute->LastWriteTime = SystemTime.QuadPart;
    FileNameAttribute->LastAccessTime = SystemTime.QuadPart;

    FileNameAttribute->FileAttributes = FileAttributes;
    if (FileRecord->Flags & FRH_DIRECTORY)
        FileNameAttribute->FileAttributes |= NTFS_FILE_TYPE_DIRECTORY;

    FileNameAttribute->DirectoryFileReferenceNumber = ParentReference;

    FileNameAttribute->NameLength = Name->Length / sizeof(WCHAR);
    RtlCopyMemory(FileNameAttribute->Name, Name->Buffer, Name->Length);

    // For now, we're emulating the way Windows behaves when 8.3 name generation is disabled:
    // a name valid in both namespaces is marked as such, any other is a Win32 name, and only
    // a case-sensitive create makes a POSIX one.
    // TODO: add DOS Filename as needed
    if (CaseSensitive)
        FileNameAttribute->NameType = NTFS_FILE_NAME_POSIX;
    else if (RtlIsNameLegalDOS8Dot3((PUNICODE_STRING)Name, NULL, NULL))
        FileNameAttribute->NameType = NTFS_FILE_NAME_WIN32_AND_DOS;
    else
        FileNameAttribute->NameType = NTFS_FILE_NAME_WIN32;

    FileRecord->LinkCount++;

    AttributeAddress->Length = ResidentHeaderLength +
        FIELD_OFFSET(FILENAME_ATTRIBUTE, Name) + Name->Length;
    AttributeAddress->Length = ALIGN_UP_BY(AttributeAddress->Length, ATTR_RECORD_ALIGNMENT);

    AttributeAddress->Resident.ValueLength = FIELD_OFFSET(FILENAME_ATTRIBUTE, Name) + Name->Length;
    AttributeAddress->Resident.ValueOffset = ResidentHeaderLength;
    AttributeAddress->Resident.Flags = RA_INDEXED;

    // move the attribute-end and file-record-end markers to the end of the file record
    AttributeAddress = (PNTFS_ATTR_RECORD)((ULONG_PTR)AttributeAddress + AttributeAddress->Length);
    SetFileRecordEnd(FileRecord, AttributeAddress, FileRecordEnd);

    return STATUS_SUCCESS;
}

/**
* @name AddIndexAllocation
* @implemented
*
* Adds an empty $INDEX_ALLOCATION of an index to a file, and to its $ATTRIBUTE_LIST if it has
* one: an attribute that isn't in there doesn't exist for other systems.
*
* @param Vcb
* Pointer to an NTFS_VCB for the destination volume.
*
* @param FileRecord
* Pointer to the base record of the file. The caller writes it back.
*
* @param Name
* Name of the index, NameLength characters long. Most often, this will be L"$I30".
*
* @return
* STATUS_SUCCESS, or an error of NtfsAddAttributeToFile().
*/
NTSTATUS
AddIndexAllocation(PNTFS_VCB Vcb,
                   PFILE_RECORD_HEADER FileRecord,
                   PCWSTR Name,
                   USHORT NameLength)
{
    ULONG NameOffset = FIELD_OFFSET(NTFS_ATTR_RECORD, NonResident.CompressedSize);
    // The data run offset must be aligned to a 4-byte boundary
    ULONG DataRunOffset = ALIGN_UP_BY((sizeof(WCHAR) * NameLength) + NameOffset, DATA_RUN_ALIGNMENT);
    // The empty data run will consist of a single byte
    ULONG RecordLength = ALIGN_UP_BY(DataRunOffset + 1, ATTR_RECORD_ALIGNMENT);
    UCHAR Buffer[0x80];
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)Buffer;

    ASSERT(RecordLength <= sizeof(Buffer));

    RtlZeroMemory(Attribute, RecordLength);
    Attribute->Type = AttributeIndexAllocation;
    Attribute->Length = RecordLength;
    Attribute->IsNonResident = TRUE;
    Attribute->NameLength = NameLength;
    Attribute->NameOffset = NameOffset;
    Attribute->NonResident.MappingPairsOffset = DataRunOffset;
    Attribute->NonResident.HighestVCN = (LONGLONG)-1;
    RtlCopyMemory((PCHAR)((ULONG_PTR)Attribute + NameOffset), Name, NameLength * sizeof(WCHAR));

    return NtfsAddAttributeToFile(Vcb, FileRecord, Attribute);
}

/**
* @name AddIndexRoot
* @implemented
*
* Adds an $INDEX_ROOT attribute to a given FileRecord.
*
* @param Vcb
* Pointer to an NTFS_VCB for the destination volume.
*
* @param FileRecord
* Pointer to a complete file record to add the attribute to. Caller is responsible for
* ensuring FileRecord is large enough to contain $INDEX_ROOT.
*
* @param AttributeAddress
* Pointer to the region of memory that will receive the $INDEX_ROOT attribute.
* This address must reside within FileRecord. Must be aligned to an 8-byte boundary (relative to FileRecord).
*
* @param NewIndexRoot
* Pointer to an INDEX_ROOT_ATTRIBUTE containing the index root that will be copied to the new attribute.
*
* @param RootLength
* The length of NewIndexRoot, in bytes.
*
* @param Name
* Pointer to a string of 16-bit Unicode characters naming the attribute. Most often, this will be L"$I30".
*
* @param NameLength
* The number of wide-characters in the name. L"$I30" Would use 4 here.
*
* @return
* STATUS_SUCCESS on success. STATUS_NOT_IMPLEMENTED if target address isn't at the end
* of the given file record.
*
* @remarks
* This function is intended to assist in creating new folders.
* Only adding the attribute to the end of the file record is supported; AttributeAddress must
* be of type AttributeEnd.
* It's the caller's responsibility to ensure the given file record has enough memory allocated
* for the attribute, and this memory must have been zeroed.
*/
NTSTATUS
AddIndexRoot(PNTFS_VCB Vcb,
             PFILE_RECORD_HEADER FileRecord,
             PNTFS_ATTR_RECORD AttributeAddress,
             PINDEX_ROOT_ATTRIBUTE NewIndexRoot,
             ULONG RootLength,
             PCWSTR Name,
             USHORT NameLength)
{
    ULONG AttributeLength;
    // Calculate the header length
    ULONG ResidentHeaderLength = FIELD_OFFSET(NTFS_ATTR_RECORD, Resident.Reserved) + sizeof(UCHAR);
    // Back up the file record's final ULONG (even though it doesn't matter)
    ULONG FileRecordEnd = AttributeAddress->Length;
    ULONG NameOffset;
    ULONG ValueOffset;
    ULONG BytesAvailable;

    if (AttributeAddress->Type != AttributeEnd)
    {
        DPRINT1("FIXME: Can only add $DATA attribute to the end of a file record.\n");
        return STATUS_NOT_IMPLEMENTED;
    }

    NameOffset = ResidentHeaderLength;

    // Calculate ValueOffset, which will be aligned to a 4-byte boundary
    ValueOffset = ALIGN_UP_BY(NameOffset + (sizeof(WCHAR) * NameLength), VALUE_OFFSET_ALIGNMENT);

    // Calculate length of attribute
    AttributeLength = ValueOffset + RootLength;
    AttributeLength = ALIGN_UP_BY(AttributeLength, ATTR_RECORD_ALIGNMENT);

    // Make sure the file record is large enough for the new attribute
    BytesAvailable = Vcb->NtfsInfo.BytesPerFileRecord - FileRecord->BytesInUse;
    if (BytesAvailable < AttributeLength)
    {
        DPRINT1("FIXME: Not enough room in file record for index allocation attribute!\n");
        return STATUS_NOT_IMPLEMENTED;
    }

    // Set Attribute fields
    RtlZeroMemory(AttributeAddress, AttributeLength);

    AttributeAddress->Type = AttributeIndexRoot;
    AttributeAddress->Length = AttributeLength;
    AttributeAddress->NameLength = NameLength;
    AttributeAddress->NameOffset = NameOffset;
    AttributeAddress->Instance = FileRecord->NextAttributeNumber++;

    AttributeAddress->Resident.ValueLength = RootLength;
    AttributeAddress->Resident.ValueOffset = ValueOffset;

    // Set the name
    RtlCopyMemory((PCHAR)((ULONG_PTR)AttributeAddress + NameOffset), Name, NameLength * sizeof(WCHAR));

    // Copy the index root attribute
    RtlCopyMemory((PCHAR)((ULONG_PTR)AttributeAddress + ValueOffset), NewIndexRoot, RootLength);

    // move the attribute-end and file-record-end markers to the end of the file record
    AttributeAddress = (PNTFS_ATTR_RECORD)((ULONG_PTR)AttributeAddress + AttributeAddress->Length);
    SetFileRecordEnd(FileRecord, AttributeAddress, FileRecordEnd);

    return STATUS_SUCCESS;
}

/*
 * Attribute extents
 *
 * The mapping pairs of a fragmented non-resident attribute can outgrow a file record.
 * NTFS then splits the attribute into extents: attribute records of the same type and
 * name, each in another file record, each mapping the VCNs from its LowestVCN to its
 * HighestVCN. The first one, LowestVCN 0, has the sizes; the others have none and carry
 * the first one's header otherwise. The base record's $ATTRIBUTE_LIST names every extent,
 * sorted by starting VCN. Like Windows, an attribute leaves the base record for an
 * extension record before it's split, so its extents come and go without the attributes
 * of the base record moving.
 *
 * In memory the attribute is one context: pRecord copies the first extent but with a
 * HighestVCN covering the whole attribute, and the MCB maps all of it
 * (NtfsLoadAttributeExtents). NtfsStoreAttributeExtents() writes the MCB back over them.
 */

typedef struct _NTFS_EXTENT
{
    ULONGLONG Index;                /* The record that holds it */
    USHORT Instance;
    ULONGLONG LowestVcn;
    PFILE_RECORD_HEADER Record;     /* Its record, read in */
    BOOLEAN OwnRecord;              /* Record is a buffer of its own */
    ULONGLONG NewLowestVcn;         /* What it maps after the store, nothing if equal */
    ULONGLONG NewEndVcn;
} NTFS_EXTENT, *PNTFS_EXTENT;

static
NTSTATUS
NtfsResizeAttributeRecord(PNTFS_VCB Vcb,
                          PNTFS_ATTR_CONTEXT AttrContext,
                          ULONG AttrOffset,
                          PFILE_RECORD_HEADER FileRecord,
                          ULONG NewLength);

static
NTSTATUS
NtfsStoreMappingPairsEx(PNTFS_VCB Vcb,
                        PNTFS_ATTR_CONTEXT AttrContext,
                        ULONG AttrOffset,
                        PFILE_RECORD_HEADER FileRecord,
                        PFILE_RECORD_HEADER BaseRecord,
                        ULONGLONG VcnCount,
                        PBOOLEAN Written);

static
NTSTATUS
NtfsDecodeMappingPairs(PUCHAR DataRun,
                       PUCHAR DataRunEnd,
                       PLARGE_MCB DataRunsMCB,
                       PULONGLONG pNextVBN);

static
BOOLEAN
NtfsAttributeCanHaveExtents(PNTFS_ATTR_CONTEXT Context)
{
    PNTFS_ATTR_RECORD Attribute = Context->pRecord;

    /* The list itself can't be listed, and $MFT's data maps the MFT records the
     * extents would be read from */
    return Attribute->IsNonResident &&
           Attribute->Type != AttributeAttributeList &&
           !((Context->FileMFTIndex & NTFS_MFT_MASK) == NTFS_FILE_MFT &&
             Attribute->Type == AttributeData && Attribute->NameLength == 0);
}

/* The offset of the attribute Type with this Instance in Record, 0 if it has none */
static
ULONG
NtfsFindAttributeInstance(PFILE_RECORD_HEADER Record,
                          ULONG Type,
                          USHORT Instance)
{
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Record->AttributeOffset);
    PNTFS_ATTR_RECORD End = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Record->BytesInUse);

    while (Attribute < End && Attribute->Type != AttributeEnd && Attribute->Length != 0)
    {
        if (Attribute->Type == Type && Attribute->Instance == Instance)
            return (ULONG)((ULONG_PTR)Attribute - (ULONG_PTR)Record);

        Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Attribute + Attribute->Length);
    }

    return 0;
}

/**
* @name NtfsGetLaterExtents
*
* Collects, from the $ATTRIBUTE_LIST of BaseRecord, the extents of the attribute First is
* the first extent of, but that one, in VCN order.
*
* @param Extents
* Receives a pool array (TAG_NTFS), NULL when there are none.
*/
static
NTSTATUS
NtfsGetLaterExtents(PNTFS_VCB Vcb,
                    PFILE_RECORD_HEADER BaseRecord,
                    PNTFS_ATTR_RECORD First,
                    PNTFS_EXTENT *Extents,
                    PULONG Count)
{
    PNTFS_ATTRIBUTE_LIST_ITEM List;
    ULONG Length, Offset, Pass, Found = 0;
    NTSTATUS Status;

    *Extents = NULL;
    *Count = 0;

    if (!NtfsRecordHasAttributeList(BaseRecord))
        return STATUS_SUCCESS;

    Status = NtfsReadAttributeList(Vcb, BaseRecord, &List, &Length);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Count them, then fill them in */
    for (Pass = 0; Pass < 2 && NT_SUCCESS(Status); Pass++)
    {
        ULONGLONG LastVcn = 0;

        Found = 0;
        for (Offset = 0; Offset + NTFS_LIST_ENTRY_NAME_OFFSET <= Length; )
        {
            PNTFS_ATTRIBUTE_LIST_ITEM Item = (PNTFS_ATTRIBUTE_LIST_ITEM)((ULONG_PTR)List + Offset);

            if (Item->Length < NTFS_LIST_ENTRY_NAME_OFFSET || Offset + Item->Length > Length ||
                Item->NameOffset + Item->NameLength * sizeof(WCHAR) > Item->Length)
            {
                Status = STATUS_FILE_CORRUPT_ERROR;
                break;
            }
            Offset += Item->Length;

            if (Item->Type != First->Type || Item->NameLength != First->NameLength ||
                Item->StartingVCN == 0 ||
                RtlCompareMemory((PUCHAR)Item + Item->NameOffset,
                                 (PUCHAR)First + First->NameOffset,
                                 First->NameLength * sizeof(WCHAR)) != First->NameLength * sizeof(WCHAR))
            {
                continue;
            }

            /* The list is sorted: each extent starts past the one before */
            if (Item->StartingVCN <= LastVcn)
            {
                Status = STATUS_FILE_CORRUPT_ERROR;
                break;
            }
            LastVcn = Item->StartingVCN;

            if (*Extents != NULL)
            {
                (*Extents)[Found].Index = Item->MFTIndex & NTFS_MFT_MASK;
                (*Extents)[Found].Instance = Item->Instance;
                (*Extents)[Found].LowestVcn = Item->StartingVCN;
            }
            Found++;
        }

        if (NT_SUCCESS(Status) && Pass == 0)
        {
            if (Found == 0)
                break;

            *Extents = ExAllocatePoolWithTag(NonPagedPool, Found * sizeof(NTFS_EXTENT), TAG_NTFS);
            if (*Extents == NULL)
                Status = STATUS_INSUFFICIENT_RESOURCES;
            else
                RtlZeroMemory(*Extents, Found * sizeof(NTFS_EXTENT));
        }
    }

    ExFreePoolWithTag(List, TAG_NTFS);

    if (!NT_SUCCESS(Status) && *Extents != NULL)
    {
        ExFreePoolWithTag(*Extents, TAG_NTFS);
        *Extents = NULL;
    }
    else
    {
        *Count = Found;
    }

    return Status;
}

/**
* @name NtfsLoadAttributeExtents
* @implemented
*
* Completes the context of an attribute found through its base record when it's split into
* extents: the runs of every extent go into its MCB, and pRecord's HighestVCN covers them
* all.
*
* @return
* STATUS_SUCCESS, also when the attribute has no other extents; STATUS_FILE_CORRUPT_ERROR
* if they don't map its VCNs in order and without gaps.
*/
NTSTATUS
NtfsLoadAttributeExtents(PNTFS_VCB Vcb,
                         PFILE_RECORD_HEADER BaseRecord,
                         PNTFS_ATTR_CONTEXT Context)
{
    PNTFS_ATTR_RECORD First = Context->pRecord;
    PFILE_RECORD_HEADER Record = NULL;
    PNTFS_EXTENT Extents;
    ULONGLONG NextVcn, TotalVcns;
    ULONG Count, i;
    NTSTATUS Status;

    if (!First->IsNonResident || First->NonResident.LowestVCN != 0 || Context->FirstExtentEnd != 0)
        return STATUS_SUCCESS;

    NextVcn = First->NonResident.HighestVCN + 1;
    TotalVcns = First->NonResident.AllocatedSize / Vcb->NtfsInfo.BytesPerCluster;
    if (NextVcn >= TotalVcns)
        return STATUS_SUCCESS;

    Status = NtfsGetLaterExtents(Vcb, BaseRecord, First, &Extents, &Count);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Count == 0)
        return STATUS_FILE_CORRUPT_ERROR;

    Record = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (Record == NULL)
        Status = STATUS_INSUFFICIENT_RESOURCES;

    for (i = 0; NT_SUCCESS(Status) && i < Count; i++)
    {
        PFILE_RECORD_HEADER Holder = BaseRecord;
        PNTFS_ATTR_RECORD Extent;
        ULONG Offset;

        if (Extents[i].LowestVcn != NextVcn)
        {
            DPRINT("Extent of record %I64u starts at VCN %I64u, %I64u expected\n",
                   BaseRecord->MFTRecordNumber, Extents[i].LowestVcn, NextVcn);
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }

        if (Extents[i].Index != BaseRecord->MFTRecordNumber)
        {
            Status = NtfsReadExtensionRecord(Vcb, BaseRecord, Extents[i].Index, Record);
            if (!NT_SUCCESS(Status))
                break;
            Holder = Record;
        }

        Offset = NtfsFindAttributeInstance(Holder, First->Type, Extents[i].Instance);
        Extent = (PNTFS_ATTR_RECORD)((ULONG_PTR)Holder + Offset);
        if (Offset == 0 || !Extent->IsNonResident ||
            Extent->NonResident.LowestVCN != NextVcn ||
            Extent->NonResident.HighestVCN < (LONGLONG)NextVcn ||
            Extent->NonResident.MappingPairsOffset >= Extent->Length)
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }

        Status = NtfsDecodeMappingPairs((PUCHAR)Extent + Extent->NonResident.MappingPairsOffset,
                                        (PUCHAR)Extent + Extent->Length,
                                        &Context->DataRunsMCB,
                                        &NextVcn);
        if (NT_SUCCESS(Status) && NextVcn != (ULONGLONG)Extent->NonResident.HighestVCN + 1)
            Status = STATUS_FILE_CORRUPT_ERROR;
    }

    if (NT_SUCCESS(Status) && NextVcn != TotalVcns)
        Status = STATUS_FILE_CORRUPT_ERROR;

    if (NT_SUCCESS(Status))
    {
        Context->FirstExtentEnd = First->NonResident.HighestVCN + 1;
        First->NonResident.HighestVCN = NextVcn - 1;
    }

    if (Record != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Record);
    ExFreePoolWithTag(Extents, TAG_NTFS);

    return Status;
}

/**
* @name NtfsEncodeMappingPairs
*
* Encodes the runs of an MCB from StartVcn up to EndVcn, as many whole runs as fit in
* MaxSize bytes with the terminator. A hole the MCB doesn't reach is encoded as one.
*
* @param Reached
* Receives the VCN after the last run encoded: EndVcn when they all fit.
*/
static
VOID
NtfsEncodeMappingPairs(PLARGE_MCB Mcb,
                       ULONGLONG StartVcn,
                       ULONGLONG EndVcn,
                       PUCHAR Buffer,
                       ULONG MaxSize,
                       PULONG Used,
                       PULONGLONG Reached)
{
    ULONGLONG Vcn = StartVcn;
    LONGLONG LastLcn = 0;
    ULONG Offset = 0;

    ASSERT(MaxSize != 0);

    while (Vcn < EndVcn)
    {
        LONGLONG Lcn, Count, Delta = 0;
        UCHAR LengthSize, OffsetSize = 0;

        if (!FsRtlLookupLargeMcbEntry(Mcb, Vcn, &Lcn, &Count, NULL, NULL, NULL))
        {
            Lcn = -1;
            Count = EndVcn - Vcn;
        }
        ASSERT(Count > 0);
        Count = (LONGLONG)min((ULONGLONG)Count, EndVcn - Vcn);

        LengthSize = GetPackedByteCount(Count, TRUE);
        if (Lcn != -1)
        {
            Delta = Lcn - LastLcn;
            OffsetSize = GetPackedByteCount(Delta, TRUE);
        }

        /* The run, and the terminator after it */
        if (Offset + 1 + LengthSize + OffsetSize + 1 > MaxSize)
            break;

        Buffer[Offset++] = (OffsetSize << 4) | LengthSize;
        RtlCopyMemory(Buffer + Offset, &Count, LengthSize);
        Offset += LengthSize;
        RtlCopyMemory(Buffer + Offset, &Delta, OffsetSize);
        Offset += OffsetSize;

        if (Lcn != -1)
            LastLcn = Lcn;
        Vcn += Count;
    }

    Buffer[Offset++] = 0;
    *Used = Offset;
    *Reached = Vcn;
}

/* The bytes of mapping pairs the attribute at Offset in Record can grow to, the record
 * otherwise left as it is */
static
ULONG
NtfsRoomForRuns(PNTFS_VCB Vcb,
                PFILE_RECORD_HEADER Record,
                ULONG Offset)
{
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Offset);
    ULONG Room = ALIGN_DOWN_BY(Vcb->NtfsInfo.BytesPerFileRecord - Record->BytesInUse + Attribute->Length,
                               ATTR_RECORD_ALIGNMENT);

    return Room > Attribute->NonResident.MappingPairsOffset ? Room - Attribute->NonResident.MappingPairsOffset : 0;
}

/**
* @name NtfsResizeRecordAttribute
*
* Gives the attribute at AttrOffset in a file record a new length in place, moving the
* attributes behind it. The bytes it grows by are left for the caller to fill.
*/
static
NTSTATUS
NtfsResizeRecordAttribute(PNTFS_VCB Vcb,
                          PFILE_RECORD_HEADER FileRecord,
                          ULONG AttrOffset,
                          ULONG NewLength)
{
    PNTFS_ATTR_RECORD Destination = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + AttrOffset);
    ULONG OldLength = Destination->Length;
    PNTFS_ATTR_RECORD Next = (PNTFS_ATTR_RECORD)((ULONG_PTR)Destination + OldLength);

    ASSERT(NewLength % ATTR_RECORD_ALIGNMENT == 0);

    if (NewLength == OldLength)
        return STATUS_SUCCESS;

    if (NewLength > OldLength && FileRecord->BytesInUse + (NewLength - OldLength) > Vcb->NtfsInfo.BytesPerFileRecord)
        return STATUS_DISK_FULL;

    if (Next->Type != AttributeEnd)
    {
        PNTFS_ATTR_RECORD Final = MoveAttributes(Vcb, Next, AttrOffset + OldLength, (ULONG_PTR)Destination + NewLength);
        SetFileRecordEnd(FileRecord, Final, FILE_RECORD_END);
    }
    else
    {
        SetFileRecordEnd(FileRecord, (PNTFS_ATTR_RECORD)((ULONG_PTR)Destination + NewLength), FILE_RECORD_END);
    }

    Destination->Length = NewLength;

    return STATUS_SUCCESS;
}

/* Gives the attribute at Offset in Record the runs of Mcb in [StartVcn, EndVcn) */
static
NTSTATUS
NtfsWriteExtentRuns(PNTFS_VCB Vcb,
                    PLARGE_MCB Mcb,
                    PFILE_RECORD_HEADER Record,
                    ULONG Offset,
                    ULONGLONG StartVcn,
                    ULONGLONG EndVcn,
                    PUCHAR Runs)
{
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Offset);
    ULONG Used;
    ULONGLONG Reached;
    NTSTATUS Status;

    NtfsEncodeMappingPairs(Mcb, StartVcn, EndVcn, Runs, Vcb->NtfsInfo.BytesPerFileRecord, &Used, &Reached);
    ASSERT(Reached == EndVcn);

    Status = NtfsResizeRecordAttribute(Vcb, Record, Offset,
                                       ALIGN_UP_BY(Attribute->NonResident.MappingPairsOffset + Used, ATTR_RECORD_ALIGNMENT));
    if (!NT_SUCCESS(Status))
        return Status;

    RtlZeroMemory((PUCHAR)Attribute + Attribute->NonResident.MappingPairsOffset,
                  Attribute->Length - Attribute->NonResident.MappingPairsOffset);
    RtlCopyMemory((PUCHAR)Attribute + Attribute->NonResident.MappingPairsOffset, Runs, Used);
    Attribute->NonResident.LowestVCN = StartVcn;
    Attribute->NonResident.HighestVCN = (LONGLONG)EndVcn - 1;

    return STATUS_SUCCESS;
}

/* Makes the attribute at Offset in Record a later extent of the attribute First is the
 * first extent of: its header, without sizes. Its own runs and VCN range follow. */
static
NTSTATUS
NtfsMakeLaterExtent(PNTFS_VCB Vcb,
                    PNTFS_ATTR_RECORD First,
                    PFILE_RECORD_HEADER Record,
                    ULONG Offset)
{
    /* First is a copy of the header: it mustn't lie in Record, which moves */
    PNTFS_ATTR_RECORD Attribute;
    USHORT Instance;
    ULONG HeaderLength = First->NonResident.MappingPairsOffset;
    NTSTATUS Status;

    Status = NtfsResizeRecordAttribute(Vcb, Record, Offset, ALIGN_UP_BY(HeaderLength + 1, ATTR_RECORD_ALIGNMENT));
    if (!NT_SUCCESS(Status))
        return Status;

    Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Offset);
    Instance = Attribute->Instance;
    RtlZeroMemory(Attribute, ALIGN_UP_BY(HeaderLength + 1, ATTR_RECORD_ALIGNMENT));
    RtlCopyMemory(Attribute, First, HeaderLength);
    Attribute->Length = ALIGN_UP_BY(HeaderLength + 1, ATTR_RECORD_ALIGNMENT);
    Attribute->Instance = Instance;
    Attribute->NonResident.AllocatedSize = 0;
    Attribute->NonResident.DataSize = 0;
    Attribute->NonResident.InitializedSize = 0;
    if (First->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE))
        Attribute->NonResident.CompressedSize = 0;

    return STATUS_SUCCESS;
}

/**
* @name NtfsStoreAttributeExtents
*
* NtfsStoreMappingPairs() for an attribute whose first extent is in an extension record:
* spreads VcnCount clusters of the runs of its MCB over its extents, keeping each where it
* is while its runs still fit, making new extents in new extension records for what is left
* and dropping the ones past the end, and rewrites the $ATTRIBUTE_LIST to match. Sets the
* first extent's HighestVCN and AllocatedSize, and the context follows.
*
* @param Holder
* The extension record holding the first extent, at AttrOffset. Changed in place.
*
* @param BaseRecord
* The base record in memory, which follows the list, or NULL to read it.
*
* @param Written
* Set once a record has been written. On a failure before that, nothing on the disk or in
* Holder and BaseRecord changed.
*
* @remarks
* Every record is written here, Holder and the base record too.
*/
static
NTSTATUS
NtfsStoreAttributeExtents(PNTFS_VCB Vcb,
                          PNTFS_ATTR_CONTEXT Context,
                          PFILE_RECORD_HEADER Holder,
                          ULONG AttrOffset,
                          PFILE_RECORD_HEADER BaseRecord,
                          ULONGLONG VcnCount,
                          PBOOLEAN Written)
{
    const ULONG RecordSize = Vcb->NtfsInfo.BytesPerFileRecord;
    PNTFS_ATTR_RECORD First = (PNTFS_ATTR_RECORD)((ULONG_PTR)Holder + AttrOffset);
    PFILE_RECORD_HEADER OwnBase = NULL, SavedHolder = NULL, SavedBase = NULL, Template = NULL;
    PNTFS_EXTENT Extents = NULL;
    PULONGLONG NewStart = NULL, NewIndices = NULL;
    PNTFS_ATTR_RECORD NewRecord;
    PUCHAR Runs = NULL;
    UCHAR HeaderBuffer[sizeof(NTFS_ATTR_RECORD) + 2 * NTFS_MAX_NAME_LENGTH + ATTR_RECORD_ALIGNMENT];
    PNTFS_ATTR_RECORD FirstHeader = (PNTFS_ATTR_RECORD)HeaderBuffer;
    ULONG Count = 0, NewCount = 0, Created = 0, MaxNew, Used, i;
    ULONGLONG NextVcn, FirstEnd, OldEnd;
    NTSTATUS Status;

    *Written = FALSE;
    ASSERT(Holder->BaseFileRecord != 0);
    ASSERT(First->IsNonResident && First->NonResident.LowestVCN == 0);

    if (BaseRecord == NULL)
    {
        OwnBase = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
        if (OwnBase == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        Status = ReadFileRecord(Vcb, Holder->BaseFileRecord & NTFS_MFT_MASK, OwnBase);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
        BaseRecord = OwnBase;
    }
    ASSERT(BaseRecord->MFTRecordNumber == (Holder->BaseFileRecord & NTFS_MFT_MASK));

    Runs = ExAllocatePoolWithTag(NonPagedPool, RecordSize, TAG_NTFS);
    SavedHolder = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    SavedBase = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    Template = NtfsCreateEmptyFileRecord(Vcb);
    if (Runs == NULL || SavedHolder == NULL || SavedBase == NULL || Template == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }
    RtlCopyMemory(SavedHolder, Holder, RecordSize);
    RtlCopyMemory(SavedBase, BaseRecord, RecordSize);

    // The extents after the first, each with its record read in
    Status = NtfsGetLaterExtents(Vcb, BaseRecord, First, &Extents, &Count);
    for (i = 0; NT_SUCCESS(Status) && i < Count; i++)
    {
        ULONG j;

        if (Extents[i].Index == Holder->MFTRecordNumber)
        {
            Extents[i].Record = Holder;
        }
        else if (Extents[i].Index == BaseRecord->MFTRecordNumber)
        {
            Extents[i].Record = BaseRecord;
        }
        else
        {
            for (j = 0; j < i && Extents[j].Index != Extents[i].Index; j++)
                ;
            if (j < i)
            {
                Extents[i].Record = Extents[j].Record;
            }
            else
            {
                Extents[i].Record = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
                if (Extents[i].Record == NULL)
                {
                    Status = STATUS_INSUFFICIENT_RESOURCES;
                    break;
                }
                Extents[i].OwnRecord = TRUE;
                Status = NtfsReadExtensionRecord(Vcb, BaseRecord, Extents[i].Index, Extents[i].Record);
            }
        }

        if (NT_SUCCESS(Status) &&
            NtfsFindAttributeInstance(Extents[i].Record, First->Type, Extents[i].Instance) == 0)
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
        }
    }
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    /* Lay the runs out. An extent keeps what it maps while that still fits, so growing
     * the attribute changes only the last ones; past that, each takes as many runs as its
     * record has room for. */
    NtfsEncodeMappingPairs(&Context->DataRunsMCB, 0, VcnCount, Runs,
                           NtfsRoomForRuns(Vcb, Holder, AttrOffset), &Used, &FirstEnd);
    OldEnd = (ULONGLONG)(First->NonResident.HighestVCN + 1);
    if (Count != 0 && OldEnd != 0 && OldEnd < FirstEnd)
        FirstEnd = OldEnd;
    if (FirstEnd == 0 && VcnCount != 0)
    {
        Status = STATUS_DISK_FULL;
        goto Cleanup;
    }

    NextVcn = FirstEnd;
    for (i = 0; i < Count; i++)
    {
        PFILE_RECORD_HEADER Record = Extents[i].Record;
        ULONG Offset = NtfsFindAttributeInstance(Record, First->Type, Extents[i].Instance);
        PNTFS_ATTR_RECORD Extent = (PNTFS_ATTR_RECORD)((ULONG_PTR)Record + Offset);
        ULONGLONG End = NextVcn;

        if (NextVcn < VcnCount)
        {
            /* Its header becomes the first extent's, which may be longer */
            ULONG Room = NtfsRoomForRuns(Vcb, Record, Offset);

            if (First->NonResident.MappingPairsOffset > Extent->NonResident.MappingPairsOffset)
                Room = (Room > First->NonResident.MappingPairsOffset - Extent->NonResident.MappingPairsOffset) ?
                       Room - (First->NonResident.MappingPairsOffset - Extent->NonResident.MappingPairsOffset) : 0;

            NtfsEncodeMappingPairs(&Context->DataRunsMCB, NextVcn, VcnCount, Runs, max(Room, 1), &Used, &End);
            OldEnd = (ULONGLONG)(Extent->NonResident.HighestVCN + 1);
            if (i + 1 < Count && Extents[i].LowestVcn == NextVcn && OldEnd > NextVcn && OldEnd < End)
                End = OldEnd;
        }

        Extents[i].NewLowestVcn = NextVcn;
        Extents[i].NewEndVcn = End;
        NextVcn = End;
    }

    /* New extents for the rest. Each holds at least a run, so there are no more of them
     * than runs left. */
    MaxNew = 0;
    if (NextVcn < VcnCount)
    {
        ULONG Room = ALIGN_DOWN_BY(RecordSize - Template->BytesInUse, ATTR_RECORD_ALIGNMENT) -
                     First->NonResident.MappingPairsOffset;
        ULONGLONG Vcn, Reached;

        for (Vcn = NextVcn; Vcn < VcnCount; Vcn = Reached, MaxNew++)
        {
            NtfsEncodeMappingPairs(&Context->DataRunsMCB, Vcn, VcnCount, Runs, Room, &Used, &Reached);

            /* An empty record holds the longest run */
            ASSERT(Reached > Vcn);
            if (Reached == Vcn)
            {
                Status = STATUS_DISK_FULL;
                goto Cleanup;
            }
        }

        NewStart = ExAllocatePoolWithTag(NonPagedPool, (MaxNew + 1) * sizeof(ULONGLONG), TAG_NTFS);
        NewIndices = ExAllocatePoolWithTag(NonPagedPool, (MaxNew + 1) * sizeof(ULONGLONG), TAG_NTFS);
        if (NewStart == NULL || NewIndices == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Cleanup;
        }

        for (Vcn = NextVcn; Vcn < VcnCount; )
        {
            NewStart[NewCount++] = Vcn;
            NtfsEncodeMappingPairs(&Context->DataRunsMCB, Vcn, VcnCount, Runs, Room, &Used, &Vcn);
        }
        NewStart[NewCount] = VcnCount;
    }

    // Change the records in memory: the first extent, then the others
    Status = NtfsWriteExtentRuns(Vcb, &Context->DataRunsMCB, Holder, AttrOffset, 0, FirstEnd, Runs);
    if (NT_SUCCESS(Status))
    {
        First = (PNTFS_ATTR_RECORD)((ULONG_PTR)Holder + AttrOffset);
        First->NonResident.AllocatedSize = VcnCount * Vcb->NtfsInfo.BytesPerCluster;
        ASSERT(First->NonResident.MappingPairsOffset <= sizeof(HeaderBuffer));
        RtlCopyMemory(FirstHeader, First, First->NonResident.MappingPairsOffset);
    }

    for (i = 0; NT_SUCCESS(Status) && i < Count; i++)
    {
        PFILE_RECORD_HEADER Record = Extents[i].Record;
        ULONG Offset = NtfsFindAttributeInstance(Record, FirstHeader->Type, Extents[i].Instance);

        if (Extents[i].NewEndVcn == Extents[i].NewLowestVcn)
        {
            NtfsRemoveAttribute(Record, Offset);
            continue;
        }

        Status = NtfsMakeLaterExtent(Vcb, FirstHeader, Record, Offset);
        if (NT_SUCCESS(Status))
        {
            Status = NtfsWriteExtentRuns(Vcb, &Context->DataRunsMCB, Record, Offset,
                                         Extents[i].NewLowestVcn, Extents[i].NewEndVcn, Runs);
        }
    }

    // The new extents, in records of their own
    for (i = 0; NT_SUCCESS(Status) && i < NewCount; i++)
    {
        PFILE_RECORD_HEADER Record = NtfsCreateEmptyFileRecord(Vcb);
        UCHAR Header[sizeof(HeaderBuffer)];
        PNTFS_ATTR_RECORD Extent = (PNTFS_ATTR_RECORD)Header;
        ULONG Offset;

        if (Record == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }

        /* An empty extent goes in first, then takes the first extent's header and its runs */
        RtlZeroMemory(Header, sizeof(Header));
        RtlCopyMemory(Header, FirstHeader, FirstHeader->NonResident.MappingPairsOffset);
        Extent->Length = ALIGN_UP_BY(FirstHeader->NonResident.MappingPairsOffset + 1, ATTR_RECORD_ALIGNMENT);
        Record->BaseFileRecord = NtfsRecordReference(BaseRecord);
        Status = NtfsInsertAttributeRecord(Vcb, Record, Extent, NULL);
        if (NT_SUCCESS(Status))
        {
            Offset = Record->AttributeOffset;
            Status = NtfsMakeLaterExtent(Vcb, FirstHeader, Record, Offset);
        }
        if (NT_SUCCESS(Status))
        {
            Status = NtfsWriteExtentRuns(Vcb, &Context->DataRunsMCB, Record, Offset,
                                         NewStart[i], NewStart[i + 1], Runs);
        }
        if (NT_SUCCESS(Status))
        {
            Status = AddNewMftEntry(Record, Vcb, &NewIndices[i], TRUE);
            if (NT_SUCCESS(Status))
                Created++;
        }

        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Record);
    }

    if (!NT_SUCCESS(Status))
    {
        /* Nothing refers to the new records yet */
        for (i = 0; i < Created; i++)
        {
            NTSTATUS FreeStatus = FreeMftEntry(Vcb, NewIndices[i]);
            if (!NT_SUCCESS(FreeStatus))
                DPRINT("Couldn't free extension record %I64u (Status %lx)\n", NewIndices[i], FreeStatus);
        }
        RtlCopyMemory(Holder, SavedHolder, RecordSize);
        RtlCopyMemory(BaseRecord, SavedBase, RecordSize);
        goto Cleanup;
    }

    // Write the records that changed, the list last, rebuilt from them
    *Written = TRUE;
    Status = UpdateFileRecord(Vcb, Holder->MFTRecordNumber, Holder);
    for (i = 0; NT_SUCCESS(Status) && i < Count; i++)
    {
        ULONG j;

        if (Extents[i].Record == Holder || Extents[i].Record == BaseRecord)
            continue;
        for (j = 0; j < i && Extents[j].Record != Extents[i].Record; j++)
            ;
        if (j == i)
            Status = UpdateFileRecord(Vcb, Extents[i].Index, Extents[i].Record);
    }
    if (NT_SUCCESS(Status))
        Status = NtfsRebuildAttributeList(Vcb, BaseRecord, NewIndices, NewCount);
    if (NT_SUCCESS(Status))
        Status = UpdateFileRecord(Vcb, BaseRecord->MFTRecordNumber, BaseRecord);

    /* The context follows what the disk has now */
    First = (PNTFS_ATTR_RECORD)((ULONG_PTR)Holder + AttrOffset);
    NewRecord = ExAllocatePoolWithTag(NonPagedPool, First->Length, TAG_NTFS);
    if (NewRecord == NULL)
    {
        NTSTATUS AllocStatus = STATUS_INSUFFICIENT_RESOURCES;

        /* The old copy stays, with the new sizes */
        Context->pRecord->NonResident.AllocatedSize = First->NonResident.AllocatedSize;
        Status = NT_SUCCESS(Status) ? AllocStatus : Status;
    }
    else
    {
        RtlCopyMemory(NewRecord, First, First->Length);
        ExFreePoolWithTag(Context->pRecord, TAG_NTFS);
        Context->pRecord = NewRecord;
    }
    Context->FirstExtentEnd = (FirstEnd < VcnCount) ? FirstEnd : 0;
    Context->pRecord->NonResident.HighestVCN = (LONGLONG)VcnCount - 1;

    if (!NT_SUCCESS(Status))
        DPRINT("Couldn't store the extents of record %I64u (Status %lx)\n", BaseRecord->MFTRecordNumber, Status);

Cleanup:
    if (Extents != NULL)
    {
        for (i = 0; i < Count; i++)
        {
            if (Extents[i].OwnRecord)
                ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Extents[i].Record);
        }
        ExFreePoolWithTag(Extents, TAG_NTFS);
    }
    if (NewStart != NULL)
        ExFreePoolWithTag(NewStart, TAG_NTFS);
    if (NewIndices != NULL)
        ExFreePoolWithTag(NewIndices, TAG_NTFS);
    if (Template != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Template);
    if (SavedBase != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, SavedBase);
    if (SavedHolder != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, SavedHolder);
    if (Runs != NULL)
        ExFreePoolWithTag(Runs, TAG_NTFS);
    if (OwnBase != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, OwnBase);

    return Status;
}

/**
* @name NtfsMoveAttributeToExtension
*
* Moves the attribute at AttrOffset in a base record, as it is, into a new extension record
* of its own, and names it in the $ATTRIBUTE_LIST, which this creates if needed. Both records
* are written, and the context follows the attribute.
*
* @param Child
* Receives the new record, from the file record lookaside list, which the caller frees.
*
* @param ChildOffset
* Receives the offset of the attribute in it.
*
* @return
* STATUS_SUCCESS, or an error with BaseRecord and the disk as they were.
*/
static
NTSTATUS
NtfsMoveAttributeToExtension(PNTFS_VCB Vcb,
                             PNTFS_ATTR_CONTEXT Context,
                             PFILE_RECORD_HEADER BaseRecord,
                             ULONG AttrOffset,
                             PFILE_RECORD_HEADER *Child,
                             PULONG ChildOffset)
{
    PNTFS_ATTR_RECORD Attribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)BaseRecord + AttrOffset);
    ULONG Type = Attribute->Type;
    PFILE_RECORD_HEADER Saved;
    ULONGLONG ChildIndex;
    USHORT Instance;
    NTSTATUS Status, UndoStatus;

    ASSERT(BaseRecord->BaseFileRecord == 0);

    Saved = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    *Child = NtfsCreateEmptyFileRecord(Vcb);
    if (Saved == NULL || *Child == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Failed;
    }

    /* It fit the base record, so it fits an empty one */
    (*Child)->BaseFileRecord = NtfsRecordReference(BaseRecord);
    Status = NtfsInsertAttributeRecord(Vcb, *Child, Attribute, &Instance);
    ASSERT(NT_SUCCESS(Status));
    if (NT_SUCCESS(Status))
        Status = AddNewMftEntry(*Child, Vcb, &ChildIndex, TRUE);
    if (!NT_SUCCESS(Status))
        goto Failed;

    RtlCopyMemory(Saved, BaseRecord, Vcb->NtfsInfo.BytesPerFileRecord);
    NtfsRemoveAttribute(BaseRecord, AttrOffset);
    Status = NtfsRebuildAttributeList(Vcb, BaseRecord, &ChildIndex, 1);
    if (NT_SUCCESS(Status))
        Status = UpdateFileRecord(Vcb, BaseRecord->MFTRecordNumber, BaseRecord);
    if (!NT_SUCCESS(Status))
    {
        RtlCopyMemory(BaseRecord, Saved, Vcb->NtfsInfo.BytesPerFileRecord);
        UndoStatus = UpdateFileRecord(Vcb, BaseRecord->MFTRecordNumber, BaseRecord);
        if (NT_SUCCESS(UndoStatus))
            UndoStatus = FreeMftEntry(Vcb, ChildIndex);
        if (!NT_SUCCESS(UndoStatus))
            DPRINT("Couldn't undo moving an attribute of record %I64u (Status %lx)\n", BaseRecord->MFTRecordNumber, UndoStatus);
        goto Failed;
    }

    Context->FileMFTIndex = ChildIndex;
    Context->pRecord->Instance = Instance;
    *ChildOffset = NtfsFindAttributeInstance(*Child, Type, Instance);
    ASSERT(*ChildOffset != 0);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Saved);
    return STATUS_SUCCESS;

Failed:
    if (*Child != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, *Child);
    *Child = NULL;
    if (Saved != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Saved);
    return Status;
}

/**
* @name AddRun
* @implemented
*
* Adds a run of allocated clusters to a non-resident attribute.
*
* @param Vcb
* Pointer to an NTFS_VCB for the destination volume.
*
* @param AttrContext
* Pointer to an NTFS_ATTR_CONTEXT describing the destination attribute.
*
* @param AttrOffset
* Byte offset of the destination attribute relative to its file record.
*
* @param FileRecord
* Pointer to a complete copy of the file record containing the destination attribute, or of
* the base record of its file. Must be at least Vcb->NtfsInfo.BytesPerFileRecord bytes long.
*
* @param NextAssignedCluster
* Logical cluster number of the start of the data run being added.
*
* @param RunLength
* How many clusters are in the data run being added. Can't be 0.
*
* @return
* STATUS_SUCCESS on success. STATUS_INSUFFICIENT_RESOURCES if an allocation fails,
* STATUS_DISK_FULL if no file record can take the runs, or an I/O error.
*
* @remarks
* Clusters should have been allocated previously with NtfsAllocateClusters(). When the
* runs no longer fit the base record, the attribute moves to an extension record, and
* when they don't fit that either it's split into extents: the context then names another
* record than FileRecord, which follows if it's the base record.
*/
NTSTATUS
AddRun(PNTFS_VCB Vcb,
       PNTFS_ATTR_CONTEXT AttrContext,
       ULONG AttrOffset,
       PFILE_RECORD_HEADER FileRecord,
       ULONGLONG NextAssignedCluster,
       ULONG RunLength)
{
    PFILE_RECORD_HEADER OriginalRecord = FileRecord;
    PFILE_RECORD_HEADER BaseRecord, Child = NULL, Holder;
    PFILE_RECORD_HEADER SavedRecord;
    PNTFS_ATTR_RECORD SavedAttribute;
    PNTFS_ATTR_RECORD Destination;
    ULONGLONG NextVcn;
    BOOLEAN Added = FALSE, Written = FALSE, Spread = FALSE;
    BOOLEAN MasterContext = (AttrContext == Vcb->MFTContext);
    NTSTATUS Status;

    ASSERT(AttrContext->pRecord->IsNonResident);
    ASSERT(RunLength != 0);
    Status = NtfsResolveAttributeHolder(Vcb, AttrContext, OriginalRecord, &FileRecord, &AttrOffset);
    if (!NT_SUCCESS(Status))
        return Status;
    Holder = FileRecord;

    /* A base record the caller has follows the changes to the $ATTRIBUTE_LIST */
    BaseRecord = (OriginalRecord->BaseFileRecord == 0) ? OriginalRecord : NULL;

    NextVcn = AttrContext->pRecord->NonResident.AllocatedSize / Vcb->NtfsInfo.BytesPerCluster;
    ASSERT(NextVcn == AttrContext->pRecord->NonResident.HighestVCN + 1 || NextVcn == 0);

    SavedRecord = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (SavedRecord == NULL)
    {
        NtfsReleaseAttributeHolder(Vcb, OriginalRecord, FileRecord);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    SavedAttribute = ExAllocatePoolWithTag(NonPagedPool, AttrContext->pRecord->Length, TAG_NTFS);
    if (SavedAttribute == NULL)
    {
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, SavedRecord);
        NtfsReleaseAttributeHolder(Vcb, OriginalRecord, FileRecord);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlCopyMemory(SavedRecord, FileRecord, Vcb->NtfsInfo.BytesPerFileRecord);
    RtlCopyMemory(SavedAttribute, AttrContext->pRecord, AttrContext->pRecord->Length);

    if (MasterContext)
    {
        KeEnterCriticalRegion();
        ExAcquireResourceExclusiveLite(&Vcb->MftContextResource, TRUE);
    }
    _SEH2_TRY
    {
        Added = FsRtlAddLargeMcbEntry(&AttrContext->DataRunsMCB, NextVcn, NextAssignedCluster, RunLength);
        Status = Added ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    if (NT_SUCCESS(Status))
        Status = NtfsStoreMappingPairsEx(Vcb, AttrContext, AttrOffset, FileRecord, BaseRecord, NextVcn + RunLength, &Spread);
    if (Status == STATUS_DISK_FULL && FileRecord->BaseFileRecord == 0 && NtfsAttributeCanHaveExtents(AttrContext))
    {
        /* The base record has no room for the runs. Like Windows, the attribute moves to an
         * extension record of its own, where it can be split into extents. */
        Status = NtfsMoveAttributeToExtension(Vcb, AttrContext, FileRecord, AttrOffset, &Child, &AttrOffset);
        if (NT_SUCCESS(Status))
        {
            SavedAttribute->Instance = AttrContext->pRecord->Instance;
            Holder = Child;
            Status = NtfsStoreMappingPairsEx(Vcb, AttrContext, AttrOffset, Child, FileRecord, NextVcn + RunLength, &Spread);
        }
    }
    if (NT_SUCCESS(Status))
    {
        Destination = (PNTFS_ATTR_RECORD)((PUCHAR)Holder + AttrOffset);
        if (AttrContext->pRecord->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE))
        {
            AttrContext->pRecord->NonResident.CompressedSize += (ULONGLONG)RunLength * Vcb->NtfsInfo.BytesPerCluster;
            Destination->NonResident.CompressedSize = AttrContext->pRecord->NonResident.CompressedSize;
        }
        Written = TRUE;
        Status = UpdateFileRecord(Vcb, AttrContext->FileMFTIndex & NTFS_MFT_MASK, Holder);
    }

    if (!NT_SUCCESS(Status) && (Spread || (Written && Holder != FileRecord)))
    {
        /* Records on the disk may map the run already: it stays claimed, as the context says */
        DPRINT("Couldn't add a run to record %I64u (Status %lx)\n", AttrContext->FileMFTIndex, Status);
        ASSERT(AttrContext->pRecord->NonResident.AllocatedSize > NextVcn * Vcb->NtfsInfo.BytesPerCluster);
        goto Cleanup;
    }
    if (!NT_SUCCESS(Status) && Written)
    {
        NTSTATUS RollbackStatus = UpdateFileRecord(Vcb, AttrContext->FileMFTIndex, SavedRecord);

        if (!NT_SUCCESS(RollbackStatus))
        {
            /* Keep the allocation claimed if the disk may still refer to it. */
            DPRINT1("Couldn't restore attribute allocation (Status %lx)\n", RollbackStatus);
            goto Cleanup;
        }
    }
    if (!NT_SUCCESS(Status))
    {
        if (Added)
            FsRtlTruncateLargeMcb(&AttrContext->DataRunsMCB, NextVcn);
        /* A base record the attribute left stays as the disk has it now */
        if (Holder == FileRecord)
            RtlCopyMemory(FileRecord, SavedRecord, Vcb->NtfsInfo.BytesPerFileRecord);
        ExFreePoolWithTag(AttrContext->pRecord, TAG_NTFS);
        AttrContext->pRecord = SavedAttribute;
        SavedAttribute = NULL;
    }
Cleanup:
    if (MasterContext)
    {
        ExReleaseResourceLite(&Vcb->MftContextResource);
        KeLeaveCriticalRegion();
    }
    if (SavedAttribute != NULL)
        ExFreePoolWithTag(SavedAttribute, TAG_NTFS);
    if (Child != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Child);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, SavedRecord);
    NtfsReleaseAttributeHolder(Vcb, OriginalRecord, FileRecord);
    return Status;
}

/**
* @name AddStandardInformation
* @implemented
*
* Adds a $STANDARD_INFORMATION attribute to a given FileRecord.
*
* @param FileRecord
* Pointer to a complete file record to add the attribute to. Caller is responsible for
* ensuring FileRecord is large enough to contain $STANDARD_INFORMATION.
*
* @param AttributeAddress
* Pointer to the region of memory that will receive the $STANDARD_INFORMATION attribute.
* This address must reside within FileRecord. Must be aligned to an 8-byte boundary (relative to FileRecord).
*
* @param FileAttributes
* The FILE_ATTRIBUTE_* flags the file starts with.
*
* @return
* STATUS_SUCCESS on success. STATUS_NOT_IMPLEMENTED if target address isn't at the end
* of the given file record.
*
* @remarks
* Only adding the attribute to the end of the file record is supported; AttributeAddress must
* be of type AttributeEnd.
* As it's implemented, this function is only intended to assist in creating new file records. It
* could be made more general-purpose by considering file records with an $ATTRIBUTE_LIST.
* It's the caller's responsibility to ensure the given file record has enough memory allocated
* for the attribute.
*/
NTSTATUS
AddStandardInformation(PFILE_RECORD_HEADER FileRecord,
                       PNTFS_ATTR_RECORD AttributeAddress,
                       ULONG FileAttributes)
{
    ULONG ResidentHeaderLength = FIELD_OFFSET(NTFS_ATTR_RECORD, Resident.Reserved) + sizeof(UCHAR);
    PSTANDARD_INFORMATION StandardInfo = (PSTANDARD_INFORMATION)((LONG_PTR)AttributeAddress + ResidentHeaderLength);
    LARGE_INTEGER SystemTime;
    ULONG FileRecordEnd = AttributeAddress->Length;

    if (AttributeAddress->Type != AttributeEnd)
    {
        DPRINT1("FIXME: Can only add $STANDARD_INFORMATION attribute to the end of a file record.\n");
        return STATUS_NOT_IMPLEMENTED;
    }

    AttributeAddress->Type = AttributeStandardInformation;
    AttributeAddress->Length = sizeof(STANDARD_INFORMATION) + ResidentHeaderLength;
    AttributeAddress->Length = ALIGN_UP_BY(AttributeAddress->Length, ATTR_RECORD_ALIGNMENT);
    AttributeAddress->Resident.ValueLength = sizeof(STANDARD_INFORMATION);
    AttributeAddress->Resident.ValueOffset = ResidentHeaderLength;
    AttributeAddress->Instance = FileRecord->NextAttributeNumber++;

    RtlZeroMemory(StandardInfo, sizeof(STANDARD_INFORMATION));

    // set dates and times
    KeQuerySystemTime(&SystemTime);
    StandardInfo->CreationTime = SystemTime.QuadPart;
    StandardInfo->ChangeTime = SystemTime.QuadPart;
    StandardInfo->LastWriteTime = SystemTime.QuadPart;
    StandardInfo->LastAccessTime = SystemTime.QuadPart;
    StandardInfo->FileAttribute = FileAttributes;

    // move the attribute-end and file-record-end markers to the end of the file record
    AttributeAddress = (PNTFS_ATTR_RECORD)((ULONG_PTR)AttributeAddress + AttributeAddress->Length);
    SetFileRecordEnd(FileRecord, AttributeAddress, FileRecordEnd);

    return STATUS_SUCCESS;
}

/* Adds the runs of one attribute record to an MCB, from VCN *pNextVBN on. On failure the
 * MCB may have some of them. */
static
NTSTATUS
NtfsDecodeMappingPairs(PUCHAR DataRun,
                       PUCHAR DataRunEnd,
                       PLARGE_MCB DataRunsMCB,
                       PULONGLONG pNextVBN)
{
    LONGLONG  DataRunOffset;
    ULONGLONG DataRunLength;
    LONGLONG  DataRunStartLCN;
    ULONGLONG LastLCN = 0;
    BOOLEAN   IsSparse;

    while (TRUE)
    {
        // The header, the run it describes and the terminator must all be in the buffer
        if (DataRun >= DataRunEnd ||
            (*DataRun != 0 &&
             ((*DataRun & 0xF) == 0 || (*DataRun & 0xF) > sizeof(ULONGLONG) ||
              (*DataRun >> 4) > sizeof(LONGLONG) ||
              DataRunEnd - DataRun <= 1 + (*DataRun & 0xF) + (*DataRun >> 4))))
        {
            DPRINT1("Data runs reach past the end of the attribute\n");
            return STATUS_FILE_CORRUPT_ERROR;
        }

        if (*DataRun == 0)
            break;

        DataRun = DecodeRun(DataRun, &DataRunOffset, &DataRunLength, &IsSparse);

        if (DataRunLength == 0 ||
            DataRunLength > MAXLONGLONG - *pNextVBN ||
            (!IsSparse &&
             ((DataRunOffset < 0 && LastLCN < (ULONGLONG)(-(DataRunOffset + 1)) + 1) ||
              (DataRunOffset >= 0 && LastLCN > MAXLONGLONG - DataRunOffset))))
        {
            return STATUS_FILE_CORRUPT_ERROR;
        }

        if (!IsSparse)
        {
            // Normal data run.
            DataRunStartLCN = LastLCN + DataRunOffset;
            if (DataRunLength - 1 > MAXLONGLONG - DataRunStartLCN)
                return STATUS_FILE_CORRUPT_ERROR;
            LastLCN = DataRunStartLCN;

            _SEH2_TRY{
                if (!FsRtlAddLargeMcbEntry(DataRunsMCB,
                                           *pNextVBN,
                                           DataRunStartLCN,
                                           DataRunLength))
                {
                    ExRaiseStatus(STATUS_UNSUCCESSFUL);
                }
            } _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER) {
                _SEH2_YIELD(return _SEH2_GetExceptionCode());
            } _SEH2_END;

        }

        *pNextVBN += DataRunLength;
    }

    return STATUS_SUCCESS;
}

/**
* @name ConvertDataRunsToLargeMCB
* @implemented
*
* Converts binary data runs to a map control block.
*
* @param DataRun
* Pointer to the run data
*
* @param DataRunEnd
* End of the buffer holding the run data, normally the end of the attribute
* record. The runs and their terminator must lie entirely before it.
*
* @param DataRunsMCB
* Pointer to an unitialized LARGE_MCB structure.
*
* @return
* STATUS_SUCCESS on success, STATUS_INSUFFICIENT_RESOURCES or STATUS_UNSUCCESSFUL if we fail to
* initialize the mcb or add an entry. STATUS_FILE_CORRUPT_ERROR if the runs reach past
* DataRunEnd.
*
* @remarks
* Initializes the LARGE_MCB pointed to by DataRunsMCB. If this function succeeds, you
* need to call FsRtlUninitializeLargeMcb() when you're done with DataRunsMCB. This
* function will ensure the LargeMCB has been unitialized in case of failure.
*
*/
NTSTATUS
ConvertDataRunsToLargeMCB(PUCHAR DataRun,
                          PUCHAR DataRunEnd,
                          PLARGE_MCB DataRunsMCB,
                          PULONGLONG pNextVBN)
{
    NTSTATUS Status;

    // Initialize the MCB, potentially catch an exception
    _SEH2_TRY{
        FsRtlInitializeLargeMcb(DataRunsMCB, NonPagedPool);
    } _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER) {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    } _SEH2_END;

    Status = NtfsDecodeMappingPairs(DataRun, DataRunEnd, DataRunsMCB, pNextVBN);
    if (!NT_SUCCESS(Status))
        FsRtlUninitializeLargeMcb(DataRunsMCB);

    return Status;
}

/**
* @name ConvertLargeMCBToDataRuns
* @implemented
*
* Converts a map control block to a series of encoded data runs (used by non-resident attributes).
*
* @param DataRunsMCB
* Pointer to a LARGE_MCB structure describing the data runs.
*
* @param VcnCount
* Number of VCNs the runs must describe, HighestVCN + 1. A hole the MCB doesn't
* reach, at the end of a sparse stream, is encoded up to this point.
*
* @param RunBuffer
* Pointer to the buffer that will receive the encoded data runs.
*
* @param MaxBufferSize
* Size of RunBuffer, in bytes.
*
* @param UsedBufferSize
* Pointer to a ULONG that will receive the size of the data runs in bytes. Can't be NULL.
*
* @return
* STATUS_SUCCESS on success, STATUS_BUFFER_TOO_SMALL if RunBuffer is too small to contain the
* complete output.
*
*/
NTSTATUS
ConvertLargeMCBToDataRuns(PLARGE_MCB DataRunsMCB,
                          ULONGLONG VcnCount,
                          PUCHAR RunBuffer,
                          ULONG MaxBufferSize,
                          PULONG UsedBufferSize)
{
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG RunBufferOffset = 0;
    LONGLONG  DataRunOffset = 0;
    ULONGLONG LastLCN = 0;
    ULONGLONG NextVcn = 0;
    LONGLONG Vbn, Lbn, Count;
    ULONG i;
    BOOLEAN Tail = FALSE;


    DPRINT("\t[Vbn, Lbn, Count]\n");

    if (MaxBufferSize == 0)
    {
        *UsedBufferSize = 0;
        return STATUS_BUFFER_TOO_SMALL;
    }

    // Encode only the requested VCN range, including any trailing hole.
    for (i = 0; NextVcn < VcnCount; i++)
    {
        UCHAR DataRunOffsetSize = 0;
        UCHAR DataRunLengthSize = 0;
        UCHAR ControlByte = 0;

        if (!FsRtlGetNextLargeMcbEntry(DataRunsMCB, i, &Vbn, &Lbn, &Count))
        {
            if (NextVcn >= VcnCount)
                break;

            /* The MCB only knows mapped clusters, so a hole at the end isn't in it */
            Vbn = NextVcn;
            Lbn = -1;
            Count = VcnCount - NextVcn;
            Tail = TRUE;
        }
        else if (Vbn > (LONGLONG)NextVcn)
        {
            /* FsRtl reports a hole between two runs as a run with no LBN, but encode one
             * that isn't reported the same way; the next entry comes round again */
            Count = Vbn - NextVcn;
            Vbn = NextVcn;
            Lbn = -1;
            i--;
        }

        ASSERT((ULONGLONG)Vbn == NextVcn && Count > 0);
        Count = (LONGLONG)min((ULONGLONG)Count, VcnCount - NextVcn);

        // [vbn, lbn, count]
        DPRINT("\t[%I64d, %I64d,%I64d]\n", Vbn, Lbn, Count);

        // determine how to represent DataRunLengthSize with the minimum number of bytes
        DPRINT("Determining how many bytes needed to represent %I64x\n", Count);
        DataRunLengthSize = GetPackedByteCount(Count, TRUE);
        DPRINT("%d bytes needed.\n", DataRunLengthSize);

        /* A sparse run has no offset, and the next real run is relative to the last real one */
        if (Lbn != -1)
        {
            DataRunOffset = Lbn - LastLCN;
            LastLCN = Lbn;

            // now we need to determine how to represent DataRunOffset with the minimum number of bytes
            DPRINT("Determining how many bytes needed to represent %I64x\n", DataRunOffset);
            DataRunOffsetSize = GetPackedByteCount(DataRunOffset, TRUE);
            DPRINT("%d bytes needed.\n", DataRunOffsetSize);
        }

        // ensure the next data run + end marker would be <= Max buffer size
        if (RunBufferOffset + 2 + DataRunLengthSize + DataRunOffsetSize > MaxBufferSize)
        {
            Status = STATUS_BUFFER_TOO_SMALL;
            DPRINT1("FIXME: Ran out of room in buffer for data runs!\n");
            break;
        }

        // pack and copy the control byte
        ControlByte = (DataRunOffsetSize << 4) + DataRunLengthSize;
        RunBuffer[RunBufferOffset++] = ControlByte;

        // copy DataRunLength
        RtlCopyMemory(RunBuffer + RunBufferOffset, &Count, DataRunLengthSize);
        RunBufferOffset += DataRunLengthSize;

        // copy DataRunOffset
        RtlCopyMemory(RunBuffer + RunBufferOffset, &DataRunOffset, DataRunOffsetSize);
        RunBufferOffset += DataRunOffsetSize;

        NextVcn = Vbn + Count;

        if (Tail)
            break;
    }

    // End of data runs
    RunBuffer[RunBufferOffset++] = 0;

    *UsedBufferSize = RunBufferOffset;
    DPRINT("New Size of DataRuns: %ld\n", *UsedBufferSize);

    return Status;
}

PUCHAR
DecodeRun(PUCHAR DataRun,
          LONGLONG *DataRunOffset,
          ULONGLONG *DataRunLength,
          PBOOLEAN IsSparse)
{
    UCHAR DataRunOffsetSize;
    UCHAR DataRunLengthSize;
    CHAR i;

    DataRunOffsetSize = (*DataRun >> 4) & 0xF;
    DataRunLengthSize = *DataRun & 0xF;
    *DataRunOffset = 0;
    *DataRunLength = 0;
    *IsSparse = (DataRunOffsetSize == 0);
    DataRun++;
    for (i = 0; i < DataRunLengthSize; i++)
    {
        *DataRunLength += ((ULONG64)*DataRun) << (i * 8);
        DataRun++;
    }

    /* NTFS 3+ sparse files have no offset at all. This must be reported
     * apart from the offset: it is a signed delta, and a real run one
     * cluster below the previous one decodes to -1 too. */
    if (!*IsSparse)
    {
        for (i = 0; i < DataRunOffsetSize - 1; i++)
        {
            *DataRunOffset += ((ULONG64)*DataRun) << (i * 8);
            DataRun++;
        }
        /* The last byte contains sign so we must process it different way. */
        *DataRunOffset = ((LONG64)(CHAR)(*(DataRun++)) << (i * 8)) + *DataRunOffset;
    }

    DPRINT("DataRunOffsetSize: %x\n", DataRunOffsetSize);
    DPRINT("DataRunLengthSize: %x\n", DataRunLengthSize);
    DPRINT("DataRunOffset: %x\n", *DataRunOffset);
    DPRINT("DataRunLength: %x\n", *DataRunLength);

    return DataRun;
}

BOOLEAN
FindRun(PNTFS_ATTR_RECORD NresAttr,
        ULONGLONG vcn,
        PULONGLONG lcn,
        PULONGLONG count)
{
    BOOLEAN IsSparse;

    if (vcn < NresAttr->NonResident.LowestVCN || vcn > NresAttr->NonResident.HighestVCN)
        return FALSE;

    DecodeRun((PUCHAR)((ULONG_PTR)NresAttr + NresAttr->NonResident.MappingPairsOffset), (PLONGLONG)lcn, count, &IsSparse);

    return TRUE;
}

/**
* @name NtfsFreeClusterRange
*
* Returns an allocated range to the bitmap, keeping the in-memory bitmap and
* free-cluster count unchanged if its bitmap write fails.
*/
NTSTATUS
NtfsFreeClusterRange(PDEVICE_EXTENSION Vcb, ULONG FirstCluster, ULONG ClusterCount)
{
    NTSTATUS Status;

    ASSERT(ClusterCount != 0);
    ASSERT((ULONGLONG)FirstCluster + ClusterCount <= Vcb->ClusterBitmap.SizeOfBitMap);
    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&Vcb->BitmapResource, TRUE);
    RtlClearBits(&Vcb->ClusterBitmap, FirstCluster, ClusterCount);
    Status = NtfsWriteVolumeBitmap(Vcb, FirstCluster, ClusterCount);
    if (NT_SUCCESS(Status))
        Vcb->FreeClusterCount += ClusterCount;
    else
        RtlSetBits(&Vcb->ClusterBitmap, FirstCluster, ClusterCount);
    /* The range may have held logged metadata (rollbacks, moves): no
     * record may be replayed over its next owner. */
    if (NT_SUCCESS(Status))
        Status = NtfsLfsCheckpoint(Vcb->LfsWriter);
    ExReleaseResourceLite(&Vcb->BitmapResource);
    KeLeaveCriticalRegion();
    return Status;
}

/**
* @name FreeClusters
* @implemented
*
* Shrinks the allocation size of a non-resident attribute by a given number of clusters.
* Frees the clusters from the volume's $BITMAP file as well as the attribute's data runs.
*
* @param Vcb
* Pointer to an NTFS_VCB for the destination volume.
*
* @param AttrContext
* Pointer to an NTFS_ATTR_CONTEXT describing the attribute from which the clusters will be freed.
*
* @param AttrOffset
* Byte offset of the destination attribute relative to its file record.
*
* @param FileRecord
* Pointer to a complete copy of the file record containing the attribute. Must be at least
* Vcb->NtfsInfo.BytesPerFileRecord bytes long.
*
* @param ClustersToFree
* Number of clusters that should be freed from the end of the data stream. Must be no more
* Than the number of clusters assigned to the attribute (HighestVCN + 1).
*
* @return
* STATUS_SUCCESS on success. STATUS_INVALID_PARAMETER if AttrContext describes a resident attribute,
* or if the caller requested more clusters be freed than the attribute has been allocated.
* STATUS_INSUFFICIENT_RESOURCES if allocating a buffer for the data runs fails or
* if ConvertDataRunsToLargeMCB() fails.
* STATUS_BUFFER_TOO_SMALL if ConvertLargeMCBToDataRuns() fails.
*
*
*/
NTSTATUS
FreeClusters(PNTFS_VCB Vcb,
             PNTFS_ATTR_CONTEXT AttrContext,
             ULONG AttrOffset,
             PFILE_RECORD_HEADER FileRecord,
             ULONG ClustersToFree)
{
    return NtfsFreeAttributeClusters(Vcb, AttrContext, AttrOffset, FileRecord,
                                     FileRecord->BaseFileRecord == 0 ? FileRecord : NULL,
                                     ClustersToFree);
}

/* FreeClusters() for an attribute split into extents: the extents past the new end go */
static
NTSTATUS
NtfsShortenExtents(PNTFS_VCB Vcb,
                   PNTFS_ATTR_CONTEXT AttrContext,
                   ULONG AttrOffset,
                   PFILE_RECORD_HEADER FileRecord,
                   PFILE_RECORD_HEADER BaseRecord,
                   ULONGLONG NewCount,
                   ULONG Freed,
                   PBOOLEAN Written)
{
    PFILE_RECORD_HEADER Holder = FileRecord, Child = NULL, Saved;
    PNTFS_ATTR_RECORD Destination;
    NTSTATUS Status = STATUS_SUCCESS;

    *Written = FALSE;
    Saved = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (Saved == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* Its extents change without the base record's attributes moving once it's out of there */
    if (FileRecord->BaseFileRecord == 0)
    {
        ASSERT(BaseRecord == FileRecord);
        Status = NtfsMoveAttributeToExtension(Vcb, AttrContext, FileRecord, AttrOffset, &Child, &AttrOffset);
        Holder = Child;
    }

    if (NT_SUCCESS(Status))
    {
        RtlCopyMemory(Saved, Holder, Vcb->NtfsInfo.BytesPerFileRecord);
        Destination = (PNTFS_ATTR_RECORD)((PUCHAR)Holder + AttrOffset);
        Destination->NonResident.DataSize = min(Destination->NonResident.DataSize, NewCount * Vcb->NtfsInfo.BytesPerCluster);
        Destination->NonResident.InitializedSize = min(Destination->NonResident.InitializedSize, Destination->NonResident.DataSize);
        if (Destination->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE))
        {
            /* On a damaged volume it may be too small already */
            Destination->NonResident.CompressedSize -= min(Destination->NonResident.CompressedSize,
                                                           (ULONGLONG)Freed * Vcb->NtfsInfo.BytesPerCluster);
        }

        Status = NtfsStoreAttributeExtents(Vcb, AttrContext, Holder, AttrOffset, BaseRecord, NewCount, Written);
        if (!NT_SUCCESS(Status) && !*Written)
            RtlCopyMemory(Holder, Saved, Vcb->NtfsInfo.BytesPerFileRecord);
    }

    if (Child != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Child);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Saved);
    return Status;
}

/**
* @name NtfsFreeAttributeClusters
*
* FreeClusters() with the base record the caller has in memory, or NULL, which follows a
* change to the $ATTRIBUTE_LIST when the attribute is split into extents. These can make
* the attribute leave a base record FileRecord is: the context then says where it is.
*/
NTSTATUS
NtfsFreeAttributeClusters(PNTFS_VCB Vcb,
                          PNTFS_ATTR_CONTEXT AttrContext,
                          ULONG AttrOffset,
                          PFILE_RECORD_HEADER FileRecord,
                          PFILE_RECORD_HEADER BaseRecord,
                          ULONG ClustersToFree)
{
    PFILE_RECORD_HEADER WriteImage = NULL;
    PNTFS_ATTR_RECORD Destination = NULL;
    PUCHAR Runs = NULL;
    ULONG RunBytes, Freed = 0, Lowest = MAXULONG, Highest = 0;
    ULONGLONG OldCount, NewCount, Vcn;
    LONGLONG Lbn, Count;
    BOOLEAN Extents = (AttrContext->FirstExtentEnd != 0);
    /* A later extent on its own, of a file whose records go (NtfsFreeRecordClusters) */
    BOOLEAN Lone = (AttrContext->pRecord->NonResident.LowestVCN != 0);
    NTSTATUS Status;

    ASSERT(AttrContext->pRecord->IsNonResident);
    if (ClustersToFree == 0)
        return STATUS_SUCCESS;
    OldCount = AttrContext->pRecord->NonResident.HighestVCN + 1;
    ASSERT(ClustersToFree <= OldCount);
    NewCount = OldCount - ClustersToFree;
    ASSERT(!Lone || NewCount == AttrContext->pRecord->NonResident.LowestVCN);

    for (Vcn = NewCount; Vcn < OldCount; Vcn += Count)
    {
        if (!FsRtlLookupLargeMcbEntry(&AttrContext->DataRunsMCB, Vcn, &Lbn, &Count, NULL, NULL, NULL))
        {
            Lbn = -1;
            Count = OldCount - Vcn;
        }
        Count = min(Count, OldCount - Vcn);
        ASSERT(Count > 0);
        if (Lbn != -1)
        {
            Freed += (ULONG)Count;
            Lowest = min(Lowest, (ULONG)Lbn);
            Highest = max(Highest, (ULONG)(Lbn + Count - 1));
        }
    }

    if (Lone)
    {
        /* Its record is freed with it, so only the clusters need to go */
        Status = STATUS_SUCCESS;
    }
    else if (Extents)
    {
        BOOLEAN Written;

        /* The records stop mapping the clusters before they go */
        Status = NtfsShortenExtents(Vcb, AttrContext, AttrOffset, FileRecord, BaseRecord, NewCount, Freed, &Written);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    else
    {
        /* Prepare the shorter mapping before giving away any clusters. Neither
         * allocation failure nor a failed record write may leave a live mapping
         * pointing into free space. The encoder can clip the existing MCB. */
        Runs = ExAllocatePoolWithTag(NonPagedPool, Vcb->NtfsInfo.BytesPerFileRecord, TAG_NTFS);
        if (Runs == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        WriteImage = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
        if (WriteImage == NULL)
        {
            ExFreePoolWithTag(Runs, TAG_NTFS);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        Status = ConvertLargeMCBToDataRuns(&AttrContext->DataRunsMCB, NewCount, Runs,
                                           Vcb->NtfsInfo.BytesPerFileRecord, &RunBytes);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
        RtlCopyMemory(WriteImage, FileRecord, Vcb->NtfsInfo.BytesPerFileRecord);
        Destination = (PNTFS_ATTR_RECORD)((PUCHAR)WriteImage + AttrOffset);
        ASSERT(RunBytes <= Destination->Length - Destination->NonResident.MappingPairsOffset);
        RtlZeroMemory((PUCHAR)Destination + Destination->NonResident.MappingPairsOffset,
                      Destination->Length - Destination->NonResident.MappingPairsOffset);
        RtlCopyMemory((PUCHAR)Destination + Destination->NonResident.MappingPairsOffset, Runs, RunBytes);
        Destination->NonResident.HighestVCN = NewCount - 1;
        Destination->NonResident.AllocatedSize = NewCount * Vcb->NtfsInfo.BytesPerCluster;
        Destination->NonResident.DataSize = min(Destination->NonResident.DataSize, Destination->NonResident.AllocatedSize);
        Destination->NonResident.InitializedSize = min(Destination->NonResident.InitializedSize, Destination->NonResident.DataSize);

        if (Destination->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE))
        {
            /* On a damaged volume it may be too small already */
            Destination->NonResident.CompressedSize -= min(Destination->NonResident.CompressedSize,
                                                           (ULONGLONG)Freed * Vcb->NtfsInfo.BytesPerCluster);
        }

        Status = UpdateFileRecord(Vcb, AttrContext->FileMFTIndex & NTFS_MFT_MASK, WriteImage);
        if (!NT_SUCCESS(Status))
        {
            NTSTATUS RollbackStatus = UpdateFileRecord(Vcb, AttrContext->FileMFTIndex & NTFS_MFT_MASK, FileRecord);
            if (!NT_SUCCESS(RollbackStatus))
                DPRINT1("Couldn't restore allocation before free (Status %lx)\n", RollbackStatus);
            goto Cleanup;
        }
    }

    if (Freed != 0)
    {
        KeEnterCriticalRegion();
        ExAcquireResourceExclusiveLite(&Vcb->BitmapResource, TRUE);
        for (Vcn = NewCount; Vcn < OldCount; Vcn += Count)
        {
            if (!FsRtlLookupLargeMcbEntry(&AttrContext->DataRunsMCB, Vcn, &Lbn, &Count, NULL, NULL, NULL))
                break;
            Count = min(Count, OldCount - Vcn);
            if (Lbn != -1)
                RtlClearBits(&Vcb->ClusterBitmap, (ULONG)Lbn, (ULONG)Count);
        }
        Status = NtfsWriteVolumeBitmap(Vcb, Lowest, Highest - Lowest + 1);
        if (NT_SUCCESS(Status))
            Vcb->FreeClusterCount += Freed;
        else
        {
            /* The shorter record is durable. A failed bitmap write may leak
             * these clusters; it must never leave a live reference to free ones. */
            for (Vcn = NewCount; Vcn < OldCount; Vcn += Count)
            {
                if (!FsRtlLookupLargeMcbEntry(&AttrContext->DataRunsMCB, Vcn, &Lbn, &Count, NULL, NULL, NULL))
                    break;
                Count = min(Count, OldCount - Vcn);
                if (Lbn != -1)
                    RtlSetBits(&Vcb->ClusterBitmap, (ULONG)Lbn, (ULONG)Count);
            }
        }
        /* Logged images of this metadata may still target the clusters:
         * none may be replayed over a later owner's data. */
        if (NT_SUCCESS(Status) && NtfsAttributeIsMetadata(AttrContext))
            Status = NtfsLfsCheckpoint(Vcb->LfsWriter);
        ExReleaseResourceLite(&Vcb->BitmapResource);
        KeLeaveCriticalRegion();
    }

    if (AttrContext == Vcb->MFTContext)
    {
        KeEnterCriticalRegion();
        ExAcquireResourceExclusiveLite(&Vcb->MftContextResource, TRUE);
    }
    FsRtlTruncateLargeMcb(&AttrContext->DataRunsMCB, NewCount);
    if (Destination != NULL)
        RtlCopyMemory(AttrContext->pRecord, Destination, Destination->Length);
    if (AttrContext == Vcb->MFTContext)
    {
        ExReleaseResourceLite(&Vcb->MftContextResource);
        KeLeaveCriticalRegion();
    }
    if (WriteImage != NULL)
        RtlCopyMemory(FileRecord, WriteImage, Vcb->NtfsInfo.BytesPerFileRecord);
Cleanup:
    if (WriteImage != NULL)
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, WriteImage);
    if (Runs != NULL)
        ExFreePoolWithTag(Runs, TAG_NTFS);
    return Status;
}

/**
* @name NtfsResizeAttributeRecord
*
* Gives an attribute record a new length in place, moving the attributes behind it. The
* bytes it grows by are left for the caller to fill; AttrContext's copy follows.
*/
static
NTSTATUS
NtfsResizeAttributeRecord(PNTFS_VCB Vcb,
                          PNTFS_ATTR_CONTEXT AttrContext,
                          ULONG AttrOffset,
                          PFILE_RECORD_HEADER FileRecord,
                          ULONG NewLength)
{
    ULONG OldLength = ((PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + AttrOffset))->Length;
    PNTFS_ATTR_RECORD Copy;
    NTSTATUS Status;

    if (NewLength == OldLength)
        return STATUS_SUCCESS;

    Copy = ExAllocatePoolWithTag(NonPagedPool, NewLength, TAG_NTFS);
    if (Copy == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = NtfsResizeRecordAttribute(Vcb, FileRecord, AttrOffset, NewLength);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Copy, TAG_NTFS);
        return Status;
    }

    RtlZeroMemory(Copy, NewLength);
    RtlCopyMemory(Copy, AttrContext->pRecord, min(OldLength, NewLength));
    Copy->Length = NewLength;
    ExFreePoolWithTag(AttrContext->pRecord, TAG_NTFS);
    AttrContext->pRecord = Copy;

    return STATUS_SUCCESS;
}

/**
* @name NtfsStoreMappingPairs
* @implemented
*
* Writes the runs of AttrContext's MCB into the attribute, VcnCount clusters of it with any
* trailing hole, resizing the record as needed, and sets HighestVCN and AllocatedSize to
* match. The caller writes FileRecord back.
*
* @return
* STATUS_SUCCESS, or STATUS_DISK_FULL if the runs don't fit and the attribute can't be
* split into extents here: its record is a base record (AddRun moves it out first), or it's
* one that never has extents.
*
* @remarks
* An attribute that is or becomes split into extents, in an extension record, is stored by
* NtfsStoreAttributeExtents(), which writes every record it changes, the base record too.
* A caller holding the base record in memory must read it again.
*/
static
NTSTATUS
NtfsStoreMappingPairsEx(PNTFS_VCB Vcb,
                        PNTFS_ATTR_CONTEXT AttrContext,
                        ULONG AttrOffset,
                        PFILE_RECORD_HEADER FileRecord,
                        PFILE_RECORD_HEADER BaseRecord,
                        ULONGLONG VcnCount,
                        PBOOLEAN Written)
{
    PNTFS_ATTR_RECORD Destination = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + AttrOffset);
    PUCHAR RunBuffer;
    ULONG RunBufferSize;
    ULONG NewLength;
    NTSTATUS Status = STATUS_DISK_FULL;

    ASSERT(AttrContext->pRecord->IsNonResident);
    *Written = FALSE;

    if (AttrContext->FirstExtentEnd == 0)
    {
        RunBuffer = ExAllocatePoolWithTag(NonPagedPool, Vcb->NtfsInfo.BytesPerFileRecord, TAG_NTFS);
        if (RunBuffer == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        Status = ConvertLargeMCBToDataRuns(&AttrContext->DataRunsMCB, VcnCount, RunBuffer,
                                           Vcb->NtfsInfo.BytesPerFileRecord, &RunBufferSize);
        if (NT_SUCCESS(Status))
        {
            NewLength = ALIGN_UP_BY(Destination->NonResident.MappingPairsOffset + RunBufferSize, ATTR_RECORD_ALIGNMENT);
            Status = NtfsResizeAttributeRecord(Vcb, AttrContext, AttrOffset, FileRecord, NewLength);
        }
        else if (Status == STATUS_BUFFER_TOO_SMALL)
        {
            Status = STATUS_DISK_FULL;
        }

        if (NT_SUCCESS(Status))
        {
            Destination->NonResident.HighestVCN = VcnCount - 1;
            Destination->NonResident.AllocatedSize = VcnCount * Vcb->NtfsInfo.BytesPerCluster;
            RtlCopyMemory((PUCHAR)Destination + Destination->NonResident.MappingPairsOffset, RunBuffer, RunBufferSize);

            /* The copy follows the record, header and runs alike */
            RtlCopyMemory(AttrContext->pRecord, Destination, Destination->Length);
        }

        ExFreePoolWithTag(RunBuffer, TAG_NTFS);

        if (Status != STATUS_DISK_FULL)
            return Status;
    }

    /* The runs don't fit one record, or are spread over several already */
    if (FileRecord->BaseFileRecord == 0 || !NtfsAttributeCanHaveExtents(AttrContext))
        return STATUS_DISK_FULL;

    return NtfsStoreAttributeExtents(Vcb, AttrContext, FileRecord, AttrOffset, BaseRecord, VcnCount, Written);
}

/**
* @name NtfsGetAttributeRecord
*
* The record holding the attribute of AttrContext, to change it: FileRecord, at *AttrOffset,
* or, once a store moved the attribute out of the base record FileRecord, the extension
* record holding it now, read into a buffer, with *AttrOffset set to its place there.
* NtfsPutAttributeRecord() writes that one and gives it back: the caller writes FileRecord.
*/
static
NTSTATUS
NtfsGetAttributeRecord(PNTFS_VCB Vcb,
                       PNTFS_ATTR_CONTEXT AttrContext,
                       PFILE_RECORD_HEADER FileRecord,
                       PULONG AttrOffset,
                       PFILE_RECORD_HEADER *Holder)
{
    if ((AttrContext->FileMFTIndex & NTFS_MFT_MASK) == FileRecord->MFTRecordNumber)
    {
        *Holder = FileRecord;
        return STATUS_SUCCESS;
    }

    ASSERT(FileRecord->BaseFileRecord == 0);
    return NtfsResolveAttributeHolder(Vcb, AttrContext, FileRecord, Holder, AttrOffset);
}

static
NTSTATUS
NtfsPutAttributeRecord(PNTFS_VCB Vcb,
                       PFILE_RECORD_HEADER FileRecord,
                       PFILE_RECORD_HEADER Holder,
                       NTSTATUS Status)
{
    if (Holder != FileRecord)
    {
        if (NT_SUCCESS(Status))
            Status = UpdateFileRecord(Vcb, Holder->MFTRecordNumber, Holder);
        NtfsReleaseAttributeHolder(Vcb, FileRecord, Holder);
    }

    return Status;
}

/**
* @name NtfsStoreRuns
*
* NtfsStoreMappingPairs() of the attribute at AttrOffset in Holder, the record that
* NtfsGetAttributeRecord() gave for FileRecord. Runs that don't fit the base record move the
* attribute to an extension record of its own, where it can be split into extents, as AddRun
* does: both records are written then, and the context names the new one.
*/
static
NTSTATUS
NtfsStoreRuns(PNTFS_VCB Vcb,
              PNTFS_ATTR_CONTEXT AttrContext,
              ULONG AttrOffset,
              PFILE_RECORD_HEADER Holder,
              PFILE_RECORD_HEADER FileRecord,
              ULONGLONG VcnCount)
{
    PFILE_RECORD_HEADER Child;
    BOOLEAN Written;
    NTSTATUS Status;

    Status = NtfsStoreMappingPairsEx(Vcb, AttrContext, AttrOffset, Holder,
                                     (Holder != FileRecord) ? FileRecord : NULL, VcnCount, &Written);
    if (Status != STATUS_DISK_FULL || Holder->BaseFileRecord != 0 || !NtfsAttributeCanHaveExtents(AttrContext))
        return Status;

    Status = NtfsMoveAttributeToExtension(Vcb, AttrContext, Holder, AttrOffset, &Child, &AttrOffset);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtfsStoreMappingPairsEx(Vcb, AttrContext, AttrOffset, Child, Holder, VcnCount, &Written);
    if (NT_SUCCESS(Status) && !Written)
        Status = UpdateFileRecord(Vcb, AttrContext->FileMFTIndex & NTFS_MFT_MASK, Child);
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Child);

    return Status;
}

/**
* @name NtfsStoreMappingPairs
* @implemented
*
* Writes VcnCount clusters of the runs of AttrContext's MCB into the attribute; see
* NtfsStoreMappingPairsEx(). FileRecord is the record the attribute was found in, which the
* caller writes back. When the runs outgrow a base record, the attribute moves out of it into
* an extension record (see NtfsStoreRuns()): the context then names another record than
* FileRecord, and the caller commits with NtfsCommitAttributeContext(). A store on a context
* that moved already finds the attribute where it is now.
*/
NTSTATUS
NtfsStoreMappingPairs(PNTFS_VCB Vcb,
                      PNTFS_ATTR_CONTEXT AttrContext,
                      ULONG AttrOffset,
                      PFILE_RECORD_HEADER FileRecord,
                      ULONGLONG VcnCount)
{
    PFILE_RECORD_HEADER Holder;
    NTSTATUS Status;

    Status = NtfsGetAttributeRecord(Vcb, AttrContext, FileRecord, &AttrOffset, &Holder);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtfsStoreRuns(Vcb, AttrContext, AttrOffset, Holder, FileRecord, VcnCount);
    return NtfsPutAttributeRecord(Vcb, FileRecord, Holder, Status);
}

/**
* @name NtfsSetAttributeUnits
* @implemented
*
* Makes a non-resident attribute sparse (NTFS_ATTR_SPARSE) or LZNT1-compressed
* (NTFS_ATTR_COMPRESSED_LZNT1): it gets the long header that counts the clusters it really
* has, an allocation unit of 16 clusters, and its allocation rounded up to whole units with
* a hole. The caller writes FileRecord back.
*/
NTSTATUS
NtfsSetAttributeUnits(PNTFS_VCB Vcb,
                      PNTFS_ATTR_CONTEXT AttrContext,
                      ULONG AttrOffset,
                      PFILE_RECORD_HEADER FileRecord,
                      USHORT Flag)
{
    const ULONG ShortHeader = FIELD_OFFSET(NTFS_ATTR_RECORD, NonResident.CompressedSize);
    const ULONG LongHeader = sizeof(NTFS_ATTR_RECORD);
    PFILE_RECORD_HEADER Holder, Child;
    PNTFS_ATTR_RECORD Destination;
    ULONG OldLength;
    ULONGLONG Allocated = 0, Clusters;
    LONGLONG Vbn, Lbn, Count;
    ULONG i;
    NTSTATUS Status;

    ASSERT(AttrContext->pRecord->IsNonResident);
    ASSERT(Flag == NTFS_ATTR_SPARSE || Flag == NTFS_ATTR_COMPRESSED_LZNT1);

    Status = NtfsGetAttributeRecord(Vcb, AttrContext, FileRecord, &AttrOffset, &Holder);
    if (!NT_SUCCESS(Status))
        return Status;
    Destination = (PNTFS_ATTR_RECORD)((ULONG_PTR)Holder + AttrOffset);
    OldLength = Destination->Length;

    /* An attribute that has units already has the long header */
    if (!(Destination->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE)))
    {
        ASSERT(Destination->NonResident.MappingPairsOffset >= ShortHeader);

        Status = NtfsResizeAttributeRecord(Vcb, AttrContext, AttrOffset, Holder, OldLength + (LongHeader - ShortHeader));
        if (Status == STATUS_DISK_FULL && Holder->BaseFileRecord == 0 && NtfsAttributeCanHaveExtents(AttrContext))
        {
            /* A full base record: the attribute moves to an extension record of its own,
             * as when its runs outgrow it */
            ASSERT(Holder == FileRecord);
            Status = NtfsMoveAttributeToExtension(Vcb, AttrContext, Holder, AttrOffset, &Child, &AttrOffset);
            if (!NT_SUCCESS(Status))
                return Status;
            Holder = Child;
            Destination = (PNTFS_ATTR_RECORD)((ULONG_PTR)Holder + AttrOffset);
            Status = NtfsResizeAttributeRecord(Vcb, AttrContext, AttrOffset, Holder, OldLength + (LongHeader - ShortHeader));
        }
        if (Status == STATUS_DISK_FULL && Holder->BaseFileRecord != 0 && NtfsAttributeCanHaveExtents(AttrContext))
        {
            /* Its runs fill the extension record. They give way to the longer header,
             * and the store spreads them over the extents again: the MCB has them all. */
            OldLength = ALIGN_UP_BY(Destination->NonResident.MappingPairsOffset + 1, ATTR_RECORD_ALIGNMENT);
            Status = NtfsResizeAttributeRecord(Vcb, AttrContext, AttrOffset, Holder, OldLength);
            if (NT_SUCCESS(Status))
            {
                RtlZeroMemory((PUCHAR)Destination + Destination->NonResident.MappingPairsOffset,
                              OldLength - Destination->NonResident.MappingPairsOffset);
                Destination->NonResident.HighestVCN = -1;
                Status = NtfsResizeAttributeRecord(Vcb, AttrContext, AttrOffset, Holder,
                                                   OldLength + (LongHeader - ShortHeader));
            }
        }
        if (!NT_SUCCESS(Status))
            return NtfsPutAttributeRecord(Vcb, FileRecord, Holder, Status);

        /* The name and runs move behind the longer header */
        RtlMoveMemory((PUCHAR)Destination + LongHeader, (PUCHAR)Destination + ShortHeader, OldLength - ShortHeader);
        if (Destination->NameLength != 0 && Destination->NameOffset >= ShortHeader)
            Destination->NameOffset += (LongHeader - ShortHeader);
        Destination->NonResident.MappingPairsOffset += (LongHeader - ShortHeader);

        for (i = 0; FsRtlGetNextLargeMcbEntry(&AttrContext->DataRunsMCB, i, &Vbn, &Lbn, &Count); i++)
        {
            if (Lbn != -1)
                Allocated += Count;
        }
        Destination->NonResident.CompressedSize = Allocated * Vcb->NtfsInfo.BytesPerCluster;
    }

    Destination->Flags |= Flag;
    Destination->NonResident.CompressionUnit = NTFS_SPARSE_UNIT_SHIFT;
    RtlCopyMemory(AttrContext->pRecord, Destination, Destination->Length);

    Clusters = Destination->NonResident.AllocatedSize / Vcb->NtfsInfo.BytesPerCluster;
    Status = NtfsStoreRuns(Vcb, AttrContext, AttrOffset, Holder, FileRecord,
                           ALIGN_UP_BY(Clusters, NtfsSparseUnitClusters(AttrContext)));
    return NtfsPutAttributeRecord(Vcb, FileRecord, Holder, Status);
}

/**
* @name NtfsClearAttributeUnits
* @implemented
*
* Undoes NtfsSetAttributeUnits() for one flag: once neither is left, the attribute gets back
* the short header and no allocation unit. Only an attribute without clusters may lose its
* units. The caller writes FileRecord back.
*/
NTSTATUS
NtfsClearAttributeUnits(PNTFS_VCB Vcb,
                        PNTFS_ATTR_CONTEXT AttrContext,
                        ULONG AttrOffset,
                        PFILE_RECORD_HEADER FileRecord,
                        USHORT Flag)
{
    const ULONG ShortHeader = FIELD_OFFSET(NTFS_ATTR_RECORD, NonResident.CompressedSize);
    const ULONG LongHeader = sizeof(NTFS_ATTR_RECORD);
    PNTFS_ATTR_RECORD Destination = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + AttrOffset);
    ULONG OldLength = Destination->Length;

    ASSERT(AttrContext->pRecord->IsNonResident);

    Destination->Flags &= ~Flag;
    if (Destination->Flags & (NTFS_ATTR_COMPRESSION_MASK | NTFS_ATTR_SPARSE))
    {
        RtlCopyMemory(AttrContext->pRecord, Destination, Destination->Length);
        return STATUS_SUCCESS;
    }

    ASSERT(Destination->NonResident.CompressedSize == 0);

    /* The name and runs move in behind the shorter header */
    RtlMoveMemory((PUCHAR)Destination + ShortHeader, (PUCHAR)Destination + LongHeader, OldLength - LongHeader);
    if (Destination->NameLength != 0 && Destination->NameOffset >= LongHeader)
        Destination->NameOffset -= (LongHeader - ShortHeader);
    Destination->NonResident.MappingPairsOffset -= (LongHeader - ShortHeader);
    Destination->NonResident.CompressionUnit = 0;
    RtlCopyMemory(AttrContext->pRecord, Destination, OldLength - (LongHeader - ShortHeader));

    return NtfsResizeAttributeRecord(Vcb, AttrContext, AttrOffset, FileRecord, OldLength - (LongHeader - ShortHeader));
}

/**
* @name NtfsMakeAttributeSparse
* @implemented
*
* Makes a non-resident attribute sparse; see NtfsSetAttributeUnits().
*/
NTSTATUS
NtfsMakeAttributeSparse(PNTFS_VCB Vcb,
                        PNTFS_ATTR_CONTEXT AttrContext,
                        ULONG AttrOffset,
                        PFILE_RECORD_HEADER FileRecord)
{
    ASSERT(!(AttrContext->pRecord->Flags & NTFS_ATTR_COMPRESSION_MASK));

    return NtfsSetAttributeUnits(Vcb, AttrContext, AttrOffset, FileRecord, NTFS_ATTR_SPARSE);
}

/**
* @name NtfsSetMcbRun
* @implemented
*
* Changes a run of a map control block, which raises an exception if there is no memory.
*
* @param Lcn
* The first cluster of the run, or -1 to make it a hole
*/
NTSTATUS
NtfsSetMcbRun(PLARGE_MCB Mcb,
              LONGLONG Vcn,
              LONGLONG Lcn,
              LONGLONG Count)
{
    NTSTATUS Status = STATUS_SUCCESS;

    _SEH2_TRY
    {
        if (Lcn == -1)
            FsRtlRemoveLargeMcbEntry(Mcb, Vcn, Count);
        else if (!FsRtlAddLargeMcbEntry(Mcb, Vcn, Lcn, Count))
            Status = STATUS_FILE_CORRUPT_ERROR;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}

/**
* @name NtfsZeroClusters
*
* Writes zeros over clusters on the volume.
*/
static
NTSTATUS
NtfsZeroClusters(PNTFS_VCB Vcb,
                 ULONGLONG Lcn,
                 ULONGLONG Count)
{
    const ULONG ChunkSize = 64 * 1024;
    ULONGLONG Offset = Lcn * Vcb->NtfsInfo.BytesPerCluster;
    ULONGLONG End = (Lcn + Count) * Vcb->NtfsInfo.BytesPerCluster;
    PUCHAR Zeros;
    NTSTATUS Status = STATUS_SUCCESS;

    Zeros = ExAllocatePoolWithTag(NonPagedPool, ChunkSize, TAG_NTFS);
    if (Zeros == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Zeros, ChunkSize);

    for (; Offset < End && NT_SUCCESS(Status); Offset += ChunkSize)
    {
        Status = NtfsWriteDiskCached(Vcb, Offset, (ULONG)min(ChunkSize, End - Offset), Zeros);
    }

    ExFreePoolWithTag(Zeros, TAG_NTFS);

    return Status;
}

/**
* @name NtfsAllocateSparseRange
* @implemented
*
* Gives the holes of an attribute in [StartVcn, StartVcn + VcnCount) clusters, which read as
* zeros like the holes did. Holes belong to sparse attributes, but one without the flag that
* has them is filled the same way. The caller writes FileRecord back.
*/
NTSTATUS
NtfsAllocateSparseRange(PNTFS_VCB Vcb,
                        PNTFS_ATTR_CONTEXT AttrContext,
                        ULONG AttrOffset,
                        PFILE_RECORD_HEADER FileRecord,
                        ULONGLONG StartVcn,
                        ULONGLONG VcnCount)
{
    PFILE_RECORD_HEADER Holder;
    PNTFS_ATTR_RECORD Destination;
    ULONGLONG TotalVcns = AttrContext->pRecord->NonResident.HighestVCN + 1;
    ULONGLONG Vcn = StartVcn, End = StartVcn + VcnCount;
    ULONG Desired = 0;
    BOOLEAN Changed = FALSE;
    NTSTATUS Status;

    ASSERT(End <= TotalVcns);

    Status = NtfsGetAttributeRecord(Vcb, AttrContext, FileRecord, &AttrOffset, &Holder);
    if (!NT_SUCCESS(Status))
        return Status;
    Destination = (PNTFS_ATTR_RECORD)((ULONG_PTR)Holder + AttrOffset);

    while (Vcn < End && NT_SUCCESS(Status))
    {
        LONGLONG Lbn, Length;
        ULONG Assigned, First;

        if (!FsRtlLookupLargeMcbEntry(&AttrContext->DataRunsMCB, Vcn, &Lbn, &Length, NULL, NULL, NULL))
        {
            /* Past the last mapping, the rest is a hole */
            Lbn = -1;
            Length = TotalVcns - Vcn;
        }
        Length = min(Length, (LONGLONG)(End - Vcn));

        if (Lbn != -1)
        {
            Desired = (ULONG)(Lbn + Length);
            Vcn += Length;
            continue;
        }

        Status = NtfsAllocateClusters(Vcb, Desired, (ULONG)Length, &First, &Assigned);
        if (NT_SUCCESS(Status))
            Status = NtfsZeroClusters(Vcb, First, Assigned);
        if (NT_SUCCESS(Status))
            Status = NtfsSetMcbRun(&AttrContext->DataRunsMCB, Vcn, First, Assigned);

        if (NT_SUCCESS(Status))
        {
            /* Only the long header of a sparse or compressed attribute counts what it has */
            if (Destination->Flags & (NTFS_ATTR_SPARSE | NTFS_ATTR_COMPRESSION_MASK))
            {
                Destination->NonResident.CompressedSize += (ULONGLONG)Assigned * Vcb->NtfsInfo.BytesPerCluster;
                AttrContext->pRecord->NonResident.CompressedSize = Destination->NonResident.CompressedSize;
            }
            Desired = First + Assigned;
            Vcn += Assigned;
            Changed = TRUE;
        }
    }

    if (Changed)
    {
        NTSTATUS StoreStatus = NtfsStoreRuns(Vcb, AttrContext, AttrOffset, Holder, FileRecord, TotalVcns);
        if (NT_SUCCESS(Status))
            Status = StoreStatus;
    }

    return NtfsPutAttributeRecord(Vcb, FileRecord, Holder, Status);
}

/* A range remains allocated until its new mapping is committed. A caller
 * that needs a durable barrier (journal trimming) supplies one before the
 * bitmap can expose the clusters to another file. Failed edits are discarded
 * by the caller; failure never makes a still-referenced cluster reusable. */
NTSTATUS
NtfsDeallocateSparseRangeEx(PDEVICE_EXTENSION Vcb,
                            PNTFS_ATTR_CONTEXT AttrContext,
                            ULONG AttrOffset,
                            PFILE_RECORD_HEADER FileRecord,
                            ULONGLONG StartVcn,
                            ULONGLONG VcnCount,
                            PNTFS_SPARSE_COMMIT_BARRIER Barrier)
{
    typedef struct
    {
        ULONG Lcn;
        ULONG Count;
    } NTFS_RELEASED_RUN;
    NTFS_RELEASED_RUN *Runs;
    PFILE_RECORD_HEADER Holder;
    PNTFS_ATTR_RECORD Destination;
    ULONGLONG TotalVcns = AttrContext->pRecord->NonResident.HighestVCN + 1;
    ULONGLONG Vcn = StartVcn, End;
    ULONG Capacity, Count = 0, i;
    NTSTATUS Status = STATUS_SUCCESS, MapStatus = STATUS_SUCCESS;

    ASSERT(AttrContext->pRecord->Flags & (NTFS_ATTR_SPARSE | NTFS_ATTR_COMPRESSION_MASK));
    if (StartVcn >= TotalVcns || VcnCount == 0)
        return STATUS_SUCCESS;
    End = StartVcn + min(VcnCount, TotalVcns - StartVcn);
    Capacity = FsRtlNumberOfRunsInLargeMcb(&AttrContext->DataRunsMCB);
    if (Capacity == 0)
        return STATUS_SUCCESS;
    ASSERT(Capacity <= MAXULONG / sizeof(*Runs));
    Runs = ExAllocatePoolWithTag(NonPagedPool, Capacity * sizeof(*Runs), TAG_NTFS);
    if (Runs == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = NtfsGetAttributeRecord(Vcb, AttrContext, FileRecord, &AttrOffset, &Holder);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Runs, TAG_NTFS);
        return Status;
    }
    Destination = (PNTFS_ATTR_RECORD)((ULONG_PTR)Holder + AttrOffset);
    ASSERT(Destination->Flags & (NTFS_ATTR_SPARSE | NTFS_ATTR_COMPRESSION_MASK));

    while (Vcn < End)
    {
        LONGLONG Lbn, Length;

        if (!FsRtlLookupLargeMcbEntry(&AttrContext->DataRunsMCB, Vcn, &Lbn, &Length, NULL, NULL, NULL))
            break;
        Length = min(Length, (LONGLONG)(End - Vcn));
        ASSERT(Length > 0);
        if (Lbn != -1)
        {
            ASSERT(Count < Capacity);
            ASSERT((ULONGLONG)Lbn + Length <= Vcb->ClusterBitmap.SizeOfBitMap);
            MapStatus = NtfsSetMcbRun(&AttrContext->DataRunsMCB, Vcn, -1, Length);
            if (!NT_SUCCESS(MapStatus))
                break;
            Runs[Count].Lcn = (ULONG)Lbn;
            Runs[Count++].Count = (ULONG)Length;
            ASSERT(Destination->NonResident.CompressedSize >= (ULONGLONG)Length * Vcb->NtfsInfo.BytesPerCluster);
            Destination->NonResident.CompressedSize -= (ULONGLONG)Length * Vcb->NtfsInfo.BytesPerCluster;
            AttrContext->pRecord->NonResident.CompressedSize = Destination->NonResident.CompressedSize;
        }
        Vcn += Length;
    }

    if (Count != 0)
    {
        Status = NtfsStoreRuns(Vcb, AttrContext, AttrOffset, Holder, FileRecord, TotalVcns);
        if (NT_SUCCESS(Status))
            Status = NtfsCommitAttributeContext(Vcb, AttrContext, Holder);
        if (NT_SUCCESS(Status) && Barrier != NULL)
            Status = Barrier(Vcb);
        if (NT_SUCCESS(Status))
        {
            KeEnterCriticalRegion();
            ExAcquireResourceExclusiveLite(&Vcb->BitmapResource, TRUE);
            for (i = 0; i < Count; i++)
            {
                RtlClearBits(&Vcb->ClusterBitmap, Runs[i].Lcn, Runs[i].Count);
                Vcb->FreeClusterCount += Runs[i].Count;
                Status = NtfsWriteVolumeBitmap(Vcb, Runs[i].Lcn, Runs[i].Count);
                if (!NT_SUCCESS(Status))
                {
                    /* Keep a failed release unavailable in memory. Its new
                     * mapping is already safe; repair can reclaim the leak. */
                    RtlSetBits(&Vcb->ClusterBitmap, Runs[i].Lcn, Runs[i].Count);
                    Vcb->FreeClusterCount -= Runs[i].Count;
                    break;
                }
            }
            if (NT_SUCCESS(Status) && NtfsAttributeIsMetadata(AttrContext))
                Status = NtfsLfsCheckpoint(Vcb->LfsWriter);
            ExReleaseResourceLite(&Vcb->BitmapResource);
            KeLeaveCriticalRegion();
        }
    }
    NtfsReleaseAttributeHolder(Vcb, FileRecord, Holder);
    ExFreePoolWithTag(Runs, TAG_NTFS);
    /* Whatever was released is stored, but the caller wanted more */
    return NT_SUCCESS(Status) ? MapStatus : Status;
}

NTSTATUS
NtfsDeallocateSparseRange(PNTFS_VCB Vcb,
                          PNTFS_ATTR_CONTEXT AttrContext,
                          ULONG AttrOffset,
                          PFILE_RECORD_HEADER FileRecord,
                          ULONGLONG StartVcn,
                          ULONGLONG VcnCount)
{
    return NtfsDeallocateSparseRangeEx(Vcb, AttrContext, AttrOffset, FileRecord,
                                      StartVcn, VcnCount, NULL);
}

static
NTSTATUS
InternalReadNonResidentAttributes(PFIND_ATTR_CONTXT Context)
{
    ULONGLONG ListSize;
    PNTFS_ATTR_RECORD Attribute;
    PNTFS_ATTR_CONTEXT ListContext;

    DPRINT("InternalReadNonResidentAttributes(%p)\n", Context);

    Attribute = Context->CurrAttr;
    ASSERT(Attribute->Type == AttributeAttributeList);

    if (Context->OnlyResident)
    {
        Context->NonResidentStart = NULL;
        Context->NonResidentEnd = NULL;
        return STATUS_SUCCESS;
    }

    if (Context->NonResidentStart != NULL)
    {
        return STATUS_FILE_CORRUPT_ERROR;
    }

    ListContext = PrepareAttributeContext(Attribute);
    if (ListContext == NULL)
        return STATUS_FILE_CORRUPT_ERROR;

    ListSize = AttributeDataLength(ListContext->pRecord);
    if (ListSize > 0xFFFFFFFF)
    {
        ReleaseAttributeContext(ListContext);
        return STATUS_BUFFER_OVERFLOW;
    }

    /* A list being built starts empty: no entries to walk */
    if (ListSize < sizeof(NTFS_ATTRIBUTE_LIST_ITEM))
    {
        ReleaseAttributeContext(ListContext);
        return STATUS_SUCCESS;
    }

    Context->NonResidentStart = ExAllocatePoolWithTag(NonPagedPool, (ULONG)ListSize, TAG_NTFS);
    if (Context->NonResidentStart == NULL)
    {
        ReleaseAttributeContext(ListContext);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (ReadAttribute(Context->Vcb, ListContext, 0, (PCHAR)Context->NonResidentStart, (ULONG)ListSize) != ListSize)
    {
        ExFreePoolWithTag(Context->NonResidentStart, TAG_NTFS);
        Context->NonResidentStart = NULL;
        ReleaseAttributeContext(ListContext);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    ReleaseAttributeContext(ListContext);
    Context->NonResidentEnd = (PNTFS_ATTRIBUTE_LIST_ITEM)((PCHAR)Context->NonResidentStart + ListSize);
    return STATUS_SUCCESS;
}

/* Whether a whole item of the attribute list starts at Item */
static
BOOLEAN
NtfsIsAttributeListItemValid(PFIND_ATTR_CONTXT Context,
                             PNTFS_ATTRIBUTE_LIST_ITEM Item)
{
    ULONG_PTR Remaining;

    if (Item < Context->NonResidentStart || Item >= Context->NonResidentEnd)
        return FALSE;

    Remaining = (ULONG_PTR)Context->NonResidentEnd - (ULONG_PTR)Item;
    if (Remaining < sizeof(ULONG) || Item->Type == AttributeEnd)
        return FALSE;

    return Remaining >= RTL_SIZEOF_THROUGH_FIELD(NTFS_ATTRIBUTE_LIST_ITEM, Instance) &&
           Item->Length >= RTL_SIZEOF_THROUGH_FIELD(NTFS_ATTRIBUTE_LIST_ITEM, Instance) &&
           Item->Length <= Remaining &&
           Item->NameOffset + Item->NameLength * sizeof(WCHAR) <= Item->Length;
}

static
PNTFS_ATTRIBUTE_LIST_ITEM
InternalGetNextAttributeListItem(PFIND_ATTR_CONTXT Context)
{
    PNTFS_ATTRIBUTE_LIST_ITEM NextItem;

    if (Context->NonResidentCur == (PVOID)-1)
    {
        return NULL;
    }

    if (Context->NonResidentCur == NULL || Context->NonResidentCur->Type == AttributeEnd)
    {
        Context->NonResidentCur = (PVOID)-1;
        return NULL;
    }

    if (Context->NonResidentCur->Length == 0)
    {
        DPRINT1("Broken length list entry length !");
        Context->NonResidentCur = (PVOID)-1;
        return NULL;
    }

    NextItem = (PNTFS_ATTRIBUTE_LIST_ITEM)((PCHAR)Context->NonResidentCur + Context->NonResidentCur->Length);
    if (!NtfsIsAttributeListItemValid(Context, NextItem))
    {
        Context->NonResidentCur = (PVOID)-1;
        return NULL;
    }

    Context->NonResidentCur = NextItem;
    return NextItem;
}

NTSTATUS
FindFirstAttributeListItem(PFIND_ATTR_CONTXT Context,
                           PNTFS_ATTRIBUTE_LIST_ITEM *Item)
{
    if (Context->NonResidentStart == NULL ||
        !NtfsIsAttributeListItemValid(Context, Context->NonResidentStart))
    {
        return STATUS_UNSUCCESSFUL;
    }

    Context->NonResidentCur = Context->NonResidentStart;
    *Item = Context->NonResidentCur;
    return STATUS_SUCCESS;
}

NTSTATUS
FindNextAttributeListItem(PFIND_ATTR_CONTXT Context,
                          PNTFS_ATTRIBUTE_LIST_ITEM *Item)
{
    *Item = InternalGetNextAttributeListItem(Context);
    if (*Item == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}

/* Whether the attribute, its name and its value or mapping pairs lie within the
 * used part of the file record. The lengths come from the disk. */
static
BOOLEAN
NtfsIsAttributeValid(PNTFS_ATTR_RECORD Attribute,
                     PNTFS_ATTR_RECORD End)
{
    ULONG_PTR Remaining = (ULONG_PTR)End - (ULONG_PTR)Attribute;
    ULONG Length;

    if (Remaining < RTL_SIZEOF_THROUGH_FIELD(NTFS_ATTR_RECORD, Resident))
        return FALSE;

    Length = Attribute->Length;
    if (Length < RTL_SIZEOF_THROUGH_FIELD(NTFS_ATTR_RECORD, Resident) || Length > Remaining)
        return FALSE;

    if (Attribute->NameLength != 0 &&
        Attribute->NameOffset + Attribute->NameLength * sizeof(WCHAR) > Length)
    {
        return FALSE;
    }

    if (Attribute->IsNonResident)
    {
        return Length >= FIELD_OFFSET(NTFS_ATTR_RECORD, NonResident.CompressedSize) &&
               Attribute->NonResident.MappingPairsOffset < Length;
    }

    return Attribute->Resident.ValueOffset <= Length &&
           Attribute->Resident.ValueLength <= Length - Attribute->Resident.ValueOffset;
}

/* Whether the runs of a non-resident attribute map the VCNs it says they do, to clusters
 * the volume has, and its sizes agree with that. Of an attribute split into extents, not
 * Whole, only the first one has sizes, and they are those of all extents. */
static
BOOLEAN
NtfsAreRunsValid(PDEVICE_EXTENSION Vcb,
                 PNTFS_ATTR_RECORD Attribute,
                 BOOLEAN Whole)
{
    ULONGLONG ClusterCount = Vcb->NtfsInfo.ClusterCount;
    ULONGLONG Vcn = Attribute->NonResident.LowestVCN;
    ULONGLONG RunLength, Allocated;
    LONGLONG Lcn = 0, RunOffset;
    BOOLEAN IsSparse;
    PUCHAR Run = (PUCHAR)Attribute + Attribute->NonResident.MappingPairsOffset;
    PUCHAR End = (PUCHAR)Attribute + Attribute->Length;

    if (Vcn > MAXLONGLONG)
        return FALSE;

    for (;;)
    {
        if (Run >= End)
            return FALSE;
        if (*Run == 0)
            break;
        if ((*Run & 0xF) == 0 || (*Run & 0xF) > sizeof(ULONGLONG) ||
            (*Run >> 4) > sizeof(LONGLONG) ||
            End - Run <= 1 + (*Run & 0xF) + (*Run >> 4))
        {
            return FALSE;
        }

        Run = DecodeRun(Run, &RunOffset, &RunLength, &IsSparse);
        if (RunLength == 0 || RunLength > MAXLONGLONG - Vcn)
            return FALSE;
        Vcn += RunLength;

        if (!IsSparse)
        {
            /* Lcn is one of the volume: neither comparison can overflow */
            if (RunOffset < -Lcn || RunOffset >= (LONGLONG)ClusterCount - Lcn)
                return FALSE;
            Lcn += RunOffset;
            if (RunLength > ClusterCount - Lcn)
                return FALSE;
        }
    }

    if (Vcn != (ULONGLONG)Attribute->NonResident.HighestVCN + 1)
        return FALSE;

    if (Attribute->NonResident.LowestVCN != 0)
        return TRUE;

    Allocated = Attribute->NonResident.AllocatedSize / Vcb->NtfsInfo.BytesPerCluster;
    return Attribute->NonResident.AllocatedSize % Vcb->NtfsInfo.BytesPerCluster == 0 &&
           (Whole ? Vcn == Allocated : Vcn <= Allocated) &&
           (ULONGLONG)Attribute->NonResident.DataSize <= Attribute->NonResident.AllocatedSize &&
           (ULONGLONG)Attribute->NonResident.InitializedSize <= Attribute->NonResident.AllocatedSize;
}

/* Whether a $FILE_NAME of Length bytes holds the name it says it does */
static
BOOLEAN
NtfsIsFileNameValid(PFILENAME_ATTRIBUTE FileName,
                    ULONG Length)
{
    if (Length < FIELD_OFFSET(FILENAME_ATTRIBUTE, Name) ||
        FileName->NameLength == 0 ||
        FIELD_OFFSET(FILENAME_ATTRIBUTE, Name) + FileName->NameLength * sizeof(WCHAR) > Length)
    {
        return FALSE;
    }

    /* 8.3 */
    return FileName->NameType != NTFS_FILE_NAME_DOS || FileName->NameLength <= 12;
}

/* Whether the entries of an index node lie within the Size bytes that start at its header,
 * the last one marked as such. FileNames says that the keys are file names. */
static
BOOLEAN
NtfsAreIndexEntriesValid(PINDEX_HEADER_ATTRIBUTE Header,
                         ULONG Size,
                         BOOLEAN FileNames)
{
    PINDEX_ENTRY_ATTRIBUTE Entry;
    ULONG Offset, ChildLength;

    if (Header->TotalSizeOfEntries > Size ||
        Header->FirstEntryOffset < sizeof(*Header) ||
        Header->FirstEntryOffset % sizeof(ULONGLONG) != 0)
    {
        return FALSE;
    }

    for (Offset = Header->FirstEntryOffset;
         Offset < Header->TotalSizeOfEntries &&
         Header->TotalSizeOfEntries - Offset >= FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName);
         Offset += Entry->Length)
    {
        Entry = (PINDEX_ENTRY_ATTRIBUTE)((PUCHAR)Header + Offset);
        ChildLength = (Entry->Flags & NTFS_INDEX_ENTRY_NODE) ? sizeof(ULONGLONG) : 0;

        if (Entry->Length < FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName) + ChildLength ||
            Entry->Length % sizeof(ULONGLONG) != 0 ||
            Entry->Length > Header->TotalSizeOfEntries - Offset)
        {
            return FALSE;
        }

        if (Entry->Flags & NTFS_INDEX_ENTRY_END)
            return TRUE;

        if (FIELD_OFFSET(INDEX_ENTRY_ATTRIBUTE, FileName) + Entry->KeyLength + ChildLength > Entry->Length)
            return FALSE;

        if (FileNames)
        {
            if (!NtfsIsFileNameValid(&Entry->FileName, Entry->KeyLength))
                return FALSE;
        }
        else if (Entry->Data.ViewIndex.DataLength != 0 &&
                 (ULONG)Entry->Data.ViewIndex.DataOffset + Entry->Data.ViewIndex.DataLength > Entry->Length)
        {
            return FALSE;
        }
    }

    return FALSE;
}

static
BOOLEAN
NtfsIsDirectoryIndex(PNTFS_ATTR_RECORD Attribute)
{
    return Attribute->NameLength == 4 &&
           RtlEqualMemory((PUCHAR)Attribute + Attribute->NameOffset, L"$I30", 4 * sizeof(WCHAR));
}

static
BOOLEAN
NtfsIsIndexRootValid(PDEVICE_EXTENSION Vcb,
                     PNTFS_ATTR_RECORD Attribute)
{
    PINDEX_ROOT_ATTRIBUTE Root = (PINDEX_ROOT_ATTRIBUTE)((PUCHAR)Attribute + Attribute->Resident.ValueOffset);
    BOOLEAN FileNames = NtfsIsDirectoryIndex(Attribute);

    if (Attribute->Resident.ValueLength < sizeof(*Root) ||
        Root->SizeOfEntry != Vcb->NtfsInfo.BytesPerIndexRecord ||
        (FileNames && Root->AttributeType != AttributeFileName))
    {
        return FALSE;
    }

    /* File names are sorted as such, and nothing else is */
    switch (Root->CollationRule)
    {
        case COLLATION_FILE_NAME:
            if (!FileNames)
                return FALSE;
            break;

        case COLLATION_BINARY:
        case COLLATION_NTOFS_ULONG:
        case COLLATION_NTOFS_SID:
        case COLLATION_NTOFS_SECURITY_HASH:
        case COLLATION_NTOFS_ULONGS:
            if (FileNames)
                return FALSE;
            break;

        default:
            return FALSE;
    }

    return NtfsAreIndexEntriesValid(&Root->Header,
                                    Attribute->Resident.ValueLength - FIELD_OFFSET(INDEX_ROOT_ATTRIBUTE, Header),
                                    FileNames);
}

/**
* @name NtfsCheckFileRecord
*
* Checks a file record that was read from the disk, its update sequence array already
* applied: its attributes, and the values that the rest of the driver looks into without
* asking again. The record gets its number, which volumes before NTFS 3.1 don't store.
*
* @return
* STATUS_SUCCESS, or STATUS_FILE_CORRUPT_ERROR.
*/
NTSTATUS
NtfsCheckFileRecord(PDEVICE_EXTENSION Vcb,
                    ULONGLONG Index,
                    PFILE_RECORD_HEADER Record)
{
    PNTFS_ATTR_RECORD Attribute, End;
    ULONG Offset, ValueLength;
    PVOID Value;
    BOOLEAN HasInformation = FALSE, HasList = FALSE, Valid = TRUE;

    Record->MFTRecordNumber = (ULONG)Index;

    if (Record->BytesInUse > Vcb->NtfsInfo.BytesPerFileRecord ||
        Record->AttributeOffset < sizeof(FILE_RECORD_HEADER) ||
        Record->AttributeOffset % ATTR_RECORD_ALIGNMENT != 0)
    {
        goto Corrupt;
    }

    End = (PNTFS_ATTR_RECORD)((PUCHAR)Record + Record->BytesInUse);
    for (Offset = Record->AttributeOffset; ; Offset += Attribute->Length)
    {
        /* The end marker has to be there */
        if (Offset + sizeof(ULONG) > Record->BytesInUse)
            goto Corrupt;

        Attribute = (PNTFS_ATTR_RECORD)((PUCHAR)Record + Offset);
        if (Attribute->Type == AttributeEnd)
            break;

        if (!NtfsIsAttributeValid(Attribute, End) || Attribute->Length % ATTR_RECORD_ALIGNMENT != 0)
            goto Corrupt;

        if (Attribute->Type == AttributeAttributeList)
            HasList = TRUE;

        /* Without an attribute list, which comes before all that can be split, there are no
         * further extents. The clusters of a file that is gone don't matter. */
        if (Attribute->IsNonResident && (Record->Flags & FRH_IN_USE) &&
            !NtfsAreRunsValid(Vcb, Attribute,
                              Record->BaseFileRecord == 0 &&
                              (!HasList || Attribute->Type == AttributeAttributeList)))
        {
            goto Corrupt;
        }

        /* These are always resident */
        switch (Attribute->Type)
        {
            case AttributeStandardInformation:
            case AttributeFileName:
            case AttributeObjectId:
            case AttributeVolumeName:
            case AttributeVolumeInformation:
            case AttributeIndexRoot:
            case AttributeEAInformation:
                if (Attribute->IsNonResident)
                    goto Corrupt;
                break;

            default:
                continue;
        }

        Value = (PUCHAR)Attribute + Attribute->Resident.ValueOffset;
        ValueLength = Attribute->Resident.ValueLength;
        switch (Attribute->Type)
        {
            case AttributeStandardInformation:
                Valid = (ValueLength >= FIELD_OFFSET(STANDARD_INFORMATION, QuotaId));
                HasInformation = TRUE;
                break;

            case AttributeFileName:
                Valid = NtfsIsFileNameValid(Value, ValueLength);
                break;

            case AttributeVolumeInformation:
                Valid = (ValueLength >= FIELD_OFFSET(VOLINFO_ATTRIBUTE, Unknown2));
                break;

            case AttributeIndexRoot:
                Valid = NtfsIsIndexRootValid(Vcb, Attribute);
                break;

            case AttributeEAInformation:
                Valid = (ValueLength >= 2 * sizeof(USHORT) + sizeof(ULONG));
                break;

            default:
                break;
        }
        if (!Valid)
            goto Corrupt;
    }

    /* Every file has it, in its base record */
    if ((Record->Flags & FRH_IN_USE) && Record->BaseFileRecord == 0 && !HasInformation)
        goto Corrupt;

    return STATUS_SUCCESS;

Corrupt:
    DPRINT1("File record %I64u is corrupt\n", Index);
    return STATUS_FILE_CORRUPT_ERROR;
}

/**
* @name NtfsFixupIndexBuffer
*
* Applies the update sequence array of an index buffer read from the index allocation
* Context, and checks the buffer and its entries.
*/
NTSTATUS
NtfsFixupIndexBuffer(PDEVICE_EXTENSION Vcb,
                     PNTFS_ATTR_CONTEXT Context,
                     PINDEX_BUFFER Buffer,
                     ULONG BufferSize)
{
    NTSTATUS Status;

    if (Buffer->Ntfs.Type != NRH_INDX_TYPE)
        return STATUS_FILE_CORRUPT_ERROR;

    Status = FixupUpdateSequenceArray(Vcb, &Buffer->Ntfs, BufferSize);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Buffer->Header.AllocatedSize != BufferSize - FIELD_OFFSET(INDEX_BUFFER, Header) ||
        !NtfsAreIndexEntriesValid(&Buffer->Header,
                                  BufferSize - FIELD_OFFSET(INDEX_BUFFER, Header),
                                  NtfsIsDirectoryIndex(Context->pRecord)))
    {
        DPRINT1("Index buffer at VCN %I64u is corrupt\n", Buffer->VCN);
        return STATUS_FILE_CORRUPT_ERROR;
    }

    return STATUS_SUCCESS;
}

static
PNTFS_ATTR_RECORD
InternalGetNextAttribute(PFIND_ATTR_CONTXT Context)
{
    PNTFS_ATTR_RECORD NextAttribute;

    if (Context->CurrAttr == (PVOID)-1)
    {
        return NULL;
    }

    if (Context->CurrAttr >= Context->FirstAttr &&
        Context->CurrAttr < Context->LastAttr)
    {
        if (Context->CurrAttr->Length == 0)
        {
            DPRINT1("Broken length!\n");
            Context->CurrAttr = (PVOID)-1;
            return NULL;
        }

        NextAttribute = (PNTFS_ATTR_RECORD)((ULONG_PTR)Context->CurrAttr + Context->CurrAttr->Length);

        if (NextAttribute > Context->LastAttr || NextAttribute < Context->FirstAttr)
        {
            DPRINT1("Broken length: 0x%lx!\n", Context->CurrAttr->Length);
            Context->CurrAttr = (PVOID)-1;
            return NULL;
        }

        Context->Offset += ((ULONG_PTR)NextAttribute - (ULONG_PTR)Context->CurrAttr);
        Context->CurrAttr = NextAttribute;

        if ((ULONG_PTR)Context->LastAttr - (ULONG_PTR)Context->CurrAttr >= sizeof(ULONG) &&
            Context->CurrAttr->Type != AttributeEnd)
        {
            if (NtfsIsAttributeValid(Context->CurrAttr, Context->LastAttr))
                return Context->CurrAttr;

            DPRINT1("Broken attribute 0x%lx at offset 0x%lx!\n",
                    Context->CurrAttr->Type, Context->Offset);
        }
    }

    if (Context->NonResidentStart == NULL)
    {
        Context->CurrAttr = (PVOID)-1;
        return NULL;
    }

    Context->CurrAttr = (PVOID)-1;
    return NULL;
}

NTSTATUS
FindFirstAttribute(PFIND_ATTR_CONTXT Context,
                   PDEVICE_EXTENSION Vcb,
                   PFILE_RECORD_HEADER FileRecord,
                   BOOLEAN OnlyResident,
                   PNTFS_ATTR_RECORD * Attribute)
{
    NTSTATUS Status;

    DPRINT("FindFistAttribute(%p, %p, %p, %p, %u, %p)\n", Context, Vcb, FileRecord, OnlyResident, Attribute);

    Context->Vcb = Vcb;
    Context->OnlyResident = OnlyResident;
    Context->FirstAttr = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + FileRecord->AttributeOffset);
    Context->CurrAttr = Context->FirstAttr;
    Context->LastAttr = (PNTFS_ATTR_RECORD)((ULONG_PTR)FileRecord + FileRecord->BytesInUse);
    Context->NonResidentStart = NULL;
    Context->NonResidentEnd = NULL;
    Context->Offset = FileRecord->AttributeOffset;

    if (FileRecord->BytesInUse > Vcb->NtfsInfo.BytesPerFileRecord ||
        FileRecord->AttributeOffset + sizeof(ULONG) > FileRecord->BytesInUse)
    {
        DPRINT1("Broken file record: attributes at 0x%x, 0x%lx bytes in use\n",
                FileRecord->AttributeOffset, FileRecord->BytesInUse);
        Context->CurrAttr = (PVOID)-1;
        return STATUS_FILE_CORRUPT_ERROR;
    }

    if (Context->FirstAttr->Type == AttributeEnd)
    {
        Context->CurrAttr = (PVOID)-1;
        return STATUS_END_OF_FILE;
    }
    else if (!NtfsIsAttributeValid(Context->FirstAttr, Context->LastAttr))
    {
        DPRINT1("Broken attribute 0x%lx at offset 0x%x!\n",
                Context->FirstAttr->Type, FileRecord->AttributeOffset);
        Context->CurrAttr = (PVOID)-1;
        return STATUS_FILE_CORRUPT_ERROR;
    }
    else if (Context->FirstAttr->Type == AttributeAttributeList)
    {
        Status = InternalReadNonResidentAttributes(Context);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }

        *Attribute = InternalGetNextAttribute(Context);
        if (*Attribute == NULL)
        {
            return STATUS_END_OF_FILE;
        }
    }
    else
    {
        *Attribute = Context->CurrAttr;
        Context->Offset = (UCHAR*)Context->CurrAttr - (UCHAR*)FileRecord;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
FindNextAttribute(PFIND_ATTR_CONTXT Context,
                  PNTFS_ATTR_RECORD * Attribute)
{
    NTSTATUS Status;

    DPRINT("FindNextAttribute(%p, %p)\n", Context, Attribute);

    *Attribute = InternalGetNextAttribute(Context);
    if (*Attribute == NULL)
    {
        return STATUS_END_OF_FILE;
    }

    if (Context->CurrAttr->Type != AttributeAttributeList)
    {
        return STATUS_SUCCESS;
    }

    Status = InternalReadNonResidentAttributes(Context);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    *Attribute = InternalGetNextAttribute(Context);
    if (*Attribute == NULL)
    {
        return STATUS_END_OF_FILE;
    }

    return STATUS_SUCCESS;
}

VOID
FindCloseAttribute(PFIND_ATTR_CONTXT Context)
{
    if (Context->NonResidentStart != NULL)
    {
        ExFreePoolWithTag(Context->NonResidentStart, TAG_NTFS);
        Context->NonResidentStart = NULL;
    }
}

static
VOID
NtfsDumpFileNameAttribute(PNTFS_ATTR_RECORD Attribute)
{
    PFILENAME_ATTRIBUTE FileNameAttr;

    DbgPrint("  $FILE_NAME ");

//    DbgPrint(" Length %lu  Offset %hu ", Attribute->Resident.ValueLength, Attribute->Resident.ValueOffset);

    FileNameAttr = (PFILENAME_ATTRIBUTE)((ULONG_PTR)Attribute + Attribute->Resident.ValueOffset);
    DbgPrint(" (%x) '%.*S' ", FileNameAttr->NameType, FileNameAttr->NameLength, FileNameAttr->Name);
    DbgPrint(" '%x' \n", FileNameAttr->FileAttributes);
    DbgPrint(" AllocatedSize: %I64u\nDataSize: %I64u\n", FileNameAttr->AllocatedSize, FileNameAttr->DataSize);
    DbgPrint(" File reference: 0x%016I64x\n", FileNameAttr->DirectoryFileReferenceNumber);
}


static
VOID
NtfsDumpStandardInformationAttribute(PNTFS_ATTR_RECORD Attribute)
{
    PSTANDARD_INFORMATION StandardInfoAttr;

    DbgPrint("  $STANDARD_INFORMATION ");

//    DbgPrint(" Length %lu  Offset %hu ", Attribute->Resident.ValueLength, Attribute->Resident.ValueOffset);

    StandardInfoAttr = (PSTANDARD_INFORMATION)((ULONG_PTR)Attribute + Attribute->Resident.ValueOffset);
    DbgPrint(" '%x' ", StandardInfoAttr->FileAttribute);
}


static
VOID
NtfsDumpVolumeNameAttribute(PNTFS_ATTR_RECORD Attribute)
{
    PWCHAR VolumeName;

    DbgPrint("  $VOLUME_NAME ");

//    DbgPrint(" Length %lu  Offset %hu ", Attribute->Resident.ValueLength, Attribute->Resident.ValueOffset);

    VolumeName = (PWCHAR)((ULONG_PTR)Attribute + Attribute->Resident.ValueOffset);
    DbgPrint(" '%.*S' ", Attribute->Resident.ValueLength / sizeof(WCHAR), VolumeName);
}


static
VOID
NtfsDumpVolumeInformationAttribute(PNTFS_ATTR_RECORD Attribute)
{
    PVOLINFO_ATTRIBUTE VolInfoAttr;

    DbgPrint("  $VOLUME_INFORMATION ");

//    DbgPrint(" Length %lu  Offset %hu ", Attribute->Resident.ValueLength, Attribute->Resident.ValueOffset);

    VolInfoAttr = (PVOLINFO_ATTRIBUTE)((ULONG_PTR)Attribute + Attribute->Resident.ValueOffset);
    DbgPrint(" NTFS Version %u.%u  Flags 0x%04hx ",
             VolInfoAttr->MajorVersion,
             VolInfoAttr->MinorVersion,
             VolInfoAttr->Flags);
}


static
VOID
NtfsDumpIndexRootAttribute(PNTFS_ATTR_RECORD Attribute)
{
    PINDEX_ROOT_ATTRIBUTE IndexRootAttr;
    ULONG CurrentOffset;
    ULONG CurrentNode;

    IndexRootAttr = (PINDEX_ROOT_ATTRIBUTE)((ULONG_PTR)Attribute + Attribute->Resident.ValueOffset);

    if (IndexRootAttr->AttributeType == AttributeFileName)
        ASSERT(IndexRootAttr->CollationRule == COLLATION_FILE_NAME);

    DbgPrint("  $INDEX_ROOT (%u bytes per index record, %u clusters) ", IndexRootAttr->SizeOfEntry, IndexRootAttr->ClustersPerIndexRecord);

    if (IndexRootAttr->Header.Flags == INDEX_ROOT_SMALL)
    {
        DbgPrint(" (small)\n");
    }
    else
    {
        ASSERT(IndexRootAttr->Header.Flags == INDEX_ROOT_LARGE);
        DbgPrint(" (large)\n");
    }

    DbgPrint("   Offset to first index: 0x%lx\n   Total size of index entries: 0x%lx\n   Allocated size of node: 0x%lx\n",
             IndexRootAttr->Header.FirstEntryOffset,
             IndexRootAttr->Header.TotalSizeOfEntries,
             IndexRootAttr->Header.AllocatedSize);
    CurrentOffset = IndexRootAttr->Header.FirstEntryOffset;
    CurrentNode = 0;
    // print details of every node in the index
    while (CurrentOffset < IndexRootAttr->Header.TotalSizeOfEntries)
    {
        PINDEX_ENTRY_ATTRIBUTE currentIndexExtry = (PINDEX_ENTRY_ATTRIBUTE)((ULONG_PTR)IndexRootAttr + 0x10 + CurrentOffset);
        DbgPrint("   Index Node Entry %lu", CurrentNode++);
        if (BooleanFlagOn(currentIndexExtry->Flags, NTFS_INDEX_ENTRY_NODE))
            DbgPrint(" (Branch)");
        else
            DbgPrint(" (Leaf)");
        if (BooleanFlagOn(currentIndexExtry->Flags, NTFS_INDEX_ENTRY_END))
        {
            DbgPrint(" (Dummy Key)");
        }
        DbgPrint("\n    File Reference: 0x%016I64x\n", currentIndexExtry->Data.Directory.IndexedFile);
        DbgPrint("    Index Entry Length: 0x%x\n", currentIndexExtry->Length);
        DbgPrint("    Index Key Length: 0x%x\n", currentIndexExtry->KeyLength);

        // if this isn't the final (dummy) node, print info about the key (Filename attribute)
        if (!(currentIndexExtry->Flags & NTFS_INDEX_ENTRY_END))
        {
            UNICODE_STRING Name;
            DbgPrint("     Parent File Reference: 0x%016I64x\n", currentIndexExtry->FileName.DirectoryFileReferenceNumber);
            DbgPrint("     $FILENAME indexed: ");
            Name.Length = currentIndexExtry->FileName.NameLength * sizeof(WCHAR);
            Name.MaximumLength = Name.Length;
            Name.Buffer = currentIndexExtry->FileName.Name;
            DbgPrint("'%wZ'\n", &Name);
        }

        // if this node has a sub-node beneath it
        if (currentIndexExtry->Flags & NTFS_INDEX_ENTRY_NODE)
        {
            // Print the VCN of the sub-node
            PULONGLONG SubNodeVCN = (PULONGLONG)((ULONG_PTR)currentIndexExtry + currentIndexExtry->Length - sizeof(ULONGLONG));
            DbgPrint("    VCN of sub-node: 0x%llx\n", *SubNodeVCN);
        }

        CurrentOffset += currentIndexExtry->Length;
        ASSERT(currentIndexExtry->Length);
    }

}


static
VOID
NtfsDumpAttribute(PDEVICE_EXTENSION Vcb,
                  PNTFS_ATTR_RECORD Attribute)
{
    UNICODE_STRING Name;

    ULONGLONG lcn = 0;
    ULONGLONG runcount = 0;

    switch (Attribute->Type)
    {
        case AttributeFileName:
            NtfsDumpFileNameAttribute(Attribute);
            break;

        case AttributeStandardInformation:
            NtfsDumpStandardInformationAttribute(Attribute);
            break;

        case AttributeObjectId:
            DbgPrint("  $OBJECT_ID ");
            break;

        case AttributeSecurityDescriptor:
            DbgPrint("  $SECURITY_DESCRIPTOR ");
            break;

        case AttributeVolumeName:
            NtfsDumpVolumeNameAttribute(Attribute);
            break;

        case AttributeVolumeInformation:
            NtfsDumpVolumeInformationAttribute(Attribute);
            break;

        case AttributeData:
            DbgPrint("  $DATA ");
            //DataBuf = ExAllocatePool(NonPagedPool,AttributeLengthAllocated(Attribute));
            break;

        case AttributeIndexRoot:
            NtfsDumpIndexRootAttribute(Attribute);
            break;

        case AttributeIndexAllocation:
            DbgPrint("  $INDEX_ALLOCATION ");
            break;

        case AttributeBitmap:
            DbgPrint("  $BITMAP ");
            break;

        case AttributeReparsePoint:
            DbgPrint("  $REPARSE_POINT ");
            break;

        case AttributeEAInformation:
            DbgPrint("  $EA_INFORMATION ");
            break;

        case AttributeEA:
            DbgPrint("  $EA ");
            break;

        case AttributePropertySet:
            DbgPrint("  $PROPERTY_SET ");
            break;

        case AttributeLoggedUtilityStream:
            DbgPrint("  $LOGGED_UTILITY_STREAM ");
            break;

        default:
            DbgPrint("  Attribute %lx ",
                     Attribute->Type);
            break;
    }

    if (Attribute->Type != AttributeAttributeList)
    {
        if (Attribute->NameLength != 0)
        {
            Name.Length = Attribute->NameLength * sizeof(WCHAR);
            Name.MaximumLength = Name.Length;
            Name.Buffer = (PWCHAR)((ULONG_PTR)Attribute + Attribute->NameOffset);

            DbgPrint("'%wZ' ", &Name);
        }

        DbgPrint("(%s)\n",
                 Attribute->IsNonResident ? "non-resident" : "resident");

        if (Attribute->IsNonResident)
        {
            FindRun(Attribute,0,&lcn, &runcount);

            DbgPrint("  AllocatedSize %I64u  DataSize %I64u InitilizedSize %I64u\n",
                     Attribute->NonResident.AllocatedSize, Attribute->NonResident.DataSize, Attribute->NonResident.InitializedSize);
            DbgPrint("  logical clusters: %I64u - %I64u\n",
                     lcn, lcn + runcount - 1);
        }
        else
            DbgPrint("    %u bytes of data\n", Attribute->Resident.ValueLength);
    }
}


VOID NtfsDumpDataRunData(PUCHAR DataRun)
{
    UCHAR DataRunOffsetSize;
    UCHAR DataRunLengthSize;
    CHAR i;

    DbgPrint("%02x ", *DataRun);

    if (*DataRun == 0)
        return;

    DataRunOffsetSize = (*DataRun >> 4) & 0xF;
    DataRunLengthSize = *DataRun & 0xF;

    DataRun++;
    for (i = 0; i < DataRunLengthSize; i++)
    {
        DbgPrint("%02x ", *DataRun);
        DataRun++;
    }

    for (i = 0; i < DataRunOffsetSize; i++)
    {
        DbgPrint("%02x ", *DataRun);
        DataRun++;
    }

    NtfsDumpDataRunData(DataRun);
}


VOID
NtfsDumpDataRuns(PVOID StartOfRun,
                 ULONGLONG CurrentLCN)
{
    PUCHAR DataRun = StartOfRun;
    LONGLONG DataRunOffset;
    ULONGLONG DataRunLength;
    BOOLEAN IsSparse;

    if (CurrentLCN == 0)
    {
        DPRINT("Dumping data runs.\n\tData:\n\t\t");
        NtfsDumpDataRunData(StartOfRun);
        DbgPrint("\n\tRuns:\n\t\tOff\t\tLCN\t\tLength\n");
    }

    DataRun = DecodeRun(DataRun, &DataRunOffset, &DataRunLength, &IsSparse);

    if (!IsSparse)
        CurrentLCN += DataRunOffset;

    DbgPrint("\t\t%I64d\t", DataRunOffset);
    if (DataRunOffset < 99999)
        DbgPrint("\t");
    DbgPrint("%I64u\t", CurrentLCN);
    if (CurrentLCN < 99999)
        DbgPrint("\t");
    DbgPrint("%I64u\n", DataRunLength);

    if (*DataRun == 0)
        DbgPrint("\t\t00\n");
    else
        NtfsDumpDataRuns(DataRun, CurrentLCN);
}


VOID
NtfsDumpFileAttributes(PDEVICE_EXTENSION Vcb,
                       PFILE_RECORD_HEADER FileRecord)
{
    NTSTATUS Status;
    FIND_ATTR_CONTXT Context;
    PNTFS_ATTR_RECORD Attribute;

    Status = FindFirstAttribute(&Context, Vcb, FileRecord, FALSE, &Attribute);
    while (NT_SUCCESS(Status))
    {
        NtfsDumpAttribute(Vcb, Attribute);

        Status = FindNextAttribute(&Context, &Attribute);
    }

    FindCloseAttribute(&Context);
}

/* $FILE_NAME is always resident in its containing record. Looking for a
 * particular namespace must not read the $ATTRIBUTE_LIST on every pass.
 * An attribute-list entry identifies the name by instance instead. */
static PFILENAME_ATTRIBUTE
NtfsFindResidentName(PDEVICE_EXTENSION Vcb,
                     PFILE_RECORD_HEADER Record,
                     UCHAR NameType,
                     PNTFS_ATTRIBUTE_LIST_ITEM Item)
{
    ULONG Position = Record->AttributeOffset;

    if (Record->BytesInUse > Vcb->NtfsInfo.BytesPerFileRecord ||
        Position < FIELD_OFFSET(FILE_RECORD_HEADER, Padding))
        return NULL;

    while (Position < Record->BytesInUse &&
           Record->BytesInUse - Position >= FIELD_OFFSET(NTFS_ATTR_RECORD, Resident))
    {
        PNTFS_ATTR_RECORD Attr = (PNTFS_ATTR_RECORD)((PUCHAR)Record + Position);
        PFILENAME_ATTRIBUTE Name;

        if (Attr->Type == AttributeEnd || Attr->Length < FIELD_OFFSET(NTFS_ATTR_RECORD, Resident) ||
            Attr->Length > Record->BytesInUse - Position)
            break;
        Position += Attr->Length;
        if (Attr->Type != AttributeFileName || (Item && Attr->Instance != Item->Instance))
            continue;

        if (Attr->IsNonResident || Attr->Length < RTL_SIZEOF_THROUGH_FIELD(NTFS_ATTR_RECORD, Resident) ||
            Attr->Resident.ValueOffset < RTL_SIZEOF_THROUGH_FIELD(NTFS_ATTR_RECORD, Resident) ||
            Attr->Resident.ValueOffset > Attr->Length ||
            Attr->Resident.ValueLength > Attr->Length - Attr->Resident.ValueOffset ||
            Attr->Resident.ValueLength < FIELD_OFFSET(FILENAME_ATTRIBUTE, Name))
            break;
        Name = (PFILENAME_ATTRIBUTE)((PUCHAR)Attr + Attr->Resident.ValueOffset);
        if (!Name->NameLength || Name->NameType > NTFS_FILE_NAME_WIN32_AND_DOS ||
            (Name->NameType == NTFS_FILE_NAME_DOS && Name->NameLength > 12) ||
            FIELD_OFFSET(FILENAME_ATTRIBUTE, Name) + Name->NameLength * sizeof(WCHAR) >
            Attr->Resident.ValueLength)
            break;

        if (Item || Name->NameType == NameType ||
            (Name->NameType == NTFS_FILE_NAME_WIN32_AND_DOS &&
             (NameType == NTFS_FILE_NAME_WIN32 || NameType == NTFS_FILE_NAME_DOS)))
            return Name;
    }
    return NULL;
}

PFILENAME_ATTRIBUTE
GetFileNameFromRecord(PDEVICE_EXTENSION Vcb,
                      PFILE_RECORD_HEADER FileRecord,
                      UCHAR NameType)
{
    return NtfsFindResidentName(Vcb, FileRecord, NameType, NULL);
}

PFILENAME_ATTRIBUTE
NtfsGetDosNameFromRecord(PDEVICE_EXTENSION Vcb,
                         PFILE_RECORD_HEADER FileRecord,
                         PFILENAME_ATTRIBUTE LongName)
{
    PFILENAME_ATTRIBUTE Win32 = GetFileNameFromRecord(Vcb, FileRecord, NTFS_FILE_NAME_WIN32);
    PFILENAME_ATTRIBUTE Dos = GetFileNameFromRecord(Vcb, FileRecord, NTFS_FILE_NAME_DOS);

    /* A short name belongs to a directory link, not to every hard link of
     * the file. Do not report the original link's alias for another name. */
    if (!Win32 || !Dos || Dos->NameType != NTFS_FILE_NAME_DOS ||
        Win32->DirectoryFileReferenceNumber != LongName->DirectoryFileReferenceNumber ||
        Dos->DirectoryFileReferenceNumber != LongName->DirectoryFileReferenceNumber ||
        Win32->NameLength != LongName->NameLength ||
        RtlCompareMemory(Win32->Name, LongName->Name, LongName->NameLength * sizeof(WCHAR)) !=
                        LongName->NameLength * sizeof(WCHAR))
        return NULL;
    return Dos;
}

/**
* GetPackedByteCount
* Returns the minimum number of bytes needed to represent the value of a
* 64-bit number. Used to encode data runs.
*/
UCHAR
GetPackedByteCount(LONGLONG NumberToPack,
                   BOOLEAN IsSigned)
{
    if (!IsSigned)
    {
        if (NumberToPack >= 0x0100000000000000)
            return 8;
        if (NumberToPack >= 0x0001000000000000)
            return 7;
        if (NumberToPack >= 0x0000010000000000)
            return 6;
        if (NumberToPack >= 0x0000000100000000)
            return 5;
        if (NumberToPack >= 0x0000000001000000)
            return 4;
        if (NumberToPack >= 0x0000000000010000)
            return 3;
        if (NumberToPack >= 0x0000000000000100)
            return 2;
        return 1;
    }

    if (NumberToPack > 0)
    {
        // we have to make sure the number that gets encoded won't be interpreted as negative
        if (NumberToPack >= 0x0080000000000000)
            return 8;
        if (NumberToPack >= 0x0000800000000000)
            return 7;
        if (NumberToPack >= 0x0000008000000000)
            return 6;
        if (NumberToPack >= 0x0000000080000000)
            return 5;
        if (NumberToPack >= 0x0000000000800000)
            return 4;
        if (NumberToPack >= 0x0000000000008000)
            return 3;
        if (NumberToPack >= 0x0000000000000080)
            return 2;
    }
    else
    {
        // negative number
        if (NumberToPack <= 0xff80000000000000)
            return 8;
        if (NumberToPack <= 0xffff800000000000)
            return 7;
        if (NumberToPack <= 0xffffff8000000000)
            return 6;
        if (NumberToPack <= 0xffffffff80000000)
            return 5;
        if (NumberToPack <= 0xffffffffff800000)
            return 4;
        if (NumberToPack <= 0xffffffffffff8000)
            return 3;
        if (NumberToPack <= 0xffffffffffffff80)
            return 2;
    }
    return 1;
}

NTSTATUS
GetLastClusterInDataRun(PDEVICE_EXTENSION Vcb, PNTFS_ATTR_RECORD Attribute, PULONGLONG LastCluster)
{
    LARGE_MCB Runs;
    ULONGLONG NextVbn = 0;
    LONGLONG Vbn, Lbn, Count;
    ULONG i;
    NTSTATUS Status;

    if (!Attribute->IsNonResident)
        return STATUS_INVALID_PARAMETER;
    if (Attribute->NonResident.MappingPairsOffset >= Attribute->Length)
        return STATUS_FILE_CORRUPT_ERROR;
    Status = ConvertDataRunsToLargeMCB((PUCHAR)Attribute + Attribute->NonResident.MappingPairsOffset,
                                      (PUCHAR)Attribute + Attribute->Length, &Runs, &NextVbn);
    if (!NT_SUCCESS(Status))
        return Status;

    *LastCluster = 0;
    for (i = 0; FsRtlGetNextLargeMcbEntry(&Runs, i, &Vbn, &Lbn, &Count); i++)
    {
        if (Lbn != -1)
            *LastCluster = Lbn + Count - 1;
    }
    FsRtlUninitializeLargeMcb(&Runs);
    return STATUS_SUCCESS;
}

PSTANDARD_INFORMATION
GetStandardInformationFromRecord(PDEVICE_EXTENSION Vcb,
                                 PFILE_RECORD_HEADER FileRecord)
{
    NTSTATUS Status;
    FIND_ATTR_CONTXT Context;
    PNTFS_ATTR_RECORD Attribute;
    PSTANDARD_INFORMATION StdInfo;

    Status = FindFirstAttribute(&Context, Vcb, FileRecord, FALSE, &Attribute);
    while (NT_SUCCESS(Status))
    {
        if (Attribute->Type == AttributeStandardInformation)
        {
            StdInfo = (PSTANDARD_INFORMATION)((ULONG_PTR)Attribute + Attribute->Resident.ValueOffset);
            FindCloseAttribute(&Context);
            return StdInfo;
        }

        Status = FindNextAttribute(&Context, &Attribute);
    }

    FindCloseAttribute(&Context);
    return NULL;
}

/**
* @name GetFileNameAttributeLength
* @implemented
*
* Returns the size of a given FILENAME_ATTRIBUTE, in bytes.
*
* @param FileNameAttribute
* Pointer to a FILENAME_ATTRIBUTE to determine the size of.
*
* @remarks
* The length of a FILENAME_ATTRIBUTE is variable and is dependent on the length of the file name stored at the end.
* This function operates on the FILENAME_ATTRIBUTE proper, so don't try to pass it a PNTFS_ATTR_RECORD.
*/
ULONG GetFileNameAttributeLength(PFILENAME_ATTRIBUTE FileNameAttribute)
{
    ULONG Length = FIELD_OFFSET(FILENAME_ATTRIBUTE, Name) + (FileNameAttribute->NameLength * sizeof(WCHAR));
    return Length;
}

/**
* @name NtfsHasNtfs3StandardInformation
* @implemented
*
* Whether a file's $STANDARD_INFORMATION has the NTFS 3.0 fields: owner, SecurityId, quota
* and USN. One written by NTFS before 3.0 ends before them.
*/
BOOLEAN
NtfsHasNtfs3StandardInformation(PDEVICE_EXTENSION Vcb,
                                PFILE_RECORD_HEADER FileRecord)
{
    PNTFS_ATTR_CONTEXT Context;
    BOOLEAN Has;

    if (!NT_SUCCESS(FindAttribute(Vcb, FileRecord, AttributeStandardInformation, L"", 0, &Context, NULL)))
        return FALSE;

    Has = AttributeDataLength(Context->pRecord) >= sizeof(STANDARD_INFORMATION);
    ReleaseAttributeContext(Context);

    return Has;
}

PFILENAME_ATTRIBUTE
GetBestFileNameFromRecord(PDEVICE_EXTENSION Vcb,
                          PFILE_RECORD_HEADER FileRecord)
{
    PFILENAME_ATTRIBUTE FileName;

    FileName = GetFileNameFromRecord(Vcb, FileRecord, NTFS_FILE_NAME_POSIX);
    if (FileName == NULL)
    {
        FileName = GetFileNameFromRecord(Vcb, FileRecord, NTFS_FILE_NAME_WIN32);
        if (FileName == NULL)
        {
            FileName = GetFileNameFromRecord(Vcb, FileRecord, NTFS_FILE_NAME_DOS);
        }
    }

    return FileName;
}

/* A resident $FILE_NAME can live in an extension record even when the
 * entire $DATA fits in the base record. Keep the containing record alive
 * for as long as the name is used. Release it with NtfsReleaseAttributeHolder. */
NTSTATUS
NtfsGetFileNameHolder(PDEVICE_EXTENSION Vcb,
                      PFILE_RECORD_HEADER BaseRecord,
                      PFILE_RECORD_HEADER *Holder,
                      PFILENAME_ATTRIBUTE *FileName)
{
    PNTFS_ATTRIBUTE_LIST_ITEM List, Item;
    PFILE_RECORD_HEADER Extension = NULL;
    ULONG Length, Offset;
    NTSTATUS Status;

    *Holder = BaseRecord;
    *FileName = GetBestFileNameFromRecord(Vcb, BaseRecord);
    if (*FileName != NULL)
        return STATUS_SUCCESS;

    Status = NtfsReadAttributeList(Vcb, BaseRecord, &List, &Length);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = STATUS_OBJECT_NAME_NOT_FOUND;
    for (Offset = 0; Offset < Length; Offset += Item->Length)
    {
        Item = (PNTFS_ATTRIBUTE_LIST_ITEM)((PUCHAR)List + Offset);
        if (Length - Offset < NTFS_LIST_ENTRY_NAME_OFFSET ||
            Item->Length < NTFS_LIST_ENTRY_NAME_OFFSET || Item->Length > Length - Offset)
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }
        if (Item->Type != AttributeFileName)
            continue;
        if (Item->NameLength || Item->StartingVCN ||
            (Item->MFTIndex & NTFS_MFT_MASK) == BaseRecord->MFTRecordNumber)
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }

        Extension = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
        if (Extension == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        Status = ReadFileRecord(Vcb, Item->MFTIndex & NTFS_MFT_MASK, Extension);
        if (!NT_SUCCESS(Status))
            break;

        /* Never use a stale list entry to read or update an unrelated file. */
        Status = STATUS_FILE_CORRUPT_ERROR;
        if (!(Extension->Flags & FRH_IN_USE) ||
            NtfsRecordReference(Extension) != Item->MFTIndex ||
            Extension->BaseFileRecord != NtfsRecordReference(BaseRecord))
            break;

        *FileName = NtfsFindResidentName(Vcb, Extension, 0, Item);
        if (*FileName != NULL)
        {
            *Holder = Extension;
            Status = STATUS_SUCCESS;
        }
        break;
    }

    if (Extension && !NT_SUCCESS(Status))
        ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Extension);
    ExFreePoolWithTag(List, TAG_NTFS);
    return Status;
}

/* EOF */
