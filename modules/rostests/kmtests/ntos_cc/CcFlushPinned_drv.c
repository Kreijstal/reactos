/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test driver: an explicit CcFlushCache waits for a pinned BCB
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * fastfat changes the FAT like this: pin the sector, add it to its
 * DirtyFatMcb, mark the BCB dirty, change the entry, unpin. Its volume-file
 * paging write writes the DirtyFatMcb runs to every FAT copy and then takes
 * them off. A write of the sector between "add to DirtyFatMcb" and "change"
 * writes the old entry and forgets the sector: the change is never written.
 * Windows' CcFlushCache acquires the BCB resource of each dirty BCB it writes,
 * so it waits for the pinner to unpin.
 *
 * This driver models the volume file: a dirty flag stands for the
 * DirtyFatMcb run of page 0, and its paging write copies byte 0 to two "FAT
 * copies" (with a pause in between, as two I/Os) only while the flag is set,
 * then clears it. The test dirties the page once, pins it again, sets the
 * flag and marks the BCB dirty, then has another thread run CcFlushCache
 * before it changes byte 0 and unpins. Both FAT copies must end up with the
 * change.
 *
 * The same again with the flusher at APC_LEVEL: the memory manager pages out
 * at that IRQL, and a file system can have to flush its metadata then. The
 * paging write also reads a part of the file that is not in memory yet.
 *
 * At last, page 0 stays pinned while another thread flushes only page 2. That
 * is not held up by the pin, and leaves page 0 alone: ext2 keeps BCBs pinned
 * for long and flushes what is between them. It also gives these BCBs to an
 * owner of its own, and another thread unpins them for that owner.
 *
 * While a BCB changes hands between two exclusive pinners, a third pin has to
 * wait as well, and undoing a mapping leaves the new pinner's lock alone.
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

#define OLD_BYTE   0xBA
#define FIRST_BYTE 0x11
#define NEW_BYTE   0x5A

typedef struct _TEST_FCB
{
    FSRTL_ADVANCED_FCB_HEADER Header;
    SECTION_OBJECT_POINTERS SectionObjectPointers;
    FAST_MUTEX HeaderMutex;
} TEST_FCB, *PTEST_FCB;

static KMT_IRP_HANDLER TestIrpHandler;
static FAST_IO_DISPATCH TestFastIoDispatch;

/* The "DirtyFatMcb" run of page 0 and the two FAT copies on "disk" */
static volatile BOOLEAN SectorDirty = FALSE;
static UCHAR Fat1Byte = OLD_BYTE;
static UCHAR Fat2Byte = OLD_BYTE;
static volatile LONG DiskWrites = 0;

/* The last byte written to page 2 */
static UCHAR OtherByte = OLD_BYTE;

/* What the paging write of page 0 saw */
static volatile KIRQL WriteIrql;
static volatile LONG ReadsInWrite = 0;
static LONGLONG ReadInWriteOffset = 0;
static UCHAR ReadInWriteByte;

/* Views of the file: the first one has page 0, each flush reads another one */
#define VIEW_COUNT 3

typedef struct _FLUSHER
{
    PTEST_FCB Fcb;
    KIRQL Irql;
    KIRQL IrqlAfter;
    PLARGE_INTEGER Offset;
    ULONG Length;
    IO_STATUS_BLOCK IoStatus;
} FLUSHER, *PFLUSHER;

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

    *DeviceName = L"CcFlushPinned";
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

