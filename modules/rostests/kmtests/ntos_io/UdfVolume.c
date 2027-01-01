/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests reading good and damaged UDF volumes
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>
#include <ntifs.h>
#include <ntdddisk.h>
#include <ntddcdrm.h>
#include <ntddscsi.h>

/* Exported by ntoskrnl but not by every import library kmtest_drv links with */
typedef NTSTATUS (NTAPI *PFN_IO_CREATE_DRIVER)(PUNICODE_STRING, PDRIVER_INITIALIZE);
typedef VOID (NTAPI *PFN_IO_DELETE_DRIVER)(PDRIVER_OBJECT);

#define BLOCK_SIZE      2048
#define BLOCK_COUNT     1200
#define DISK_SIZE       (BLOCK_COUNT * BLOCK_SIZE)

/* Physical blocks */
#define VDS_BLOCK       32
#define LVD_BLOCK       (VDS_BLOCK + 1)
#define PD_BLOCK        (VDS_BLOCK + 2)
#define USD_BLOCK       (VDS_BLOCK + 3)
#define TD_BLOCK        (VDS_BLOCK + 4)
#define LVID_BLOCK      64
#define ANCHOR_BLOCK    256
#define PART_START      272
#define PART_LENGTH     920

/* Blocks in the partition */
#define FSD_LBN         0
#define ROOT_LBN        1
#define ROOT_DATA_LBN   2
#define BITMAP_LBN      3
#define ONE_LBN         4
#define TWO_LBN         5
#define TWO_DATA1_LBN   8
#define TWO_DATA2_LBN   6
#define MANY_LBN        10
#define DIR_LBN         11
#define DIR_DATA_LBN    12
#define STREAMS_LBN     13
#define STREAMS_DATA_LBN 14
#define DESC_LBN        20
#define FRAG_LBN        500

/* A file with this many blocks, each with an own block of allocation descriptors */
#define FRAG_COUNT      400
#define ROOT_FILES      4

/* These blocks are free in the test of the bitmap */
#define FREE_LBN        908
#define FREE_COUNT      10

/* The virtual partition of a CD-R */
#define VAT_LBN         (BLOCK_COUNT - 1 - PART_START)
#define VAT_ENTRIES     64
#define VAT_FREE        0xFFFFFFFF
#define MOVED_LBN       (FRAG_LBN + FRAG_COUNT)

/* The metadata partition has two pieces, one file crosses the border */
#define META_LENGTH     16
#define META_BORDER     (TWO_DATA1_LBN + 1)
#define META1_LBN       (FRAG_LBN + FRAG_COUNT)
#define META2_LBN       (META1_LBN + META_BORDER + 1)
#define META_FILE_LBN   (META2_LBN + META_LENGTH - META_BORDER + 1)
#define META_MIRROR_LBN (META_FILE_LBN + 1)

#define LABEL_LENGTH    60

/* Closing files at the same time */
#define CLOSE_THREADS   4
#define CLOSE_LOOPS     3000

/* Descriptor tags */
#define TAG_PVD         1
#define TAG_ANCHOR      2
#define TAG_PD          5
#define TAG_LVD         6
#define TAG_USD         7
#define TAG_TD          8
#define TAG_LVID        9
#define TAG_FSD         256
#define TAG_FID         257
#define TAG_AED         258
#define TAG_FE          261
#define TAG_SBD         264

/* Kinds of allocation descriptors */
#define AD_SHORT        0
#define AD_LONG         1
#define AD_IN_ICB       3
#define AD_CONTINUED    0xC0000000

#define FID_DIRECTORY   2
#define FID_PARENT      8

/* The own requests of our driver */
#define IOCTL_UDF_SET_NOTIFICATION_EVENT    CTL_CODE(0x911, 0x000c, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_UDF_IS_VOLUME_JUST_MOUNTED    CTL_CODE(0x911, 0x000d, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_UDF_SET_OPTIONS               CTL_CODE(0x911, 0x000f, METHOD_BUFFERED, FILE_ANY_ACCESS)

static PDRIVER_OBJECT TestDriverObject;
static PDEVICE_OBJECT DiskDevice;
static PUCHAR DiskData;

/* The disc is another one when this has changed */
static ULONG MediaChangeCount = 1;

/* This read request fails, 1 is the next one */
static LONG FailRead;

/* This block of the disc can't be read if it is not 0 */
static ULONG BadBlock;

