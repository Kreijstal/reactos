/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     NTFS fragmented allocation, record overflow and truncation
 */

#include <kmt_test.h>
#include "NtfsKmt.h"

static NTSTATUS
Reserve(HANDLE File, ULONGLONG Size)
{
    FILE_ALLOCATION_INFORMATION Allocation;
    IO_STATUS_BLOCK IoStatus;

    Allocation.AllocationSize.QuadPart = Size;
    return ZwSetInformationFile(File, &IoStatus, &Allocation, sizeof(Allocation), FileAllocationInformation);
}

static NTSTATUS
SetSize(HANDLE File, ULONGLONG Size)
{
    FILE_END_OF_FILE_INFORMATION End;
    IO_STATUS_BLOCK IoStatus;

    End.EndOfFile.QuadPart = Size;
    return ZwSetInformationFile(File, &IoStatus, &End, sizeof(End), FileEndOfFileInformation);
}

static VOID
TestCrowdedGrowth(PCWSTR Root, ULONG StreamCount)
{
    WCHAR Dir[MAX_PATH], Path[MAX_PATH], OtherPath[MAX_PATH], StreamPath[MAX_PATH];
    HANDLE File = NULL, Blocker = NULL, Stream = NULL;
    FILE_FS_SIZE_INFORMATION VolumeSize;
    FILE_STANDARD_INFORMATION Before, After;
    IO_STATUS_BLOCK IoStatus;
    UCHAR Data[64], ReadBack[64];
    PUCHAR Buffer = NULL;
    ULONG i, j, ClusterSize, Length;
    ULONG_PTR Returned;
    NTSTATUS Status;
    BOOLEAN Zero;

    Status = NtfsKmtPrepareDirectory(Root, StreamCount == 8 ? L"KMT_NTFS_ALLOC_SMALL" : L"KMT_NTFS_ALLOC_LARGE", Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) return;
    NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Dir, L"grow.bin");
    NtfsKmtJoin(OtherPath, RTL_NUMBER_OF(OtherPath), Dir, L"blocker.bin");
    RtlFillMemory(Data, sizeof(Data), 'U');
    Status = NtfsKmtCreateFileWithData(Path, Data, sizeof(Data));
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;

    /* Fill the file record with resident attributes. Growing its default
     * stream must preserve every named stream when mapping pairs need room. */
    for (i = 0; i < StreamCount; i++)
    {
        RtlStringCchPrintfW(StreamPath, RTL_NUMBER_OF(StreamPath), L"%ls:s%02lu", Path, i);
        for (j = 0; j < sizeof(Data); j++) Data[j] = (UCHAR)(i + j);
        Status = NtfsKmtCreateFileWithData(StreamPath, Data, sizeof(Data));
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status)) goto Cleanup;
    }
    Status = NtfsKmtOpen(&File, Path, FILE_ALL_ACCESS, FILE_NON_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = NtfsKmtCreate(&Blocker, NULL, OtherPath, FILE_ALL_ACCESS, FILE_ATTRIBUTE_NORMAL,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           FILE_CREATE, FILE_NON_DIRECTORY_FILE, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = ZwQueryVolumeInformationFile(File, &IoStatus, &VolumeSize, sizeof(VolumeSize), FileFsSizeInformation);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    ClusterSize = VolumeSize.SectorsPerAllocationUnit * VolumeSize.BytesPerSector;

    /* Interleave reservations to exercise disjoint mapping pairs. Allocation
     * is distinct from EOF, and closing the blocker would release its reserve. */
    for (i = 1; i <= 32; i++)
    {
        Status = Reserve(File, (ULONGLONG)i * ClusterSize);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status)) goto Cleanup;
        Status = Reserve(Blocker, (ULONGLONG)i * ClusterSize);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status)) goto Cleanup;
    }
    Status = NtfsKmtQueryInfo(File, &Before, sizeof(Before), FileStandardInformation, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_longlong(Before.EndOfFile.QuadPart, sizeof(Data));
    ok(Before.AllocationSize.QuadPart >= 32 * (ULONGLONG)ClusterSize, "reservation was lost\n");

    Status = Reserve(File, ((ULONGLONG)VolumeSize.TotalAllocationUnits.QuadPart + 1) * ClusterSize);
    ok_eq_hex(Status, STATUS_DISK_FULL);
    Status = NtfsKmtQueryInfo(File, &After, sizeof(After), FileStandardInformation, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_longlong(After.EndOfFile.QuadPart, Before.EndOfFile.QuadPart);
    ok_eq_longlong(After.AllocationSize.QuadPart, Before.AllocationSize.QuadPart);

    Status = SetSize(File, 32 * (ULONGLONG)ClusterSize);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = NtfsKmtRead(File, 0, ReadBack, sizeof(ReadBack), &Returned);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Returned, sizeof(ReadBack));
    RtlFillMemory(Data, sizeof(Data), 'U');
    ok(RtlEqualMemory(ReadBack, Data, sizeof(Data)), "growing changed existing data\n");
    Status = NtfsKmtRead(File, 31 * (ULONGLONG)ClusterSize, ReadBack, sizeof(ReadBack), &Returned);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Returned, sizeof(ReadBack));
    Zero = TRUE;
    for (j = 0; j < sizeof(ReadBack); j++) if (ReadBack[j] != 0) Zero = FALSE;
    ok(Zero, "newly initialized allocation is not zero\n");

    /* NTFS truncates to the cluster-rounded allocation, unlike FAT's
     * byte-exact allocation shrink (MS-FSA 2.1.5.15.1, footnote 178). */
    Status = Reserve(File, 2 * (ULONGLONG)ClusterSize + 1);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = NtfsKmtQueryInfo(File, &After, sizeof(After), FileStandardInformation, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_longlong(After.EndOfFile.QuadPart, 3 * (ULONGLONG)ClusterSize);
    ok_eq_longlong(After.AllocationSize.QuadPart, 3 * (ULONGLONG)ClusterSize);
    Status = Reserve(File, 3 * (ULONGLONG)ClusterSize - 1);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = NtfsKmtQueryInfo(File, &After, sizeof(After), FileStandardInformation, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_longlong(After.EndOfFile.QuadPart, 3 * (ULONGLONG)ClusterSize);
    ok_eq_longlong(After.AllocationSize.QuadPart, 3 * (ULONGLONG)ClusterSize);

    Status = SetSize(File, 1);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = NtfsKmtWrite(File, 65536 + 7, "V", 1, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    ZwClose(Blocker); Blocker = NULL;
    ZwClose(File); File = NULL;
    Status = NtfsKmtOpen(&File, Path, GENERIC_READ, FILE_NON_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Length = 65536 + 8;
    Buffer = NtfsKmtAlloc(Length);
    if (Buffer == NULL) { ok(FALSE, "read buffer allocation failed\n"); goto Cleanup; }
    Status = NtfsKmtRead(File, 0, Buffer, Length, &Returned);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Returned, Length);
    if (NT_SUCCESS(Status) && Returned == Length)
    {
        ok(Buffer[0] == 'U' && Buffer[Length - 1] == 'V', "truncate/regrow lost boundary bytes\n");
        Zero = TRUE;
        for (j = 1; j < Length - 1; j++) if (Buffer[j] != 0) Zero = FALSE;
        ok(Zero, "truncate/regrow exposed old allocation contents\n");
    }
    for (i = 0; i < StreamCount; i++)
    {
        RtlStringCchPrintfW(StreamPath, RTL_NUMBER_OF(StreamPath), L"%ls:s%02lu", Path, i);
        Status = NtfsKmtOpen(&Stream, StreamPath, GENERIC_READ, FILE_NON_DIRECTORY_FILE);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status)) goto Cleanup;
        Status = NtfsKmtRead(Stream, 0, ReadBack, sizeof(ReadBack), &Returned);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok_eq_ulongptr(Returned, sizeof(ReadBack));
        for (j = 0; j < sizeof(Data); j++) Data[j] = (UCHAR)(i + j);
        ok(RtlEqualMemory(ReadBack, Data, sizeof(Data)), "named stream %lu changed during growth\n", i);
        ZwClose(Stream); Stream = NULL;
    }
Cleanup:
    if (Buffer != NULL) NtfsKmtFree(Buffer);
    if (Stream != NULL) ZwClose(Stream);
    if (Blocker != NULL) ZwClose(Blocker);
    if (File != NULL) ZwClose(File);
    Status = NtfsKmtDeleteTree(Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

static VOID
TestFailedResidentGrowth(PCWSTR Root)
{
    WCHAR Path[MAX_PATH];
    HANDLE File = NULL;
    FILE_FS_SIZE_INFORMATION Size;
    FILE_STANDARD_INFORMATION Standard;
    IO_STATUS_BLOCK IoStatus;
    UCHAR Data[600], ReadBack[600];
    ULONG_PTR Read;
    NTSTATUS Status;
    ULONG i;

    NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Root, L"KMT_NTFS_RESIDENT_FULL.bin");
    for (i = 0; i < sizeof(Data); i++) Data[i] = (UCHAR)(i * 37 + 11);
    Status = NtfsKmtCreateFileWithData(Path, Data, sizeof(Data));
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) return;
    Status = NtfsKmtOpen(&File, Path, FILE_ALL_ACCESS, FILE_NON_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = ZwQueryVolumeInformationFile(File, &IoStatus, &Size, sizeof(Size), FileFsSizeInformation);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = SetSize(File, ((ULONGLONG)Size.TotalAllocationUnits.QuadPart + 1) *
                           Size.SectorsPerAllocationUnit * Size.BytesPerSector);
    ok_eq_hex(Status, STATUS_DISK_FULL);
    Status = NtfsKmtQueryStandard(File, &Standard);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_longlong(Standard.EndOfFile.QuadPart, sizeof(Data));
    Status = NtfsKmtRead(File, 0, ReadBack, sizeof(ReadBack), &Read);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Read, sizeof(ReadBack));
    ok(RtlEqualMemory(Data, ReadBack, sizeof(Data)), "failed growth lost the resident value\n");
    ZwClose(File); File = NULL;
    Status = NtfsKmtOpen(&File, Path, GENERIC_READ, FILE_NON_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = NtfsKmtQueryStandard(File, &Standard);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_longlong(Standard.EndOfFile.QuadPart, sizeof(Data));
    Status = NtfsKmtRead(File, 0, ReadBack, sizeof(ReadBack), &Read);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Read, sizeof(ReadBack));
    ok(RtlEqualMemory(Data, ReadBack, sizeof(Data)), "resident data was lost after reopen\n");
Cleanup:
    if (File != NULL) ZwClose(File);
    Status = NtfsKmtDelete(Path);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

#define EXTENT_SEED 0x1721

/* Appends Count clusters to File from cluster Start, each followed by one of
 * Other's, so that every cluster File gets is a run of its own. Returns the
 * clusters appended. */
static ULONG
GrowInterleaved(HANDLE File, HANDLE Other, PUCHAR Buffer, ULONG ClusterSize, ULONG Start, ULONG Count)
{
    ULONG i;
    NTSTATUS Status;

    for (i = 0; i < Count; i++)
    {
        ULONGLONG Offset = (ULONGLONG)(Start + i) * ClusterSize;

        NtfsKmtFillPattern(Buffer, ClusterSize, EXTENT_SEED, Offset);
        Status = NtfsKmtWrite(File, Offset, Buffer, ClusterSize, NULL);
        if (!NT_SUCCESS(Status))
        {
            ok(FALSE, "Appending cluster %lu failed with 0x%lx\n", Start + i, Status);
            break;
        }
        RtlFillMemory(Buffer, ClusterSize, 'O');
        Status = NtfsKmtWrite(Other, (ULONGLONG)(Start + i) * ClusterSize, Buffer, ClusterSize, NULL);
        if (!NT_SUCCESS(Status))
        {
            ok(FALSE, "Appending to the other file failed with 0x%lx\n", Status);
            break;
        }
    }
    return i;
}

/* File reads back its Count clusters of pattern */
static VOID
CheckClusters(HANDLE File, PUCHAR Buffer, ULONG ClusterSize, ULONG Count, PCSTR When)
{
    ULONG_PTR Read;
    NTSTATUS Status;
    ULONG i;

    for (i = 0; i < Count; i++)
    {
        Status = NtfsKmtRead(File, (ULONGLONG)i * ClusterSize, Buffer, ClusterSize, &Read);
        if (!NT_SUCCESS(Status) || Read != ClusterSize ||
            NtfsKmtCheckPattern(Buffer, ClusterSize, EXTENT_SEED, (ULONGLONG)i * ClusterSize) != (SIZE_T)-1)
        {
            ok(FALSE, "%s: cluster %lu reads back wrong (0x%lx, %Iu bytes)\n", When, i, Status, Read);
            return;
        }
    }
}

static ULONG
CountExtents(HANDLE File)
{
    STARTING_VCN_INPUT_BUFFER Vcn;
    PRETRIEVAL_POINTERS_BUFFER Pointers;
    ULONG Size = 256 * 1024, Count = 0;
    NTSTATUS Status;

    Pointers = NtfsKmtAlloc(Size);
    if (Pointers == NULL)
        return 0;
    Vcn.StartingVcn.QuadPart = 0;
    Status = NtfsKmtFsctl(File, FSCTL_GET_RETRIEVAL_POINTERS, &Vcn, sizeof(Vcn), Pointers, Size, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
        Count = Pointers->ExtentCount;
    NtfsKmtFree(Pointers);
    return Count;
}

/* The mapping pairs of a file on fragmented space outgrow its file record.
 * Like Windows, NTFS then splits $DATA into extents in extension records,
 * named by the $ATTRIBUTE_LIST, and the file grows on: growth must not fail
 * with STATUS_DISK_FULL while the volume has room (bug 1721). */
static VOID
TestAttributeExtents(PCWSTR Root)
{
    const ULONG Runs = 1200, Regrowth = 400, Kept = 16;
    WCHAR Dir[MAX_PATH], Path[MAX_PATH], OtherPath[MAX_PATH];
    HANDLE File = NULL, Other = NULL;
    FILE_FS_SIZE_INFORMATION VolumeSize;
    FILE_STANDARD_INFORMATION Standard;
    IO_STATUS_BLOCK IoStatus;
    PUCHAR Buffer = NULL;
    ULONG ClusterSize, Grown, Extents;
    NTSTATUS Status;

    Status = NtfsKmtPrepareDirectory(Root, L"KMT_NTFS_ALLOC_EXTENTS", Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) return;
    NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Dir, L"extents.bin");
    NtfsKmtJoin(OtherPath, RTL_NUMBER_OF(OtherPath), Dir, L"other.bin");
    Status = NtfsKmtCreate(&File, NULL, Path, FILE_ALL_ACCESS, FILE_ATTRIBUTE_NORMAL, 0,
                           FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = NtfsKmtCreate(&Other, NULL, OtherPath, FILE_ALL_ACCESS, FILE_ATTRIBUTE_NORMAL, 0,
                           FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = ZwQueryVolumeInformationFile(File, &IoStatus, &VolumeSize, sizeof(VolumeSize), FileFsSizeInformation);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    ClusterSize = VolumeSize.SectorsPerAllocationUnit * VolumeSize.BytesPerSector;
    if ((ULONGLONG)VolumeSize.AvailableAllocationUnits.QuadPart < 4ULL * (Runs + Regrowth))
    {
        skip(FALSE, "Not enough free space for %lu clusters\n", 4 * (Runs + Regrowth));
        goto Cleanup;
    }
    Buffer = NtfsKmtAlloc(ClusterSize);
    if (Buffer == NULL) { ok(FALSE, "buffer allocation failed\n"); goto Cleanup; }

    Grown = GrowInterleaved(File, Other, Buffer, ClusterSize, 0, Runs);
    ok_eq_ulong(Grown, Runs);
    Extents = CountExtents(File);
    trace("%lu clusters in %lu runs\n", Grown, Extents);
    if (Extents < Runs / 2)
    {
        /* The allocator kept the file together: no record overflowed */
        skip(FALSE, "Only %lu runs for %lu clusters\n", Extents, Grown);
    }
    Status = NtfsKmtQueryStandard(File, &Standard);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_longlong(Standard.EndOfFile.QuadPart, (LONGLONG)Grown * ClusterSize);
    /* While it is open a growing file may keep clusters reserved past its
     * end, as Windows' NTFS does (truncated when the last handle goes) */
    ok(Standard.AllocationSize.QuadPart >= (LONGLONG)Grown * ClusterSize &&
       Standard.AllocationSize.QuadPart % ClusterSize == 0,
       "AllocationSize %I64d for %lu clusters\n", Standard.AllocationSize.QuadPart, Grown);
    CheckClusters(File, Buffer, ClusterSize, Grown, "grown");

    /* Opened again, the file finds every extent through its attribute list */
    ZwClose(File); File = NULL;
    Status = NtfsKmtOpen(&File, Path, FILE_ALL_ACCESS, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = NtfsKmtQueryStandard(File, &Standard);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_longlong(Standard.AllocationSize.QuadPart, (LONGLONG)Grown * ClusterSize);
    ok_eq_ulong(CountExtents(File), Extents);
    CheckClusters(File, Buffer, ClusterSize, Grown, "reopened");

    /* Truncated, the later extents go; grown again, they come back */
    Status = SetSize(File, (ULONGLONG)Kept * ClusterSize);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    CheckClusters(File, Buffer, ClusterSize, Kept, "truncated");
    Grown = Kept + GrowInterleaved(File, Other, Buffer, ClusterSize, Kept, Runs + Regrowth - Kept);
    ok_eq_ulong(Grown, Runs + Regrowth);
    ZwClose(File); File = NULL;
    Status = NtfsKmtOpen(&File, Path, GENERIC_READ, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) goto Cleanup;
    Status = NtfsKmtQueryStandard(File, &Standard);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_longlong(Standard.EndOfFile.QuadPart, (LONGLONG)Grown * ClusterSize);
    CheckClusters(File, Buffer, ClusterSize, Grown, "regrown");

Cleanup:
    if (Buffer != NULL) NtfsKmtFree(Buffer);
    if (Other != NULL) ZwClose(Other);
    if (File != NULL) ZwClose(File);
    Status = NtfsKmtDeleteTree(Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

START_TEST(NtfsAllocation)
{
    WCHAR Root[MAX_PATH];

    if (!NtfsKmtFindVolume(Root, NULL)) return;
    TestFailedResidentGrowth(Root);
    TestCrowdedGrowth(Root, 8);
    TestCrowdedGrowth(Root, 30);
    TestAttributeExtents(Root);
}
