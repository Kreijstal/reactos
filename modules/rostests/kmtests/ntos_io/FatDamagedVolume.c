/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests how FAT handles damaged and unusual volumes
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>
#include <ntifs.h>
#include <ntdddisk.h>

/* Exported by ntoskrnl but not by every import library kmtest_drv links with */
typedef NTSTATUS (NTAPI *PFN_IO_CREATE_DRIVER)(PUNICODE_STRING, PDRIVER_INITIALIZE);
typedef VOID (NTAPI *PFN_IO_DELETE_DRIVER)(PDRIVER_OBJECT);

#define SECTOR_SIZE     512
#define SECTOR_COUNT    60400
#define DISK_SIZE       (SECTOR_COUNT * SECTOR_SIZE)
#define DATA_SIZE       (512 * 1024)

/* A FAT16 volume with one sector per cluster */
#define FAT_SECTORS     240
#define ROOT_ENTRIES    512
#define FAT_OFFSET      SECTOR_SIZE
#define ROOT_OFFSET     (FAT_OFFSET + FAT_SECTORS * SECTOR_SIZE)
#define FILE_CLUSTERS   40000

static PDRIVER_OBJECT TestDriverObject;
static PDEVICE_OBJECT DiskDevice;
static PUCHAR DiskData;

static
NTSTATUS
TestDeviceControl(
    _Inout_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStack)
{
    ULONG Length = IoStack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;

    switch (IoStack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_DISK_GET_DRIVE_GEOMETRY:
        {
            PDISK_GEOMETRY Geometry = Buffer;

            if (Length < sizeof(*Geometry))
                return STATUS_BUFFER_TOO_SMALL;
            RtlZeroMemory(Geometry, sizeof(*Geometry));
            Geometry->MediaType = FixedMedia;
            Geometry->BytesPerSector = SECTOR_SIZE;
            Geometry->SectorsPerTrack = 8;
            Geometry->TracksPerCylinder = 1;
            Geometry->Cylinders.QuadPart = DISK_SIZE / SECTOR_SIZE / 8;
            Irp->IoStatus.Information = sizeof(*Geometry);
            return STATUS_SUCCESS;
        }

        case IOCTL_DISK_GET_PARTITION_INFO:
        {
            PPARTITION_INFORMATION Partition = Buffer;

            if (Length < sizeof(*Partition))
                return STATUS_BUFFER_TOO_SMALL;
            RtlZeroMemory(Partition, sizeof(*Partition));
            Partition->PartitionLength.QuadPart = DISK_SIZE;
            Partition->PartitionType = PARTITION_FAT_16;
            Partition->PartitionNumber = 1;
            Partition->RecognizedPartition = TRUE;
            Irp->IoStatus.Information = sizeof(*Partition);
            return STATUS_SUCCESS;
        }

        case IOCTL_DISK_GET_LENGTH_INFO:
        {
            PGET_LENGTH_INFORMATION LengthInfo = Buffer;

            if (Length < sizeof(*LengthInfo))
                return STATUS_BUFFER_TOO_SMALL;
            LengthInfo->Length.QuadPart = DISK_SIZE;
            Irp->IoStatus.Information = sizeof(*LengthInfo);
            return STATUS_SUCCESS;
        }

        case IOCTL_DISK_IS_WRITABLE:
        case IOCTL_DISK_CHECK_VERIFY:
            return STATUS_SUCCESS;
    }

    return STATUS_INVALID_DEVICE_REQUEST;
}

