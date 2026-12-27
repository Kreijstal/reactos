/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests that NTFS survives a damaged file record, and that the other files do
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>
#include "NtfsKmt.h"

#define DATA_SIZE       65536
#define RECORD_SIZE     1024
#define BLOCK_SIZE      4096
#define FILE_COUNT      200

typedef enum _DAMAGE
{
    NoStandardInformation,
    NotInUse,
    NameTooLong,
    MoreClustersThanRuns,
    RunOutsideVolume,
    DataSizeTooBig,
    NoEndMarker,
    MarkedBad,
    DamageCount
} DAMAGE;

static PCSTR const DamageNames[DamageCount] =
{
    "No $STANDARD_INFORMATION",
    "Record not in use",
    "File name longer than its attribute",
    "More clusters than the runs map",
    "Run outside of the volume",
    "More data than allocated",
    "No end marker",
    "Record marked bad"
};

static USHORT Get16(PUCHAR Data, ULONG Offset) { USHORT Value; RtlCopyMemory(&Value, Data + Offset, sizeof(Value)); return Value; }
static ULONG Get32(PUCHAR Data, ULONG Offset) { ULONG Value; RtlCopyMemory(&Value, Data + Offset, sizeof(Value)); return Value; }
static VOID Put32(PUCHAR Data, ULONG Offset, ULONG Value) { RtlCopyMemory(Data + Offset, &Value, sizeof(Value)); }

/* Puts back the bytes that the update sequence number stands in for at the end of each
 * sector, or with Protect puts the number there */
static
VOID
FixSectors(
    _Inout_ PUCHAR Record,
    _In_ ULONG Size,
    _In_ BOOLEAN Protect)
{
    ULONG Usa = Get16(Record, 4), i;

    for (i = 1; i <= Size / 512; i++)
    {
        if (Protect)
        {
            RtlCopyMemory(Record + Usa + 2 * i, Record + i * 512 - 2, 2);
            RtlCopyMemory(Record + i * 512 - 2, Record + Usa, 2);
        }
        else
        {
            RtlCopyMemory(Record + i * 512 - 2, Record + Usa + 2 * i, 2);
        }
    }
}

/* Offset of the first attribute of a type, or of the end marker for 0xFFFFFFFF */
static
ULONG
FindType(
    _In_ PUCHAR Record,
    _In_ ULONG Type)
{
    ULONG Offset, Length;

    for (Offset = Get16(Record, 0x14); Offset < RECORD_SIZE - 0x50; Offset += Length)
    {
        if (Get32(Record, Offset) == Type)
            return Offset;
        Length = Get32(Record, Offset + 4);
        if (Get32(Record, Offset) == 0xFFFFFFFF || Length == 0 || Length > RECORD_SIZE)
            break;
    }
    return 0;
}

static
BOOLEAN
DamageRecord(
    _Inout_ PUCHAR Record,
    _In_ DAMAGE Damage)
{
    ULONG Info = FindType(Record, 0x10);
    ULONG Name = FindType(Record, 0x30);
    ULONG Data = FindType(Record, 0x80);
    ULONG End = FindType(Record, 0xFFFFFFFF);
    PUCHAR Runs;

    if (Info == 0 || Name == 0 || Data == 0 || End == 0 || Record[Data + 8] != 1)
        return FALSE;

    switch (Damage)
    {
        case NoStandardInformation:
            Put32(Record, Info, 0x15);
            break;

        case NotInUse:
            Record[0x16] &= ~1;
            break;

        case NameTooLong:
            Record[Name + Get16(Record, Name + 0x14) + 0x40] = 255;
            break;

        case MoreClustersThanRuns:
            Put32(Record, Data + 0x18, Get32(Record, Data + 0x18) + 1000);
            break;

        case RunOutsideVolume:
            /* The highest byte of the first run's cluster number. With three bytes that is
             * past 32 GB. */
            Runs = Record + Data + Get16(Record, Data + 0x20);
            if ((Runs[0] >> 4) < 3)
                return FALSE;
            Runs[(Runs[0] & 0xF) + (Runs[0] >> 4)] = 0x7F;
            break;

        case DataSizeTooBig:
            Put32(Record, Data + 0x34, 0x100);
            break;

        case NoEndMarker:
            Put32(Record, End, 0x100);
            break;

        case MarkedBad:
            RtlCopyMemory(Record, "BAAD", 4);
            break;

        default:
            return FALSE;
    }
    return TRUE;
}

