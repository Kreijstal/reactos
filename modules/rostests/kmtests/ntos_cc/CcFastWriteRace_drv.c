/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test driver: the sizes of a file change while FsRtlCopyWrite waits for its lock
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 *
 * FsRtlCopyWrite decides from the sizes of the file whether it takes the lock
 * shared or exclusive, and has to look at them again once it has the lock.
 * This driver holds the lock until a writer waits for it, changes the sizes
 * and lets the writer go on. FastIoCheckIfPossible sees the lock it then has.
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

#define OLD_BYTE   0xBA
#define NEW_BYTE   0x5A
#define CACHE_SIZE (2 * VACB_MAPPING_GRANULARITY)
#define _4GB       0x100000000LL

typedef struct _TEST_FCB
{
    FSRTL_ADVANCED_FCB_HEADER Header;
    SECTION_OBJECT_POINTERS SectionObjectPointers;
    FAST_MUTEX HeaderMutex;
    ERESOURCE Resource;
} TEST_FCB, *PTEST_FCB;

typedef struct _WRITER
{
    PFILE_OBJECT FileObject;
    LARGE_INTEGER Offset;
    BOOLEAN Result;
    UCHAR Data[PAGE_SIZE];
} WRITER, *PWRITER;

static KMT_IRP_HANDLER TestIrpHandler;
static FAST_IO_DISPATCH TestFastIoDispatch;

static volatile LONG Checks;
static volatile BOOLEAN Exclusive;

static
BOOLEAN
NTAPI
FastIoCheckIfPossible(
    _In_ PFILE_OBJECT FileObject,
    _In_ PLARGE_INTEGER FileOffset,
    _In_ ULONG Length,
    _In_ BOOLEAN Wait,
    _In_ ULONG LockKey,
    _In_ BOOLEAN CheckForReadOperation,
    _Out_ PIO_STATUS_BLOCK IoStatus,
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PTEST_FCB Fcb = FileObject->FsContext;

    Exclusive = ExIsResourceAcquiredExclusiveLite(&Fcb->Resource);
    InterlockedIncrement(&Checks);
    return TRUE;
}

static
BOOLEAN
NTAPI
FastIoRead(
    _In_ PFILE_OBJECT FileObject,
    _In_ PLARGE_INTEGER FileOffset,
    _In_ ULONG Length,
    _In_ BOOLEAN Wait,
    _In_ ULONG LockKey,
    _Out_ PVOID Buffer,
    _Out_ PIO_STATUS_BLOCK IoStatus,
    _In_ PDEVICE_OBJECT DeviceObject)
{
    IoStatus->Status = STATUS_NOT_SUPPORTED;
    return FALSE;
}

static
BOOLEAN
NTAPI
FastIoWrite(
    _In_ PFILE_OBJECT FileObject,
    _In_ PLARGE_INTEGER FileOffset,
    _In_ ULONG Length,
    _In_ BOOLEAN Wait,
    _In_ ULONG LockKey,
    _Out_ PVOID Buffer,
    _Out_ PIO_STATUS_BLOCK IoStatus,
    _In_ PDEVICE_OBJECT DeviceObject)
{
    IoStatus->Status = STATUS_NOT_SUPPORTED;
    return FALSE;
}

NTSTATUS
TestEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PCUNICODE_STRING RegistryPath,
    _Out_ PCWSTR *DeviceName,
    _Inout_ INT *Flags)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(RegistryPath);

    *DeviceName = L"CcFastWriteRace";
    *Flags = TESTENTRY_NO_EXCLUSIVE_DEVICE |
             TESTENTRY_BUFFERED_IO_DEVICE |
             TESTENTRY_NO_READONLY_DEVICE;

    KmtRegisterIrpHandler(IRP_MJ_CLEANUP, NULL, TestIrpHandler);
    KmtRegisterIrpHandler(IRP_MJ_CREATE, NULL, TestIrpHandler);
    KmtRegisterIrpHandler(IRP_MJ_READ, NULL, TestIrpHandler);
    KmtRegisterIrpHandler(IRP_MJ_WRITE, NULL, TestIrpHandler);

    TestFastIoDispatch.SizeOfFastIoDispatch = sizeof(TestFastIoDispatch);
    TestFastIoDispatch.FastIoCheckIfPossible = FastIoCheckIfPossible;
    TestFastIoDispatch.FastIoRead = FastIoRead;
    TestFastIoDispatch.FastIoWrite = FastIoWrite;
    DriverObject->FastIoDispatch = &TestFastIoDispatch;

    return STATUS_SUCCESS;
}