/* The partition of the file entries that directories refer to */
static USHORT FilePartition;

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
        case IOCTL_CDROM_READ_TOC:
        {
            PCDROM_TOC Toc = Buffer;
            ULONG Lba = BLOCK_COUNT + 150;
            ULONG Size = FIELD_OFFSET(CDROM_TOC, TrackData[2]);

            if (Length < Size)
                return STATUS_BUFFER_TOO_SMALL;
            RtlZeroMemory(Toc, Size);
            Toc->Length[1] = (UCHAR)(Size - 2);
            Toc->FirstTrack = Toc->LastTrack = 1;
            Toc->TrackData[0].Control = Toc->TrackData[1].Control = 4;
            Toc->TrackData[0].Adr = Toc->TrackData[1].Adr = 1;
            Toc->TrackData[0].TrackNumber = 1;
            Toc->TrackData[0].Address[2] = 2;
            Toc->TrackData[1].TrackNumber = 0xAA;
            Toc->TrackData[1].Address[1] = (UCHAR)(Lba / 75 / 60);
            Toc->TrackData[1].Address[2] = (UCHAR)(Lba / 75 % 60);
            Toc->TrackData[1].Address[3] = (UCHAR)(Lba % 75);
            Irp->IoStatus.Information = Size;
            return STATUS_SUCCESS;
        }

        case IOCTL_CDROM_GET_DRIVE_GEOMETRY:
        case IOCTL_DISK_GET_DRIVE_GEOMETRY:
        {
            PDISK_GEOMETRY Geometry = Buffer;

            if (Length < sizeof(*Geometry))
                return STATUS_BUFFER_TOO_SMALL;
            RtlZeroMemory(Geometry, sizeof(*Geometry));
            Geometry->MediaType = RemovableMedia;
            Geometry->BytesPerSector = BLOCK_SIZE;
            Geometry->SectorsPerTrack = 8;
            Geometry->TracksPerCylinder = 1;
            Geometry->Cylinders.QuadPart = DISK_SIZE / BLOCK_SIZE / 8;
            Irp->IoStatus.Information = sizeof(*Geometry);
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

        case IOCTL_CDROM_CHECK_VERIFY:
        case IOCTL_DISK_CHECK_VERIFY:
        case IOCTL_STORAGE_CHECK_VERIFY:
            if (Length >= sizeof(ULONG))
            {
                *(PULONG)Buffer = MediaChangeCount;
                Irp->IoStatus.Information = sizeof(ULONG);
            }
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
    if (FailRead > 0 && InterlockedDecrement(&FailRead) == 0)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (BadBlock != 0 &&
        Offset < (LONGLONG)(BadBlock + 1) * BLOCK_SIZE &&
        Offset + Length > (LONGLONG)BadBlock * BLOCK_SIZE)
    {
        return STATUS_DEVICE_DATA_ERROR;
    }

    Buffer = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
    if (Buffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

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

        case IRP_MJ_WRITE:
            Status = STATUS_MEDIA_WRITE_PROTECTED;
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
    UNICODE_STRING DiskName = RTL_CONSTANT_STRING(L"\\Device\\KmtestUdfDisc");
    NTSTATUS Status;
    ULONG i;

    UNREFERENCED_PARAMETER(RegistryPath);

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = TestDispatch;

    Status = IoCreateDevice(DriverObject, 0, &DiskName, FILE_DEVICE_CD_ROM, 0, FALSE, &DiskDevice);
    if (!NT_SUCCESS(Status))
        return Status;

    TestDriverObject = DriverObject;
    ObReferenceObject(DriverObject);

    DiskDevice->Flags |= DO_DIRECT_IO;
    DiskDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static
VOID
Put16(
    _Out_ PUCHAR Data,
    _In_ ULONG Offset,
    _In_ USHORT Value)
{
    Data[Offset] = (UCHAR)Value;
    Data[Offset + 1] = (UCHAR)(Value >> 8);
}

static
VOID
Put32(
    _Out_ PUCHAR Data,
    _In_ ULONG Offset,
    _In_ ULONG Value)
{
    Put16(Data, Offset, (USHORT)Value);
    Put16(Data, Offset + 2, (USHORT)(Value >> 16));
}

static
PUCHAR
Block(
    _In_ ULONG Number)
{
    return DiskData + Number * BLOCK_SIZE;
}

static
PUCHAR
PartBlock(
    _In_ ULONG Lbn)
{
    return Block(PART_START + Lbn);
}

/* Every descriptor starts with a tag that has checksums */
static
VOID
SetTag(
    _Inout_ PUCHAR Desc,
    _In_ USHORT Ident,
    _In_ ULONG Location,
    _In_ ULONG Length)
{
    USHORT Crc = 0;
    UCHAR Sum = 0;
    ULONG i, Bit;

    for (i = 16; i < Length; i++)
    {
        Crc ^= (USHORT)(Desc[i] << 8);
        for (Bit = 0; Bit < 8; Bit++)
            Crc = (Crc & 0x8000) ? (USHORT)((Crc << 1) ^ 0x1021) : (USHORT)(Crc << 1);
    }

    Put16(Desc, 0, Ident);
    Put16(Desc, 2, 2);
    Desc[4] = 0;
    Desc[5] = 0;
    Put16(Desc, 6, 1);
    Put16(Desc, 8, Crc);
    Put16(Desc, 10, (USHORT)(Length - 16));
    Put32(Desc, 12, Location);
    for (i = 0; i < 16; i++)
        Sum += Desc[i];
    Desc[4] = Sum;
}

static
VOID
PutTime(
    _Out_ PUCHAR Data,
    _In_ ULONG Offset)
{
    Put16(Data, Offset, 0x1000);
    Put16(Data, Offset + 2, 2026);
    Data[Offset + 4] = 1;
    Data[Offset + 5] = 1;
}

/* A file entry, returns the place for the data or allocation descriptors */
static
PUCHAR
PutFile(
    _In_ ULONG Lbn,
    _In_ BOOLEAN Directory,
    _In_ USHORT AdType,
    _In_ ULONG Size,
    _In_ ULONG AdLength)
{
    PUCHAR Desc = PartBlock(Lbn);

    Put16(Desc, 20, 4);                 /* Strategy */
    Put16(Desc, 24, 1);
    Desc[27] = Directory ? 4 : 5;
    Put16(Desc, 34, AdType);
    Put32(Desc, 44, 0x14A5);            /* Permissions */
    Put16(Desc, 48, 1);                 /* Links */
    Put32(Desc, 56, Size);
    Put32(Desc, 64, AdType == AD_IN_ICB ? 0 : (Size + BLOCK_SIZE - 1) / BLOCK_SIZE);
    PutTime(Desc, 72);
    PutTime(Desc, 84);
    PutTime(Desc, 96);
    Put32(Desc, 108, 1);
    Put32(Desc, 160, Lbn + 16);         /* Unique id */
    Put32(Desc, 172, AdLength);
    return Desc + 176;
}

static
VOID
SealFile(
    _In_ ULONG Lbn)
{
    SetTag(PartBlock(Lbn), TAG_FE, Lbn, BLOCK_SIZE);
}

/* An entry of a directory, returns the offset of the next one */
static
ULONG
PutEntry(
    _In_ ULONG DataLbn,
    _In_ ULONG Offset,
    _In_ UCHAR Characteristics,
    _In_ ULONG FileLbn,
    _In_reads_bytes_(NameLength) const VOID *Name,
    _In_ UCHAR NameLength)
{
    PUCHAR Desc = PartBlock(DataLbn) + Offset;
    ULONG Length = (38 + NameLength + 3) & ~3;

    Put16(Desc, 16, 1);
    Desc[18] = Characteristics;
    Desc[19] = NameLength;
    Put32(Desc, 20, BLOCK_SIZE);
    Put32(Desc, 24, FileLbn);
    Put16(Desc, 28, FilePartition);
    RtlCopyMemory(Desc + 38, Name, NameLength);
    SetTag(Desc, TAG_FID, DataLbn, Length);
    return Offset + Length;
}

static
VOID
BuildSpaceDescriptor(
    _In_ ULONG Count)
{
    Put32(Block(USD_BLOCK), 20, Count);
    SetTag(Block(USD_BLOCK), TAG_USD, USD_BLOCK, 512);
}

/* A good volume */
static
VOID
BuildVolume(VOID)
{
    static const UCHAR WideName[] = { 16, 0, 'M', 0, 'a', 0, 'n', 0x04, 0x34 };
    PUCHAR Desc;
    ULONG i, Offset;

    RtlZeroMemory(DiskData, DISK_SIZE);

    /* Volume recognition */
    RtlCopyMemory(Block(16), "\0BEA01\1", 7);
    RtlCopyMemory(Block(17), "\0NSR02\1", 7);
    RtlCopyMemory(Block(18), "\0TEA01\1", 7);

    Desc = Block(ANCHOR_BLOCK);
    Put32(Desc, 16, 16 * BLOCK_SIZE);
    Put32(Desc, 20, VDS_BLOCK);
    SetTag(Desc, TAG_ANCHOR, ANCHOR_BLOCK, 512);

    Desc = Block(VDS_BLOCK);
    Put16(Desc, 56, 1);
    Put16(Desc, 58, 1);
    PutTime(Desc, 376);
    SetTag(Desc, TAG_PVD, VDS_BLOCK, 512);

    Desc = Block(LVD_BLOCK);
    Put32(Desc, 212, BLOCK_SIZE);
    RtlCopyMemory(Desc + 217, "*OSTA UDF Compliant", 19);
    Put16(Desc, 240, 0x0102);
    Put32(Desc, 248, BLOCK_SIZE);       /* File set */
    Put32(Desc, 252, FSD_LBN);
    Put32(Desc, 264, 6);
    Put32(Desc, 268, 1);
    Put32(Desc, 432, BLOCK_SIZE);
    Put32(Desc, 436, LVID_BLOCK);
    Desc[440] = 1;                      /* Partition map */
    Desc[441] = 6;
    Put16(Desc, 442, 1);
    SetTag(Desc, TAG_LVD, LVD_BLOCK, 446);

    Desc = Block(PD_BLOCK);
    Put16(Desc, 20, 1);
    RtlCopyMemory(Desc + 25, "+NSR02", 6);
    Put32(Desc, 64, BLOCK_SIZE);        /* Unallocated space bitmap */
    Put32(Desc, 68, BITMAP_LBN);
    Put32(Desc, 184, 1);
    Put32(Desc, 188, PART_START);
    Put32(Desc, 192, PART_LENGTH);
    SetTag(Desc, TAG_PD, PD_BLOCK, 512);

    BuildSpaceDescriptor(0);
    SetTag(Block(TD_BLOCK), TAG_TD, TD_BLOCK, 512);

    Desc = Block(LVID_BLOCK);
    PutTime(Desc, 16);
    Put32(Desc, 28, 1);                 /* Closed */
    Put32(Desc, 40, 1000);
    Put32(Desc, 72, 1);
    Put32(Desc, 76, 46);
    Put32(Desc, 84, PART_LENGTH);
    Put32(Desc, 120, 3);
    Put32(Desc, 124, 2);
    Put16(Desc, 128, 0x0102);
    Put16(Desc, 130, 0x0102);
    Put16(Desc, 132, 0x0102);
    SetTag(Desc, TAG_LVID, LVID_BLOCK, 134);

    /* The partition */
    Desc = PartBlock(FSD_LBN);
    PutTime(Desc, 16);
    Put16(Desc, 28, 3);
    Put16(Desc, 30, 3);
    Put32(Desc, 400, BLOCK_SIZE);
    Put32(Desc, 404, ROOT_LBN);
    RtlCopyMemory(Desc + 417, "*OSTA UDF Compliant", 19);
    Put16(Desc, 440, 0x0102);
    SetTag(Desc, TAG_FSD, FSD_LBN, 512);

    Desc = PartBlock(BITMAP_LBN);
    Put32(Desc, 16, PART_LENGTH);
    Put32(Desc, 20, PART_LENGTH / 8);
    SetTag(Desc, TAG_SBD, BITMAP_LBN, 24);

    Offset = PutEntry(ROOT_DATA_LBN, 0, FID_DIRECTORY | FID_PARENT, ROOT_LBN, NULL, 0);
    Offset = PutEntry(ROOT_DATA_LBN, Offset, 0, ONE_LBN, "\10ONE.TXT", 8);
    Offset = PutEntry(ROOT_DATA_LBN, Offset, 0, TWO_LBN, "\10TWO.BIN", 8);
    Offset = PutEntry(ROOT_DATA_LBN, Offset, 0, MANY_LBN, WideName, sizeof(WideName));
    Offset = PutEntry(ROOT_DATA_LBN, Offset, FID_DIRECTORY, DIR_LBN, "\10DIR", 4);
    Desc = PutFile(ROOT_LBN, TRUE, AD_SHORT, Offset, 8);
    Put32(Desc, 0, Offset);
    Put32(Desc, 4, ROOT_DATA_LBN);
    SealFile(ROOT_LBN);

    /* The data is in the file entry */
    Desc = PutFile(ONE_LBN, FALSE, AD_IN_ICB, 5, 5);
    RtlCopyMemory(Desc, "Hello", 5);
    SealFile(ONE_LBN);

    /* Two extents */
    Desc = PutFile(TWO_LBN, FALSE, AD_SHORT, BLOCK_SIZE + 100, 16);
    Put32(Desc, 0, BLOCK_SIZE);
    Put32(Desc, 4, TWO_DATA1_LBN);
    Put32(Desc, 8, 100);
    Put32(Desc, 12, TWO_DATA2_LBN);
    SealFile(TWO_LBN);
    RtlFillMemory(PartBlock(TWO_DATA1_LBN), BLOCK_SIZE, 0x11);
    RtlFillMemory(PartBlock(TWO_DATA2_LBN), BLOCK_SIZE, 0x22);

    /* A chain of blocks with allocation descriptors */
    Desc = PutFile(MANY_LBN, FALSE, AD_LONG, FRAG_COUNT * BLOCK_SIZE, 16);
    Put32(Desc, 0, AD_CONTINUED | BLOCK_SIZE);
    Put32(Desc, 4, DESC_LBN);
    SealFile(MANY_LBN);
    for (i = 0; i < FRAG_COUNT; i++)
    {
        /* Backwards, so that the extents are not merged */
        Desc = PartBlock(DESC_LBN + i);
        Put32(Desc, 24, BLOCK_SIZE);
        Put32(Desc, 28, FRAG_LBN + FRAG_COUNT - 1 - i);
        if (i < FRAG_COUNT - 1)
        {
            Put32(Desc, 40, AD_CONTINUED | BLOCK_SIZE);
            Put32(Desc, 44, DESC_LBN + i + 1);
        }
        Put32(Desc, 20, i < FRAG_COUNT - 1 ? 32 : 16);
        SetTag(Desc, TAG_AED, DESC_LBN + i, 24);
        Put32(PartBlock(FRAG_LBN + FRAG_COUNT - 1 - i), 8, i);
    }

    Offset = PutEntry(DIR_DATA_LBN, 0, FID_DIRECTORY | FID_PARENT, ROOT_LBN, NULL, 0);
    Offset = PutEntry(DIR_DATA_LBN, Offset, 0, ONE_LBN, "\10LINK.TXT", 9);
    Desc = PutFile(DIR_LBN, TRUE, AD_SHORT, Offset, 8);
    Put32(Desc, 0, Offset);
    Put32(Desc, 4, DIR_DATA_LBN);
    SealFile(DIR_LBN);
}

/*
 * The same volume on a CD-R. File entries have numbers in a virtual partition,
 * the last block of the disc has the table with their real places. The numbers
 * are also valid ones of the physical partition, but other blocks are there.
 */
static
VOID
BuildVatVolume(VOID)
{
    static const UCHAR Moved[] = { FSD_LBN, ROOT_LBN, ONE_LBN, TWO_LBN, MANY_LBN, DIR_LBN };
    static const UCHAR InPlace[] = { ROOT_DATA_LBN, TWO_DATA1_LBN, TWO_DATA2_LBN, DIR_DATA_LBN };
    PUCHAR Desc;
    ULONG i;

    FilePartition = 1;
    BuildVolume();
    FilePartition = 0;

    Desc = Block(LVD_BLOCK);
    Put16(Desc, 256, 1);                /* File set */
    Put32(Desc, 264, 6 + 64);
    Put32(Desc, 268, 2);
    Desc[446] = 2;                      /* Second partition map */
    Desc[447] = 64;
    RtlCopyMemory(Desc + 451, "*UDF Virtual Partition", 22);
    Put16(Desc, 474, 0x0200);
    Put16(Desc, 482, 1);
    SetTag(Desc, TAG_LVD, LVD_BLOCK, 510);

    Desc = Block(PD_BLOCK);
    Put32(Desc, 64, 0);                 /* No bitmap */
    Put32(Desc, 68, 0);
    Put32(Desc, 184, 2);                /* Write once */
    Put32(Desc, 192, BLOCK_COUNT - PART_START);
    SetTag(Desc, TAG_PD, PD_BLOCK, 512);

    Desc = PartBlock(FSD_LBN);
    Put16(Desc, 408, 1);                /* Root directory */
    SetTag(Desc, TAG_FSD, FSD_LBN, 512);

    Desc = PutFile(VAT_LBN, FALSE, AD_IN_ICB, 152 + VAT_ENTRIES * 4, 152 + VAT_ENTRIES * 4);
    Desc[27 - 176] = 248;
    Put16(Desc, 0, 152);
    Put32(Desc, 132, VAT_FREE);
    Put32(Desc, 136, 3);
    Put32(Desc, 140, 2);
    Put16(Desc, 144, 0x0200);
    Put16(Desc, 146, 0x0200);
    Put16(Desc, 148, 0x0200);
    for (i = 0; i < VAT_ENTRIES; i++)
        Put32(Desc, 152 + i * 4, VAT_FREE);
    for (i = 0; i < RTL_NUMBER_OF(InPlace); i++)
        Put32(Desc, 152 + InPlace[i] * 4, InPlace[i]);
    for (i = 0; i < RTL_NUMBER_OF(Moved); i++)
    {
        Put32(Desc, 152 + Moved[i] * 4, MOVED_LBN + Moved[i]);
        RtlCopyMemory(PartBlock(MOVED_LBN + Moved[i]), PartBlock(Moved[i]), BLOCK_SIZE);
        RtlFillMemory(PartBlock(Moved[i]), BLOCK_SIZE, 0xCC);
    }
    SealFile(VAT_LBN);
}

/*
 * The same volume as UDF 2.50 has it. The file entries and directories are in
 * a metadata partition, which is the contents of a file.
 */
static
VOID
BuildMetadataVolume(VOID)
{
    PUCHAR Desc;
    ULONG i;

    FilePartition = 1;
    BuildVolume();
    FilePartition = 0;

    Desc = Block(LVD_BLOCK);
    Put16(Desc, 240, 0x0250);
    Put16(Desc, 256, 1);                /* File set */
    Put32(Desc, 264, 6 + 64);
    Put32(Desc, 268, 2);
    Desc[446] = 2;                      /* Second partition map */
    Desc[447] = 64;
    RtlCopyMemory(Desc + 451, "*UDF Metadata Partition", 23);
    Put16(Desc, 474, 0x0250);
    Put16(Desc, 482, 1);
    Put32(Desc, 486, META_FILE_LBN);
    Put32(Desc, 490, META_MIRROR_LBN);
    Put32(Desc, 494, 0xFFFFFFFF);       /* No bitmap */
    Put32(Desc, 498, 32);
    Put16(Desc, 502, 1);
    SetTag(Desc, TAG_LVD, LVD_BLOCK, 510);

    Desc = Block(PD_BLOCK);
    Put32(Desc, 64, 0);
    Put32(Desc, 68, 0);
    SetTag(Desc, TAG_PD, PD_BLOCK, 512);

    Desc = PartBlock(FSD_LBN);
    Put16(Desc, 408, 1);                /* Root directory */
    SetTag(Desc, TAG_FSD, FSD_LBN, 512);

    /* One extent in the partition, two on the disc */
    Desc = PutFile(TWO_LBN, FALSE, AD_SHORT, BLOCK_SIZE + 100, 8);
    Put32(Desc, 0, BLOCK_SIZE + 100);
    Put32(Desc, 4, TWO_DATA1_LBN);
    SealFile(TWO_LBN);
    RtlFillMemory(PartBlock(TWO_DATA1_LBN + 1), BLOCK_SIZE, 0x22);

    for (i = 0; i < META_LENGTH; i++)
    {
        RtlCopyMemory(PartBlock(i < META_BORDER ? META1_LBN + i : META2_LBN + i - META_BORDER),
                      PartBlock(i),
                      BLOCK_SIZE);
        RtlFillMemory(PartBlock(i), BLOCK_SIZE, 0xCC);
    }

    for (i = 0; i < 2; i++)
    {
        Desc = PutFile(META_FILE_LBN + i, FALSE, AD_SHORT, META_LENGTH * BLOCK_SIZE, 16);
        Desc[27 - 176] = (UCHAR)(250 + i);
        Put32(Desc, 0, META_BORDER * BLOCK_SIZE);
        Put32(Desc, 4, META1_LBN);
        Put32(Desc, 8, (META_LENGTH - META_BORDER) * BLOCK_SIZE);
        Put32(Desc, 12, META2_LBN);
        SealFile(META_FILE_LBN + i);
    }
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
    LARGE_INTEGER Delay;
    HANDLE VolumeHandle;
    NTSTATUS Status;
    ULONG i;

    Status = OpenFile(&VolumeHandle, L"\\Device\\KmtestUdfDisc", GENERIC_READ, FILE_OPEN);
    if (!NT_SUCCESS(Status))
        return;

    /* A worker may still be closing the last file */
    Delay.QuadPart = -20 * 10000;
    for (i = 0; i < 100; i++)
    {
        Status = ZwFsControlFile(VolumeHandle, NULL, NULL, NULL, &IoStatusBlock, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0);
        if (NT_SUCCESS(Status))
            break;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = ZwFsControlFile(VolumeHandle, NULL, NULL, NULL, &IoStatusBlock, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ZwClose(VolumeHandle);
}

/* The number of files in a directory without "." and "..", or -1 */
static
LONG
CountFiles(
    _In_ PCWSTR Directory,
    _In_ PCSTR Description)
{
    IO_STATUS_BLOCK IoStatusBlock;
    PFILE_NAMES_INFORMATION Info;
    HANDLE Handle;
    NTSTATUS Status;
    LONG Count = 0;
    ULONG i;

    Status = OpenFile(&Handle, Directory, FILE_LIST_DIRECTORY, FILE_OPEN);
    if (!NT_SUCCESS(Status))
        return -1;

    Info = ExAllocatePoolWithTag(PagedPool, PAGE_SIZE, 'tseT');
    if (skip(Info != NULL, "Out of memory\n"))
    {
        ZwClose(Handle);
        return -1;
    }

    for (i = 0; i < 100; i++)
    {
        Status = ZwQueryDirectoryFile(Handle,
                                      NULL,
                                      NULL,
                                      NULL,
                                      &IoStatusBlock,
                                      Info,
                                      PAGE_SIZE,
                                      FileNamesInformation,
                                      TRUE,
                                      NULL,
                                      i == 0);
        if (!NT_SUCCESS(Status))
            break;
        if (Info->FileName[0] != L'.')
            Count++;
    }
    ok(Status == STATUS_NO_MORE_FILES || Status == STATUS_NO_SUCH_FILE,
       "%s: the directory ended with 0x%lx\n", Description, Status);

    ExFreePoolWithTag(Info, 'tseT');
    ZwClose(Handle);
    return Count;
}

static
NTSTATUS
ReadAt(
    _In_ PCWSTR Name,
    _In_ ULONG Offset,
    _Out_writes_bytes_(Length) PUCHAR Buffer,
    _In_ ULONG Length,
    _Out_ PULONG_PTR ReadLength)
{
    IO_STATUS_BLOCK IoStatusBlock;
    LARGE_INTEGER ByteOffset;
    HANDLE Handle;
    NTSTATUS Status;

    *ReadLength = 0;
    RtlZeroMemory(Buffer, Length);
    Status = OpenFile(&Handle, Name, GENERIC_READ, FILE_OPEN);
    if (!NT_SUCCESS(Status))
        return Status;

    ByteOffset.QuadPart = Offset;
    Status = ZwReadFile(Handle, NULL, NULL, NULL, &IoStatusBlock, Buffer, Length, &ByteOffset, NULL);
    if (NT_SUCCESS(Status))
        *ReadLength = IoStatusBlock.Information;
    ZwClose(Handle);
    return Status;
}

static
VOID
CheckOne(
    _In_ PCSTR Description)
{
    UCHAR Buffer[16];
    ULONG_PTR Length;
    NTSTATUS Status;

    Status = ReadAt(L"\\Device\\KmtestUdfDisc\\ONE.TXT", 0, Buffer, sizeof(Buffer), &Length);
    ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Description, Status);
    ok(Length == 5 && RtlEqualMemory(Buffer, "Hello", 5), "%s: read %lu bytes\n", Description, (ULONG)Length);
}

static
VOID
CheckVolume(
    _In_ PCSTR Description)
{
    PUCHAR Buffer;
    ULONG_PTR Length;
    NTSTATUS Status;
    LONG Count;
    ULONG i, Wrong;

    trace("%s\n", Description);
    Count = CountFiles(L"\\Device\\KmtestUdfDisc\\", Description);
    ok(Count == ROOT_FILES, "%s: %ld files\n", Description, Count);
    Count = CountFiles(L"\\Device\\KmtestUdfDisc\\DIR", Description);
    ok(Count == 1, "%s: %ld files in DIR\n", Description, Count);
    CheckOne(Description);

    Buffer = ExAllocatePoolWithTag(PagedPool, FRAG_COUNT * BLOCK_SIZE, 'tseT');
    if (!skip(Buffer != NULL, "Out of memory\n"))
    {
        Status = ReadAt(L"\\Device\\KmtestUdfDisc\\TWO.BIN", 0, Buffer, 2 * BLOCK_SIZE, &Length);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok(Length == BLOCK_SIZE + 100, "Read %lu bytes\n", (ULONG)Length);
        ok(Buffer[0] == 0x11 && Buffer[BLOCK_SIZE - 1] == 0x11 &&
           Buffer[BLOCK_SIZE] == 0x22 && Buffer[BLOCK_SIZE + 99] == 0x22,
           "Read 0x%x 0x%x 0x%x 0x%x\n",
           Buffer[0], Buffer[BLOCK_SIZE - 1], Buffer[BLOCK_SIZE], Buffer[BLOCK_SIZE + 99]);

        /* The name has a Cyrillic letter */
        Status = ReadAt(L"\\Device\\KmtestUdfDisc\\Man\x0434", 0, Buffer, FRAG_COUNT * BLOCK_SIZE, &Length);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok(Length == FRAG_COUNT * BLOCK_SIZE, "Read %lu bytes\n", (ULONG)Length);
        for (i = 0, Wrong = 0; i < FRAG_COUNT; i++)
        {
            if (*(PULONG)(Buffer + i * BLOCK_SIZE + 8) != i)
                Wrong++;
        }
        ok(Wrong == 0, "%lu of %d blocks are wrong\n", Wrong, FRAG_COUNT);
        ExFreePoolWithTag(Buffer, 'tseT');
    }
    DismountVolume();
}

static
VOID
TestRefused(
    _In_ PCSTR Damage)
{
    LONG Count = CountFiles(L"\\Device\\KmtestUdfDisc\\", Damage);

    ok(Count == -1, "%s: the volume was mounted, %ld files\n", Damage, Count);
    DismountVolume();
}

static
VOID
TestGoodVolume(VOID)
{
    BuildVolume();
    CheckVolume("Good volume");
}

/* Space outside of the partition has absolute addresses */
static
VOID
TestSpaceDescriptor(VOID)
{
    PUCHAR Desc = Block(USD_BLOCK);

    BuildVolume();
    Put32(Desc, 24, 32 * BLOCK_SIZE);
    Put32(Desc, 28, 128);
    Put32(Desc, 32, 8 * BLOCK_SIZE);
    Put32(Desc, 36, PART_START + PART_LENGTH);
    Put32(Desc, 40, 8 * BLOCK_SIZE);
    Put32(Desc, 44, BLOCK_COUNT + 1000);
    BuildSpaceDescriptor(3);
    CheckVolume("Space descriptor");
}

/* The files in the system stream directory are optional */
static
VOID
TestSystemStreams(VOID)
{
    PUCHAR Desc;
    ULONG Length;

    BuildVolume();
    Length = PutEntry(STREAMS_DATA_LBN, 0, FID_DIRECTORY | FID_PARENT, STREAMS_LBN, NULL, 0);
    Desc = PutFile(STREAMS_LBN, TRUE, AD_SHORT, Length, 8);
    Desc[27 - 176] = 13;
    Put32(Desc, 0, Length);
    Put32(Desc, 4, STREAMS_DATA_LBN);
    SealFile(STREAMS_LBN);

    Desc = PartBlock(FSD_LBN);
    Put32(Desc, 464, BLOCK_SIZE);
    Put32(Desc, 468, STREAMS_LBN);
    SetTag(Desc, TAG_FSD, FSD_LBN, 512);
    CheckVolume("System streams");
}

static
VOID
TestVat(VOID)
{
    BuildVatVolume();
    CheckVolume("CD-R");

    /* The root directory is not in the table */
    BuildVatVolume();
    Put32(PartBlock(VAT_LBN), 176 + 152 + ROOT_LBN * 4, VAT_FREE);
    SealFile(VAT_LBN);
    TestRefused("Free block in the VAT");

    BuildVatVolume();
    Put32(PartBlock(VAT_LBN), 176 + 152 + ROOT_LBN * 4, 0x7FFFFFF0);
    SealFile(VAT_LBN);
    TestRefused("VAT entry behind the end");
}

static
VOID
TestMetadata(VOID)
{
    BuildMetadataVolume();
    CheckVolume("Metadata partition");

    /* There is a second copy of the file entry */
    BuildMetadataVolume();
    PartBlock(META_FILE_LBN)[100] ^= 1;
    CheckVolume("Damaged metadata file");

    PartBlock(META_MIRROR_LBN)[100] ^= 1;
    TestRefused("Two damaged metadata files");

    /* The partition ends in front of the root directory */
    BuildMetadataVolume();
    Put32(PartBlock(META_FILE_LBN), 56, BLOCK_SIZE);
    Put32(PartBlock(META_FILE_LBN), 172, 8);
    Put32(PartBlock(META_FILE_LBN), 176, BLOCK_SIZE);
    SealFile(META_FILE_LBN);
    TestRefused("Short metadata file");
}

/* The drive says that somebody may have changed the disc */
static
VOID
ChangeDisc(VOID)
{
    MediaChangeCount++;
    DiskDevice->Flags |= DO_VERIFY_VOLUME;
}

static
VOID
TestVerify(
    _In_ PCSTR Description,
    _In_ VOID (*Build)(VOID))
{
    PDEVICE_OBJECT Volume;
    HANDLE Handle;
    PUCHAR Desc;
    NTSTATUS Status;
    LONG Count;

    trace("%s\n", Description);
    Build();
    CheckOne(Description);
    Volume = DiskDevice->Vpb->DeviceObject;
    ok(Volume != NULL, "%s: not mounted\n", Description);

    /* It is still the same disc */
    ChangeDisc();
    CheckOne(Description);
    ok(DiskDevice->Vpb->DeviceObject == Volume, "%s: mounted again\n", Description);
    ok((DiskDevice->Flags & DO_VERIFY_VOLUME) == 0, "%s: not verified\n", Description);

    /* Another disc, but the drive has a problem at first */
    BuildVolume();
    Desc = PartBlock(FSD_LBN);
    RtlCopyMemory(Desc + 112, "\10OTHER", 6);
    Desc[112 + 127] = 6;
    SetTag(Desc, TAG_FSD, FSD_LBN, 512);
    PutEntry(ROOT_DATA_LBN,
             PutEntry(ROOT_DATA_LBN, 0, FID_DIRECTORY | FID_PARENT, ROOT_LBN, NULL, 0),
             0,
             ONE_LBN,
             "\10NEW.TXT",
             8);
    ChangeDisc();
    FailRead = 3;
    Status = OpenFile(&Handle, L"\\Device\\KmtestUdfDisc\\ONE.TXT", GENERIC_READ, FILE_OPEN);
    ok(Status == STATUS_INSUFFICIENT_RESOURCES, "%s: 0x%lx\n", Description, Status);
    if (NT_SUCCESS(Status))
        ZwClose(Handle);
    FailRead = 0;

    Status = OpenFile(&Handle, L"\\Device\\KmtestUdfDisc\\ONE.TXT", GENERIC_READ, FILE_OPEN);
    ok(Status == STATUS_OBJECT_NAME_NOT_FOUND, "%s: 0x%lx\n", Description, Status);
    if (NT_SUCCESS(Status))
        ZwClose(Handle);
    Count = CountFiles(L"\\Device\\KmtestUdfDisc\\", Description);
    ok(Count == ROOT_FILES, "%s: %ld files\n", Description, Count);
    Status = OpenFile(&Handle, L"\\Device\\KmtestUdfDisc\\NEW.TXT", GENERIC_READ, FILE_OPEN);
    ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Description, Status);
    if (NT_SUCCESS(Status))
        ZwClose(Handle);
    DismountVolume();
}

/* If there is not enough memory for a request, nobody may think that the disc is empty or damaged */
static
VOID
TestNoMemory(
    _In_ PCSTR Description,
    _In_ VOID (*Build)(VOID))
{
    HANDLE Handle;
    NTSTATUS Status;
    LONG i;

    trace("%s\n", Description);
    Build();
    for (i = 1; i < 200; i++)
    {
        FailRead = i;
        Status = OpenFile(&Handle, L"\\Device\\KmtestUdfDisc\\ONE.TXT", GENERIC_READ, FILE_OPEN);
        if (NT_SUCCESS(Status))
            ZwClose(Handle);
        if (FailRead > 0)
            break;
        ok(Status == STATUS_INSUFFICIENT_RESOURCES || Status == STATUS_SUCCESS,
           "%s, request %ld: 0x%lx\n", Description, i, Status);
        DismountVolume();
    }
    FailRead = 0;
    ok(i > 5 && i < 200, "%s: %ld requests\n", Description, i);
    CheckVolume(Description);
}

/* The label can have 126 characters, the VPB has space for 32 */
static
VOID
TestLongLabel(VOID)
{
    PUCHAR Desc;
    LONG Count;
    USHORT Length;
    ULONG i;

    BuildVolume();
    Desc = PartBlock(FSD_LBN);
    Desc[112] = 8;
    for (i = 0; i < LABEL_LENGTH; i++)
        Desc[113 + i] = (UCHAR)('A' + i % 26);
    Desc[112 + 127] = LABEL_LENGTH + 1;
    SetTag(Desc, TAG_FSD, FSD_LBN, 512);

    Count = CountFiles(L"\\Device\\KmtestUdfDisc\\", "Long label");
    ok(Count == ROOT_FILES, "Long label: %ld files\n", Count);

    Length = DiskDevice->Vpb->VolumeLabelLength;
    ok(Length == MAXIMUM_VOLUME_LABEL_LENGTH, "The label has %u bytes\n", Length);
    ok(DiskDevice->Vpb->VolumeLabel[0] == L'A' && DiskDevice->Vpb->VolumeLabel[31] == L'F',
       "The label is wrong\n");
    DismountVolume();
}

/* A scratch on the disc must not be taken for data */
static
VOID
TestUnreadable(VOID)
{
    UCHAR Buffer[BLOCK_SIZE / 8];
    ULONG_PTR Length;
    NTSTATUS Status;
    ULONG i;

    BuildVolume();
    CheckOne("Unreadable block");
    BadBlock = PART_START + FRAG_LBN + FRAG_COUNT - 1 - 100;
    for (i = 0; i < 2; i++)
    {
        Status = ReadAt(L"\\Device\\KmtestUdfDisc\\Man\x0434", 100 * BLOCK_SIZE, Buffer, sizeof(Buffer), &Length);
        ok(Status == STATUS_DEVICE_DATA_ERROR, "Read %lu: 0x%lx, %lu bytes, 0x%lx\n",
           i, Status, (ULONG)Length, *(PULONG)(Buffer + 8));
    }

    /* Only the page with the block is affected */
    Status = ReadAt(L"\\Device\\KmtestUdfDisc\\Man\x0434", 102 * BLOCK_SIZE, Buffer, sizeof(Buffer), &Length);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Length == sizeof(Buffer) && *(PULONG)(Buffer + 8) == 102,
       "%lu bytes, 0x%lx\n", (ULONG)Length, *(PULONG)(Buffer + 8));

    /* The drive can read it after all */
    BadBlock = 0;
    CheckVolume("Readable again");

    /* The last block of a file, only a part of it is used */
    BuildVolume();
    BadBlock = PART_START + TWO_DATA2_LBN;
    CheckOne("Unreadable last block");
    for (i = 0; i < 2; i++)
    {
        Status = ReadAt(L"\\Device\\KmtestUdfDisc\\TWO.BIN", BLOCK_SIZE, Buffer, sizeof(Buffer), &Length);
        ok(Status == STATUS_DEVICE_DATA_ERROR, "Read %lu: 0x%lx, %lu bytes, 0x%x\n",
           i, Status, (ULONG)Length, Buffer[0]);
    }
    BadBlock = 0;
    CheckVolume("Last block readable again");
}

/* The damage concerns one file only */
static
VOID
TestBadFile(
    _In_ PCSTR Damage,
    _In_ PCWSTR Name)
{
    UCHAR Buffer[16];
    ULONG_PTR Length;
    NTSTATUS Status;
    LONG Count;

    Status = ReadAt(Name, 0, Buffer, sizeof(Buffer), &Length);
    ok(Status == STATUS_FILE_CORRUPT_ERROR || Status == STATUS_UNSUCCESSFUL,
       "%s: 0x%lx\n", Damage, Status);
    CheckOne(Damage);
    Count = CountFiles(L"\\Device\\KmtestUdfDisc\\", Damage);
    ok(Count == ROOT_FILES, "%s: %ld files\n", Damage, Count);
    DismountVolume();
}

/* Opens and closes a file relative to its directory, in both orders */
/* The status of the last file that could not be opened */
static volatile NTSTATUS OpenStatus;

static
VOID
NTAPI
CloseThread(
    _In_ PVOID Context)
{
    PLONG Failures = Context;
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"LINK.TXT");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE DirHandle, FileHandle;
    NTSTATUS Status;
    ULONG i;

    for (i = 0; i < CLOSE_LOOPS; i++)
    {
        Status = OpenFile(&DirHandle, L"\\Device\\KmtestUdfDisc\\DIR", FILE_LIST_DIRECTORY, FILE_OPEN);
        if (!NT_SUCCESS(Status))
        {
            OpenStatus = Status;
            InterlockedIncrement(Failures);
            continue;
        }

        InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, DirHandle, NULL);
        Status = ZwCreateFile(&FileHandle,
                              GENERIC_READ | SYNCHRONIZE,
                              &ObjectAttributes,
                              &IoStatusBlock,
                              NULL,
                              0,
                              FILE_SHARE_READ,
                              FILE_OPEN,
                              FILE_SYNCHRONOUS_IO_NONALERT,
                              NULL,
                              0);
        if (!NT_SUCCESS(Status))
        {
            OpenStatus = Status;
            InterlockedIncrement(Failures);
            ZwClose(DirHandle);
            continue;
        }

        if (i & 1)
        {
            ZwClose(DirHandle);
            ZwClose(FileHandle);
        }
        else
        {
            ZwClose(FileHandle);
            ZwClose(DirHandle);
        }
    }
}

