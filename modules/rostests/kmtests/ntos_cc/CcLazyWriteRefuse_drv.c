/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test driver for a lazy-write scan that is refused by the file system
 * COPYRIGHT:   Copyright 2026 ReactOS Developers
 *
 * The lazy writer calls AcquireForLazyWrite without waiting and without the
 * cache manager's lock. A file system holding the file's resources refuses
 * it. Meanwhile any other thread may flush the next dirty file, which takes
 * that file's view off the dirty list. The scan must not then continue from
 * the view it had picked as the next one before it dropped the lock.
 *
 * Two files are written through the cache: First, then Second, so that
 * First's view comes first on the dirty list. The first lazy write of First
 * flushes Second and refuses. Later ones are accepted.
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

typedef struct _TEST_FCB
{
    FSRTL_ADVANCED_FCB_HEADER Header;
    SECTION_OBJECT_POINTERS SectionObjectPointers;
    FAST_MUTEX HeaderMutex;
    BOOLEAN IsFirst;
    BOOLEAN IsSecond;
    LONG PagingWrites;
} TEST_FCB, *PTEST_FCB;

static KMT_IRP_HANDLER TestIrpHandler;
static FAST_IO_DISPATCH TestFastIoDispatch;

static PTEST_FCB SecondFcb;
static volatile LONG Armed;
static volatile LONG Refused;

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

    *DeviceName = L"CcLazyWriteRefuse";
    *Flags = TESTENTRY_NO_EXCLUSIVE_DEVICE |
             TESTENTRY_BUFFERED_IO_DEVICE |
             TESTENTRY_NO_READONLY_DEVICE;

    KmtRegisterIrpHandler(IRP_MJ_CLEANUP, NULL, TestIrpHandler);
    KmtRegisterIrpHandler(IRP_MJ_CREATE, NULL, TestIrpHandler);
    KmtRegisterIrpHandler(IRP_MJ_READ, NULL, TestIrpHandler);
    KmtRegisterIrpHandler(IRP_MJ_WRITE, NULL, TestIrpHandler);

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
    PTEST_FCB Fcb = Context;
    IO_STATUS_BLOCK IoStatus;

    if (Fcb->IsFirst && InterlockedCompareExchange(&Armed, 0, 1) == 1)
    {
        /* The lazy writer must not wait here, or it can't be refused */
        ok_bool_false(Wait, "AcquireForLazyWrite Wait:");
        CcFlushCache(&SecondFcb->SectionObjectPointers, NULL, 0, &IoStatus);
        ok_eq_hex(IoStatus.Status, STATUS_SUCCESS);
        InterlockedExchange(&Refused, 1);
        return FALSE;
    }

    return TRUE;
}

static
VOID
NTAPI
ReleaseFromLazyWrite(
    _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
}

static
BOOLEAN
NTAPI
AcquireForReadAhead(
    _In_ PVOID Context,
    _In_ BOOLEAN Wait)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Wait);
    return TRUE;
}

static
VOID
NTAPI
ReleaseFromReadAhead(
    _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
}

static CACHE_MANAGER_CALLBACKS Callbacks = {
    AcquireForLazyWrite,
    ReleaseFromLazyWrite,
    AcquireForReadAhead,
    ReleaseFromReadAhead,
};