/* Writes Size bytes at Offset from cluster Lcn, or from the start of the MFT if that is -1,
 * or reads them with Write FALSE. Nobody may use the volume; the next open mounts it again. */
static
NTSTATUS
AccessVolume(
    _In_ WCHAR Letter,
    _In_ LONGLONG Lcn,
    _In_ ULONGLONG Offset,
    _Inout_ PUCHAR Buffer,
    _In_ ULONG Size,
    _In_ BOOLEAN Write)
{
    NTFS_VOLUME_DATA_BUFFER VolumeData;
    ULONG_PTR Length;
    HANDLE Volume;
    NTSTATUS Status;

    Status = NtfsKmtOpenVolume(Letter, FILE_READ_DATA | FILE_WRITE_DATA, &Volume);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtfsKmtFsctl(Volume, FSCTL_GET_NTFS_VOLUME_DATA, NULL, 0, &VolumeData, sizeof(VolumeData), NULL);
    if (NT_SUCCESS(Status))
        Status = NtfsKmtFsctl(Volume, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        if (Lcn == -1)
            Lcn = VolumeData.MftStartLcn.QuadPart;
        Offset += Lcn * VolumeData.BytesPerCluster;
        if (Write)
            Status = NtfsKmtWrite(Volume, Offset, Buffer, Size, &Length);
        else
            Status = NtfsKmtRead(Volume, Offset, Buffer, Size, &Length);
        ok_eq_hex(Status, STATUS_SUCCESS);

        NtfsKmtFsctl(Volume, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, NULL);
        NtfsKmtFsctl(Volume, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0, NULL);
    }
    ZwClose(Volume);
    return Status;
}

/* Gets the file record of a file, and its number */
static
NTSTATUS
ReadRecordOf(
    _In_ WCHAR Letter,
    _In_ PCWSTR Path,
    _In_ ULONG Options,
    _Out_ PULONGLONG Index,
    _Out_ PUCHAR Record)
{
    HANDLE Handle;
    NTSTATUS Status;

    Status = NtfsKmtOpen(&Handle, Path, FILE_READ_ATTRIBUTES | SYNCHRONIZE, Options);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return Status;
    *Index = NtfsKmtQueryFileId(Handle) & 0xFFFFFFFFFFFFULL;
    ZwClose(Handle);

    Status = AccessVolume(Letter, -1, *Index * RECORD_SIZE, Record, RECORD_SIZE, FALSE);
    if (NT_SUCCESS(Status) &&
        skip(RtlEqualMemory(Record, "FILE", 4) && Get32(Record, 0x2C) == (ULONG)*Index,
             "Record %I64u isn't in the first extent of the MFT\n", *Index))
    {
        return STATUS_UNSUCCESSFUL;
    }
    return Status;
}