VOID
TestUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();
}

static
BOOLEAN
NTAPI
AcquireForLazyWrite(
    _In_ PVOID Context,
    _In_ BOOLEAN Wait)
{
    return TRUE;
}

static
VOID
NTAPI
ReleaseFromLazyWrite(
    _In_ PVOID Context)
{
}

static
BOOLEAN
NTAPI
AcquireForReadAhead(
    _In_ PVOID Context,
    _In_ BOOLEAN Wait)
{
    return TRUE;
}

static
VOID
NTAPI
ReleaseFromReadAhead(
    _In_ PVOID Context)
{
}

static CACHE_MANAGER_CALLBACKS Callbacks = {
    AcquireForLazyWrite,
    ReleaseFromLazyWrite,
    AcquireForReadAhead,
    ReleaseFromReadAhead,
};

static
VOID
NTAPI
WriterRoutine(
    _In_ PVOID Context)
{
    PWRITER Writer = Context;
    IO_STATUS_BLOCK IoStatus;

    Writer->Result = FsRtlCopyWrite(Writer->FileObject,
                                    &Writer->Offset,
                                    sizeof(Writer->Data),
                                    TRUE,
                                    0,
                                    Writer->Data,
                                    &IoStatus,
                                    Writer->FileObject->DeviceObject);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
VOID
SetSizes(
    _In_ PTEST_FCB Fcb,
    _In_ LONGLONG AllocationSize,
    _In_ LONGLONG FileSize)
{
    Fcb->Header.AllocationSize.QuadPart = AllocationSize;
    Fcb->Header.FileSize.QuadPart = FileSize;
    Fcb->Header.ValidDataLength.QuadPart = FileSize;
}

/* Write a page; the sizes change while the writer waits for the lock */
static
BOOLEAN
WriteWithChange(
    _In_ PFILE_OBJECT FileObject,
    _In_ LONGLONG Offset,
    _In_ LONGLONG AllocationSize,
    _In_ LONGLONG FileSize,
    _In_ LONGLONG NewAllocationSize,
    _In_ LONGLONG NewFileSize)
{
    PTEST_FCB Fcb = FileObject->FsContext;
    LARGE_INTEGER Pause;
    PWRITER Writer;
    PKTHREAD Thread;
    BOOLEAN Result;
    ULONG i;

    Writer = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Writer), 'PfcC');
    ok(Writer != NULL, "No memory\n");
    if (Writer == NULL)
        return FALSE;
    Writer->FileObject = FileObject;
    Writer->Offset.QuadPart = Offset;
    Writer->Result = FALSE;
    RtlFillMemory(Writer->Data, sizeof(Writer->Data), NEW_BYTE);
    Checks = 0;
    Exclusive = FALSE;

    ExAcquireResourceExclusiveLite(&Fcb->Resource, TRUE);
    SetSizes(Fcb, AllocationSize, FileSize);
    Thread = KmtStartThread(WriterRoutine, Writer);
    Pause.QuadPart = -10 * 1000 * 10LL;
    for (i = 0; i < 1000; i++)
    {
        if (ExGetSharedWaiterCount(&Fcb->Resource) + ExGetExclusiveWaiterCount(&Fcb->Resource) != 0)
            break;
        KeDelayExecutionThread(KernelMode, FALSE, &Pause);
    }
    ok(i < 1000, "The writer does not wait for the lock\n");
    SetSizes(Fcb, NewAllocationSize, NewFileSize);
    ExReleaseResourceLite(&Fcb->Resource);

    KmtFinishThread(Thread, NULL);
    Result = Writer->Result;
    ExFreePoolWithTag(Writer, 'PfcC');
    return Result;
}

