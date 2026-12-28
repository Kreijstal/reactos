/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests that NTFS refuses damaged volumes and reports unreadable clusters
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
#define DISK_SIZE       (512 * 1024)
#define MFT_CLUSTER     4
#define RECORD_SIZE     1024
#define RECORD_COUNT    32
#define MOUNT_COUNT     20
#define ATTRIBUTE_OFFSET 0x80

/* The file of the volume that can be mounted */
#define BITMAP_CLUSTER  3
#define UPCASE_CLUSTER  16
#define UPCASE_SIZE     (65536 * sizeof(WCHAR))
#define FILE_CLUSTER    64
#define FILE_CLUSTERS   16
#define FILE_RECORD     24
#define BAD_CLUSTER     5

static PDRIVER_OBJECT TestDriverObject;
static PDEVICE_OBJECT DiskDevice;
static PUCHAR DiskData;
static LONG MftReads;

/* This cluster of the disk can't be read if it is not 0 */
static ULONG BadCluster;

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

        case IOCTL_DISK_IS_WRITABLE:
            return STATUS_MEDIA_WRITE_PROTECTED;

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
    if (BadCluster != 0 &&
        Offset < (LONGLONG)(BadCluster + 1) * CLUSTER_SIZE &&
        Offset + Length > (LONGLONG)BadCluster * CLUSTER_SIZE)
    {
        return STATUS_DEVICE_DATA_ERROR;
    }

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

/* Adds an attribute without a name behind the others, returns the place of its value */
static
PUCHAR
AddAttribute(
    _Inout_ PUCHAR Record,
    _In_ ULONG Type,
    _In_ USHORT Instance,
    _In_ PCWSTR Name,
    _In_ ULONG ValueLength)
{
    ULONG End = *(PULONG)(Record + 0x18) - 8;
    ULONG NameLength = (ULONG)wcslen(Name);
    ULONG ValueOffset = ALIGN_UP_BY(0x18 + NameLength * sizeof(WCHAR), 8);
    ULONG Length = ALIGN_UP_BY(ValueOffset + ValueLength, 8);
    PUCHAR Attribute = Record + End;

    RtlZeroMemory(Attribute, Length);
    Put32(Attribute, 0x00, Type);
    Put32(Attribute, 0x04, Length);
    Attribute[0x09] = (UCHAR)NameLength;
    Put16(Attribute, 0x0A, 0x18);
    Put16(Attribute, 0x0E, Instance);
    Put32(Attribute, 0x10, ValueLength);
    Put16(Attribute, 0x14, (USHORT)ValueOffset);
    RtlCopyMemory(Attribute + 0x18, Name, NameLength * sizeof(WCHAR));
    Put32(Attribute, Length, 0xFFFFFFFF);
    Put32(Record, 0x18, End + Length + 8);
    Put16(Record, 0x28, Instance + 1);
    return Attribute + ValueOffset;
}

/* Adds an unnamed $DATA with one run */
static
VOID
AddData(
    _Inout_ PUCHAR Record,
    _In_ USHORT Instance,
    _In_ UCHAR Cluster,
    _In_ ULONG Size)
{
    ULONG End = *(PULONG)(Record + 0x18) - 8;
    ULONG Clusters = (Size + CLUSTER_SIZE - 1) / CLUSTER_SIZE;
    PUCHAR Attribute = Record + End;

    RtlZeroMemory(Attribute, 0x48);
    Put32(Attribute, 0x00, 0x80);
    Put32(Attribute, 0x04, 0x48);
    Attribute[0x08] = 1;                /* Not resident */
    Put16(Attribute, 0x0A, 0x40);
    Put16(Attribute, 0x0E, Instance);
    Put64(Attribute, 0x18, Clusters - 1);
    Put16(Attribute, 0x20, 0x40);       /* Mapping pairs */
    Put64(Attribute, 0x28, (ULONGLONG)Clusters * CLUSTER_SIZE);
    Put64(Attribute, 0x30, Size);
    Put64(Attribute, 0x38, Size);
    Attribute[0x40] = 0x11;
    Attribute[0x41] = (UCHAR)Clusters;
    Attribute[0x42] = Cluster;
    Put32(Attribute, 0x48, 0xFFFFFFFF);
    Put32(Record, 0x18, End + 0x48 + 8);
    Put16(Record, 0x28, Instance + 1);
}

/* The value of $FILE_NAME, in the root directory */
static
VOID
PutFileName(
    _Out_ PUCHAR Value,
    _In_ PCWSTR Name,
    _In_ ULONG Size,
    _In_ ULONG Attributes)
{
    ULONG Length = (ULONG)wcslen(Name);

    RtlZeroMemory(Value, 0x42);
    Put64(Value, 0x00, 5 | (5ULL << 48));
    Put64(Value, 0x28, ALIGN_UP_BY(Size, CLUSTER_SIZE));
    Put64(Value, 0x30, Size);
    Put32(Value, 0x38, Attributes);
    Value[0x40] = (UCHAR)Length;
    Value[0x41] = 3;                    /* Win32 and DOS */
    RtlCopyMemory(Value + 0x42, Name, Length * sizeof(WCHAR));
}

