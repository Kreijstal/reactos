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
 * disk below the file system until they hold the data.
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
    _In_ LONGLONG PartitionStart,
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
        Offset.QuadPart = PartitionStart + Runs->Extents[i].Lcn.QuadPart * ClusterSize;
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

START_TEST(NtfsLazyWrite)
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
    LONGLONG PartitionStart = 0;
    LARGE_INTEGER Delay;
    ULONG ClusterSize, Done, Second;
    ULONG_PTR Written;
    BOOLEAN Same = FALSE;
    NTSTATUS Status;

    if (!NtfsKmtFindVolume(Root, &Letter))
        return;
    Status = NtfsKmtGetVolumeDisk(Letter, &Disk);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    Status = NtfsKmtPrepareDirectory(Root, L"KMT_NTFS_LAZY_WRITE", Dir);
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
        Status = ReadRuns(DiskHandle, PartitionStart, ClusterSize, &Runs.Header, OnDisk);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
        if (RtlEqualMemory(OnDisk, Data, FILE_BYTES))
        {
            Same = TRUE;
            break;
        }
        Delay.QuadPart = -10LL * 1000 * 1000;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    ok(Same, "%lu seconds after it was written the file is still not on the disk (%lu bytes differ)\n",
       WAIT_SECONDS, Differing(OnDisk, Data, FILE_BYTES));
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
        Status = ReadRuns(DiskHandle, PartitionStart, ClusterSize, &Runs.Header, OnDisk);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok(RtlEqualMemory(OnDisk, Data, FILE_BYTES), "Not on the disk after a flush either (%lu bytes differ)\n",
           Differing(OnDisk, Data, FILE_BYTES));
    }

Cleanup:
    if (File)
        ZwClose(File);
    if (DiskHandle)
        ZwClose(DiskHandle);
    NtfsKmtFree(Data);
    NtfsKmtFree(OnDisk);
    NtfsKmtDeleteTree(Dir);
}