static
UCHAR
CachedByte(
    _In_ PFILE_OBJECT FileObject,
    _In_ LONGLONG Position)
{
    LARGE_INTEGER Offset;
    PUCHAR Buffer;
    PVOID Bcb;
    UCHAR Byte;

    Offset.QuadPart = Position;
    if (!CcMapData(FileObject, &Offset, 1, MAP_WAIT, &Bcb, (PVOID *)&Buffer))
    {
        ok(FALSE, "CcMapData failed\n");
        return 0;
    }
    Byte = Buffer[0];
    CcUnpinData(Bcb);
    return Byte;
}

static
VOID
TestSizeChanges(
    _In_ PFILE_OBJECT FileObject)
{
    PTEST_FCB Fcb = FileObject->FsContext;
    LONGLONG Large;
    BOOLEAN Result;

    /* The second round has an allocation size for the path of large files */
    for (Large = 0; Large <= _4GB; Large += _4GB)
    {
        trace("Allocation size above 4 GB: %u\n", Large != 0);

        /* Nothing changes: a write into the valid data shares the lock */
        Result = WriteWithChange(FileObject, 0x4000, Large + CACHE_SIZE, 0x10000,
                                 Large + CACHE_SIZE, 0x10000);
        ok_bool_true(Result, "FsRtlCopyWrite");
        ok_eq_long(Checks, 1L);
        ok_bool_false(Exclusive, "Exclusive");
        ok_eq_hex(CachedByte(FileObject, 0x4000), NEW_BYTE);

        /* The file becomes shorter: the write makes it longer again, and needs
           the lock for itself */
        Result = WriteWithChange(FileObject, 0xF000, Large + CACHE_SIZE, 0x10000,
                                 Large + CACHE_SIZE, 0xF000);
        ok_bool_true(Result, "FsRtlCopyWrite");
        ok_eq_long(Checks, 1L);
        ok_bool_true(Exclusive, "Exclusive");
        ok_eq_longlong(Fcb->Header.FileSize.QuadPart, 0x10000LL);
        ok_eq_longlong(Fcb->Header.ValidDataLength.QuadPart, 0x10000LL);
        ok_eq_hex(CachedByte(FileObject, 0xF000), NEW_BYTE);

        /* Much shorter: that is left to the file system */
        Result = WriteWithChange(FileObject, 0xF000, Large + CACHE_SIZE, 0x10000,
                                 Large + CACHE_SIZE, 0x1000);
        ok_bool_false(Result, "FsRtlCopyWrite");
        ok_eq_longlong(Fcb->Header.FileSize.QuadPart, 0x1000LL);
        ok_eq_longlong(Fcb->Header.ValidDataLength.QuadPart, 0x1000LL);
    }

    /* The file grows past 4 GB before the append has the lock. The data must
       not go to the position without the upper half. */
    ok_eq_hex(CachedByte(FileObject, 0x21000), OLD_BYTE);
    Result = WriteWithChange(FileObject, -1LL, CACHE_SIZE, 0x1000,
                             _4GB + CACHE_SIZE, _4GB + 0x21000);
    ok_bool_false(Result, "FsRtlCopyWrite");
    ok_eq_hex(CachedByte(FileObject, 0x21000), OLD_BYTE);
    ok_eq_longlong(Fcb->Header.FileSize.QuadPart, _4GB + 0x21000);

    SetSizes(Fcb, CACHE_SIZE, CACHE_SIZE);
}

static
PVOID
MapAndLockUserBuffer(
    _In_ _Out_ PIRP Irp,
    _In_ ULONG BufferLength)
{
    PMDL Mdl;

    if (Irp->MdlAddress == NULL)
    {
        Mdl = IoAllocateMdl(Irp->UserBuffer, BufferLength, FALSE, FALSE, Irp);
        if (Mdl == NULL)
        {
            return NULL;
        }

        _SEH2_TRY
        {
            MmProbeAndLockPages(Mdl, Irp->RequestorMode, IoWriteAccess);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            IoFreeMdl(Mdl);
            Irp->MdlAddress = NULL;
            _SEH2_YIELD(return NULL);
        }
        _SEH2_END;
    }

    return MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
}

