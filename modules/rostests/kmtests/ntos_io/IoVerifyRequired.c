/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that volumes stay usable when their disk wants to be verified
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include <kmt_test.h>
#include <ntddstor.h>
#include <ntdddisk.h>

/*
 * A disk with removable media that was reset or whose medium may have changed
 * sets DO_VERIFY_VOLUME on its own device and refuses all requests. The volumes
 * are on its partitions: their file systems have to verify them, once, and then
 * everything goes on. IOCTL_DISK_INTERNAL_SET_VERIFY does to the disk what such
 * an event does.
 */

#define FILE_LENGTH PAGE_SIZE
#define TIMEOUT_SECONDS 15

typedef enum _VERIFY_OPERATION
{
    OpRead,
    OpWrite,
    OpCreate,
    OpImage,
    OpMax
} VERIFY_OPERATION;

static const char *OperationNames[OpMax] = { "read", "write", "create", "image" };

typedef struct _VERIFY_CONTEXT
{
    VERIFY_OPERATION Operation;
    WCHAR Letter;
    HANDLE File;
    PVOID Buffer;
    NTSTATUS Status;
} VERIFY_CONTEXT, *PVERIFY_CONTEXT;

/* A thread that never comes back still uses this */
static VERIFY_CONTEXT Context;

static
NTSTATUS
OpenFile(
    _Out_ PHANDLE File,
    _In_ PCWSTR Name,
    _In_ ACCESS_MASK Access,
    _In_ ULONG Disposition,
    _In_ ULONG Options)
{
    UNICODE_STRING NameString;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;

    RtlInitUnicodeString(&NameString, Name);
    InitializeObjectAttributes(&ObjectAttributes,
                               &NameString,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL,
                               NULL);
    return ZwCreateFile(File,
                        Access | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatus,
                        NULL,
                        FILE_ATTRIBUTE_NORMAL,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        Disposition,
                        Options | FILE_SYNCHRONOUS_IO_NONALERT,
                        NULL,
                        0);
}

static
VOID
DeleteFile(
    _In_ PCWSTR Name)
{
    UNICODE_STRING NameString;
    OBJECT_ATTRIBUTES ObjectAttributes;

    RtlInitUnicodeString(&NameString, Name);
    InitializeObjectAttributes(&ObjectAttributes,
                               &NameString,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL,
                               NULL);
    ZwDeleteFile(&ObjectAttributes);
}

/* Copy a program file that nobody has loaded from there yet */
static
NTSTATUS
CopyImage(
    _In_ PCWSTR Target)
{
    HANDLE Source, File;
    IO_STATUS_BLOCK IoStatus;
    FILE_STANDARD_INFORMATION Standard;
    PVOID Data;
    NTSTATUS Status;

    Status = OpenFile(&Source, L"\\SystemRoot\\system32\\version.dll", GENERIC_READ, FILE_OPEN, 0);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = ZwQueryInformationFile(Source, &IoStatus, &Standard, sizeof(Standard), FileStandardInformation);
    if (NT_SUCCESS(Status))
    {
        Data = ExAllocatePoolWithTag(PagedPool, Standard.EndOfFile.LowPart, 'VmtK');
        if (!Data)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
        else
        {
            Status = ZwReadFile(Source, NULL, NULL, NULL, &IoStatus, Data, Standard.EndOfFile.LowPart, NULL, NULL);
            if (NT_SUCCESS(Status))
                Status = OpenFile(&File, Target, GENERIC_WRITE, FILE_OVERWRITE_IF, 0);
            if (NT_SUCCESS(Status))
            {
                Status = ZwWriteFile(File, NULL, NULL, NULL, &IoStatus, Data, Standard.EndOfFile.LowPart, NULL, NULL);
                ZwClose(File);
            }
            ExFreePoolWithTag(Data, 'VmtK');
        }
    }
    ZwClose(Source);
    return Status;
}

