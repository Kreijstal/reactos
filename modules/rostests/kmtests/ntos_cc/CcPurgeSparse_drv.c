/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test driver: dropping the last cached page of a large file that
 *              has few pages in the cache takes no time, and a page that is
 *              dropped during a cached read comes back
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

#define FILE_BYTE 0xBA

/* The size of a disk; its volume stream is what this is about */
#define TEST_FILE_SIZE (512LL * 1024 * 1024 * 1024)
#define LIMIT_MS 1000

typedef struct _TEST_FCB
{
    FSRTL_ADVANCED_FCB_HEADER Header;
    SECTION_OBJECT_POINTERS SectionObjectPointers;
    FAST_MUTEX HeaderMutex;
    ERESOURCE Resource;
    BOOLEAN NotAcquired;
} TEST_FCB, *PTEST_FCB;

static KMT_IRP_HANDLER TestIrpHandler;
static FAST_IO_DISPATCH TestFastIoDispatch;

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

static
VOID
NTAPI
AcquireFile(
    _In_ PFILE_OBJECT FileObject)
{
    PTEST_FCB Fcb = FileObject->FsContext;

    /* A file system just waits here, for itself */
    Fcb->NotAcquired = (ExIsResourceAcquiredSharedLite(&Fcb->Resource) &&
                        !ExIsResourceAcquiredExclusiveLite(&Fcb->Resource));
    ok(!Fcb->NotAcquired, "Deadlock: this thread has the file locked already\n");
    if (!Fcb->NotAcquired)
        ExAcquireResourceExclusiveLite(&Fcb->Resource, TRUE);
}