static
VOID
NTAPI
CloseOtherThread(
    _In_ PVOID Context)
{
    PLONG Failures = Context;
    HANDLE FileHandle;
    NTSTATUS Status;
    ULONG i;

    for (i = 0; i < CLOSE_LOOPS; i++)
    {
        Status = OpenFile(&FileHandle, L"\\Device\\KmtestUdfDisc\\TWO.BIN", GENERIC_READ, FILE_OPEN);
        if (NT_SUCCESS(Status))
            ZwClose(FileHandle);
        else
        {
            OpenStatus = Status;
            InterlockedIncrement(Failures);
        }
    }
}

/*
 * Files of different directories are closed at once. The threads wait for locks
 * of the volume then, which must be valid until the volume is gone.
 */
static
VOID
TestCloseTwoDirectories(VOID)
{
    PKTHREAD Threads[CLOSE_THREADS];
    LONG Failures = 0;
    ULONG i;

    BuildVolume();
    for (i = 0; i < CLOSE_THREADS; i++)
        Threads[i] = KmtStartThread((i & 1) ? CloseOtherThread : CloseThread, &Failures);
    for (i = 0; i < CLOSE_THREADS; i++)
        KmtFinishThread(Threads[i], NULL);
    ok(Failures == 0, "%ld files could not be opened, 0x%lx\n", Failures, OpenStatus);
    DismountVolume();
}

