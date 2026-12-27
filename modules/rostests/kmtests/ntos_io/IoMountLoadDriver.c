/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests that a mount which loads a file system driver keeps no reference to the volume
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>
#include <ntifs.h>

/* Exported by ntoskrnl but not by every import library kmtest_drv links with */
typedef NTSTATUS (NTAPI *PFN_IO_CREATE_DRIVER)(PUNICODE_STRING, PDRIVER_INITIALIZE);
typedef VOID (NTAPI *PFN_IO_DELETE_DRIVER)(PDRIVER_OBJECT);

static PDRIVER_OBJECT TestDriverObject;
static PDEVICE_OBJECT DiskDevice;
static PDEVICE_OBJECT RecognizerDevice;
static LONG MountCount;
static LONG LoadCount;

static
NTSTATUS
NTAPI
TestDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;

    if (IoStack->MajorFunction == IRP_MJ_CREATE ||
        IoStack->MajorFunction == IRP_MJ_CLEANUP ||
        IoStack->MajorFunction == IRP_MJ_CLOSE)
    {
        Status = STATUS_SUCCESS;
    }
    else if (DeviceObject == RecognizerDevice &&
             IoStack->MajorFunction == IRP_MJ_FILE_SYSTEM_CONTROL)
    {
        if (IoStack->MinorFunction == IRP_MN_LOAD_FILE_SYSTEM)
        {
            InterlockedIncrement(&LoadCount);
            Status = STATUS_SUCCESS;
        }
        else if (IoStack->MinorFunction == IRP_MN_MOUNT_VOLUME)
        {
            Status = STATUS_UNRECOGNIZED_VOLUME;

            /* Like a file system recognizer: know the volume, but need the real driver */
            if (IoStack->Parameters.MountVolume.DeviceObject == DiskDevice &&
                InterlockedIncrement(&MountCount) == 1)
            {
                Status = STATUS_FS_DRIVER_REQUIRED;
            }
        }
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = 0;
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
    UNICODE_STRING DiskName = RTL_CONSTANT_STRING(L"\\Device\\KmtestMountDisk");
    UNICODE_STRING RecognizerName = RTL_CONSTANT_STRING(L"\\Device\\KmtestMountRecognizer");
    NTSTATUS Status;
    ULONG i;

    UNREFERENCED_PARAMETER(RegistryPath);

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = TestDispatch;

    Status = IoCreateDevice(DriverObject, 0, &DiskName, FILE_DEVICE_DISK, 0, FALSE, &DiskDevice);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = IoCreateDevice(DriverObject,
                            0,
                            &RecognizerName,
                            FILE_DEVICE_DISK_FILE_SYSTEM,
                            0,
                            FALSE,
                            &RecognizerDevice);
    if (!NT_SUCCESS(Status))
    {
        IoDeleteDevice(DiskDevice);
        return Status;
    }

    TestDriverObject = DriverObject;
    ObReferenceObject(DriverObject);

    DiskDevice->Flags |= DO_DIRECT_IO;
    DiskDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    RecognizerDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

START_TEST(IoMountLoadDriver)
{
    PFN_IO_CREATE_DRIVER pIoCreateDriver;
    PFN_IO_DELETE_DRIVER pIoDeleteDriver;
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\KmtestMountLoad");
    UNICODE_STRING RootName = RTL_CONSTANT_STRING(L"\\Device\\KmtestMountDisk\\");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE FileHandle;
    LONG_PTR Pointers, PointersAfter;
    NTSTATUS Status;

    pIoCreateDriver = (PFN_IO_CREATE_DRIVER)KmtGetSystemRoutineAddress(L"IoCreateDriver");
    pIoDeleteDriver = (PFN_IO_DELETE_DRIVER)KmtGetSystemRoutineAddress(L"IoDeleteDriver");
    if (skip(pIoCreateDriver != NULL && pIoDeleteDriver != NULL,
             "IoCreateDriver or IoDeleteDriver is not exported\n"))
    {
        return;
    }

    MountCount = 0;
    LoadCount = 0;
    Status = pIoCreateDriver(&DriverName, TestDriverInit);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No test driver\n"))
        return;

    /* New file systems are asked first */
    IoRegisterFileSystem(RecognizerDevice);

    ok_eq_long(DiskDevice->ReferenceCount, 0L);
    ObReferenceObject(DiskDevice);
    Pointers = ObDereferenceObject(DiskDevice);

    /* No file system knows this disk */
    InitializeObjectAttributes(&ObjectAttributes, &RootName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenFile(&FileHandle,
                        FILE_LIST_DIRECTORY | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    ok(!NT_SUCCESS(Status), "Opened a volume without a file system\n");
    if (NT_SUCCESS(Status))
        ZwClose(FileHandle);

    /* The driver was loaded once and the mount tried again */
    ok_eq_long(LoadCount, 1L);
    ok(MountCount >= 2, "%ld mount requests\n", MountCount);

    /* Nobody has the volume open: a reference that stays would keep it forever after its removal */
    ok_eq_long(DiskDevice->ReferenceCount, 0L);
    ObReferenceObject(DiskDevice);
    PointersAfter = ObDereferenceObject(DiskDevice);
    ok_eq_longptr(PointersAfter, Pointers);

    IoUnregisterFileSystem(RecognizerDevice);
    IoDeleteDevice(RecognizerDevice);

    /* Let the disk go in any case */
    DiskDevice->ReferenceCount = 0;
    IoDeleteDevice(DiskDevice);

    pIoDeleteDriver(TestDriverObject);
    ObDereferenceObject(TestDriverObject);
}
