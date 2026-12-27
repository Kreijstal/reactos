/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests that NTFS refuses damaged volumes and leaves nothing behind
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>
#include <ntifs.h>
#include <ntdddisk.h>

/* Exported by ntoskrnl but not by every import library kmtest_drv links with */
typedef NTSTATUS (NTAPI *PFN_IO_CREATE_DRIVER)(PUNICODE_STRING, PDRIVER_INITIALIZE);
typedef VOID (NTAPI *PFN_IO_DELETE_DRIVER)(PDRIVER_OBJECT);
typedef NTSTATUS (NTAPI *PFN_ZW_QUERY_SYSTEM_INFORMATION)(ULONG, PVOID, ULONG, PULONG);

#define TEST_SYSTEM_LOOKASIDE_INFORMATION 45

typedef struct _TEST_LOOKASIDE_INFORMATION
{
    USHORT CurrentDepth;
    USHORT MaximumDepth;
    ULONG TotalAllocates;
    ULONG AllocateMisses;
    ULONG TotalFrees;
    ULONG FreeMisses;
    ULONG Type;
    ULONG Tag;
    ULONG Size;
} TEST_LOOKASIDE_INFORMATION, *PTEST_LOOKASIDE_INFORMATION;

/* The lists NTFS has for the file records of each volume */
#define TAG_FILE_RECORD 'rftN'

#define SECTOR_SIZE     512
#define CLUSTER_SIZE    4096
#define DISK_SIZE       (256 * 1024)
#define MFT_CLUSTER     4
#define RECORD_SIZE     1024
#define RECORD_COUNT    16
#define MOUNT_COUNT     20
#define ATTRIBUTE_OFFSET 0x80

static PDRIVER_OBJECT TestDriverObject;
static PDEVICE_OBJECT DiskDevice;
static PUCHAR DiskData;
static LONG MftReads;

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
            Partition->PartitionType = PARTITION_IFS;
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

        case IOCTL_DISK_CHECK_VERIFY:
            return STATUS_SUCCESS;
    }

    return STATUS_INVALID_DEVICE_REQUEST;
}