/* Lists a directory. Returns a bit for each of the names a, b and c. */
static
ULONG
ListNames(
    _In_ PCWSTR Dir)
{
    PFILE_BOTH_DIR_INFORMATION Info, Buffer;
    IO_STATUS_BLOCK IoStatus;
    ULONG Found = 0, Scans = 0;
    HANDLE Handle;
    NTSTATUS Status;

    Status = NtfsKmtOpen(&Handle, Dir, FILE_LIST_DIRECTORY | SYNCHRONIZE, FILE_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return 0;

    Buffer = NtfsKmtAlloc(PAGE_SIZE);
    while (Buffer != NULL && Scans < 10)
    {
        Status = ZwQueryDirectoryFile(Handle, NULL, NULL, NULL, &IoStatus, Buffer, PAGE_SIZE,
                                      FileBothDirectoryInformation, FALSE, NULL, Scans == 0);
        Scans++;
        if (!NT_SUCCESS(Status))
        {
            ok_eq_hex(Status, STATUS_NO_MORE_FILES);
            break;
        }
        for (Info = Buffer; ; Info = (PFILE_BOTH_DIR_INFORMATION)((PUCHAR)Info + Info->NextEntryOffset))
        {
            if (Info->FileNameLength == sizeof(WCHAR) && Info->FileName[0] >= L'a' && Info->FileName[0] <= L'c')
            {
                Found |= 1 << (Info->FileName[0] - L'a');
                ok(Info->EndOfFile.QuadPart == DATA_SIZE, "File %C has %I64d bytes\n",
                   Info->FileName[0], Info->EndOfFile.QuadPart);
                ok(Info->CreationTime.QuadPart != 0, "File %C has no creation time\n", Info->FileName[0]);
            }
            if (Info->NextEntryOffset == 0)
                break;
        }
    }

    if (Buffer != NULL)
        ExFreePoolWithTag(Buffer, NTFS_KMT_TAG);
    ZwClose(Handle);
    return Found;
}

/* Whether the file opens and has its data */
static
NTSTATUS
ReadBack(
    _In_ PCWSTR Path,
    _In_ ULONG Seed,
    _Out_ PUCHAR Buffer)
{
    ULONG_PTR Length = 0;
    HANDLE Handle;
    NTSTATUS Status;

    Status = NtfsKmtOpen(&Handle, Path, FILE_READ_DATA | SYNCHRONIZE, FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtfsKmtRead(Handle, 0, Buffer, DATA_SIZE, &Length);
    if (NT_SUCCESS(Status))
        ok(Length == DATA_SIZE && NtfsKmtCheckPattern(Buffer, DATA_SIZE, Seed, 0) == (SIZE_T)-1,
           "File %lu has other data\n", Seed);
    ZwClose(Handle);
    return Status;
}

START_TEST(NtfsDamagedRecord)
{
    WCHAR Root[MAX_PATH], Dir[MAX_PATH], Path[3][MAX_PATH], Letter;
    PUCHAR Buffer, Good, Bad;
    ULONG i, Found;
    ULONGLONG Index;
    BOOLEAN Damaged;
    NTSTATUS Status;

    if (!NtfsKmtFindVolume(Root, &Letter))
    {
        ok(FALSE, "No writable NTFS volume found (attach an NTFS data disk)\n");
        return;
    }
    Status = NtfsKmtPrepareDirectory(Root, L"kmt_ntfs_damaged", Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    Buffer = NtfsKmtAlloc(DATA_SIZE);
    Good = NtfsKmtAlloc(PAGE_SIZE);
    Bad = NtfsKmtAlloc(PAGE_SIZE);
    if (skip(Buffer != NULL && Good != NULL && Bad != NULL, "Out of memory\n"))
        goto Cleanup;

    for (i = 0; i < 3; i++)
    {
        RtlStringCchPrintfW(Path[i], RTL_NUMBER_OF(Path[i]), L"%ls\\%c", Dir, L'a' + i);
        NtfsKmtFillPattern(Buffer, DATA_SIZE, i, 0);
        Status = NtfsKmtCreateFileWithData(Path[i], Buffer, DATA_SIZE);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }
    Status = ReadRecordOf(Letter, Path[1], FILE_NON_DIRECTORY_FILE, &Index, Good);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    for (i = 0; i < DamageCount; i++)
    {
        RtlCopyMemory(Bad, Good, RECORD_SIZE);
        FixSectors(Bad, RECORD_SIZE, FALSE);
        Damaged = DamageRecord(Bad, i);
        FixSectors(Bad, RECORD_SIZE, TRUE);
        if (!Damaged)
        {
            trace("%s: not possible with this record\n", DamageNames[i]);
            continue;
        }
        Status = AccessVolume(Letter, -1, Index * RECORD_SIZE, Bad, RECORD_SIZE, TRUE);
        if (!NT_SUCCESS(Status))
            break;

        /* The directory still has all three names, and the neighbours are fine */
        Found = ListNames(Dir);
        ok(Found == 7, "%s: found names %lx\n", DamageNames[i], Found);
        Status = ReadBack(Path[0], 0, Buffer);
        ok(Status == STATUS_SUCCESS, "%s: the file before: 0x%lx\n", DamageNames[i], Status);
        Status = ReadBack(Path[1], 1, Buffer);
        ok(Status == STATUS_FILE_CORRUPT_ERROR, "%s: the damaged file: 0x%lx\n", DamageNames[i], Status);
        Status = ReadBack(Path[2], 2, Buffer);
        ok(Status == STATUS_SUCCESS, "%s: the file behind: 0x%lx\n", DamageNames[i], Status);

        Status = AccessVolume(Letter, -1, Index * RECORD_SIZE, Good, RECORD_SIZE, TRUE);
        if (!NT_SUCCESS(Status))
            break;
        Status = ReadBack(Path[1], 1, Buffer);
        ok(Status == STATUS_SUCCESS, "%s: the repaired file: 0x%lx\n", DamageNames[i], Status);
    }

Cleanup:
    if (Buffer != NULL)
        ExFreePoolWithTag(Buffer, NTFS_KMT_TAG);
    if (Good != NULL)
        ExFreePoolWithTag(Good, NTFS_KMT_TAG);
    if (Bad != NULL)
        ExFreePoolWithTag(Bad, NTFS_KMT_TAG);
    Status = NtfsKmtDeleteTree(Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

/* The number of files f000 to f199 a listing has, each only once */
static
ULONG
CountFiles(
    _In_ PCWSTR Dir)
{
    PFILE_NAMES_INFORMATION Info, Buffer;
    BOOLEAN Seen[FILE_COUNT];
    IO_STATUS_BLOCK IoStatus;
    ULONG Found = 0, Scans, Number;
    HANDLE Handle;
    NTSTATUS Status;

    RtlZeroMemory(Seen, sizeof(Seen));
    Status = NtfsKmtOpen(&Handle, Dir, FILE_LIST_DIRECTORY | SYNCHRONIZE, FILE_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return 0;

    Buffer = NtfsKmtAlloc(PAGE_SIZE);
    for (Scans = 0; Buffer != NULL && Scans < 100; Scans++)
    {
        Status = ZwQueryDirectoryFile(Handle, NULL, NULL, NULL, &IoStatus, Buffer, PAGE_SIZE,
                                      FileNamesInformation, FALSE, NULL, Scans == 0);
        if (!NT_SUCCESS(Status))
            break;
        for (Info = Buffer; ; Info = (PFILE_NAMES_INFORMATION)((PUCHAR)Info + Info->NextEntryOffset))
        {
            if (Info->FileNameLength == 4 * sizeof(WCHAR) && Info->FileName[0] == L'f')
            {
                Number = (Info->FileName[1] - L'0') * 100 + (Info->FileName[2] - L'0') * 10 + Info->FileName[3] - L'0';
                if (Number < FILE_COUNT && !Seen[Number])
                {
                    Seen[Number] = TRUE;
                    Found++;
                }
            }
            if (Info->NextEntryOffset == 0)
                break;
        }
    }
    ok_eq_hex(Status, STATUS_NO_MORE_FILES);

    if (Buffer != NULL)
        ExFreePoolWithTag(Buffer, NTFS_KMT_TAG);
    ZwClose(Handle);
    return Found;
}

/* Makes the first index block of a directory its own child, for names behind its last one.
 * The name of a file that would go there is returned in Name. */
static
BOOLEAN
LoopBlock(
    _Inout_ PUCHAR Block,
    _Out_writes_(16) PWCHAR Name)
{
    ULONG Last = 0, Entry, Total;
    ULONGLONG Vcn;

    if (!RtlEqualMemory(Block, "INDX", 4) || Get16(Block, 6) != BLOCK_SIZE / 512 + 1)
        return FALSE;
    FixSectors(Block, BLOCK_SIZE, FALSE);

    Total = Get32(Block, 0x18 + 4);
    for (Entry = 0x18 + Get32(Block, 0x18); !(Block[Entry + 0x0C] & 2); Entry += Get16(Block, Entry + 8))
    {
        Last = Entry;
        if (Get16(Block, Entry + 8) == 0 || Entry + Get16(Block, Entry + 8) >= 0x18 + Total)
            return FALSE;
    }
    if (Last == 0 || Get16(Block, Entry + 8) != 0x10 || Total + 8 > Get32(Block, 0x18 + 8) ||
        Block[Last + 0x10 + 0x40] != 4)
    {
        return FALSE;
    }

    RtlCopyMemory(Name, Block + Last + 0x10 + 0x42, 4 * sizeof(WCHAR));
    Name[4] = L'a';
    Name[5] = UNICODE_NULL;

    Block[Entry + 8] = 0x18;
    Block[Entry + 0x0C] |= 1;
    RtlCopyMemory(&Vcn, Block + 0x10, sizeof(Vcn));
    RtlCopyMemory(Block + Entry + 0x10, &Vcn, sizeof(Vcn));
    Put32(Block, 0x18 + 4, Total + 8);
    Block[0x18 + 0x0C] |= 1;

    FixSectors(Block, BLOCK_SIZE, TRUE);
    return TRUE;
}

/* Whether the attribute at Offset in the record Index is in an attribute list */
static
BOOLEAN
IsListed(
    _In_ PUCHAR List,
    _In_ ULONG Length,
    _In_ PUCHAR Record,
    _In_ ULONG Offset,
    _In_ ULONG Index)
{
    ULONG Item;

    for (Item = 0; Item + 0x1A <= Length && Get16(List, Item + 4) != 0; Item += Get16(List, Item + 4))
    {
        if (Get32(List, Item) == Get32(Record, Offset) &&
            Get32(List, Item + 0x10) == Index &&
            Get16(List, Item + 0x18) == Get16(Record, Offset + 0x0E))
        {
            return TRUE;
        }
    }
    return FALSE;
}

/* A directory that has its attributes in several records, before it gets many files */
START_TEST(NtfsAttributeList)
{
    WCHAR Root[MAX_PATH], Dir[MAX_PATH], Path[MAX_PATH], Letter;
    PUCHAR Record, List, Runs;
    ULONG i, Offset, Failed = 0, Found, Length, Listed = 0;
    ULONGLONG Index;
    LONGLONG Lcn = 0;
    NTSTATUS Status;

    if (!NtfsKmtFindVolume(Root, &Letter))
    {
        ok(FALSE, "No writable NTFS volume found (attach an NTFS data disk)\n");
        return;
    }
    Status = NtfsKmtPrepareDirectory(Root, L"kmt_ntfs_attrlist", Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    Record = NtfsKmtAlloc(RECORD_SIZE);
    List = NtfsKmtAlloc(BLOCK_SIZE);
    if (skip(Record != NULL && List != NULL, "Out of memory\n"))
        goto Cleanup;

    for (i = 0; i < 20; i++)
    {
        RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls:stream_%lu", Dir, i);
        if (!NT_SUCCESS(NtfsKmtCreateFileWithData(Path, DamageNames, 64)))
            Failed++;
    }
    for (i = 0; i < FILE_COUNT; i++)
    {
        RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls\\f%03lu", Dir, i);
        if (!NT_SUCCESS(NtfsKmtCreateFileWithData(Path, "x", 1)))
            Failed++;
    }
    ok(Failed == 0, "%lu files not created\n", Failed);

    Status = ReadRecordOf(Letter, Dir, FILE_DIRECTORY_FILE, &Index, Record);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    FixSectors(Record, RECORD_SIZE, FALSE);

    Offset = FindType(Record, 0x20);
    ok(Offset != 0, "No attribute list\n");
    if (Offset != 0)
    {
        if (Record[Offset + 8] == 0)
        {
            Length = Get32(Record, Offset + 0x10);
            RtlCopyMemory(List, Record + Offset + Get16(Record, Offset + 0x14), Length);
        }
        else
        {
            Length = min(Get32(Record, Offset + 0x30), BLOCK_SIZE);
            Runs = Record + Offset + Get16(Record, Offset + 0x20);
            RtlCopyMemory(&Lcn, Runs + 1 + (Runs[0] & 0xF), Runs[0] >> 4);
            Status = AccessVolume(Letter, Lcn, 0, List, BLOCK_SIZE, FALSE);
            if (!NT_SUCCESS(Status))
                goto Cleanup;
        }

        /* Other systems only know the attributes that are listed */
        for (Offset = Get16(Record, 0x14); Get32(Record, Offset) != 0xFFFFFFFF; Offset += Get32(Record, Offset + 4))
        {
            if (Get32(Record, Offset) == 0x20)
                continue;
            ok(IsListed(List, Length, Record, Offset, (ULONG)Index),
               "Attribute 0x%lx, instance %u isn't in the attribute list\n",
               Get32(Record, Offset), Get16(Record, Offset + 0x0E));
        }
        for (Offset = 0; Offset + 0x1A <= Length && Get16(List, Offset + 4) != 0; Offset += Get16(List, Offset + 4))
        {
            if (Get32(List, Offset) == 0x90)
                Listed |= 1;
            else if (Get32(List, Offset) == 0xA0)
                Listed |= 2;
            else if (Get32(List, Offset) == 0xB0)
                Listed |= 4;
        }
        ok(Listed == 7, "Index root, allocation and bitmap: %lx are listed\n", Listed);
    }

    Found = CountFiles(Dir);
    ok(Found == FILE_COUNT, "Found %lu files\n", Found);

Cleanup:
    if (Record != NULL)
        ExFreePoolWithTag(Record, NTFS_KMT_TAG);
    if (List != NULL)
        ExFreePoolWithTag(List, NTFS_KMT_TAG);
    Status = NtfsKmtDeleteTree(Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

START_TEST(NtfsDamagedIndex)
{
    WCHAR Root[MAX_PATH], Dir[MAX_PATH], Path[MAX_PATH], Name[16], Letter;
    PUCHAR Record, Good, Bad, Runs;
    ULONG i, Offset, Failed = 0, Found;
    ULONGLONG Index;
    LONGLONG Lcn = 0;
    NTSTATUS Status;

    if (!NtfsKmtFindVolume(Root, &Letter))
    {
        ok(FALSE, "No writable NTFS volume found (attach an NTFS data disk)\n");
        return;
    }
    Status = NtfsKmtPrepareDirectory(Root, L"kmt_ntfs_badindex", Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    Record = NtfsKmtAlloc(RECORD_SIZE);
    Good = NtfsKmtAlloc(BLOCK_SIZE);
    Bad = NtfsKmtAlloc(BLOCK_SIZE);
    if (skip(Record != NULL && Good != NULL && Bad != NULL, "Out of memory\n"))
        goto Cleanup;

    for (i = 0; i < FILE_COUNT; i++)
    {
        RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls\\f%03lu", Dir, i);
        if (!NT_SUCCESS(NtfsKmtCreateFileWithData(Path, "x", 1)))
            Failed++;
    }
    ok(Failed == 0, "%lu files not created\n", Failed);

    Status = ReadRecordOf(Letter, Dir, FILE_DIRECTORY_FILE, &Index, Record);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    FixSectors(Record, RECORD_SIZE, FALSE);

    /* The first run of $INDEX_ALLOCATION */
    Offset = FindType(Record, 0xA0);
    if (skip(Offset != 0, "The directory has no index allocation in its record\n"))
        goto Cleanup;
    Runs = Record + Offset + Get16(Record, Offset + 0x20);
    RtlCopyMemory(&Lcn, Runs + 1 + (Runs[0] & 0xF), Runs[0] >> 4);

    Status = AccessVolume(Letter, Lcn, 0, Good, BLOCK_SIZE, FALSE);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    RtlCopyMemory(Bad, Good, BLOCK_SIZE);
    if (skip(LoopBlock(Bad, Name), "Unexpected index block\n"))
        goto Cleanup;

    Status = AccessVolume(Letter, Lcn, 0, Bad, BLOCK_SIZE, TRUE);
    if (NT_SUCCESS(Status))
    {
        trace("The block is its own child\n");
        Found = CountFiles(Dir);
        ok(Found == FILE_COUNT, "Found %lu files\n", Found);

        /* What is behind the last name of the block is lost, the rest is fine */
        RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls\\%ls", Dir, Name);
        trace("Creating %ls\n", Name);
        Status = NtfsKmtCreateFileWithData(Path, "x", 1);
        ok(!NT_SUCCESS(Status), "Created a file in a loop: 0x%lx\n", Status);
        Found = CountFiles(Dir);
        ok(Found == FILE_COUNT, "Found %lu files\n", Found);

        AccessVolume(Letter, Lcn, 0, Good, BLOCK_SIZE, TRUE);
        Status = NtfsKmtCreateFileWithData(Path, "x", 1);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Found = CountFiles(Dir);
        ok(Found == FILE_COUNT, "Found %lu files\n", Found);
    }

    /* An index bitmap without the bits of its blocks */
    Offset = FindType(Record, 0xB0);
    if (Offset != 0 && Record[Offset + 8] == 0)
    {
        RtlCopyMemory(Bad, Record, RECORD_SIZE);
        Put32(Bad, Offset + 0x10, 0);
        FixSectors(Bad, RECORD_SIZE, TRUE);
        FixSectors(Record, RECORD_SIZE, TRUE);
        Status = AccessVolume(Letter, -1, Index * RECORD_SIZE, Bad, RECORD_SIZE, TRUE);
        if (NT_SUCCESS(Status))
        {
            trace("The bitmap is empty\n");
            Found = CountFiles(Dir);
            ok(Found < FILE_COUNT, "Found %lu files\n", Found);
            AccessVolume(Letter, -1, Index * RECORD_SIZE, Record, RECORD_SIZE, TRUE);
            Found = CountFiles(Dir);
            ok(Found == FILE_COUNT, "Found %lu files\n", Found);
        }
    }

Cleanup:
    if (Record != NULL)
        ExFreePoolWithTag(Record, NTFS_KMT_TAG);
    if (Good != NULL)
        ExFreePoolWithTag(Good, NTFS_KMT_TAG);
    if (Bad != NULL)
        ExFreePoolWithTag(Bad, NTFS_KMT_TAG);
    Status = NtfsKmtDeleteTree(Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

/* The first four records of the MFT have copies in $MFTMirr. A record the power failed on
 * is read from there, and put back; a copy that fell behind is made anew. */
START_TEST(NtfsMftMirror)
{
    NTFS_VOLUME_DATA_BUFFER VolumeData;
    WCHAR Root[MAX_PATH], Letter;
    PUCHAR Main, Copy;
    LONGLONG CopyLcn;
    HANDLE Volume;
    ULONG i;
    NTSTATUS Status;

    if (!NtfsKmtFindVolume(Root, &Letter))
    {
        ok(FALSE, "No writable NTFS volume found (attach an NTFS data disk)\n");
        return;
    }
    Status = NtfsKmtOpenVolume(Letter, FILE_READ_DATA, &Volume);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    Status = NtfsKmtFsctl(Volume, FSCTL_GET_NTFS_VOLUME_DATA, NULL, 0, &VolumeData, sizeof(VolumeData), NULL);
    ZwClose(Volume);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status) ||
        skip(VolumeData.BytesPerFileRecordSegment == RECORD_SIZE, "Other size of file records\n"))
    {
        return;
    }
    CopyLcn = VolumeData.Mft2StartLcn.QuadPart;

    Main = NtfsKmtAlloc(BLOCK_SIZE);
    Copy = NtfsKmtAlloc(BLOCK_SIZE);
    if (skip(Main != NULL && Copy != NULL, "Out of memory\n"))
        goto Cleanup;

    /* Round 0 to 3: this record is half written. 4 to 7: the same with its copy. 8: the copy of
     * record 0 is an old one. */
    for (i = 0; i <= 2 * 4; i++)
    {
        LONGLONG Lcn = i < 4 ? -1 : CopyLcn;

        Status = AccessVolume(Letter, Lcn, 0, Main, BLOCK_SIZE, FALSE);
        if (!NT_SUCCESS(Status))
            break;
        if (i < 8)
            Main[(i % 4) * RECORD_SIZE + 1022] ^= 0x55;
        else
            Main[8] ^= 0x55;
        Status = AccessVolume(Letter, Lcn, 0, Main, BLOCK_SIZE, TRUE);
        if (!NT_SUCCESS(Status))
            break;

        /* Mounts the volume */
        Status = AccessVolume(Letter, -1, 0, Main, BLOCK_SIZE, FALSE);
        ok(NT_SUCCESS(Status), "Round %lu: the volume isn't there: 0x%lx\n", i, Status);
        if (!NT_SUCCESS(Status))
            break;
        Status = AccessVolume(Letter, CopyLcn, 0, Copy, BLOCK_SIZE, FALSE);
        if (!NT_SUCCESS(Status))
            break;
        ok(Main[(i % 4) * RECORD_SIZE + 1022] == Main[(i % 4) * RECORD_SIZE + Get16(Main + (i % 4) * RECORD_SIZE, 4)],
           "Round %lu: the record is still damaged\n", i);
        ok(RtlEqualMemory(Main, Copy, BLOCK_SIZE), "Round %lu: the records and their copies differ\n", i);
    }

Cleanup:
    if (Main != NULL)
        ExFreePoolWithTag(Main, NTFS_KMT_TAG);
    if (Copy != NULL)
        ExFreePoolWithTag(Copy, NTFS_KMT_TAG);
}