/* Only the first part of the disk is there. The rest reads as zero and forgets what is written. */
static
NTSTATUS
TestReadWrite(
    _Inout_ PIRP Irp,
    _In_ LONGLONG Offset,
    _In_ ULONG Length,
    _In_ BOOLEAN Write)
{
    PUCHAR Buffer;
    ULONG Present;

    if (Offset < 0 || Offset > DISK_SIZE || Length > DISK_SIZE - Offset)
        return STATUS_INVALID_PARAMETER;
    if (Length == 0)
        return STATUS_SUCCESS;

    Buffer = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
    if (Buffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Present = Offset < DATA_SIZE ? min(Length, (ULONG)(DATA_SIZE - Offset)) : 0;
    if (Write)
    {
        RtlCopyMemory(DiskData + Offset, Buffer, Present);
    }
    else
    {
        RtlCopyMemory(Buffer, DiskData + Offset, Present);
        RtlZeroMemory(Buffer + Present, Length - Present);
    }

    Irp->IoStatus.Information = Length;
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
TestDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;

    UNREFERENCED_PARAMETER(DeviceObject);

    Irp->IoStatus.Information = 0;
    switch (IoStack->MajorFunction)
    {
        case IRP_MJ_CREATE:
        case IRP_MJ_CLEANUP:
        case IRP_MJ_CLOSE:
        case IRP_MJ_FLUSH_BUFFERS:
            Status = STATUS_SUCCESS;
            break;

        case IRP_MJ_READ:
            Status = TestReadWrite(Irp,
                                   IoStack->Parameters.Read.ByteOffset.QuadPart,
                                   IoStack->Parameters.Read.Length,
                                   FALSE);
            break;

        case IRP_MJ_WRITE:
            Status = TestReadWrite(Irp,
                                   IoStack->Parameters.Write.ByteOffset.QuadPart,
                                   IoStack->Parameters.Write.Length,
                                   TRUE);
            break;

        case IRP_MJ_DEVICE_CONTROL:
            Status = TestDeviceControl(Irp, IoStack);
            break;
    }

    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
NTAPI
TestDriverInit(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    UNICODE_STRING DiskName = RTL_CONSTANT_STRING(L"\\Device\\KmtestDamagedFatDisk");
    NTSTATUS Status;
    ULONG i;

    UNREFERENCED_PARAMETER(RegistryPath);

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = TestDispatch;

    Status = IoCreateDevice(DriverObject, 0, &DiskName, FILE_DEVICE_DISK, 0, FALSE, &DiskDevice);
    if (!NT_SUCCESS(Status))
        return Status;

    TestDriverObject = DriverObject;
    ObReferenceObject(DriverObject);

    DiskDevice->Flags |= DO_DIRECT_IO;
    DiskDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID Put16(PUCHAR Data, ULONG Offset, USHORT Value) { RtlCopyMemory(Data + Offset, &Value, sizeof(Value)); }
static VOID Put32(PUCHAR Data, ULONG Offset, ULONG Value) { RtlCopyMemory(Data + Offset, &Value, sizeof(Value)); }

static
VOID
AddRootEntry(
    _In_ ULONG Index,
    _In_ PCSTR Name,
    _In_ USHORT Cluster,
    _In_ ULONG Size)
{
    PUCHAR Entry = DiskData + ROOT_OFFSET + Index * 32;

    RtlZeroMemory(Entry, 32);
    RtlCopyMemory(Entry, Name, 11);
    Entry[11] = FILE_ATTRIBUTE_ARCHIVE;
    Put16(Entry, 24, 0x21);             /* 1980-01-01 */
    Put16(Entry, 26, Cluster);
    Put32(Entry, 28, Size);
}

/* A good volume with an empty root directory */
static
VOID
BuildVolume(VOID)
{
    PUCHAR Boot = DiskData;

    RtlZeroMemory(DiskData, DATA_SIZE);
    Boot[0] = 0xEB;
    Boot[1] = 0x3C;
    Boot[2] = 0x90;
    RtlCopyMemory(Boot + 3, "MSDOS5.0", 8);
    Put16(Boot, 11, SECTOR_SIZE);
    Boot[13] = 1;                       /* Sectors per cluster */
    Put16(Boot, 14, 1);                 /* Reserved sectors */
    Boot[16] = 1;                       /* FATs */
    Put16(Boot, 17, ROOT_ENTRIES);
    Put16(Boot, 19, SECTOR_COUNT);
    Boot[21] = 0xF8;
    Put16(Boot, 22, FAT_SECTORS);
    Put16(Boot, 24, 8);
    Put16(Boot, 26, 1);
    Boot[36] = 0x80;
    Boot[38] = 0x29;
    Put32(Boot, 39, 0x12345678);
    RtlCopyMemory(Boot + 43, "NO NAME    FAT16   ", 19);
    Put16(Boot, 510, 0xAA55);

    Put16(DiskData, FAT_OFFSET, 0xFFF8);
    Put16(DiskData, FAT_OFFSET + 2, 0xFFFF);
}

static
NTSTATUS
OpenFile(
    _Out_ PHANDLE FileHandle,
    _In_ PCWSTR Name,
    _In_ ACCESS_MASK Access,
    _In_ ULONG Disposition)
{
    UNICODE_STRING FileName;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;

    RtlInitUnicodeString(&FileName, Name);
    InitializeObjectAttributes(&ObjectAttributes, &FileName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    return ZwCreateFile(FileHandle,
                        Access | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        NULL,
                        0,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        Disposition,
                        FILE_SYNCHRONOUS_IO_NONALERT,
                        NULL,
                        0);
}

/* Whoever has the volume lets it go, so that the next access mounts it again */
static
VOID
DismountVolume(VOID)
{
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE VolumeHandle;
    NTSTATUS Status;

    Status = OpenFile(&VolumeHandle, L"\\Device\\KmtestDamagedFatDisk", GENERIC_READ | GENERIC_WRITE, FILE_OPEN);
    if (!NT_SUCCESS(Status))
        return;

    Status = ZwFsControlFile(VolumeHandle, NULL, NULL, NULL, &IoStatusBlock, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = ZwFsControlFile(VolumeHandle, NULL, NULL, NULL, &IoStatusBlock, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ZwClose(VolumeHandle);
}

/* The number of files in the root directory, or -1 if there is no file system */
static
LONG
CountFiles(
    _In_ PCSTR Description)
{
    IO_STATUS_BLOCK IoStatusBlock;
    PFILE_NAMES_INFORMATION Info;
    HANDLE RootHandle;
    NTSTATUS Status;
    LONG Count = 0;

    Status = OpenFile(&RootHandle, L"\\Device\\KmtestDamagedFatDisk\\", FILE_LIST_DIRECTORY, FILE_OPEN);
    if (!NT_SUCCESS(Status))
        return -1;

    Info = ExAllocatePoolWithTag(PagedPool, PAGE_SIZE, 'tseT');
    if (skip(Info != NULL, "Out of memory\n"))
    {
        ZwClose(RootHandle);
        return -1;
    }

    /* A damaged directory must not go on forever */
    while (Count <= ROOT_ENTRIES)
    {
        Status = ZwQueryDirectoryFile(RootHandle,
                                      NULL,
                                      NULL,
                                      NULL,
                                      &IoStatusBlock,
                                      Info,
                                      PAGE_SIZE,
                                      FileNamesInformation,
                                      TRUE,
                                      NULL,
                                      Count == 0);
        if (!NT_SUCCESS(Status))
            break;
        Count++;
    }
    ok(Status == STATUS_NO_MORE_FILES || Status == STATUS_NO_SUCH_FILE,
       "%s: the directory ended with 0x%lx\n", Description, Status);

    ExFreePoolWithTag(Info, 'tseT');
    ZwClose(RootHandle);
    return Count;
}

static
VOID
TestGoodVolume(VOID)
{
    LONG Count;

    BuildVolume();
    AddRootEntry(0, "ONE     TXT", 0, 0);
    AddRootEntry(1, "TWO     TXT", 0, 0);
    Count = CountFiles("Good volume");
    ok(Count == 2, "Good volume: %ld files\n", Count);
    DismountVolume();
}

/* Behind the end of a directory there may be anything */
static
VOID
TestOldEntries(VOID)
{
    HANDLE FileHandle;
    NTSTATUS Status;
    LONG Count;

    BuildVolume();
    AddRootEntry(0, "ONE     TXT", 0, 0);
    AddRootEntry(2, "OLD1    TXT", 0, 0);
    AddRootEntry(3, "OLD2    TXT", 0, 0);

    Count = CountFiles("Old entries");
    ok(Count == 1, "Old entries: %ld files\n", Count);

    /* This one takes the entry that was the end */
    Status = OpenFile(&FileHandle, L"\\Device\\KmtestDamagedFatDisk\\NEW.TXT", GENERIC_READ | GENERIC_WRITE, FILE_CREATE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
        ZwClose(FileHandle);

    Count = CountFiles("New file");
    ok(Count == 2, "New file: %ld files\n", Count);
    DismountVolume();

    Count = CountFiles("Mounted again");
    ok(Count == 2, "Mounted again: %ld files\n", Count);
    DismountVolume();
}

/* A file whose clusters go backwards, so that each of them is a run */
static
VOID
TestFragmentedFile(VOID)
{
    IO_STATUS_BLOCK IoStatusBlock;
    LARGE_INTEGER Offset, Start, End;
    HANDLE FileHandle;
    UCHAR Buffer[16];
    NTSTATUS Status;
    ULONG i, Seconds;

    BuildVolume();
    AddRootEntry(0, "FRAG    BIN", FILE_CLUSTERS + 1, FILE_CLUSTERS * SECTOR_SIZE);
    Put16(DiskData, FAT_OFFSET + 2 * 2, 0xFFFF);
    for (i = 3; i < FILE_CLUSTERS + 2; i++)
        Put16(DiskData, FAT_OFFSET + i * 2, (USHORT)(i - 1));

    /* The last cluster of the file is the first one of the volume */
    RtlFillMemory(DiskData + ROOT_OFFSET + ROOT_ENTRIES * 32, SECTOR_SIZE, 0x5A);

    KeQuerySystemTime(&Start);
    Status = OpenFile(&FileHandle, L"\\Device\\KmtestDamagedFatDisk\\FRAG.BIN", GENERIC_READ, FILE_OPEN);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Offset.QuadPart = FILE_CLUSTERS * SECTOR_SIZE - sizeof(Buffer);
        RtlZeroMemory(Buffer, sizeof(Buffer));
        Status = ZwReadFile(FileHandle, NULL, NULL, NULL, &IoStatusBlock, Buffer, sizeof(Buffer), &Offset, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok(Buffer[0] == 0x5A && Buffer[15] == 0x5A, "Read 0x%x 0x%x\n", Buffer[0], Buffer[15]);
        ZwClose(FileHandle);
    }
    KeQuerySystemTime(&End);

    Seconds = (ULONG)((End.QuadPart - Start.QuadPart) / 10000000);
    ok(Seconds < 10, "Reading a file of %d fragments took %lu seconds\n", FILE_CLUSTERS, Seconds);
    DismountVolume();
}

/* Makes a FAT32 volume of it */
static
VOID
Boot32(
    _In_ ULONG SectorsPerFat)
{
    Put16(DiskData, 14, 32);
    DiskData[16] = 2;
    Put16(DiskData, 17, 0);
    Put16(DiskData, 19, 0);
    Put16(DiskData, 22, 0);
    Put32(DiskData, 32, SECTOR_COUNT);
    RtlZeroMemory(DiskData + 36, 54);
    Put32(DiskData, 36, SectorsPerFat);
    Put32(DiskData, 44, 2);             /* Root directory */
    Put16(DiskData, 48, 1);             /* FSInfo */
    DiskData[64] = 0x80;
    DiskData[66] = 0x29;
    RtlCopyMemory(DiskData + 71, "NO NAME    FAT32   ", 19);
}

static
VOID
TestRefused(
    _In_ PCSTR Damage)
{
    LONG Count = CountFiles(Damage);

    ok(Count == -1, "%s: the volume was mounted, %ld files\n", Damage, Count);
    DismountVolume();
}

START_TEST(FatDamagedVolume)
{
    PFN_IO_CREATE_DRIVER pIoCreateDriver;
    PFN_IO_DELETE_DRIVER pIoDeleteDriver;
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\KmtestDamagedFatDisk");
    NTSTATUS Status;

    pIoCreateDriver = (PFN_IO_CREATE_DRIVER)KmtGetSystemRoutineAddress(L"IoCreateDriver");
    pIoDeleteDriver = (PFN_IO_DELETE_DRIVER)KmtGetSystemRoutineAddress(L"IoDeleteDriver");
    if (skip(pIoCreateDriver != NULL && pIoDeleteDriver != NULL, "A function is not exported\n"))
        return;

    DiskData = ExAllocatePoolWithTag(NonPagedPool, DATA_SIZE, 'tseT');
    if (skip(DiskData != NULL, "Out of memory\n"))
        return;

    Status = pIoCreateDriver(&DriverName, TestDriverInit);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No test driver\n"))
    {
        ExFreePoolWithTag(DiskData, 'tseT');
        return;
    }

    TestGoodVolume();
    TestOldEntries();
    TestFragmentedFile();

    /* The clusters would not start at a sector */
    BuildVolume();
    Put16(DiskData, 17, 5);
    TestRefused("Root directory of 5 entries");

    /* No space for a single cluster */
    BuildVolume();
    Put16(DiskData, 22, SECTOR_COUNT);
    TestRefused("FAT larger than the volume");

    BuildVolume();
    Put16(DiskData, 14, SECTOR_COUNT - 100);
    TestRefused("Too many reserved sectors");

    /* 2 FATs of 0xFFFFFF sectors, the position of the clusters has more than 32 bits */
    BuildVolume();
    Boot32(0xFFFFFF);
    TestRefused("FAT32 with FATs of 8 GB");

    /* A FAT12 whose FAT lies on both sides of 256 KB */
    BuildVolume();
    Put16(DiskData, 14, 511);
    Put16(DiskData, 19, 3000);
    Put16(DiskData, 22, 9);
    TestRefused("FAT12 across a view");

    /* The volume is still fine */
    TestGoodVolume();

    IoDeleteDevice(DiskDevice);
    pIoDeleteDriver(TestDriverObject);
    ObDereferenceObject(TestDriverObject);
    ExFreePoolWithTag(DiskData, 'tseT');
}