/* Another thread flushes the volume file explicitly */
static
VOID
NTAPI
FlusherRoutine(
    _In_ PVOID Context)
{
    PFLUSHER Flusher = Context;
    KIRQL OldIrql;

    KeRaiseIrql(Flusher->Irql, &OldIrql);
    CcFlushCache(&Flusher->Fcb->SectionObjectPointers, Flusher->Offset, Flusher->Length, &Flusher->IoStatus);
    Flusher->IrqlAfter = KeGetCurrentIrql();
    KeLowerIrql(OldIrql);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* Pin page 0 and mark it dirty the way fastfat does, before changing it */
static
BOOLEAN
PinForChange(
    _In_ PFILE_OBJECT FileObject,
    _Out_ PVOID *Bcb,
    _Out_ PUCHAR *Buffer)
{
    LARGE_INTEGER Offset = RTL_CONSTANT_LARGE_INTEGER(0LL);
    BOOLEAN Ret = FALSE;

    _SEH2_TRY
    {
        Ret = CcPinRead(FileObject, &Offset, PAGE_SIZE, PIN_WAIT, Bcb, (PVOID *)Buffer);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Ret = FALSE;
    }
    _SEH2_END;
    ok_bool_true(Ret, "CcPinRead");
    if (!Ret)
        return FALSE;

    SectorDirty = TRUE;
    CcSetDirtyPinnedData(*Bcb, NULL);
    return TRUE;
}

static
VOID
TestFlushWhilePinned(
    _In_ PFILE_OBJECT FileObject,
    _In_ KIRQL Irql,
    _In_ UCHAR OldByte,
    _In_ UCHAR NewByte)
{
    PTEST_FCB Fcb = FileObject->FsContext;
    FLUSHER Context = { Fcb, Irql, 0xFF };
    LARGE_INTEGER Timeout;
    IO_STATUS_BLOCK IoStatus;
    PKTHREAD Flusher;
    PVOID Bcb;
    PUCHAR Buffer;
    BOOLEAN FlushedWhilePinned;

    trace("Flush at IRQL %u\n", Irql);
    DiskWrites = 0;
    WriteIrql = 0xFF;
    ReadsInWrite = 0;
    ReadInWriteByte = 0;
    ReadInWriteOffset += VACB_MAPPING_GRANULARITY;

    /* An earlier change leaves the page dirty */
    if (!PinForChange(FileObject, &Bcb, &Buffer))
        return;
    ok_eq_hex(Buffer[0], OldByte);
    Buffer[1] = FIRST_BYTE;
    CcUnpinData(Bcb);

    /* The next change: pinned, in the DirtyFatMcb, not made yet */
    if (!PinForChange(FileObject, &Bcb, &Buffer))
        return;

    /* The flusher runs this driver's code: wait for its thread object (the
       driver may be unloaded as soon as this test returns). Windows holds the
       flush off until the unpin: do not wait for it forever. */
    Flusher = KmtStartThread(FlusherRoutine, &Context);
    if (!Flusher)
    {
        CcUnpinData(Bcb);
        return;
    }
    Timeout.QuadPart = -2 * 1000 * 1000 * 10LL;
    FlushedWhilePinned = (KeWaitForSingleObject(Flusher, Executive, KernelMode,
                                                FALSE, &Timeout) == STATUS_SUCCESS);
    ok(!FlushedWhilePinned, "CcFlushCache wrote the page while a BCB in it was pinned\n");
    trace("disk writes while pinned: %ld\n", DiskWrites);

    Buffer[0] = NewByte;
    CcUnpinData(Bcb);

    KmtFinishThread(Flusher, NULL);
    ok_eq_hex(Context.IoStatus.Status, STATUS_SUCCESS);
    ok_eq_uint(Context.IrqlAfter, Irql);
    ok_eq_uint(WriteIrql, Irql);
    ok(ReadsInWrite > 0, "The paging write did not read from the disk\n");
    ok_eq_hex(ReadInWriteByte, OLD_BYTE);

    /* Write back what is still dirty */
    CcFlushCache(&Fcb->SectionObjectPointers, NULL, 0, &IoStatus);
    ok_eq_hex(IoStatus.Status, STATUS_SUCCESS);

    ok(DiskWrites > 0, "No write-back at all\n");
    ok(!SectorDirty, "The DirtyFatMcb run was never written\n");
    ok(Fat1Byte == NewByte, "First FAT copy has 0x%x, expected 0x%x: the change was lost\n",
       Fat1Byte, NewByte);
    ok(Fat2Byte == NewByte, "Second FAT copy has 0x%x, expected 0x%x: the change was lost\n",
       Fat2Byte, NewByte);
}

static
VOID
TestFlushBesidePin(
    _In_ PFILE_OBJECT FileObject)
{
    LARGE_INTEGER Offset = RTL_CONSTANT_LARGE_INTEGER(2LL * PAGE_SIZE);
    PTEST_FCB Fcb = FileObject->FsContext;
    FLUSHER Context = { Fcb, PASSIVE_LEVEL, 0xFF, &Offset, PAGE_SIZE };
    LARGE_INTEGER Timeout;
    IO_STATUS_BLOCK IoStatus;
    PKTHREAD Flusher;
    PVOID Bcb, OtherBcb;
    PUCHAR Buffer, OtherBuffer;
    BOOLEAN Ret;

    /* Both pages are dirty, page 0 is about to be changed again */
    if (!PinForChange(FileObject, &Bcb, &Buffer))
        return;
    Buffer[1] = FIRST_BYTE + 1;
    CcUnpinData(Bcb);

    Ret = CcPinRead(FileObject, &Offset, PAGE_SIZE, PIN_WAIT, &OtherBcb, (PVOID *)&OtherBuffer);
    ok_bool_true(Ret, "CcPinRead");
    if (!Ret)
        return;
    OtherBuffer[0] = NEW_BYTE;
    CcSetDirtyPinnedData(OtherBcb, NULL);
    CcUnpinData(OtherBcb);

    if (!PinForChange(FileObject, &Bcb, &Buffer))
        return;
    DiskWrites = 0;

    Flusher = KmtStartThread(FlusherRoutine, &Context);
    if (!Flusher)
    {
        CcUnpinData(Bcb);
        return;
    }
    Timeout.QuadPart = -5 * 1000 * 1000 * 10LL;
    ok(KeWaitForSingleObject(Flusher, Executive, KernelMode, FALSE, &Timeout) == STATUS_SUCCESS,
       "CcFlushCache of page 2 waits for the pin of page 0\n");
    ok(OtherByte == NEW_BYTE, "Page 2 was not written\n");
    ok(DiskWrites == 0, "Page 0 was written while pinned\n");

    CcUnpinData(Bcb);
    KmtFinishThread(Flusher, NULL);
    ok_eq_hex(Context.IoStatus.Status, STATUS_SUCCESS);

    CcFlushCache(&Fcb->SectionObjectPointers, NULL, 0, &IoStatus);
    ok_eq_hex(IoStatus.Status, STATUS_SUCCESS);
    ok(DiskWrites > 0, "Page 0 was forgotten\n");
}

typedef struct _UNPINNER
{
    PVOID Bcb;
    ERESOURCE_THREAD Owner;
} UNPINNER, *PUNPINNER;

static
VOID
NTAPI
UnpinRoutine(
    _In_ PVOID Context)
{
    PUNPINNER Unpinner = Context;

    FsRtlEnterFileSystem();
    CcUnpinDataForThread(Unpinner->Bcb, Unpinner->Owner);
    FsRtlExitFileSystem();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
VOID
TestOwnerPointer(
    _In_ PFILE_OBJECT FileObject)
{
    LARGE_INTEGER Offset = RTL_CONSTANT_LARGE_INTEGER(0LL);
    UNPINNER Context;
    PVOID Bcb, Again;
    PUCHAR Buffer;
    PKTHREAD Thread;
    BOOLEAN Ret;

    Ret = CcPinRead(FileObject, &Offset, PAGE_SIZE, PIN_WAIT, &Bcb, (PVOID *)&Buffer);
    ok_bool_true(Ret, "CcPinRead");
    if (!Ret)
        return;
    Context.Bcb = Bcb;
    Context.Owner = (ERESOURCE_THREAD)&Context | 3;
    CcSetBcbOwnerPointer(Bcb, (PVOID)Context.Owner);

    /* Pins of this thread come and go in between */
    Ret = CcPinRead(FileObject, &Offset, PAGE_SIZE, PIN_WAIT, &Again, (PVOID *)&Buffer);
    ok_bool_true(Ret, "CcPinRead");
    ok_eq_pointer(Again, Bcb);
    if (Ret)
        CcUnpinData(Again);

    /* The pin of the owner is still there */
    Ret = CcPinRead(FileObject, &Offset, PAGE_SIZE, PIN_EXCLUSIVE, &Again, (PVOID *)&Buffer);
    ok_bool_false(Ret, "CcPinRead");
    if (Ret)
        CcUnpinData(Again);

    Thread = KmtStartThread(UnpinRoutine, &Context);
    KmtFinishThread(Thread, NULL);

    Ret = CcPinRead(FileObject, &Offset, PAGE_SIZE, PIN_EXCLUSIVE, &Again, (PVOID *)&Buffer);
    ok_bool_true(Ret, "CcPinRead");
    if (Ret)
        CcUnpinData(Again);
}

typedef struct _NEXT_PINNER
{
    PFILE_OBJECT FileObject;
    KEVENT Pinned;
    KEVENT Unpin;
} NEXT_PINNER, *PNEXT_PINNER;

static
VOID
NTAPI
NextPinnerRoutine(
    _In_ PVOID Context)
{
    PNEXT_PINNER Next = Context;
    LARGE_INTEGER Offset = RTL_CONSTANT_LARGE_INTEGER(0LL);
    PVOID Bcb, Buffer;
    BOOLEAN Ret;

    KeSetSystemAffinityThread(1);
    FsRtlEnterFileSystem();
    Ret = CcPinRead(Next->FileObject, &Offset, PAGE_SIZE, PIN_WAIT | PIN_EXCLUSIVE, &Bcb, &Buffer);
    ok_bool_true(Ret, "CcPinRead");
    KeSetEvent(&Next->Pinned, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(&Next->Unpin, Executive, KernelMode, FALSE, NULL);
    if (Ret)
        CcUnpinData(Bcb);
    FsRtlExitFileSystem();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
VOID
TestNextPinner(
    _In_ PFILE_OBJECT FileObject)
{
    LARGE_INTEGER Offset = RTL_CONSTANT_LARGE_INTEGER(0LL);
    LARGE_INTEGER Timeout;
    NEXT_PINNER Next;
    PVOID Bcb, MapBcb, Again, Buffer;
    PKTHREAD Thread;
    KPRIORITY Priority;
    BOOLEAN Ret, Mapped;

    Next.FileObject = FileObject;
    KeInitializeEvent(&Next.Pinned, NotificationEvent, FALSE);
    KeInitializeEvent(&Next.Unpin, NotificationEvent, FALSE);

    Ret = CcPinRead(FileObject, &Offset, PAGE_SIZE, PIN_WAIT | PIN_EXCLUSIVE, &Bcb, &Buffer);
    ok_bool_true(Ret, "CcPinRead");
    if (!Ret)
        return;

    /* The other thread gets the BCB at the unpin, but can't run before this
       one waits */
    KeSetSystemAffinityThread(1);
    Priority = KeSetPriorityThread(KeGetCurrentThread(), HIGH_PRIORITY - 1);
    Thread = KmtStartThread(NextPinnerRoutine, &Next);
    Timeout.QuadPart = -500 * 1000 * 10LL;
    KeDelayExecutionThread(KernelMode, FALSE, &Timeout);
    ok_eq_long(KeReadStateEvent(&Next.Pinned), 0L);
    CcUnpinData(Bcb);

    Ret = CcPinRead(FileObject, &Offset, PAGE_SIZE, PIN_EXCLUSIVE, &Again, &Buffer);
    ok_bool_false(Ret, "CcPinRead during the change of the owner");
    if (Ret)
        CcUnpinData(Again);

    Mapped = CcMapData(FileObject, &Offset, PAGE_SIZE, MAP_WAIT, &MapBcb, &Buffer);
    ok_bool_true(Mapped, "CcMapData");
    ok_eq_long(KeReadStateEvent(&Next.Pinned), 0L);

    Timeout.QuadPart = -10 * 1000 * 1000 * 10LL;
    ok_eq_hex(KeWaitForSingleObject(&Next.Pinned, Executive, KernelMode, FALSE, &Timeout), STATUS_SUCCESS);
    if (Mapped)
        CcUnpinData(MapBcb);

    Ret = CcPinRead(FileObject, &Offset, PAGE_SIZE, PIN_EXCLUSIVE, &Again, &Buffer);
    ok_bool_false(Ret, "CcPinRead while the other thread is the owner");
    if (Ret)
        CcUnpinData(Again);

    KeSetPriorityThread(KeGetCurrentThread(), Priority);
    KeRevertToUserAffinityThread();
    KeSetEvent(&Next.Unpin, IO_NO_INCREMENT, FALSE);
    KmtFinishThread(Thread, NULL);

    Ret = CcPinRead(FileObject, &Offset, PAGE_SIZE, PIN_EXCLUSIVE, &Again, &Buffer);
    ok_bool_true(Ret, "CcPinRead");
    if (Ret)
        CcUnpinData(Again);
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

        Fcb->Header.AllocationSize.QuadPart = VIEW_COUNT * VACB_MAPPING_GRANULARITY;
        Fcb->Header.FileSize.QuadPart = VIEW_COUNT * VACB_MAPPING_GRANULARITY;
        Fcb->Header.ValidDataLength.QuadPart = VIEW_COUNT * VACB_MAPPING_GRANULARITY;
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
            RtlFillMemory(Buffer, Length, OLD_BYTE);
        if (IoStack->Parameters.Read.ByteOffset.QuadPart == ReadInWriteOffset)
            InterlockedIncrement(&ReadsInWrite);

        Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = Length;
    }
    else if (IoStack->MajorFunction == IRP_MJ_WRITE)
    {
        ULONG Length;
        PUCHAR Buffer;

        Length = IoStack->Parameters.Write.Length;

        if (!FlagOn(Irp->Flags, IRP_NOCACHE))
        {
            /* The user-mode part's write is the trigger for the test.  Pin
             * and unpin the way a file system does: inside a critical
             * region (BCBs are resources). */
            ok_irql(PASSIVE_LEVEL);
            FsRtlEnterFileSystem();
            TestFlushWhilePinned(IoStack->FileObject, PASSIVE_LEVEL, OLD_BYTE, NEW_BYTE);
            TestFlushWhilePinned(IoStack->FileObject, APC_LEVEL, NEW_BYTE, NEW_BYTE + 1);
            TestFlushBesidePin(IoStack->FileObject);
            TestOwnerPointer(IoStack->FileObject);
            TestNextPinner(IoStack->FileObject);
            FsRtlExitFileSystem();
            Irp->IoStatus.Information = Length;
            Status = STATUS_SUCCESS;
        }
        else
        {
            /* The volume-file paging write: write the DirtyFatMcb run to
               both FAT copies, as two I/Os, then take it off */
            Buffer = MapAndLockUserBuffer(Irp, Length);
            ok(Buffer != NULL, "Null pointer!\n");
            if (Buffer != NULL && IoStack->Parameters.Write.ByteOffset.QuadPart <= 2 * PAGE_SIZE &&
                IoStack->Parameters.Write.ByteOffset.QuadPart + Length > 2 * PAGE_SIZE)
            {
                OtherByte = Buffer[2 * PAGE_SIZE - IoStack->Parameters.Write.ByteOffset.QuadPart];
            }
            if (Buffer != NULL && IoStack->Parameters.Write.ByteOffset.QuadPart == 0)
            {
                InterlockedIncrement(&DiskWrites);
                if (SectorDirty)
                {
                    LARGE_INTEGER Pause, Offset;
                    PVOID Bcb;
                    PUCHAR Data;

                    WriteIrql = KeGetCurrentIrql();
                    Offset.QuadPart = ReadInWriteOffset;
                    if (CcMapData(IoStack->FileObject, &Offset, PAGE_SIZE, MAP_WAIT, &Bcb, (PVOID *)&Data))
                    {
                        ReadInWriteByte = Data[0];
                        CcUnpinData(Bcb);
                    }

                    Fat1Byte = Buffer[0];
                    Pause.QuadPart = -50 * 1000 * 10LL;
                    KeDelayExecutionThread(KernelMode, FALSE, &Pause);
                    Fat2Byte = Buffer[0];
                    SectorDirty = FALSE;
                }
            }
            Status = STATUS_SUCCESS;
            Irp->IoStatus.Information = Length;
        }
    }
    else if (IoStack->MajorFunction == IRP_MJ_CLEANUP)
    {
        ok_irql(PASSIVE_LEVEL);
        KeInitializeEvent(&CacheUninitEvent.Event, NotificationEvent, FALSE);
        CcUninitializeCacheMap(IoStack->FileObject, &Zero, &CacheUninitEvent);
        KeWaitForSingleObject(&CacheUninitEvent.Event, Executive, KernelMode, FALSE, NULL);
        Fcb = IoStack->FileObject->FsContext;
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
