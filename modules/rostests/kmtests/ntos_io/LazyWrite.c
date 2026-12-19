/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     Data written through the cache reaches the disk without a flush
 */

#include <kmt_test.h>
#include "NtfsKmt.h"
#include <ntdddisk.h>

/*
 * A buffered write leaves its data in the cache; the lazy writer puts it on
 * the disk a few seconds later, flush or not. A copied file whose data stayed
 * in the cache for hours was lost when the machine went down: its run list had
 * been committed, so it came back the right size with whatever its clusters
 * held before.
 *
 * The test writes a file without flushing it and reads its clusters from the
 * disk below the file system until they hold the data. It runs on NTFS, where
 * all file data goes through the volume stream, and on FAT, whose FAT and
 * directories are cached in its volume file. Both are cached with pin access,
 * and Windows writes them behind like any other stream.
 */

#define FILE_BYTES      (1024 * 1024)
#define CHUNK_BYTES     (64 * 1024)
#define SEED            0x1A2E0B
#define WAIT_SECONDS    60

static
NTSTATUS
PartitionOffset(
    _In_ HANDLE DiskHandle,
    _In_ ULONG PartitionNumber,
    _Out_ PLONGLONG Offset)
{
    ULONG Size = FIELD_OFFSET(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry[32]);
    PDRIVE_LAYOUT_INFORMATION_EX Layout;
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;
    ULONG Index;

    Layout = NtfsKmtAlloc(Size);
    if (Layout == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = ZwDeviceIoControlFile(DiskHandle, NULL, NULL, NULL, &IoStatus,
                                   IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, Layout, Size);
    if (NT_SUCCESS(Status))
    {
        Status = STATUS_NOT_FOUND;
        for (Index = 0; Index < Layout->PartitionCount; Index++)
        {
            if (Layout->PartitionEntry[Index].PartitionNumber == PartitionNumber)
            {
                *Offset = Layout->PartitionEntry[Index].StartingOffset.QuadPart;
                Status = STATUS_SUCCESS;
                break;
            }
        }
    }
    NtfsKmtFree(Layout);
    return Status;
}

static
NTSTATUS
ReadRuns(
    _In_ HANDLE DiskHandle,
    _In_ LONGLONG DataStart,
    _In_ ULONG ClusterSize,
    _In_ PRETRIEVAL_POINTERS_BUFFER Runs,
    _Out_writes_bytes_(FILE_BYTES) PUCHAR Buffer)
{
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    LONGLONG Vcn = Runs->StartingVcn.QuadPart;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG i;

    for (i = 0; i < Runs->ExtentCount && NT_SUCCESS(Status); i++)
    {
        LONGLONG Next = Runs->Extents[i].NextVcn.QuadPart;
        ULONG Length;

        if (Vcn * ClusterSize >= FILE_BYTES)
            break;
        Length = (ULONG)min((Next - Vcn) * ClusterSize, FILE_BYTES - Vcn * ClusterSize);
        Offset.QuadPart = DataStart + Runs->Extents[i].Lcn.QuadPart * ClusterSize;
        Status = ZwReadFile(DiskHandle, NULL, NULL, NULL, &IoStatus,
                            Buffer + Vcn * ClusterSize, Length, &Offset, NULL);
        Vcn = Next;
    }
    return Status;
}

static
ULONG
Differing(
    _In_reads_bytes_(Length) const UCHAR *A,
    _In_reads_bytes_(Length) const UCHAR *B,
    _In_ ULONG Length)
{
    ULONG i, Count = 0;

    for (i = 0; i < Length; i++)
        if (A[i] != B[i])
            Count++;
    return Count;
}

#include <pshpack1.h>
typedef struct _FAT32_BOOT_SECTOR
{
    UCHAR Jump[3];
    UCHAR OemName[8];
    USHORT BytesPerSector;
    UCHAR SectorsPerCluster;
    USHORT ReservedSectors;
    UCHAR NumberOfFats;
    USHORT RootEntries;
    USHORT Sectors16;
    UCHAR Media;
    USHORT FatSectors16;
    USHORT SectorsPerTrack;
    USHORT Heads;
    ULONG HiddenSectors;
    ULONG Sectors32;
    ULONG FatSectors32;
} FAT32_BOOT_SECTOR, *PFAT32_BOOT_SECTOR;
#include <poppack.h>

/* Where the first FAT and the clusters of a FAT32 volume start */
static
NTSTATUS
FatLayout(
    _In_ HANDLE DiskHandle,
    _In_ LONGLONG PartitionStart,
    _Out_ PLONGLONG FatStart,
    _Out_ PULONG FatBytes,
    _Out_ PLONGLONG DataStart)
{
    UCHAR Sector[512];
    PFAT32_BOOT_SECTOR Boot = (PFAT32_BOOT_SECTOR)Sector;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    NTSTATUS Status;

    Offset.QuadPart = PartitionStart;
    Status = ZwReadFile(DiskHandle, NULL, NULL, NULL, &IoStatus, Sector, sizeof(Sector), &Offset, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    ok(Boot->FatSectors16 == 0 && Boot->RootEntries == 0, "Not a FAT32 volume\n");
    if (Boot->FatSectors16 != 0 || Boot->RootEntries != 0)
        return STATUS_UNRECOGNIZED_VOLUME;
    *FatStart = PartitionStart + (LONGLONG)Boot->ReservedSectors * Boot->BytesPerSector;
    *FatBytes = Boot->FatSectors32 * Boot->BytesPerSector;
    *DataStart = *FatStart + (LONGLONG)Boot->NumberOfFats * *FatBytes;
    return STATUS_SUCCESS;
}

/* How many FAT entries of the file's clusters are not what they will be:
 * each cluster links to the next one, and the last one ends the chain */
static
ULONG
BrokenLinks(
    _In_reads_bytes_(FatBytes) const ULONG *Fat,
    _In_ ULONG FatBytes,
    _In_ ULONG Clusters,
    _In_ PRETRIEVAL_POINTERS_BUFFER Runs)
{
    LONGLONG Vcn = Runs->StartingVcn.QuadPart;
    ULONG i, Broken = 0, Previous = 0;

    for (i = 0; i < Runs->ExtentCount && Vcn < Clusters; i++)
    {
        /* Lcn 0 is cluster 2 */
        ULONG Cluster = (ULONG)Runs->Extents[i].Lcn.QuadPart + 2;

        for (; Vcn < Runs->Extents[i].NextVcn.QuadPart && Vcn < Clusters; Vcn++, Cluster++)
        {
            if (Previous && (Fat[Previous] & 0x0FFFFFFF) != Cluster)
                Broken++;
            Previous = Cluster;
            if (Cluster >= FatBytes / sizeof(ULONG))
                return Broken + 1;
        }
    }
    if (!Previous || (Fat[Previous] & 0x0FFFFFFF) < 0x0FFFFFF8)
        Broken++;
    return Broken;
}

/* The FAT data disk of the kmtest rig, labelled KMTFAT */
static
BOOLEAN
FindFatVolume(
    _Out_writes_(MAX_PATH) PWCHAR RootPath,
    _Out_ PWCHAR DriveLetter)
{
    static const WCHAR Label[] = L"KMTFAT";
    UCHAR Buffer[sizeof(FILE_FS_VOLUME_INFORMATION) + 32 * sizeof(WCHAR)];
    PFILE_FS_VOLUME_INFORMATION VolumeInfo = (PFILE_FS_VOLUME_INFORMATION)Buffer;
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    WCHAR Letter;
    HANDLE Handle;
    NTSTATUS Status;

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        RtlStringCchPrintfW(RootPath, MAX_PATH, L"\\??\\%c:\\", Letter);
        RtlInitUnicodeString(&Name, RootPath);
        InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        Status = ZwOpenFile(&Handle, FILE_LIST_DIRECTORY | SYNCHRONIZE, &ObjectAttributes, &IoStatus,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
        if (!NT_SUCCESS(Status))
            continue;
        RtlZeroMemory(Buffer, sizeof(Buffer));
        Status = ZwQueryVolumeInformationFile(Handle, &IoStatus, VolumeInfo, sizeof(Buffer),
                                              FileFsVolumeInformation);
        ZwClose(Handle);
        if (NT_SUCCESS(Status) &&
            VolumeInfo->VolumeLabelLength == sizeof(Label) - sizeof(WCHAR) &&
            RtlEqualMemory(VolumeInfo->VolumeLabel, Label, sizeof(Label) - sizeof(WCHAR)))
        {
            *DriveLetter = Letter;
            return TRUE;
        }
    }
    skip(FALSE, "No FAT volume labelled %ls\n", Label);
    return FALSE;
}

static
VOID
TestLazyWrite(
    _In_ BOOLEAN IsFat)
{
    WCHAR Root[MAX_PATH], Dir[MAX_PATH], Path[MAX_PATH], DiskPath[64], Letter;
    NTFS_KMT_VOLUME_DISK Disk;
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    FILE_FS_SIZE_INFORMATION SizeInfo;
    STARTING_VCN_INPUT_BUFFER StartVcn;
    struct
    {
        RETRIEVAL_POINTERS_BUFFER Header;
        LARGE_INTEGER More[63];
    } Runs;
    HANDLE File = NULL, DiskHandle = NULL, Volume;
    PUCHAR Data = NULL, OnDisk = NULL;
    LONGLONG PartitionStart = 0, DataStart, FatStart = 0;
    PULONG Fat = NULL;
    ULONG FatBytes = 0, Broken = 0;
    IO_STATUS_BLOCK FatIoStatus;
    LARGE_INTEGER FatOffset;
    LARGE_INTEGER Delay;
    ULONG ClusterSize, Done, Second;
    ULONG_PTR Written;
    BOOLEAN Same = FALSE;
    NTSTATUS Status;

    if (IsFat ? !FindFatVolume(Root, &Letter) : !NtfsKmtFindVolume(Root, &Letter))
        return;
    Status = NtfsKmtGetVolumeDisk(Letter, &Disk);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    Status = NtfsKmtPrepareDirectory(Root, L"KMT_LAZY_WRITE", Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Dir, L"lazy.bin");

    Data = NtfsKmtAlloc(FILE_BYTES);
    OnDisk = NtfsKmtAlloc(FILE_BYTES);
    ok(Data != NULL && OnDisk != NULL, "Out of memory\n");
    if (Data == NULL || OnDisk == NULL)
        goto Cleanup;
    NtfsKmtFillPattern(Data, FILE_BYTES, SEED, 0);

    /* The disk itself, below the volume and its cache */
    RtlStringCchPrintfW(DiskPath, RTL_NUMBER_OF(DiskPath), L"\\Device\\Harddisk%lu\\Partition0", Disk.DiskNumber);
    RtlInitUnicodeString(&Name, DiskPath);
    InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenFile(&DiskHandle, GENERIC_READ | SYNCHRONIZE, &ObjectAttributes, &IoStatus,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        DiskHandle = NULL;
        goto Cleanup;
    }
    Status = PartitionOffset(DiskHandle, Disk.PartitionNumber, &PartitionStart);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    DataStart = PartitionStart;
    if (IsFat)
    {
        Status = FatLayout(DiskHandle, PartitionStart, &FatStart, &FatBytes, &DataStart);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
        Fat = NtfsKmtAlloc(FatBytes);
        ok(Fat != NULL, "Out of memory\n");
        if (Fat == NULL)
            goto Cleanup;
    }

    /* Write the file as a copy does, in chunks, and close it */
    Status = NtfsKmtCreate(&File, NULL, Path, GENERIC_READ | GENERIC_WRITE,
                           FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_SEQUENTIAL_ONLY, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        File = NULL;
        goto Cleanup;
    }
    for (Done = 0; Done < FILE_BYTES; Done += CHUNK_BYTES)
    {
        Status = NtfsKmtWrite(File, Done, Data + Done, CHUNK_BYTES, &Written);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
    }
    Status = ZwQueryVolumeInformationFile(File, &IoStatus, &SizeInfo, sizeof(SizeInfo), FileFsSizeInformation);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    ClusterSize = SizeInfo.SectorsPerAllocationUnit * SizeInfo.BytesPerSector;
    StartVcn.StartingVcn.QuadPart = 0;
    RtlZeroMemory(&Runs, sizeof(Runs));
    Status = NtfsKmtFsctl(File, FSCTL_GET_RETRIEVAL_POINTERS, &StartVcn, sizeof(StartVcn),
                          &Runs, sizeof(Runs), NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    ZwClose(File);
    File = NULL;

    /* Wait for the lazy writer */
    for (Second = 0; Second <= WAIT_SECONDS; Second++)
    {
        Status = ReadRuns(DiskHandle, DataStart, ClusterSize, &Runs.Header, OnDisk);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
        if (IsFat)
        {
            /* The FAT is cached in the volume file */
            FatOffset.QuadPart = FatStart;
            Status = ZwReadFile(DiskHandle, NULL, NULL, NULL, &FatIoStatus, Fat, FatBytes, &FatOffset, NULL);
            ok_eq_hex(Status, STATUS_SUCCESS);
            if (!NT_SUCCESS(Status))
                goto Cleanup;
            Broken = BrokenLinks(Fat, FatBytes, FILE_BYTES / ClusterSize, &Runs.Header);
        }
        if (RtlEqualMemory(OnDisk, Data, FILE_BYTES) && Broken == 0)
        {
            Same = TRUE;
            break;
        }
        Delay.QuadPart = -10LL * 1000 * 1000;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    ok(Same, "%lu seconds after it was written the file is still not on the disk (%lu bytes differ, %lu FAT links wrong)\n",
       WAIT_SECONDS, Differing(OnDisk, Data, FILE_BYTES), Broken);
    trace("On the disk after %lu seconds\n", Second);

    /* A flush of the volume puts it there: the test reads the right sectors */
    if (!Same)
    {
        Status = NtfsKmtOpenVolume(Letter, GENERIC_READ | GENERIC_WRITE, &Volume);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            Status = NtfsKmtFlush(Volume);
            ok_eq_hex(Status, STATUS_SUCCESS);
            ZwClose(Volume);
        }
        Status = ReadRuns(DiskHandle, DataStart, ClusterSize, &Runs.Header, OnDisk);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok(RtlEqualMemory(OnDisk, Data, FILE_BYTES), "Not on the disk after a flush either (%lu bytes differ)\n",
           Differing(OnDisk, Data, FILE_BYTES));
        if (IsFat)
        {
            FatOffset.QuadPart = FatStart;
            Status = ZwReadFile(DiskHandle, NULL, NULL, NULL, &FatIoStatus, Fat, FatBytes, &FatOffset, NULL);
            ok_eq_hex(Status, STATUS_SUCCESS);
            if (NT_SUCCESS(Status))
                ok_eq_ulong(BrokenLinks(Fat, FatBytes, FILE_BYTES / ClusterSize, &Runs.Header), 0UL);
        }
    }

Cleanup:
    if (File)
        ZwClose(File);
    if (DiskHandle)
        ZwClose(DiskHandle);
    NtfsKmtFree(Data);
    NtfsKmtFree(OnDisk);
    NtfsKmtFree(Fat);
    NtfsKmtDeleteTree(Dir);
}

START_TEST(NtfsLazyWrite)
{
    TestLazyWrite(FALSE);
}

START_TEST(FatLazyWrite)
{
    TestLazyWrite(TRUE);
}

/*
 * Many files written one after the other, as setup copies them, while the
 * lazy writer writes the FAT behind: once the volume is flushed, the FAT on
 * the disk must hold every file's chain.
 */
#define CHAIN_FILES     300

static
ULONG
ChainFileSize(
    _In_ ULONG Index)
{
    return ((Index * 7919) % 48 + 1) * 4096 + (Index % 3) * 1000;
}

START_TEST(FatLazyWriteChains)
{
    WCHAR Root[MAX_PATH], Dir[MAX_PATH], Path[MAX_PATH], Name[32], DiskPath[64], Letter;
    NTFS_KMT_VOLUME_DISK Disk;
    UNICODE_STRING DiskName;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    FILE_FS_SIZE_INFORMATION SizeInfo;
    STARTING_VCN_INPUT_BUFFER StartVcn;
    struct
    {
        RETRIEVAL_POINTERS_BUFFER Header;
        LARGE_INTEGER More[63];
    } Runs;
    HANDLE File, DiskHandle = NULL, Volume;
    PUCHAR Data = NULL;
    PULONG Fat = NULL;
    LONGLONG PartitionStart, FatStart, DataStart;
    LARGE_INTEGER Offset;
    ULONG FatBytes, ClusterSize = 0, Index, Done, Size, Chunk, Broken, BrokenFiles = 0, FirstBroken = MAXULONG;
    NTSTATUS Status;

    if (!FindFatVolume(Root, &Letter))
        return;
    Status = NtfsKmtGetVolumeDisk(Letter, &Disk);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    Status = NtfsKmtPrepareDirectory(Root, L"KMT_LAZY_CHAINS", Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    RtlStringCchPrintfW(DiskPath, RTL_NUMBER_OF(DiskPath), L"\\Device\\Harddisk%lu\\Partition0", Disk.DiskNumber);
    RtlInitUnicodeString(&DiskName, DiskPath);
    InitializeObjectAttributes(&ObjectAttributes, &DiskName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenFile(&DiskHandle, GENERIC_READ | SYNCHRONIZE, &ObjectAttributes, &IoStatus,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        DiskHandle = NULL;
        goto Cleanup;
    }
    Status = PartitionOffset(DiskHandle, Disk.PartitionNumber, &PartitionStart);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = FatLayout(DiskHandle, PartitionStart, &FatStart, &FatBytes, &DataStart);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Fat = NtfsKmtAlloc(FatBytes);
    Data = NtfsKmtAlloc(CHUNK_BYTES);
    ok(Fat != NULL && Data != NULL, "Out of memory\n");
    if (Fat == NULL || Data == NULL)
        goto Cleanup;
    NtfsKmtFillPattern(Data, CHUNK_BYTES, SEED, 0);

    for (Index = 0; Index < CHAIN_FILES; Index++)
    {
        RtlStringCchPrintfW(Name, RTL_NUMBER_OF(Name), L"f%03lu.bin", Index);
        NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Dir, Name);
        Status = NtfsKmtCreate(&File, NULL, Path, GENERIC_READ | GENERIC_WRITE, FILE_ATTRIBUTE_NORMAL,
                               FILE_SHARE_READ, FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_SEQUENTIAL_ONLY,
                               NULL, 0, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
        Size = ChainFileSize(Index);
        for (Done = 0; Done < Size && NT_SUCCESS(Status); Done += Chunk)
        {
            Chunk = min(CHUNK_BYTES, Size - Done);
            Status = NtfsKmtWrite(File, Done, Data, Chunk, NULL);
        }
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (Index == 0)
        {
            Status = ZwQueryVolumeInformationFile(File, &IoStatus, &SizeInfo, sizeof(SizeInfo), FileFsSizeInformation);
            ok_eq_hex(Status, STATUS_SUCCESS);
            ClusterSize = SizeInfo.SectorsPerAllocationUnit * SizeInfo.BytesPerSector;
        }
        ZwClose(File);
    }

    /* Everything the FAT says in memory goes to the disk now */
    Status = NtfsKmtOpenVolume(Letter, GENERIC_READ | GENERIC_WRITE, &Volume);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = NtfsKmtFlush(Volume);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ZwClose(Volume);

    Offset.QuadPart = FatStart;
    Status = ZwReadFile(DiskHandle, NULL, NULL, NULL, &IoStatus, Fat, FatBytes, &Offset, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status) || ClusterSize == 0)
        goto Cleanup;

    for (Index = 0; Index < CHAIN_FILES; Index++)
    {
        RtlStringCchPrintfW(Name, RTL_NUMBER_OF(Name), L"f%03lu.bin", Index);
        NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Dir, Name);
        Status = NtfsKmtOpen(&File, Path, FILE_READ_ATTRIBUTES | SYNCHRONIZE, FILE_NON_DIRECTORY_FILE);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            continue;
        StartVcn.StartingVcn.QuadPart = 0;
        RtlZeroMemory(&Runs, sizeof(Runs));
        Status = NtfsKmtFsctl(File, FSCTL_GET_RETRIEVAL_POINTERS, &StartVcn, sizeof(StartVcn),
                              &Runs, sizeof(Runs), NULL);
        ZwClose(File);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            continue;
        Size = ChainFileSize(Index);
        Broken = BrokenLinks(Fat, FatBytes, (Size + ClusterSize - 1) / ClusterSize, &Runs.Header);
        if (Broken)
        {
            if (FirstBroken == MAXULONG)
                FirstBroken = Index;
            BrokenFiles++;
            ULONG First = (ULONG)Runs.Header.Extents[0].Lcn.QuadPart + 2;
            ULONG Fat2Entry = 0;
            LARGE_INTEGER Fat2Offset;

            /* Does the second FAT have it? */
            Fat2Offset.QuadPart = FatStart + FatBytes + (First * 4 & ~511);
            if (NT_SUCCESS(ZwReadFile(DiskHandle, NULL, NULL, NULL, &IoStatus, Data, 512, &Fat2Offset, NULL)))
                Fat2Entry = ((PULONG)Data)[(First * 4 & 511) / 4];
            trace("f%03lu.bin: %lu FAT links wrong on the disk (first cluster %lu, FAT offset 0x%lx, FAT1 0x%lx FAT2 0x%lx)\n",
                  Index, Broken, First, (ULONG)(FatStart - PartitionStart) + First * 4, Fat[First], Fat2Entry);
        }
    }
    ok(BrokenFiles == 0, "%lu of %u files have a broken chain on the disk after a flush (first f%03lu.bin)\n",
       BrokenFiles, CHAIN_FILES, FirstBroken);

Cleanup:
    if (DiskHandle)
        ZwClose(DiskHandle);
    NtfsKmtFree(Data);
    NtfsKmtFree(Fat);
    NtfsKmtDeleteTree(Dir);
}