static
NTSTATUS
TestRead(
    _Inout_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStack)
{
    LONGLONG Offset = IoStack->Parameters.Read.ByteOffset.QuadPart;
    ULONG Length = IoStack->Parameters.Read.Length;
    PVOID Buffer;

    if (Offset < 0 || Offset > DISK_SIZE || Length > DISK_SIZE - Offset)
        return STATUS_INVALID_PARAMETER;
    if (Length == 0)
        return STATUS_SUCCESS;

    Buffer = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
    if (Buffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    if (Offset == MFT_CLUSTER * CLUSTER_SIZE)
        InterlockedIncrement(&MftReads);

    RtlCopyMemory(Buffer, DiskData + Offset, Length);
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
            Status = TestRead(Irp, IoStack);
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
    UNICODE_STRING DiskName = RTL_CONSTANT_STRING(L"\\Device\\KmtestDamagedDisk");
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
static VOID Put64(PUCHAR Data, ULONG Offset, ULONGLONG Value) { RtlCopyMemory(Data + Offset, &Value, sizeof(Value)); }

static
PUCHAR
GetRecord(
    _In_ ULONG Index)
{
    return DiskData + MFT_CLUSTER * CLUSTER_SIZE + Index * RECORD_SIZE;
}

/* A file record with $STANDARD_INFORMATION. The next attribute goes to ATTRIBUTE_OFFSET. */
static
PUCHAR
BuildRecord(
    _In_ ULONG Index)
{
    PUCHAR Record = GetRecord(Index);

    RtlZeroMemory(Record, RECORD_SIZE);
    RtlCopyMemory(Record, "FILE", 4);
    Put16(Record, 0x04, 0x30);          /* Update sequence array */
    Put16(Record, 0x06, 3);
    Put16(Record, 0x10, 1);             /* Sequence number */
    Put16(Record, 0x12, 1);             /* Links */
    Put16(Record, 0x14, 0x38);          /* First attribute */
    Put16(Record, 0x16, 1);             /* In use */
    Put32(Record, 0x18, ATTRIBUTE_OFFSET + 8); /* Bytes in use */
    Put32(Record, 0x1C, RECORD_SIZE);
    Put32(Record, 0x2C, Index);
    Put32(Record, 0x38 + 0x00, 0x10);   /* $STANDARD_INFORMATION */
    Put32(Record, 0x38 + 0x04, 0x48);
    Put32(Record, 0x38 + 0x10, 0x30);
    Put16(Record, 0x38 + 0x14, 0x18);
    Put32(Record, ATTRIBUTE_OFFSET, 0xFFFFFFFF);
    Put16(Record, 0x30, 1);             /* Update sequence number */
    Put16(Record, 1 * SECTOR_SIZE - 2, 1);
    Put16(Record, 2 * SECTOR_SIZE - 2, 1);
    return Record;
}

/* A volume whose $UpCase is not there, all the rest a mount reads before is fine */
static
VOID
BuildVolume(VOID)
{
    PUCHAR Boot = DiskData, Record;

    RtlZeroMemory(DiskData, DISK_SIZE);
    Boot[0] = 0xEB;
    Boot[1] = 0x52;
    Boot[2] = 0x90;
    RtlCopyMemory(Boot + 3, "NTFS    ", 8);
    Put16(Boot, 0x0B, SECTOR_SIZE);
    Boot[0x0D] = CLUSTER_SIZE / SECTOR_SIZE;
    Boot[0x15] = 0xF8;
    Put32(Boot, 0x24, 0x00800080);
    Put64(Boot, 0x28, DISK_SIZE / SECTOR_SIZE - 1);
    Put64(Boot, 0x30, MFT_CLUSTER);
    Put64(Boot, 0x38, 2);
    Boot[0x40] = (UCHAR)-10;            /* 1024 bytes */
    Boot[0x44] = 1;
    Put64(Boot, 0x48, 0x1234567812345678ULL);
    Put16(Boot, 0x1FE, 0xAA55);

    /* $MFT with its data */
    Record = BuildRecord(0);
    Put32(Record, ATTRIBUTE_OFFSET + 0x00, 0x80);
    Put32(Record, ATTRIBUTE_OFFSET + 0x04, 0x48);
    Record[ATTRIBUTE_OFFSET + 0x08] = 1;            /* Not resident */
    Put16(Record, ATTRIBUTE_OFFSET + 0x0A, 0x40);
    Put64(Record, ATTRIBUTE_OFFSET + 0x18, RECORD_SIZE * RECORD_COUNT / CLUSTER_SIZE - 1);
    Put16(Record, ATTRIBUTE_OFFSET + 0x20, 0x40);   /* Mapping pairs */
    Put64(Record, ATTRIBUTE_OFFSET + 0x28, RECORD_SIZE * RECORD_COUNT);
    Put64(Record, ATTRIBUTE_OFFSET + 0x30, RECORD_SIZE * RECORD_COUNT);
    Put64(Record, ATTRIBUTE_OFFSET + 0x38, RECORD_SIZE * RECORD_COUNT);
    Record[ATTRIBUTE_OFFSET + 0x40] = 0x11;
    Record[ATTRIBUTE_OFFSET + 0x41] = RECORD_SIZE * RECORD_COUNT / CLUSTER_SIZE;
    Record[ATTRIBUTE_OFFSET + 0x42] = MFT_CLUSTER;
    Put32(Record, ATTRIBUTE_OFFSET + 0x48, 0xFFFFFFFF);
    Put32(Record, 0x18, ATTRIBUTE_OFFSET + 0x48 + 8);

    /* $Volume with the version 3.1 */
    Record = BuildRecord(3);
    Put32(Record, ATTRIBUTE_OFFSET + 0x00, 0x70);
    Put32(Record, ATTRIBUTE_OFFSET + 0x04, 0x28);
    Put32(Record, ATTRIBUTE_OFFSET + 0x10, 12);     /* Value */
    Put16(Record, ATTRIBUTE_OFFSET + 0x14, 0x18);
    Record[ATTRIBUTE_OFFSET + 0x18 + 8] = 3;
    Record[ATTRIBUTE_OFFSET + 0x18 + 9] = 1;
    Put32(Record, ATTRIBUTE_OFFSET + 0x28, 0xFFFFFFFF);
    Put32(Record, 0x18, ATTRIBUTE_OFFSET + 0x28 + 8);
}

static
NTSTATUS
OpenVolume(VOID)
{
    UNICODE_STRING RootName = RTL_CONSTANT_STRING(L"\\Device\\KmtestDamagedDisk\\");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE FileHandle;
    NTSTATUS Status;

    InitializeObjectAttributes(&ObjectAttributes, &RootName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenFile(&FileHandle,
                        FILE_LIST_DIRECTORY | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    if (NT_SUCCESS(Status))
        ZwClose(FileHandle);
    return Status;
}

/* The number of lists for file records the system knows, one for each NTFS volume */
static
ULONG
CountRecordLists(
    _In_ PFN_ZW_QUERY_SYSTEM_INFORMATION pZwQuerySystemInformation)
{
    PTEST_LOOKASIDE_INFORMATION Info;
    ULONG Size = 1024 * sizeof(*Info), Length = 0, Count = 0, i;
    NTSTATUS Status;

    Info = ExAllocatePoolWithTag(NonPagedPool, Size, 'tseT');
    if (skip(Info != NULL, "Out of memory\n"))
        return 0;

    Status = pZwQuerySystemInformation(TEST_SYSTEM_LOOKASIDE_INFORMATION, Info, Size, &Length);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        for (i = 0; i < Length / sizeof(*Info); i++)
        {
            if (Info[i].Tag == TAG_FILE_RECORD)
                Count++;
        }
    }

    ExFreePoolWithTag(Info, 'tseT');
    return Count;
}

static
VOID
TestDamage(
    _In_ PFN_ZW_QUERY_SYSTEM_INFORMATION pZwQuerySystemInformation,
    _In_ PCSTR Damage,
    _In_ BOOLEAN ReadsMft)
{
    ULONG Lists, i;
    NTSTATUS Status;

    /* The first time may load the driver */
    Status = OpenVolume();
    ok(!NT_SUCCESS(Status), "%s: opened the volume\n", Damage);

    MftReads = 0;
    Lists = CountRecordLists(pZwQuerySystemInformation);
    for (i = 0; i < MOUNT_COUNT; i++)
    {
        Status = OpenVolume();
        ok(!NT_SUCCESS(Status), "%s: opened the volume\n", Damage);
    }
    ok(CountRecordLists(pZwQuerySystemInformation) == Lists,
       "%s: a failed mount left its list of file records\n", Damage);

    /* Prove that NTFS had a look */
    if (ReadsMft)
        ok(MftReads >= MOUNT_COUNT, "%s: the MFT was read %ld times\n", Damage, MftReads);
    else
        ok(MftReads == 0, "%s: the MFT was read %ld times\n", Damage, MftReads);

    ok_eq_long(DiskDevice->ReferenceCount, 0L);
}

START_TEST(NtfsDamagedVolume)
{
    PFN_IO_CREATE_DRIVER pIoCreateDriver;
    PFN_IO_DELETE_DRIVER pIoDeleteDriver;
    PFN_ZW_QUERY_SYSTEM_INFORMATION pZwQuerySystemInformation;
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\KmtestDamagedDisk");
    PUCHAR Record;
    NTSTATUS Status;

    pIoCreateDriver = (PFN_IO_CREATE_DRIVER)KmtGetSystemRoutineAddress(L"IoCreateDriver");
    pIoDeleteDriver = (PFN_IO_DELETE_DRIVER)KmtGetSystemRoutineAddress(L"IoDeleteDriver");
    pZwQuerySystemInformation = (PFN_ZW_QUERY_SYSTEM_INFORMATION)KmtGetSystemRoutineAddress(L"ZwQuerySystemInformation");
    if (skip(pIoCreateDriver != NULL && pIoDeleteDriver != NULL && pZwQuerySystemInformation != NULL,
             "A function is not exported\n"))
    {
        return;
    }

    DiskData = ExAllocatePoolWithTag(NonPagedPool, DISK_SIZE, 'tseT');
    if (skip(DiskData != NULL, "Out of memory\n"))
        return;
    BuildVolume();

    Status = pIoCreateDriver(&DriverName, TestDriverInit);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No test driver\n"))
    {
        ExFreePoolWithTag(DiskData, 'tseT');
        return;
    }

    TestDamage(pZwQuerySystemInformation, "No $UpCase", TRUE);

    /* An update sequence array that covers more than the record */
    BuildVolume();
    Record = GetRecord(0);
    Put16(Record, 0x06, 0x100);
    TestDamage(pZwQuerySystemInformation, "Sequence array too long", TRUE);

    BuildVolume();
    Put16(GetRecord(0), 0x06, 0);
    TestDamage(pZwQuerySystemInformation, "Sequence array empty", TRUE);

    BuildVolume();
    Put16(GetRecord(0), 0x04, RECORD_SIZE - 2);
    TestDamage(pZwQuerySystemInformation, "Sequence array at the end", TRUE);

    /* Attributes that leave the record */
    BuildVolume();
    Put32(GetRecord(0), 0x18, 0x10000);
    TestDamage(pZwQuerySystemInformation, "Too many bytes in use", TRUE);

    BuildVolume();
    Put16(GetRecord(0), 0x14, 0xFFF0);
    TestDamage(pZwQuerySystemInformation, "Attributes outside", TRUE);

    BuildVolume();
    Put32(GetRecord(0), ATTRIBUTE_OFFSET + 0x04, 0x10000);
    TestDamage(pZwQuerySystemInformation, "Attribute too long", TRUE);

    BuildVolume();
    Put16(GetRecord(0), ATTRIBUTE_OFFSET + 0x20, 0xFFF0);
    TestDamage(pZwQuerySystemInformation, "Mapping pairs outside", TRUE);

    /* An attribute list that cannot be read */
    BuildVolume();
    Put32(GetRecord(0), ATTRIBUTE_OFFSET, 0x20);
    Put16(GetRecord(0), ATTRIBUTE_OFFSET + 0x20, 0xFFF0);
    TestDamage(pZwQuerySystemInformation, "Broken attribute list", TRUE);

    BuildVolume();
    Put32(GetRecord(3), ATTRIBUTE_OFFSET + 0x10, 0x10000);
    TestDamage(pZwQuerySystemInformation, "Volume information too long", TRUE);

    /* Sizes in the boot sector that no volume has */
    BuildVolume();
    DiskData[0x40] = 0;
    TestDamage(pZwQuerySystemInformation, "File records of 1 byte", FALSE);

    BuildVolume();
    DiskData[0x40] = (UCHAR)-31;
    TestDamage(pZwQuerySystemInformation, "File records of 2 GB", FALSE);

    BuildVolume();
    DiskData[0x44] = 0;
    TestDamage(pZwQuerySystemInformation, "Index records of 1 byte", FALSE);

    BuildVolume();
    Put64(DiskData, 0x30, 0x100000000ULL + MFT_CLUSTER);
    TestDamage(pZwQuerySystemInformation, "MFT outside", FALSE);

    /* Let the disk go in any case */
    DiskDevice->ReferenceCount = 0;
    IoDeleteDevice(DiskDevice);

    pIoDeleteDriver(TestDriverObject);
    ObDereferenceObject(TestDriverObject);
    ExFreePoolWithTag(DiskData, 'tseT');
}