static
VOID
NTAPI
OperationThread(
    _In_ PVOID Parameter)
{
    PVERIFY_CONTEXT Ctx = Parameter;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    WCHAR Name[40];
    HANDLE Handle;

    Offset.QuadPart = 0;
    switch (Ctx->Operation)
    {
        case OpRead:
            Ctx->Status = ZwReadFile(Ctx->File, NULL, NULL, NULL, &IoStatus, Ctx->Buffer, FILE_LENGTH, &Offset, NULL);
            break;

        case OpWrite:
            Ctx->Status = ZwWriteFile(Ctx->File, NULL, NULL, NULL, &IoStatus, Ctx->Buffer, FILE_LENGTH, &Offset, NULL);
            break;

        case OpCreate:
            RtlStringCbPrintfW(Name, sizeof(Name), L"\\??\\%c:\\KMTVERI2.DAT", Ctx->Letter);
            Ctx->Status = OpenFile(&Handle, Name, GENERIC_WRITE | DELETE, FILE_OVERWRITE_IF, FILE_DELETE_ON_CLOSE);
            if (NT_SUCCESS(Ctx->Status))
                ZwClose(Handle);
            break;

        case OpImage:
            Ctx->Status = ZwCreateSection(&Handle,
                                          SECTION_MAP_READ | SECTION_MAP_EXECUTE,
                                          NULL,
                                          NULL,
                                          PAGE_EXECUTE,
                                          SEC_IMAGE,
                                          Ctx->File);
            if (NT_SUCCESS(Ctx->Status))
                ZwClose(Handle);
            break;

        default:
            break;
    }
}

