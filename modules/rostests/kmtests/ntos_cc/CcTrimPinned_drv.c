/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test driver: memory pressure does not write a page of a
 *              metadata stream while a BCB in it is pinned
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * The volume file is modelled as in CcFlushPinned: a dirty flag stands for the
 * run of page 0 in fastfat's DirtyFatMcb, and the paging write copies byte 0
 * to two "FAT copies" only while the flag is set, then clears it. A write
 * between "add to DirtyFatMcb" and "change the entry" loses the change.
 *
 * Here the memory manager is what may write the page at that moment: its page
 * writer, and the cache trimming it asks for when free pages are short. It must
 * leave the page alone until it is unpinned. On Windows the page writer never
 * writes a metadata stream (MmDisableModifiedWriteOfSection), and the lazy
 * writer skips pinned BCBs.
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

#define OLD_BYTE   0xBA
#define FIRST_BYTE 0x11
#define NEW_BYTE   0x5A

#define BLOCK_SIZE (256 * 1024)
#define MAX_BLOCKS 32768

typedef struct _TEST_FCB
{
    FSRTL_ADVANCED_FCB_HEADER Header;
    SECTION_OBJECT_POINTERS SectionObjectPointers;
    FAST_MUTEX HeaderMutex;
} TEST_FCB, *PTEST_FCB;

static KMT_IRP_HANDLER TestIrpHandler;
static FAST_IO_DISPATCH TestFastIoDispatch;

/* A test hook of the ReactOS kernel: the page writer picks one page */
typedef LONG (NTAPI *PMM_TEST_PAGE_OUT)(PVOID DataSectionObject, LONGLONG Offset);
static PMM_TEST_PAGE_OUT PageOutSegmentOffset;

/* The "DirtyFatMcb" run of page 0 and the two FAT copies on "disk" */
static volatile BOOLEAN SectorDirty = FALSE;
static UCHAR Fat1Byte = OLD_BYTE;
static UCHAR Fat2Byte = OLD_BYTE;
static volatile LONG DiskWrites = 0;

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
    UNICODE_STRING PageOutName = RTL_CONSTANT_STRING(L"MmTestPageOutSegmentOffset");

    PAGED_CODE();

    UNREFERENCED_PARAMETER(RegistryPath);

    PageOutSegmentOffset = (PMM_TEST_PAGE_OUT)MmGetSystemRoutineAddress(&PageOutName);

    *DeviceName = L"CcTrimPinned";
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

