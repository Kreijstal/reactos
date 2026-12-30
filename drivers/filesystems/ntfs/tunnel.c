/*
 * PROJECT:     ReactOS NTFS file system driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tunneling of names and creation times
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * Programs save a file by writing a new one, deleting or renaming the old one, and giving
 * its name to the new one. For some seconds the name keeps the creation time and the other
 * name (8.3 or long) of the file that had it, for the next file that gets it.
 */

/* INCLUDES *****************************************************************/

#include "ntfs.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS ****************************************************************/

/* Whether the last component of the name the file object was opened with is Name */
static
BOOLEAN
NtfsOpenedByName(
    _In_ PFILE_OBJECT FileObject,
    _In_ PUNICODE_STRING Name)
{
    UNICODE_STRING Last = FileObject->FileName;
    USHORT Length = Last.Length / sizeof(WCHAR);
    USHORT Start = Length;

    while (Start != 0 && Last.Buffer[Start - 1] != L'\\')
        Start--;

    Last.Buffer += Start;
    Last.Length = Last.MaximumLength = (Length - Start) * sizeof(WCHAR);
    return RtlEqualUnicodeString(&Last, Name, TRUE);
}

/**
* @name NtfsTunnelFileName
*
* Remembers a name that is about to leave a directory. The caller holds DirResource.
*
* @param FileObject
* The handle the name goes away through: a file opened by its 8.3 name is remembered
* under that one.
*/
VOID
NtfsTunnelFileName(
    _In_ PNTFS_VCB Vcb,
    _In_ PNTFS_FCB Fcb,
    _In_ PFILE_OBJECT FileObject)
{
    PFILENAME_ATTRIBUTE *Names, Found = NULL, Dos = NULL;
    PFILE_RECORD_HEADER Record;
    PSTANDARD_INFORMATION Info;
    UNICODE_STRING ShortName = {0}, LongName;
    LARGE_INTEGER CreationTime;
    ULONG Count, i;
    NTSTATUS Status;

    /* A directory has no tunneled name of its own, as with FAT */
    if (NtfsFCBIsDirectory(Fcb) || Fcb->Stream[0] != UNICODE_NULL)
        return;

    Record = ExAllocateFromNPagedLookasideList(&Vcb->FileRecLookasideList);
    if (Record == NULL)
        return;

    Status = ReadFileRecord(Vcb, Fcb->MFTIndex, Record);
    if (!NT_SUCCESS(Status))
        goto FreeRecord;
    Info = GetStandardInformationFromRecord(Vcb, Record);
    if (Info == NULL)
        goto FreeRecord;
    CreationTime.QuadPart = Info->CreationTime;

    Status = NtfsGetFileNames(Vcb, Record, &Names, &Count);
    if (!NT_SUCCESS(Status))
        goto FreeRecord;

    RtlInitUnicodeString(&LongName, Fcb->ObjectName + 1);
    for (i = 0; i < Count; i++)
    {
        if ((Names[i]->DirectoryFileReferenceNumber & NTFS_MFT_MASK) != Fcb->ParentMFTIndex)
            continue;
        if (Names[i]->NameType == NTFS_FILE_NAME_DOS)
            Dos = Names[i];
        else if (Names[i]->NameLength * sizeof(WCHAR) == LongName.Length &&
                 NtfsAttributeNamesEqual(Vcb, Names[i]->Name, LongName.Buffer, Names[i]->NameLength))
            Found = Names[i];
    }

    if (Found != NULL)
    {
        LongName.Buffer = Found->Name;
        LongName.Length = LongName.MaximumLength = Found->NameLength * sizeof(WCHAR);
        if (Dos != NULL && Found->NameType == NTFS_FILE_NAME_WIN32)
        {
            ShortName.Buffer = Dos->Name;
            ShortName.Length = ShortName.MaximumLength = Dos->NameLength * sizeof(WCHAR);
        }

        FsRtlAddToTunnelCache(&Vcb->Tunnel,
                              Found->DirectoryFileReferenceNumber,
                              &ShortName,
                              &LongName,
                              ShortName.Length != 0 && NtfsOpenedByName(FileObject, &ShortName),
                              sizeof(CreationTime),
                              &CreationTime);
    }

    NtfsFreeFileNames(Names, Count);

FreeRecord:
    ExFreeToNPagedLookasideList(&Vcb->FileRecLookasideList, Record);
}

/**
* @name NtfsFindTunneledName
*
* Looks for what is remembered of Name in a directory. When this returns TRUE, free Tunneled
* with NtfsFreeTunneledName.
*/
BOOLEAN
NtfsFindTunneledName(
    _In_ PNTFS_VCB Vcb,
    _In_ ULONGLONG ParentReference,
    _In_ PCUNICODE_STRING Name,
    _Out_ PNTFS_TUNNELED_NAME Tunneled)
{
    ULONG Length = sizeof(Tunneled->CreationTime);

    Tunneled->ShortName.Buffer = Tunneled->ShortBuffer;
    Tunneled->ShortName.Length = 0;
    Tunneled->ShortName.MaximumLength = sizeof(Tunneled->ShortBuffer);
    Tunneled->LongName.Buffer = Tunneled->LongBuffer;
    Tunneled->LongName.Length = 0;
    Tunneled->LongName.MaximumLength = sizeof(Tunneled->LongBuffer);

    return FsRtlFindInTunnelCache(&Vcb->Tunnel,
                                  ParentReference,
                                  (PUNICODE_STRING)Name,
                                  &Tunneled->ShortName,
                                  &Tunneled->LongName,
                                  &Length,
                                  &Tunneled->CreationTime);
}

VOID
NtfsFreeTunneledName(
    _In_ PNTFS_TUNNELED_NAME Tunneled)
{
    /* The cache allocates a buffer for a name that is longer than ours */
    if (Tunneled->LongName.Buffer != NULL && Tunneled->LongName.Buffer != Tunneled->LongBuffer)
        ExFreePool(Tunneled->LongName.Buffer);
}

/* EOF */