/* The last file of a directory and the directory itself are closed at once */
static
VOID
TestCloseRace(VOID)
{
    PKTHREAD Threads[CLOSE_THREADS];
    LONG Failures = 0, Count;
    ULONG i;

    BuildVolume();
    for (i = 0; i < CLOSE_THREADS; i++)
        Threads[i] = KmtStartThread(CloseThread, &Failures);
    for (i = 0; i < CLOSE_THREADS; i++)
        KmtFinishThread(Threads[i], NULL);
    ok(Failures == 0, "%ld files could not be opened, 0x%lx\n", Failures, OpenStatus);

    Count = CountFiles(L"\\Device\\KmtestUdfDisc\\DIR", "Close race");
    ok(Count == 1, "%ld files\n", Count);
    DismountVolume();
}

static
NTSTATUS
OpenShared(
    _Out_ PHANDLE FileHandle,
    _In_ PCWSTR Name,
    _In_ ULONG ShareAccess)
{
    UNICODE_STRING FileName;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;

    RtlInitUnicodeString(&FileName, Name);
    InitializeObjectAttributes(&ObjectAttributes, &FileName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    return ZwCreateFile(FileHandle, FILE_READ_DATA | SYNCHRONIZE, &ObjectAttributes, &IoStatusBlock, NULL, 0,
                        ShareAccess, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
}

static
VOID
TestShareAccess(VOID)
{
    static const PCWSTR One = L"\\Device\\KmtestUdfDisc\\ONE.TXT";
    static const PCWSTR Link = L"\\Device\\KmtestUdfDisc\\DIR\\LINK.TXT";
    HANDLE Handle1, Handle2;
    NTSTATUS Status;
    ULONG i;

    BuildVolume();

    /* An open that fails leaves nothing behind */
    Status = OpenShared(&Handle1, One, FILE_SHARE_READ);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        for (i = 0; i < 2; i++)
        {
            Status = OpenShared(&Handle2, One, 0);
            ok_eq_hex(Status, STATUS_SHARING_VIOLATION);
            if (NT_SUCCESS(Status))
                ZwClose(Handle2);

            Status = OpenShared(&Handle2, One, FILE_SHARE_READ);
            ok_eq_hex(Status, STATUS_SUCCESS);
            if (NT_SUCCESS(Status))
                ZwClose(Handle2);
        }
        ZwClose(Handle1);
    }

    /* Another link is the same file */
    Status = OpenShared(&Handle1, One, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = OpenShared(&Handle2, Link, FILE_SHARE_READ);
        ok_eq_hex(Status, STATUS_SHARING_VIOLATION);
        if (NT_SUCCESS(Status))
            ZwClose(Handle2);
        ZwClose(Handle1);
    }

    /* Everything is closed */
    Status = OpenShared(&Handle1, Link, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
        ZwClose(Handle1);
    DismountVolume();
}

/* The bits of the clusters that are not in the expected state */
static
ULONG
CountWrongClusters(
    _In_ PVOLUME_BITMAP_BUFFER Bitmap,
    _In_ ULONG Count)
{
    ULONG i, Cluster, Wrong = 0;
    BOOLEAN Free;

    for (i = 0; i < Count; i++)
    {
        Cluster = (ULONG)Bitmap->StartingLcn.QuadPart + i;
        Free = Cluster >= PART_START + FREE_LBN && Cluster < PART_START + FREE_LBN + FREE_COUNT;
        if (((Bitmap->Buffer[i / 8] >> (i % 8)) & 1) == Free)
            Wrong++;
    }
    return Wrong;
}

static
VOID
TestBitmap(
    _In_ HANDLE Volume)
{
    ULONG Size = FIELD_OFFSET(VOLUME_BITMAP_BUFFER, Buffer) + BLOCK_COUNT / 8 + 8;
    PVOLUME_BITMAP_BUFFER Bitmap;
    STARTING_LCN_INPUT_BUFFER Start;
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE File;
    NTSTATUS Status;
    ULONG i, Wrong;

    Bitmap = ExAllocatePoolWithTag(PagedPool, Size, 'tseT');
    if (skip(Bitmap != NULL, "Out of memory\n"))
        return;

    /* Asking must not change the answer */
    for (i = 0; i < 2; i++)
    {
        RtlFillMemory(Bitmap, Size, 0x55);
        Start.StartingLcn.QuadPart = 0;
        Status = ZwFsControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, FSCTL_GET_VOLUME_BITMAP,
                                 &Start, sizeof(Start), Bitmap, Size);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok(Bitmap->StartingLcn.QuadPart == 0, "Starts at %I64d\n", Bitmap->StartingLcn.QuadPart);
        ok(Bitmap->BitmapSize.QuadPart >= PART_START + PART_LENGTH && Bitmap->BitmapSize.QuadPart < BLOCK_COUNT + 32,
           "%I64d clusters\n", Bitmap->BitmapSize.QuadPart);
        Wrong = CountWrongClusters(Bitmap, PART_START + PART_LENGTH);
        ok(Wrong == 0, "Call %lu: %lu clusters are wrong\n", i, Wrong);
    }

    /* A part of it, from the middle of a byte */
    RtlFillMemory(Bitmap, Size, 0x55);
    Start.StartingLcn.QuadPart = PART_START + FREE_LBN + 3;
    Status = ZwFsControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, FSCTL_GET_VOLUME_BITMAP,
                             &Start, sizeof(Start), Bitmap, sizeof(*Bitmap));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Bitmap->StartingLcn.QuadPart == ((PART_START + FREE_LBN + 3) & ~7), "Starts at %I64d\n", Bitmap->StartingLcn.QuadPart);
    Wrong = CountWrongClusters(Bitmap, 8);
    ok(Wrong == 0, "%lu clusters are wrong\n", Wrong);

    Start.StartingLcn.QuadPart = 0;
    Status = ZwFsControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, FSCTL_GET_VOLUME_BITMAP,
                             &Start, sizeof(Start), Bitmap, sizeof(*Bitmap));
    ok_eq_hex(Status, STATUS_BUFFER_OVERFLOW);
    ok(Bitmap->BitmapSize.QuadPart >= PART_START + PART_LENGTH, "%I64d clusters\n", Bitmap->BitmapSize.QuadPart);
    ExFreePoolWithTag(Bitmap, 'tseT');

    /* Only a volume has one */
    Status = OpenFile(&File, L"\\Device\\KmtestUdfDisc\\ONE.TXT", GENERIC_READ, FILE_OPEN);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        UCHAR Small[64];

        Start.StartingLcn.QuadPart = 0;
        Status = ZwFsControlFile(File, NULL, NULL, NULL, &IoStatusBlock, FSCTL_GET_VOLUME_BITMAP,
                                 &Start, sizeof(Start), Small, sizeof(Small));
        ok_eq_hex(Status, STATUS_INVALID_PARAMETER);
        ZwClose(File);
    }
}

