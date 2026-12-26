/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     A dismounted volume is freed once nobody uses it any more
 */

#include <kmt_test.h>
#include "NtfsKmt.h"

/*
 * Each mount makes a volume device object. NTFS deletes it after a dismount,
 * when the last handle on the old volume is closed. It used to keep all of
 * them, each with its files and the disk below, until the system went down.
 */

#define ROUNDS  8

/* How many device objects the file system driver of the volume has */
static
ULONG
CountVolumes(
    _In_ PDRIVER_OBJECT DriverObject)
{
    PDEVICE_OBJECT Devices[128];
    ULONG Count = 0, Index;
    NTSTATUS Status;

    Status = IoEnumerateDeviceObjectList(DriverObject, Devices, sizeof(Devices), &Count);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return Count;
    for (Index = 0; Index < Count; Index++)
        ObDereferenceObject(Devices[Index]);
    return Count;
}

/* The driver can free the volume after the last close returned */
static
ULONG
WaitForVolumes(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ ULONG Expected)
{
    LARGE_INTEGER Delay;
    ULONG Count, Tries;

    Delay.QuadPart = -100 * 10000LL;
    for (Tries = 0; Tries < 100; Tries++)
    {
        Count = CountVolumes(DriverObject);
        if (Count <= Expected)
            break;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    return Count;
}

static
NTSTATUS
Dismount(
    _In_ WCHAR Letter)
{
    HANDLE Volume;
    NTSTATUS Status;

    Status = NtfsKmtOpenVolume(Letter, GENERIC_READ | GENERIC_WRITE, &Volume);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtfsKmtFsctl(Volume, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, NULL);
    ZwClose(Volume);
    return Status;
}

START_TEST(NtfsVolumeFree)
{
    WCHAR Root[MAX_PATH], Directory[MAX_PATH], File[MAX_PATH], Letter;
    PDRIVER_OBJECT DriverObject;
    PFILE_OBJECT FileObject;
    HANDLE Handle, OldHandle;
    PUCHAR Buffer;
    ULONG Before, After, Round;
    NTSTATUS Status;

    if (!NtfsKmtFindVolume(Root, &Letter))
    {
        skip(FALSE, "No writable NTFS volume\n");
        return;
    }
    Status = NtfsKmtPrepareDirectory(Root, L"kmt_volfree", Directory);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Buffer = NtfsKmtAlloc(0x10000);
    if (!NT_SUCCESS(Status) || Buffer == NULL)
        return;
    NtfsKmtFillPattern(Buffer, 0x10000, 1, 0);
    NtfsKmtJoin(File, RTL_NUMBER_OF(File), Directory, L"file");
    Status = NtfsKmtCreateFileWithData(File, Buffer, 0x10000);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = NtfsKmtOpen(&Handle, Directory, FILE_LIST_DIRECTORY, FILE_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = ObReferenceObjectByHandle(Handle, 0, *IoFileObjectType, KernelMode, (PVOID *)&FileObject, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    DriverObject = IoGetBaseFileSystemDeviceObject(FileObject)->DriverObject;
    ObReferenceObject(DriverObject);
    ObDereferenceObject(FileObject);
    ZwClose(Handle);

    /* Volumes earlier tests left behind can still go away */
    WaitForVolumes(DriverObject, 0);
    Before = CountVolumes(DriverObject);

    /* Nothing open but the volume itself. Directories and files were in use. */
    for (Round = 0; Round < ROUNDS; Round++)
    {
        Status = Dismount(Letter);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Status = NtfsKmtOpen(&Handle, File, FILE_READ_DATA, 0);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            break;
        RtlZeroMemory(Buffer, 0x10000);
        Status = NtfsKmtRead(Handle, 0, Buffer, 0x10000, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok(NtfsKmtCheckPattern(Buffer, 0x10000, 1, 0) == (SIZE_T)-1, "Round %lu: wrong data\n", Round);
        ZwClose(Handle);
    }
    After = WaitForVolumes(DriverObject, Before);
    ok(After <= Before, "%lu volumes before, %lu after %u dismounts\n", Before, After, ROUNDS);

    /* A handle that outlives the dismount keeps the old volume until its close */
    Before = After;
    Status = NtfsKmtOpen(&OldHandle, File, FILE_READ_DATA, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = NtfsKmtRead(OldHandle, 0, Buffer, 0x10000, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Status = Dismount(Letter);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Status = NtfsKmtOpen(&Handle, File, FILE_READ_DATA, 0);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
            ZwClose(Handle);
        ok_eq_uint(CountVolumes(DriverObject), Before + 1);
        Status = NtfsKmtRead(OldHandle, 0, Buffer, 0x10000, NULL);
        ok(!NT_SUCCESS(Status), "Read through a dismounted volume succeeded\n");
        ZwClose(OldHandle);
        After = WaitForVolumes(DriverObject, Before);
        ok_eq_uint(After, Before);
    }
    ObDereferenceObject(DriverObject);

Cleanup:
    NtfsKmtFree(Buffer);
    NtfsKmtDeleteTree(Directory);
}