static
NTSTATUS
TestIrpHandler(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStack)
{
    static const UNICODE_STRING FirstName = RTL_CONSTANT_STRING(L"\\First");
    static const UNICODE_STRING SecondName = RTL_CONSTANT_STRING(L"\\Second");
    LARGE_INTEGER Zero = RTL_CONSTANT_LARGE_INTEGER(0LL);
    CACHE_UNINITIALIZE_EVENT CacheUninitEvent;
    PTEST_FCB Fcb;
    NTSTATUS Status = STATUS_NOT_SUPPORTED;

    PAGED_CODE();

    Irp->IoStatus.Information = 0;

    if (IoStack->MajorFunction == IRP_MJ_CREATE)
    {
        Fcb = ExAllocatePoolZero(NonPagedPool, sizeof(*Fcb), 'RwlC');
        if (Fcb == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
        else
        {
            ExInitializeFastMutex(&Fcb->HeaderMutex);
            FsRtlSetupAdvancedHeader(&Fcb->Header, &Fcb->HeaderMutex);
            Fcb->Header.AllocationSize.QuadPart = PAGE_SIZE;
            Fcb->Header.FileSize.QuadPart = PAGE_SIZE;
            Fcb->Header.ValidDataLength.QuadPart = PAGE_SIZE;
            Fcb->Header.IsFastIoPossible = FastIoIsNotPossible;
            Fcb->IsFirst = RtlEqualUnicodeString(&IoStack->FileObject->FileName, &FirstName, TRUE);
            Fcb->IsSecond = RtlEqualUnicodeString(&IoStack->FileObject->FileName, &SecondName, TRUE);
            if (Fcb->IsSecond)
                SecondFcb = Fcb;
            IoStack->FileObject->FsContext = Fcb;
            IoStack->FileObject->SectionObjectPointer = &Fcb->SectionObjectPointers;

            CcInitializeCacheMap(IoStack->FileObject,
                                 (PCC_FILE_SIZES)&Fcb->Header.AllocationSize,
                                 FALSE, &Callbacks, Fcb);

            Irp->IoStatus.Information = FILE_OPENED;
            Status = STATUS_SUCCESS;
        }
    }
    else if (IoStack->MajorFunction == IRP_MJ_READ)
    {
        /* Cc pages the view in before the copy */
        ok(BooleanFlagOn(Irp->Flags, IRP_NOCACHE), "Cached read\n");
        RtlFillMemory(MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority),
                      IoStack->Parameters.Read.Length, 0xBA);
        Irp->IoStatus.Information = IoStack->Parameters.Read.Length;
        Status = STATUS_SUCCESS;
    }
    else if (IoStack->MajorFunction == IRP_MJ_WRITE)
    {
        Fcb = IoStack->FileObject->FsContext;
        if (!FlagOn(Irp->Flags, IRP_NOCACHE))
        {
            Status = STATUS_SUCCESS;
            _SEH2_TRY
            {
                ok_bool_true(CcCopyWrite(IoStack->FileObject,
                                         &IoStack->Parameters.Write.ByteOffset,
                                         IoStack->Parameters.Write.Length,
                                         TRUE,
                                         Irp->AssociatedIrp.SystemBuffer),
                             "CcCopyWrite returned");
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            ok_eq_hex(Status, STATUS_SUCCESS);

            /* Both views are dirty now, First's ahead of Second's */
            if (Fcb->IsSecond)
                InterlockedExchange(&Armed, 1);
            Irp->IoStatus.Information = IoStack->Parameters.Write.Length;
        }
        else
        {
            InterlockedIncrement(&Fcb->PagingWrites);
            Irp->IoStatus.Information = IoStack->Parameters.Write.Length;
            Status = STATUS_SUCCESS;
        }
    }
    else if (IoStack->MajorFunction == IRP_MJ_CLEANUP)
    {
        Fcb = IoStack->FileObject->FsContext;
        if (Fcb->IsFirst)
        {
            /* Cleanup comes after the caller let the lazy writer run */
            ok_eq_long(Refused, 1L);
            ok(Fcb->PagingWrites > 0, "The lazy writer never wrote First back\n");
        }
        else if (Fcb->IsSecond)
        {
            /* Written once, by the flush from First's refused lazy write */
            ok_eq_long(Fcb->PagingWrites, 1L);
            SecondFcb = NULL;
        }
        KeInitializeEvent(&CacheUninitEvent.Event, NotificationEvent, FALSE);
        CcUninitializeCacheMap(IoStack->FileObject, &Zero, &CacheUninitEvent);
        KeWaitForSingleObject(&CacheUninitEvent.Event, Executive, KernelMode, FALSE, NULL);
        ExFreePoolWithTag(Fcb, 'RwlC');
        IoStack->FileObject->FsContext = NULL;
        Status = STATUS_SUCCESS;
    }

    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}