static
VOID
TestExtents(VOID)
{
    UCHAR Buffer[FIELD_OFFSET(RETRIEVAL_POINTERS_BUFFER, Extents) + 4 * 2 * sizeof(LARGE_INTEGER)];
    PRETRIEVAL_POINTERS_BUFFER Extents = (PRETRIEVAL_POINTERS_BUFFER)Buffer;
    STARTING_VCN_INPUT_BUFFER Start;
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE File;
    NTSTATUS Status;

    Status = OpenFile(&File, L"\\Device\\KmtestUdfDisc\\TWO.BIN", GENERIC_READ, FILE_OPEN);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    Start.StartingVcn.QuadPart = 0;
    RtlZeroMemory(Buffer, sizeof(Buffer));
    Status = ZwFsControlFile(File, NULL, NULL, NULL, &IoStatusBlock, FSCTL_GET_RETRIEVAL_POINTERS,
                             &Start, sizeof(Start), Extents, sizeof(*Extents));
    ok_eq_hex(Status, STATUS_BUFFER_OVERFLOW);
    ok_eq_ulong(Extents->ExtentCount, 1UL);
    ok(Extents->Extents[0].Lcn.QuadPart == PART_START + TWO_DATA1_LBN, "At %I64d\n", Extents->Extents[0].Lcn.QuadPart);

    Status = ZwFsControlFile(File, NULL, NULL, NULL, &IoStatusBlock, FSCTL_GET_RETRIEVAL_POINTERS,
                             &Start, sizeof(Start), Extents, sizeof(Buffer));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Extents->ExtentCount, 2UL);
    ok(Extents->Extents[1].Lcn.QuadPart == PART_START + TWO_DATA2_LBN, "At %I64d\n", Extents->Extents[1].Lcn.QuadPart);
    ZwClose(File);
}