/* The page writer picks page 0 */
static
VOID
NTAPI
PageOutRoutine(
    _In_ PVOID Context)
{
    PTEST_FCB Fcb = Context;

    PageOutSegmentOffset(Fcb->SectionObjectPointers.DataSectionObject, 0);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
SIZE_T
AvailablePages(VOID)
{
    /* Large enough for every version */
    static union
    {
        SYSTEM_PERFORMANCE_INFORMATION Info;
        UCHAR Bytes[1024];
    } Performance;
    ULONG Length;
    NTSTATUS Status;

    Status = ZwQuerySystemInformation(SystemPerformanceInformation, &Performance,
                                      sizeof(Performance.Info), &Length);
    ok_eq_hex(Status, STATUS_SUCCESS);
    return NT_SUCCESS(Status) ? Performance.Info.AvailablePages : 0;
}

/* Keep free pages short until the page is written, for ten seconds at most:
 * the memory manager looks every two */
static
VOID
CauseMemoryPressure(
    _In_ LONG WritesBefore)
{
    PHYSICAL_ADDRESS Highest;
    SYSTEM_BASIC_INFORMATION Basic;
    LARGE_INTEGER Pause;
    PVOID *Blocks;
    ULONG Count = 0, Contiguous = 0, Round;
    SIZE_T Target, Available, Lowest = MAXULONG;
    NTSTATUS Status;

    Status = ZwQuerySystemInformation(SystemBasicInformation, &Basic, sizeof(Basic), NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    /* The balancer works towards an eighth of the memory, up to 1 GB */
    Target = min(max(Basic.NumberOfPhysicalPages / 8, 4096), 262144) * 5 / 8;

    Blocks = ExAllocatePoolWithTag(NonPagedPool, MAX_BLOCKS * sizeof(PVOID), 'PtcC');
    ok(Blocks != NULL, "No memory for the block list\n");
    if (!Blocks)
        return;

    /* Contiguous memory comes from the free lists only, pool also from the
     * standby list. MmAllocatePagesForMdl leaves more pages free. */
    Highest.QuadPart = -1LL;
    Pause.QuadPart = -50 * 1000 * 10LL;
    for (Round = 0; Round < 200 && DiskWrites == WritesBefore; Round++)
    {
        while ((Available = AvailablePages()) > Target && Count < MAX_BLOCKS)
        {
            if (Count == Contiguous)
                Blocks[Count] = MmAllocateContiguousMemory(BLOCK_SIZE, Highest);
            if (Count == Contiguous && Blocks[Count])
            {
                Contiguous++;
            }
            else
            {
                Blocks[Count] = ExAllocatePoolWithTag(NonPagedPool, BLOCK_SIZE, 'PtcC');
                if (!Blocks[Count])
                    break;
            }
            Count++;
        }
        Lowest = min(Lowest, Available);
        KeDelayExecutionThread(KernelMode, FALSE, &Pause);
    }
    trace("%lu blocks (%lu contiguous), down to %lu pages available, target %lu, round %lu\n",
          Count, Contiguous, (ULONG)Lowest, (ULONG)Target, Round);
    ok(Lowest <= Target + BLOCK_SIZE / PAGE_SIZE, "No memory pressure\n");

    while (Count--)
    {
        if (Count < Contiguous)
            MmFreeContiguousMemory(Blocks[Count]);
        else
            ExFreePoolWithTag(Blocks[Count], 'PtcC');
    }
    ExFreePoolWithTag(Blocks, 'PtcC');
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
TestWhilePinned(
    _In_ PFILE_OBJECT FileObject,
    _In_ BOOLEAN Pressure)
{
    PTEST_FCB Fcb = FileObject->FsContext;
    IO_STATUS_BLOCK IoStatus;
    PKTHREAD Thread;
    PVOID Bcb;
    PUCHAR Buffer;
    LONG WritesBefore;
    UCHAR NewByte = Pressure ? NEW_BYTE + 1 : NEW_BYTE;

    /* An earlier change leaves the page dirty */
    if (!PinForChange(FileObject, &Bcb, &Buffer))
        return;
    Buffer[1] = FIRST_BYTE;
    CcUnpinData(Bcb);

    /* The next change: pinned, in the DirtyFatMcb, not made yet */
    if (!PinForChange(FileObject, &Bcb, &Buffer))
        return;
    WritesBefore = DiskWrites;

    if (Pressure)
    {
        CauseMemoryPressure(WritesBefore);
    }
    else
    {
        Thread = KmtStartThread(PageOutRoutine, Fcb);
        KmtFinishThread(Thread, NULL);
    }
    ok(DiskWrites == WritesBefore, "The page was written while a BCB in it was pinned\n");

    Buffer[0] = NewByte;
    CcUnpinData(Bcb);

    /* Write back what is still dirty */
    CcFlushCache(&Fcb->SectionObjectPointers, NULL, 0, &IoStatus);
    ok_eq_hex(IoStatus.Status, STATUS_SUCCESS);

    ok(!SectorDirty, "The DirtyFatMcb run was never written\n");
    ok(Fat1Byte == NewByte, "First FAT copy has 0x%x, expected 0x%x: the change was lost\n",
       Fat1Byte, NewByte);
    ok(Fat2Byte == NewByte, "Second FAT copy has 0x%x, expected 0x%x: the change was lost\n",
       Fat2Byte, NewByte);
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

        Fcb = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Fcb), 'PtcC');
        RtlZeroMemory(Fcb, sizeof(*Fcb));
        ExInitializeFastMutex(&Fcb->HeaderMutex);
        FsRtlSetupAdvancedHeader(&Fcb->Header, &Fcb->HeaderMutex);

        Fcb->Header.AllocationSize.QuadPart = PAGE_SIZE;
        Fcb->Header.FileSize.QuadPart = PAGE_SIZE;
        Fcb->Header.ValidDataLength.QuadPart = PAGE_SIZE;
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
            if (!skip(PageOutSegmentOffset != NULL, "No MmTestPageOutSegmentOffset\n"))
                TestWhilePinned(IoStack->FileObject, FALSE);
            TestWhilePinned(IoStack->FileObject, TRUE);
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
            if (Buffer != NULL && IoStack->Parameters.Write.ByteOffset.QuadPart == 0)
            {
                InterlockedIncrement(&DiskWrites);
                if (SectorDirty)
                {
                    LARGE_INTEGER Pause;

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
        ExFreePoolWithTag(Fcb, 'PtcC');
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