static
NTSTATUS
TestIrpHandler(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStack)
{
    LARGE_INTEGER Zero = RTL_CONSTANT_LARGE_INTEGER(0LL);
    NTSTATUS Status;
    PTEST_FCB Fcb;
    CACHE_UNINITIALIZE_EVENT CacheUninitEvent;

    PAGED_CODE();

    DPRINT("IRP %x/%x\n", IoStack->MajorFunction, IoStack->MinorFunction);

    Status = STATUS_NOT_SUPPORTED;
    Irp->IoStatus.Information = 0;

    if (IoStack->MajorFunction == IRP_MJ_CREATE)
    {
        ok_irql(PASSIVE_LEVEL);

        Fcb = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Fcb), 'PfcC');
        RtlZeroMemory(Fcb, sizeof(*Fcb));
        ExInitializeFastMutex(&Fcb->HeaderMutex);
        FsRtlSetupAdvancedHeader(&Fcb->Header, &Fcb->HeaderMutex);

        Fcb->Header.AllocationSize.QuadPart = CACHE_SIZE;
        Fcb->Header.FileSize.QuadPart = CACHE_SIZE;
        Fcb->Header.ValidDataLength.QuadPart = CACHE_SIZE;
        Fcb->Header.IsFastIoPossible = FastIoIsQuestionable;
        ExInitializeResourceLite(&Fcb->Resource);
        Fcb->Header.Resource = &Fcb->Resource;
        IoStack->FileObject->FsContext = Fcb;
        IoStack->FileObject->SectionObjectPointer = &Fcb->SectionObjectPointers;

        CcInitializeCacheMap(IoStack->FileObject,
                             (PCC_FILE_SIZES)&Fcb->Header.AllocationSize,
                             TRUE, &Callbacks, NULL);

        Irp->IoStatus.Information = FILE_OPENED;
        Status = STATUS_SUCCESS;
    }
    else if (IoStack->MajorFunction == IRP_MJ_READ)
    {
        ULONG Length;
        PVOID Buffer;

        Length = IoStack->Parameters.Read.Length;
        ok(BooleanFlagOn(Irp->Flags, IRP_NOCACHE), "IRP not coming from Cc!\n");

        Buffer = MapAndLockUserBuffer(Irp, Length);
        ok(Buffer != NULL, "Null pointer!\n");
        if (Buffer != NULL)
            RtlFillMemory(Buffer, Length, OLD_BYTE);

        Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = Length;
    }
    else if (IoStack->MajorFunction == IRP_MJ_WRITE)
    {
        /* The user-mode part's write is the trigger for the test, the others
           come from Cc */
        if (!FlagOn(Irp->Flags, IRP_NOCACHE))
        {
            ok_irql(PASSIVE_LEVEL);
            FsRtlEnterFileSystem();
            TestSizeChanges(IoStack->FileObject);
            FsRtlExitFileSystem();
        }
        Irp->IoStatus.Information = IoStack->Parameters.Write.Length;
        Status = STATUS_SUCCESS;
    }
    else if (IoStack->MajorFunction == IRP_MJ_CLEANUP)
    {
        ok_irql(PASSIVE_LEVEL);
        KeInitializeEvent(&CacheUninitEvent.Event, NotificationEvent, FALSE);
        CcUninitializeCacheMap(IoStack->FileObject, &Zero, &CacheUninitEvent);
        KeWaitForSingleObject(&CacheUninitEvent.Event, Executive, KernelMode, FALSE, NULL);
        Fcb = IoStack->FileObject->FsContext;
        ExDeleteResourceLite(&Fcb->Resource);
        ExFreePoolWithTag(Fcb, 'PfcC');
        IoStack->FileObject->FsContext = NULL;
        Status = STATUS_SUCCESS;
    }

    if (Status == STATUS_PENDING)
    {
        IoMarkIrpPending(Irp);
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        Status = STATUS_PENDING;
    }
    else
    {
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }

    return Status;
}