static
NTSTATUS
SendModeSelect(
    _In_ HANDLE Volume,
    _In_ UCHAR Page,
    _In_ ULONG_PTR Offset)
{
    struct
    {
        SCSI_PASS_THROUGH Spt;
        UCHAR Data[16];
    } Request;
    IO_STATUS_BLOCK IoStatusBlock;

    RtlZeroMemory(&Request, sizeof(Request));
    Request.Spt.Length = sizeof(Request.Spt);
    Request.Spt.CdbLength = 10;
    Request.Spt.DataIn = SCSI_IOCTL_DATA_OUT;
    Request.Spt.DataTransferLength = sizeof(Request.Data);
    Request.Spt.TimeOutValue = 10;
    Request.Spt.DataBufferOffset = Offset;
    Request.Spt.Cdb[0] = 0x55; /* MODE SELECT(10) */
    Request.Spt.Cdb[8] = sizeof(Request.Data);
    Request.Data[8] = Page;
    Request.Data[9] = 6;
    return ZwDeviceIoControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, IOCTL_SCSI_PASS_THROUGH,
                                 &Request, sizeof(Request), &Request, sizeof(Request));
}

/* What programs can ask of the volume, also with wrong lengths and offsets */
static
VOID
TestControlRequests(VOID)
{
    UNICODE_STRING DirectoryName = RTL_CONSTANT_STRING(L"\\Device");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE Volume, Directory;
    ULONG Options[8], Dirty, i;
    UCHAR Mounted;
    PUCHAR Bits;
    NTSTATUS Status;

    trace("Control requests\n");
    BuildVolume();
    Bits = PartBlock(BITMAP_LBN) + 24;
    for (i = FREE_LBN; i < FREE_LBN + FREE_COUNT; i++)
        Bits[i / 8] |= 1 << (i % 8);

    Status = OpenFile(&Volume, L"\\Device\\KmtestUdfDisc", GENERIC_READ | GENERIC_WRITE, FILE_OPEN);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    TestBitmap(Volume);
    TestExtents();

    Dirty = 0x55555555;
    Status = ZwFsControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, FSCTL_IS_VOLUME_DIRTY,
                             NULL, 0, &Dirty, sizeof(Dirty));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(IoStatusBlock.Information, sizeof(Dirty));
    ok_eq_hex(Dirty, 0UL);

    Status = ZwDeviceIoControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, IOCTL_UDF_IS_VOLUME_JUST_MOUNTED,
                                   NULL, 0, &Mounted, sizeof(Mounted));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(IoStatusBlock.Information, sizeof(Mounted));

    /* This is not an event */
    InitializeObjectAttributes(&ObjectAttributes, &DirectoryName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = ZwOpenDirectoryObject(&Directory, DIRECTORY_QUERY, &ObjectAttributes);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = ZwDeviceIoControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, IOCTL_UDF_SET_NOTIFICATION_EVENT,
                                       &Directory, sizeof(Directory), NULL, 0);
        ok_eq_hex(Status, STATUS_OBJECT_TYPE_MISMATCH);
        ZwClose(Directory);
        if (NT_SUCCESS(Status))
        {
            /* Before it is used as one */
            Directory = NULL;
            ZwDeviceIoControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, IOCTL_UDF_SET_NOTIFICATION_EVENT,
                                  &Directory, sizeof(Directory), NULL, 0);
        }
    }

    /* Only some pages change how the disc is written, then the volume is forgotten */
    Status = SendModeSelect(Volume, 0x0E, sizeof(SCSI_PASS_THROUGH));
    ok_eq_hex(Status, STATUS_INVALID_DEVICE_REQUEST);
    Status = ZwFsControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, FSCTL_IS_VOLUME_DIRTY,
                             NULL, 0, &Dirty, sizeof(Dirty));
    ok_eq_hex(Status, STATUS_SUCCESS);

    /* There is no such data */
    trace("Wrong lengths\n");
    Status = ZwFsControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, FSCTL_IS_PATHNAME_VALID, NULL, 0, NULL, 0);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER);

    Status = SendModeSelect(Volume, 0x05, 0x70000000);
    ok_eq_hex(Status, STATUS_INVALID_DEVICE_REQUEST);

    RtlZeroMemory(Options, sizeof(Options));
    Options[0] = 0x70000000;
    Status = ZwDeviceIoControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, IOCTL_UDF_SET_OPTIONS,
                                   Options, sizeof(Options), NULL, 0);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER);

    Status = SendModeSelect(Volume, 0x05, sizeof(SCSI_PASS_THROUGH));
    ok_eq_hex(Status, STATUS_INVALID_DEVICE_REQUEST);
    Status = ZwFsControlFile(Volume, NULL, NULL, NULL, &IoStatusBlock, FSCTL_IS_VOLUME_DIRTY,
                             NULL, 0, &Dirty, sizeof(Dirty));
    ok_eq_hex(Status, STATUS_VOLUME_DISMOUNTED);

    ZwClose(Volume);
}

