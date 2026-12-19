/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     Mounting a volume whose boot sector is being rewritten
 */

#include <kmt_test.h>
#include "NtfsKmt.h"
#include <ntdddisk.h>

/*
 * A format writes the boot sector while the volume can be mounted by any
 * opener. NTFS mount recognized the volume from one read of the boot sector
 * and took its geometry from a second read: when the format had zeroed the
 * sector in between, mount divided by a sectors-per-cluster of 0 (bugcheck
 * 0x7E, c0000094, during NtfsFormat). Rewrite the boot sector on the disk
 * below the volume, valid and zeroed in turn, while the volume is mounted and
 * dismounted again and again. Each mount must either succeed or not recognize
 * the volume.
 */

#define RACE_SECONDS    8
#define SECTOR_BYTES    512

typedef struct _FLIPPER
{
    HANDLE DiskHandle;
    LARGE_INTEGER Offset;
    UCHAR Valid[SECTOR_BYTES];
    UCHAR Zeroed[SECTOR_BYTES];
    volatile LONG Stop;
    ULONG Writes;
    NTSTATUS Status;
} FLIPPER, *PFLIPPER;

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
WriteSector(
    _In_ PFLIPPER Flipper,
    _In_ PUCHAR Sector)
{
    IO_STATUS_BLOCK IoStatus;

    return ZwWriteFile(Flipper->DiskHandle, NULL, NULL, NULL, &IoStatus,
                       Sector, SECTOR_BYTES, &Flipper->Offset, NULL);
}

static
VOID
NTAPI
FlipThread(
    _In_ PVOID Context)
{
    PFLIPPER Flipper = Context;
    NTSTATUS Status = STATUS_SUCCESS;

    while (!Flipper->Stop)
    {
        Status = WriteSector(Flipper, (Flipper->Writes & 1) ? Flipper->Zeroed : Flipper->Valid);
        if (!NT_SUCCESS(Status))
            break;
        Flipper->Writes++;
    }
    Flipper->Status = Status;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* Open the volume, which mounts it if it is not, then dismount it again */
static
NTSTATUS
MountAndDismount(
    _In_ WCHAR Letter,
    _Out_ PBOOLEAN Mounted)
{
    HANDLE Volume;
    NTSTATUS Status;

    *Mounted = FALSE;
    Status = NtfsKmtOpenVolume(Letter, GENERIC_READ | GENERIC_WRITE, &Volume);
    if (!NT_SUCCESS(Status))
        return Status;
    *Mounted = TRUE;
    if (NT_SUCCESS(NtfsKmtFsctl(Volume, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, NULL)))
    {
        NtfsKmtFsctl(Volume, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, NULL);
        NtfsKmtFsctl(Volume, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0, NULL);
    }
    ZwClose(Volume);
    return STATUS_SUCCESS;
}

START_TEST(NtfsMountRace)
{
    WCHAR Root[MAX_PATH], Letter, DiskPath[64];
    NTFS_KMT_VOLUME_DISK Disk;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    UNICODE_STRING Name;
    LARGE_INTEGER Start, Now;
    LONGLONG PartitionStart;
    PFLIPPER Flipper;
    HANDLE Thread = NULL;
    PVOID ThreadObject = NULL;
    ULONG Mounts = 0, Iterations = 0;
    BOOLEAN Mounted;
    NTSTATUS Status;

    if (!NtfsKmtFindVolume(Root, &Letter))
    {
        skip(FALSE, "No writable NTFS volume\n");
        return;
    }
    Status = NtfsKmtGetVolumeDisk(Letter, &Disk);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    Flipper = NtfsKmtAlloc(sizeof(*Flipper));
    ok(Flipper != NULL, "Out of memory\n");
    if (Flipper == NULL)
        return;
    RtlZeroMemory(Flipper, sizeof(*Flipper));

    RtlStringCchPrintfW(DiskPath, RTL_NUMBER_OF(DiskPath), L"\\Device\\Harddisk%lu\\Partition0", Disk.DiskNumber);
    RtlInitUnicodeString(&Name, DiskPath);
    InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenFile(&Flipper->DiskHandle, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &ObjectAttributes,
                        &IoStatus, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NO_INTERMEDIATE_BUFFERING);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        NtfsKmtFree(Flipper);
        return;
    }
    Status = PartitionOffset(Flipper->DiskHandle, Disk.PartitionNumber, &PartitionStart);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Flipper->Offset.QuadPart = PartitionStart;
    Status = ZwReadFile(Flipper->DiskHandle, NULL, NULL, NULL, &IoStatus,
                        Flipper->Valid, SECTOR_BYTES, &Flipper->Offset, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    ok(RtlCompareMemory(Flipper->Valid + 3, "NTFS    ", 8) == 8, "Not an NTFS boot sector\n");

    /* A rewrite of the sector by itself is harmless: try it first */
    Status = WriteSector(Flipper, Flipper->Valid);
    if (!NT_SUCCESS(Status))
    {
        skip(FALSE, "The disk below the volume is not writable (0x%lx)\n", Status);
        goto Cleanup;
    }

    Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, FlipThread, Flipper);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        Thread = NULL;
        goto Cleanup;
    }
    Status = ObReferenceObjectByHandle(Thread, SYNCHRONIZE, *PsThreadType, KernelMode, &ThreadObject, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    KeQuerySystemTime(&Start);
    do
    {
        Status = MountAndDismount(Letter, &Mounted);
        if (Mounted)
            Mounts++;
        Iterations++;
        KeQuerySystemTime(&Now);
    } while (Now.QuadPart - Start.QuadPart < RACE_SECONDS * 10000000LL);

    trace("%lu mount attempts (%lu opened) against %lu boot sector writes\n",
          Iterations, Mounts, Flipper->Writes);
    ok(Mounts != 0, "The volume never mounted\n");
    ok(Flipper->Writes > 1, "The boot sector was not rewritten (0x%lx)\n", Flipper->Status);

Cleanup:
    if (Thread != NULL)
    {
        InterlockedExchange(&Flipper->Stop, 1);
        if (ThreadObject != NULL)
        {
            KeWaitForSingleObject(ThreadObject, Executive, KernelMode, FALSE, NULL);
            ObDereferenceObject(ThreadObject);
        }
        ZwClose(Thread);
    }

    /* Give the volume its boot sector back and mount it as NTFS again */
    Status = WriteSector(Flipper, Flipper->Valid);
    ok_eq_hex(Status, STATUS_SUCCESS);
    MountAndDismount(Letter, &Mounted);
    ZwClose(Flipper->DiskHandle);
    NtfsKmtFree(Flipper);
    ok(NtfsKmtFindVolume(Root, NULL), "The NTFS volume did not come back\n");
}