static
VOID
NTAPI
ReleaseFile(
    _In_ PFILE_OBJECT FileObject)
{
    PTEST_FCB Fcb = FileObject->FsContext;

    if (!Fcb->NotAcquired)
        ExReleaseResourceLite(&Fcb->Resource);
    Fcb->NotAcquired = FALSE;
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

    *DeviceName = L"CcPurgeSparse";
    *Flags = TESTENTRY_NO_EXCLUSIVE_DEVICE |
             TESTENTRY_BUFFERED_IO_DEVICE |
             TESTENTRY_NO_READONLY_DEVICE;

    KmtRegisterIrpHandler(IRP_MJ_CLEANUP, NULL, TestIrpHandler);
    KmtRegisterIrpHandler(IRP_MJ_CREATE, NULL, TestIrpHandler);
    KmtRegisterIrpHandler(IRP_MJ_READ, NULL, TestIrpHandler);
    KmtRegisterIrpHandler(IRP_MJ_WRITE, NULL, TestIrpHandler);

    TestFastIoDispatch.FastIoRead = FastIoRead;
    TestFastIoDispatch.FastIoWrite = FastIoWrite;
    TestFastIoDispatch.AcquireFileForNtCreateSection = AcquireFile;
    TestFastIoDispatch.ReleaseFileForNtCreateSection = ReleaseFile;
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
ReadPage(
    _In_ PFILE_OBJECT FileObject,
    _In_ LONGLONG Position)
{
    LARGE_INTEGER Offset;
    IO_STATUS_BLOCK IoStatus;
    UCHAR Buffer[16];
    BOOLEAN Ret = FALSE;

    RtlZeroMemory(Buffer, sizeof(Buffer));
    Offset.QuadPart = Position;
    _SEH2_TRY
    {
        Ret = CcCopyRead(FileObject, &Offset, sizeof(Buffer), TRUE, Buffer, &IoStatus);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Ret = FALSE;
    }
    _SEH2_END;
    ok(Ret == TRUE, "CcCopyRead failed at %I64x\n", Position);
    ok(Buffer[0] == FILE_BYTE, "Read 0x%x at %I64x\n", Buffer[0], Position);
}

/* With a page at the start and one near the end cached, drop the last one */
static
VOID
TestPurge(
    _In_ PFILE_OBJECT FileObject)
{
    LARGE_INTEGER Offset;
    ULONGLONG Start, Elapsed;
    BOOLEAN Ret;
    ULONG i;

    for (i = 0; i < 2; i++)
    {
        ReadPage(FileObject, 0);
        ReadPage(FileObject, TEST_FILE_SIZE - VACB_MAPPING_GRANULARITY);

        Offset.QuadPart = TEST_FILE_SIZE - VACB_MAPPING_GRANULARITY;
        Start = KeQueryInterruptTime();
        /* To the end of the file, and exactly the one view */
        Ret = CcPurgeCacheSection(FileObject->SectionObjectPointer, &Offset,
                                  (i == 0) ? 0 : VACB_MAPPING_GRANULARITY, FALSE);
        Elapsed = (KeQueryInterruptTime() - Start) / 10000;
        ok(Ret == TRUE, "CcPurgeCacheSection %lu failed\n", i);
        ok(Elapsed < LIMIT_MS, "CcPurgeCacheSection %lu took %I64u ms\n", i, Elapsed);
    }

    ReadPage(FileObject, 0);
}

/* A page is dropped (here by a purge, but it can be for lack of memory) between
   the cache manager's look at it and its use. The file system has the file
   locked during the whole read. */
static
VOID
TestFaultWithLock(
    _In_ PFILE_OBJECT FileObject)
{
    PTEST_FCB Fcb = FileObject->FsContext;
    LARGE_INTEGER Offset;
    PVOID Bcb;
    PUCHAR Buffer;
    UCHAR Byte;
    BOOLEAN Ret;

    ExAcquireResourceSharedLite(&Fcb->Resource, TRUE);

    Offset.QuadPart = 4 * VACB_MAPPING_GRANULARITY;
    Ret = CcMapData(FileObject, &Offset, 4 * PAGE_SIZE, MAP_WAIT, &Bcb, (PVOID *)&Buffer);
    ok_bool_true(Ret, "CcMapData");
    if (Ret)
    {
        /* Windows does not drop pages in use */
        Offset.QuadPart += PAGE_SIZE;
        Ret = CcPurgeCacheSection(FileObject->SectionObjectPointer, &Offset, 2 * PAGE_SIZE, FALSE);
        trace("CcPurgeCacheSection: %u\n", Ret);

        Byte = ((volatile UCHAR *)Buffer)[PAGE_SIZE];
        ok_eq_hex(Byte, FILE_BYTE);

        /* Past the valid data there are zeros, if it was dropped */
        Offset.QuadPart += PAGE_SIZE;
        Ret = CcPurgeCacheSection(FileObject->SectionObjectPointer, &Offset, PAGE_SIZE, FALSE);
        trace("CcPurgeCacheSection: %u\n", Ret);
        Fcb->Header.ValidDataLength = Offset;
        Byte = ((volatile UCHAR *)Buffer)[2 * PAGE_SIZE];
        ok(Byte == FILE_BYTE || Byte == 0, "Read 0x%x\n", Byte);
        Fcb->Header.ValidDataLength.QuadPart = TEST_FILE_SIZE;

        CcUnpinData(Bcb);
    }

    ExReleaseResourceLite(&Fcb->Resource);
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

        Fcb = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Fcb), 'SpcC');
        RtlZeroMemory(Fcb, sizeof(*Fcb));
        ExInitializeFastMutex(&Fcb->HeaderMutex);
        FsRtlSetupAdvancedHeader(&Fcb->Header, &Fcb->HeaderMutex);
        ExInitializeResourceLite(&Fcb->Resource);
        Fcb->Header.Resource = &Fcb->Resource;

        Fcb->Header.AllocationSize.QuadPart = TEST_FILE_SIZE;
        Fcb->Header.FileSize.QuadPart = TEST_FILE_SIZE;
        Fcb->Header.ValidDataLength.QuadPart = TEST_FILE_SIZE;
        Fcb->Header.IsFastIoPossible = FastIoIsNotPossible;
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
            RtlFillMemory(Buffer, Length, FILE_BYTE);

        Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = Length;
    }
    else if (IoStack->MajorFunction == IRP_MJ_WRITE)
    {
        ok(!FlagOn(Irp->Flags, IRP_NOCACHE), "Nothing is dirty\n");
        ok_irql(PASSIVE_LEVEL);

        /* The write of the user-mode part is the trigger for the test */
        FsRtlEnterFileSystem();
        TestPurge(IoStack->FileObject);
        TestFaultWithLock(IoStack->FileObject);
        FsRtlExitFileSystem();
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
        ExFreePoolWithTag(Fcb, 'SpcC');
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