START_TEST(UdfVolume)
{
    static const UCHAR EvenName[] = { 16, 0, 'M', 0, 'a', 0, 'n', 0 };
    PFN_IO_CREATE_DRIVER pIoCreateDriver;
    PFN_IO_DELETE_DRIVER pIoDeleteDriver;
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\KmtestUdfDisc");
    NTSTATUS Status;
    PUCHAR Desc;
    LONG Count;
    ULONG Offset;

    pIoCreateDriver = (PFN_IO_CREATE_DRIVER)KmtGetSystemRoutineAddress(L"IoCreateDriver");
    pIoDeleteDriver = (PFN_IO_DELETE_DRIVER)KmtGetSystemRoutineAddress(L"IoDeleteDriver");
    if (skip(pIoCreateDriver != NULL && pIoDeleteDriver != NULL, "A function is not exported\n"))
        return;

    DiskData = ExAllocatePoolWithTag(NonPagedPool, DISK_SIZE, 'tseT');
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
    TestShareAccess();
    TestCloseRace();
    TestCloseTwoDirectories();
    TestLongLabel();
    TestSpaceDescriptor();
    TestSystemStreams();
    TestVat();
    TestMetadata();
    TestUnreadable();
    TestVerify("Verify", BuildVolume);
    TestVerify("Verify a CD-R", BuildVatVolume);
    TestVerify("Verify a metadata partition", BuildMetadataVolume);
    TestNoMemory("No memory", BuildVolume);
    TestNoMemory("No memory for a CD-R", BuildVatVolume);
    TestNoMemory("No memory for a metadata partition", BuildMetadataVolume);

    /* An entry that leads back to the root directory */
    BuildVolume();
    Offset = PutEntry(DIR_DATA_LBN, 0, FID_DIRECTORY | FID_PARENT, ROOT_LBN, NULL, 0);
    PutEntry(DIR_DATA_LBN, Offset, FID_DIRECTORY, ROOT_LBN, "\10LINK.TXT", 9);
    TestBadFile("Directory loop", L"\\Device\\KmtestUdfDisc\\DIR\\LINK.TXT\\ONE.TXT");

    /* The allocation descriptors would not fit into the file entry */
    BuildVolume();
    Put32(PartBlock(TWO_LBN), 172, 0xFFFFFF00);
    SealFile(TWO_LBN);
    TestBadFile("Length of the allocation descriptors", L"\\Device\\KmtestUdfDisc\\TWO.BIN");

    BuildVolume();
    Put32(PartBlock(TWO_LBN), 168, 0xFFFFFFF0);
    SealFile(TWO_LBN);
    TestBadFile("Length of the extended attributes", L"\\Device\\KmtestUdfDisc\\TWO.BIN");

    BuildVolume();
    Put32(PartBlock(TWO_LBN), 56, 100 * BLOCK_SIZE);
    SealFile(TWO_LBN);
    TestBadFile("File size", L"\\Device\\KmtestUdfDisc\\TWO.BIN");

    BuildVolume();
    Put32(PartBlock(TWO_LBN), 176, 0x3FFFFFFF);
    SealFile(TWO_LBN);
    TestBadFile("Extent length", L"\\Device\\KmtestUdfDisc\\TWO.BIN");

    /* The descriptors go in a circle */
    BuildVolume();
    Desc = PartBlock(DESC_LBN + 1);
    Put32(Desc, 24, AD_CONTINUED | BLOCK_SIZE);
    Put32(Desc, 28, DESC_LBN + 1);
    TestBadFile("Descriptor loop", L"\\Device\\KmtestUdfDisc\\Man\x0434");

    /* The last character of a name is cut off */
    BuildVolume();
    Offset = PutEntry(ROOT_DATA_LBN, 0, FID_DIRECTORY | FID_PARENT, ROOT_LBN, NULL, 0);
    Offset += 2 * ((38 + 8 + 3) & ~3);
    PutEntry(ROOT_DATA_LBN, Offset, 0, MANY_LBN, EvenName, sizeof(EvenName));
    Count = CountFiles(L"\\Device\\KmtestUdfDisc\\", "Name of even length");
    ok(Count == ROOT_FILES, "Name of even length: %ld files\n", Count);
    CheckOne("Name of even length");
    DismountVolume();

    /* The bitmap has more bits than its extent */
    BuildVolume();
    Desc = PartBlock(BITMAP_LBN);
    Put32(Desc, 16, 0xFFFFFFFF);
    SetTag(Desc, TAG_SBD, BITMAP_LBN, 24);
    CheckOne("Bitmap size");
    DismountVolume();

    /* This table is much larger than the descriptor */
    BuildVolume();
    Desc = Block(LVID_BLOCK);
    Put32(Desc, 72, 0x10000000);
    SetTag(Desc, TAG_LVID, LVID_BLOCK, 134);
    Count = CountFiles(L"\\Device\\KmtestUdfDisc\\", "Integrity descriptor");
    ok(Count == ROOT_FILES || Count == -1, "Integrity descriptor: %ld files\n", Count);
    DismountVolume();

    BuildVolume();
    Desc = Block(LVD_BLOCK);
    Desc[441] = 0;
    SetTag(Desc, TAG_LVD, LVD_BLOCK, 446);
    TestRefused("Partition map without length");

    BuildVolume();
    Desc = Block(LVD_BLOCK);
    Put32(Desc, 268, 0x10000001);
    SetTag(Desc, TAG_LVD, LVD_BLOCK, 446);
    TestRefused("Too many partition maps");

    BuildVolume();
    Desc = Block(PD_BLOCK);
    Put32(Desc, 188, 0x7FFFFFF0);
    SetTag(Desc, TAG_PD, PD_BLOCK, 512);
    TestRefused("Partition behind the end");

    BuildVolume();
    BuildSpaceDescriptor(0x20000001);
    TestRefused("Too many space descriptors");

    /* The next file set is the same one again */
    BuildVolume();
    Desc = PartBlock(FSD_LBN);
    Put32(Desc, 448, BLOCK_SIZE);
    Put32(Desc, 452, FSD_LBN);
    SetTag(Desc, TAG_FSD, FSD_LBN, 512);
    TestRefused("File set loop");

    TestControlRequests();

    /* The volume is still fine */
    TestGoodVolume();

    IoDeleteDevice(DiskDevice);
    pIoDeleteDriver(TestDriverObject);
    ObDereferenceObject(TestDriverObject);
    ExFreePoolWithTag(DiskData, 'tseT');
}