/* A volume with one file, BIG.BIN */
static
VOID
BuildGoodVolume(VOID)
{
    static const WCHAR Name[] = L"BIG.BIN";
    const ULONG NameLength = 0x42 + sizeof(Name) - sizeof(WCHAR);
    const ULONG EntryLength = ALIGN_UP_BY(0x10 + 0x42 + sizeof(Name) - sizeof(WCHAR), 8);
    PUCHAR Record, Value, Entry;
    PWCHAR UpCase;
    ULONG i;

    BuildVolume();

    /* The bitmap of the MFT, all its records are in use */
    Record = GetRecord(0);
    RtlFillMemory(AddAttribute(Record, 0xB0, 1, L"", 8), RECORD_COUNT / 8, 0xFF);

    /* The other system files exist */
    for (i = 1; i < 12; i++)
    {
        if (i != 3)
        {
            Record = BuildRecord(i);
            Put16(Record, 0x10, (USHORT)i);
        }
    }
    Put16(GetRecord(3), 0x10, 3);

    AddData(GetRecord(1), 1, MFT_CLUSTER, 4 * RECORD_SIZE);

    /* All clusters are in use too */
    AddData(GetRecord(6), 1, BITMAP_CLUSTER, DISK_SIZE / CLUSTER_SIZE / 8);
    RtlFillMemory(DiskData + BITMAP_CLUSTER * CLUSTER_SIZE, DISK_SIZE / CLUSTER_SIZE / 8, 0xFF);

    AddData(GetRecord(10), 1, UPCASE_CLUSTER, UPCASE_SIZE);
    UpCase = (PWCHAR)(DiskData + UPCASE_CLUSTER * CLUSTER_SIZE);
    for (i = 0; i < UPCASE_SIZE / sizeof(WCHAR); i++)
        UpCase[i] = RtlUpcaseUnicodeChar((WCHAR)i);

    /* The root directory */
    Record = GetRecord(5);
    Put16(Record, 0x16, 3);
    PutFileName(AddAttribute(Record, 0x30, 1, L"", 0x42 + sizeof(WCHAR)), L".", 0, 0x10000000);
    Value = AddAttribute(Record, 0x90, 2, L"$I30", 0x20 + EntryLength + 0x10);
    Put32(Value, 0x00, 0x30);           /* Sorted by the file name */
    Put32(Value, 0x04, 1);
    Put32(Value, 0x08, CLUSTER_SIZE);
    Value[0x0C] = 1;
    Put32(Value, 0x10, 0x10);
    Put32(Value, 0x14, 0x10 + EntryLength + 0x10);
    Put32(Value, 0x18, 0x10 + EntryLength + 0x10);
    Entry = Value + 0x20;
    Put64(Entry, 0x00, FILE_RECORD | (1ULL << 48));
    Put16(Entry, 0x08, (USHORT)EntryLength);
    Put16(Entry, 0x0A, (USHORT)NameLength);
    PutFileName(Entry + 0x10, Name, FILE_CLUSTERS * CLUSTER_SIZE, FILE_ATTRIBUTE_ARCHIVE);
    Entry += EntryLength;
    Put16(Entry, 0x08, 0x10);
    Put16(Entry, 0x0C, 2);              /* The last one */

    /* The file, each cluster has its number */
    Record = BuildRecord(FILE_RECORD);
    PutFileName(AddAttribute(Record, 0x30, 1, L"", NameLength),
                Name,
                FILE_CLUSTERS * CLUSTER_SIZE,
                FILE_ATTRIBUTE_ARCHIVE);
    AddData(Record, 2, FILE_CLUSTER, FILE_CLUSTERS * CLUSTER_SIZE);
    for (i = 0; i < FILE_CLUSTERS; i++)
        RtlFillMemory(DiskData + (FILE_CLUSTER + i) * CLUSTER_SIZE, CLUSTER_SIZE, (UCHAR)(0x10 + i));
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

static
NTSTATUS
OpenBigFile(
    _Out_ PHANDLE FileHandle,
    _In_ ULONG Options)
{
    UNICODE_STRING FileName = RTL_CONSTANT_STRING(L"\\Device\\KmtestDamagedDisk\\BIG.BIN");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;

    InitializeObjectAttributes(&ObjectAttributes, &FileName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    return ZwOpenFile(FileHandle,
                      FILE_READ_DATA | SYNCHRONIZE,
                      &ObjectAttributes,
                      &IoStatusBlock,
                      FILE_SHARE_READ,
                      FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT | Options);
}

/* Only the unreadable cluster is lost, and nobody takes something else for its data */
static
VOID
TestReadClusters(
    _In_ PCSTR Description,
    _In_ ULONG Options,
    _In_ PUCHAR Buffer)
{
    IO_STATUS_BLOCK IoStatusBlock;
    LARGE_INTEGER Offset;
    HANDLE FileHandle;
    NTSTATUS Status;
    ULONG i;

    Status = OpenBigFile(&FileHandle, Options);
    ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Description, Status);
    if (!NT_SUCCESS(Status))
        return;

    for (i = 0; i < FILE_CLUSTERS; i++)
    {
        Offset.QuadPart = i * CLUSTER_SIZE;
        RtlZeroMemory(Buffer, CLUSTER_SIZE);
        IoStatusBlock.Information = 0;
        Status = ZwReadFile(FileHandle, NULL, NULL, NULL, &IoStatusBlock, Buffer, CLUSTER_SIZE, &Offset, NULL);
        if (i == BAD_CLUSTER)
        {
            ok(Status == STATUS_DEVICE_DATA_ERROR, "%s, unreadable: 0x%lx, %lu bytes, 0x%x\n",
               Description, Status, (ULONG)IoStatusBlock.Information, Buffer[0]);
        }
        else
        {
            ok(Status == STATUS_SUCCESS && Buffer[0] == 0x10 + i && Buffer[CLUSTER_SIZE - 1] == 0x10 + i,
               "%s, cluster %lu: 0x%lx, 0x%x\n", Description, i, Status, Buffer[0]);
        }
    }

    /* The whole file */
    Offset.QuadPart = 0;
    Status = ZwReadFile(FileHandle, NULL, NULL, NULL, &IoStatusBlock, Buffer, FILE_CLUSTERS * CLUSTER_SIZE, &Offset, NULL);
    ok(Status == STATUS_DEVICE_DATA_ERROR, "%s, all: 0x%lx, %lu bytes\n",
       Description, Status, (ULONG)IoStatusBlock.Information);
    ZwClose(FileHandle);
}

static
VOID
TestMappedClusters(VOID)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE FileHandle, SectionHandle;
    volatile UCHAR *View = NULL;
    SIZE_T ViewSize = 0;
    NTSTATUS Status;
    UCHAR Value;
    ULONG i;

    Status = OpenBigFile(&FileHandle, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateSection(&SectionHandle, SECTION_MAP_READ, &ObjectAttributes, NULL, PAGE_READONLY, SEC_COMMIT, FileHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = ZwMapViewOfSection(SectionHandle, ZwCurrentProcess(), (PVOID *)&View, 0, 0, NULL, &ViewSize, ViewUnmap, 0, PAGE_READONLY);
        ok_eq_hex(Status, STATUS_SUCCESS);
        for (i = 0; NT_SUCCESS(Status) && i < FILE_CLUSTERS; i++)
        {
            NTSTATUS Exception = STATUS_SUCCESS;

            Value = 0;
            _SEH2_TRY
            {
                Value = View[i * CLUSTER_SIZE];
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Exception = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            if (i == BAD_CLUSTER)
                ok(Exception == STATUS_IN_PAGE_ERROR, "Mapped, unreadable: 0x%lx, 0x%x\n", Exception, Value);
            else
                ok(Exception == STATUS_SUCCESS && Value == 0x10 + i, "Mapped, cluster %lu: 0x%lx, 0x%x\n", i, Exception, Value);
        }
        if (View != NULL)
            ZwUnmapViewOfSection(ZwCurrentProcess(), (PVOID)View);
        ZwClose(SectionHandle);
    }
    ZwClose(FileHandle);
}

static
VOID
DismountVolume(VOID)
{
    UNICODE_STRING VolumeName = RTL_CONSTANT_STRING(L"\\Device\\KmtestDamagedDisk");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    LARGE_INTEGER Delay;
    HANDLE VolumeHandle;
    NTSTATUS Status;
    ULONG i;

    InitializeObjectAttributes(&ObjectAttributes, &VolumeName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenFile(&VolumeHandle,
                        GENERIC_READ | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        FILE_SYNCHRONOUS_IO_NONALERT);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    Status = ZwFsControlFile(VolumeHandle, NULL, NULL, NULL, &IoStatusBlock, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = ZwFsControlFile(VolumeHandle, NULL, NULL, NULL, &IoStatusBlock, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ZwClose(VolumeHandle);

    /* The volume goes with its last file object, which the cache may still have */
    Delay.QuadPart = -20 * 10000;
    for (i = 0; i < 250 && DiskDevice->ReferenceCount != 0; i++)
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    ok_eq_long(DiskDevice->ReferenceCount, 0L);
}

/* The file system is there, but the disk can't read a part of a file */
static
VOID
TestUnreadable(VOID)
{
    PUCHAR Buffer;

    BuildGoodVolume();
    Buffer = ExAllocatePoolWithTag(NonPagedPool, FILE_CLUSTERS * CLUSTER_SIZE, 'tseT');
    if (skip(Buffer != NULL, "Out of memory\n"))
        return;

    BadCluster = FILE_CLUSTER + BAD_CLUSTER;
    TestReadClusters("Not cached", FILE_NO_INTERMEDIATE_BUFFERING, Buffer);
    TestMappedClusters();
    TestReadClusters("Cached", 0, Buffer);
    BadCluster = 0;
    ExFreePoolWithTag(Buffer, 'tseT');
    DismountVolume();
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

    TestUnreadable();

    IoDeleteDevice(DiskDevice);

    pIoDeleteDriver(TestDriverObject);
    ObDereferenceObject(TestDriverObject);
    ExFreePoolWithTag(DiskData, 'tseT');
}