static
NTSTATUS
DiskRequest(
    _In_ PDEVICE_OBJECT Disk,
    _In_ ULONG ControlCode)
{
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    PIRP Irp;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(ControlCode, Disk, NULL, 0, NULL, 0, FALSE, &Event, &IoStatus);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = IoCallDriver(Disk, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    return Status;
}

/* FALSE if the thread is lost */
static
BOOLEAN
TestOperation(
    _In_ PDEVICE_OBJECT Disk,
    _In_ PDEVICE_OBJECT Partition,
    _In_ VERIFY_OPERATION Operation)
{
    LARGE_INTEGER Timeout;
    PKTHREAD Thread;
    NTSTATUS Status;

    Context.Operation = Operation;
    Context.Status = STATUS_PENDING;

    Status = DiskRequest(Disk, IOCTL_DISK_INTERNAL_SET_VERIFY);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Thread = KmtStartThread(OperationThread, &Context);
    if (skip(Thread != NULL, "No thread\n"))
    {
        DiskRequest(Disk, IOCTL_DISK_INTERNAL_CLEAR_VERIFY);
        return TRUE;
    }

    Timeout.QuadPart = Int32x32To64(TIMEOUT_SECONDS, -10000000);
    Status = KeWaitForSingleObject(Thread, Executive, KernelMode, FALSE, &Timeout);
    ok(Status == STATUS_SUCCESS, "%C: %s does not come back\n", Context.Letter, OperationNames[Operation]);
    if (Status != STATUS_SUCCESS)
    {
        /* Help it out, so that the other tests can run */
        DiskRequest(Disk, IOCTL_DISK_INTERNAL_CLEAR_VERIFY);
        Status = KeWaitForSingleObject(Thread, Executive, KernelMode, FALSE, &Timeout);
        ok(Status == STATUS_SUCCESS, "%C: %s is lost\n", Context.Letter, OperationNames[Operation]);
        if (Status != STATUS_SUCCESS)
            return FALSE;
    }
    KmtFinishThread(Thread, NULL);

    ok(Context.Status == STATUS_SUCCESS, "%C: %s failed with 0x%lx\n",
       Context.Letter, OperationNames[Operation], Context.Status);
    ok(!(Partition->Flags & DO_VERIFY_VOLUME), "%C: %s left the volume unverified\n",
       Context.Letter, OperationNames[Operation]);

    DiskRequest(Disk, IOCTL_DISK_INTERNAL_CLEAR_VERIFY);
    return TRUE;
}

static
BOOLEAN
TestVolume(
    _In_ WCHAR Letter)
{
    WCHAR Name[40], ImageName[40];
    UNICODE_STRING NameString;
    HANDLE Volume, File;
    IO_STATUS_BLOCK IoStatus;
    STORAGE_DEVICE_NUMBER Number;
    PFILE_OBJECT FileObject, DiskFile;
    PDEVICE_OBJECT Disk, Partition;
    VERIFY_OPERATION Operation;
    BOOLEAN Alive = TRUE;
    NTSTATUS Status;

    RtlStringCbPrintfW(Name, sizeof(Name), L"\\??\\%c:", Letter);
    Status = OpenFile(&Volume, Name, FILE_READ_ATTRIBUTES, FILE_OPEN, 0);
    if (!NT_SUCCESS(Status))
        return TRUE;
    Status = ZwDeviceIoControlFile(Volume, NULL, NULL, NULL, &IoStatus,
                                   IOCTL_STORAGE_GET_DEVICE_NUMBER,
                                   NULL, 0, &Number, sizeof(Number));
    ZwClose(Volume);
    if (!NT_SUCCESS(Status) ||
        Number.DeviceType != FILE_DEVICE_DISK ||
        Number.PartitionNumber == 0 ||
        Number.PartitionNumber == (ULONG)-1)
    {
        return TRUE;
    }

    RtlStringCbPrintfW(Name, sizeof(Name), L"\\Device\\Harddisk%lu\\Partition0", Number.DeviceNumber);
    RtlInitUnicodeString(&NameString, Name);
    Status = IoGetDeviceObjectPointer(&NameString, FILE_READ_ATTRIBUTES, &DiskFile, &Disk);
    if (!NT_SUCCESS(Status))
        return TRUE;

    RtlStringCbPrintfW(Name, sizeof(Name), L"\\??\\%c:\\KMTVERI1.DAT", Letter);
    Status = OpenFile(&File, Name, GENERIC_READ | GENERIC_WRITE, FILE_OVERWRITE_IF,
                      FILE_NO_INTERMEDIATE_BUFFERING);
    if (!NT_SUCCESS(Status))
    {
        trace("%C: cannot be written, 0x%lx\n", Letter, Status);
        ObDereferenceObject(DiskFile);
        return TRUE;
    }

    Status = ObReferenceObjectByHandle(File, 0, *IoFileObjectType, KernelMode, (PVOID*)&FileObject, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Partition = FileObject->Vpb ? FileObject->Vpb->RealDevice : FileObject->DeviceObject;
    ObDereferenceObject(FileObject);

    trace("%C: is partition %lu of disk %lu\n", Letter, Number.PartitionNumber, Number.DeviceNumber);

    Context.Letter = Letter;
    Context.File = File;
    Status = ZwWriteFile(File, NULL, NULL, NULL, &IoStatus, Context.Buffer, FILE_LENGTH, NULL, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    for (Operation = OpRead; Alive && Operation < OpImage; Operation++)
        Alive = TestOperation(Disk, Partition, Operation);

    if (!Alive)
        return FALSE;

    ZwClose(File);
    DeleteFile(Name);

    RtlStringCbPrintfW(ImageName, sizeof(ImageName), L"\\??\\%c:\\KMTVERI3.DLL", Letter);
    Status = CopyImage(ImageName);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = OpenFile(&Context.File, ImageName, GENERIC_READ | FILE_EXECUTE, FILE_OPEN, 0);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }
    if (NT_SUCCESS(Status))
    {
        Alive = TestOperation(Disk, Partition, OpImage);
        if (!Alive)
            return FALSE;
        ZwClose(Context.File);
    }
    DeleteFile(ImageName);

    ObDereferenceObject(DiskFile);
    return TRUE;
}

START_TEST(IoVerifyRequired)
{
    WCHAR Letter;

    Context.Buffer = ExAllocatePoolWithTag(NonPagedPool, FILE_LENGTH, 'VmtK');
    if (skip(Context.Buffer != NULL, "No memory\n"))
        return;
    RtlFillMemory(Context.Buffer, FILE_LENGTH, 0x5a);

    for (Letter = L'A'; Letter <= L'Z'; Letter++)
    {
        /* A thread that is lost still uses the buffer */
        if (!TestVolume(Letter))
            return;
    }

    ExFreePoolWithTag(Context.Buffer, 'VmtK');
}
