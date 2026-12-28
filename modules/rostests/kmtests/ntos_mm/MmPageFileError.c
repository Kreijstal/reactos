/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that errors of the paging file only hurt who needs the page
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/rtlfuncs.h>

PVOID NTAPI PsGetProcessSectionBaseAddress(_In_ PEPROCESS Process);

typedef NTSTATUS NTAPI FN_MM_TEST_PAGE_OUT_PAGE(PFN_NUMBER);

static FN_MM_TEST_PAGE_OUT_PAGE *PageOutPage;

/* The file systems a paging file can be on */
static struct
{
    PCWSTR Name;
    PDRIVER_OBJECT Driver;
    PDRIVER_DISPATCH Read;
    PDRIVER_DISPATCH Write;
} FileSystems[] =
{
    { L"\\FileSystem\\fastfat" },
    { L"\\FileSystem\\vfatfs" },
    { L"\\FileSystem\\Ntfs" },
    { L"\\FileSystem\\btrfs" },
};

static PETHREAD FailThread;
static LONG FailCount;

typedef struct _PAGE_OUT
{
    PFN_NUMBER Page;
    BOOLEAN Fail;
    NTSTATUS Status;
} PAGE_OUT, *PPAGE_OUT;

static
NTSTATUS
NTAPI
FailingReadWrite(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG i;

    /* The paging file, on behalf of the test */
    if (FailThread == PsGetCurrentThread() &&
        FlagOn(Irp->Flags, IRP_PAGING_IO) &&
        FsRtlIsPagingFile(Stack->FileObject))
    {
        InterlockedIncrement(&FailCount);
        Irp->IoStatus.Status = STATUS_DEVICE_DATA_ERROR;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_DATA_ERROR;
    }

    for (i = 0; i < RTL_NUMBER_OF(FileSystems); i++)
    {
        if (FileSystems[i].Driver == DeviceObject->DriverObject)
        {
            if (Stack->MajorFunction == IRP_MJ_WRITE)
                return FileSystems[i].Write(DeviceObject, Irp);
            return FileSystems[i].Read(DeviceObject, Irp);
        }
    }

    Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

static
VOID
HookFileSystems(VOID)
{
    POBJECT_TYPE *DriverObjectType = KmtGetSystemRoutineAddress(L"IoDriverObjectType");
    UNICODE_STRING Name;
    PDRIVER_OBJECT Driver;
    ULONG i;

    if (skip(DriverObjectType != NULL, "No IoDriverObjectType\n"))
        return;

    for (i = 0; i < RTL_NUMBER_OF(FileSystems); i++)
    {
        RtlInitUnicodeString(&Name, FileSystems[i].Name);
        if (!NT_SUCCESS(ObReferenceObjectByName(&Name, OBJ_CASE_INSENSITIVE, NULL, 0, *DriverObjectType,
                                                KernelMode, NULL, (PVOID *)&Driver)))
        {
            continue;
        }
        FileSystems[i].Read = Driver->MajorFunction[IRP_MJ_READ];
        FileSystems[i].Write = Driver->MajorFunction[IRP_MJ_WRITE];
        FileSystems[i].Driver = Driver;
        KeMemoryBarrier();
        Driver->MajorFunction[IRP_MJ_READ] = FailingReadWrite;
        Driver->MajorFunction[IRP_MJ_WRITE] = FailingReadWrite;
    }
}

static
VOID
UnhookFileSystems(VOID)
{
    LARGE_INTEGER Delay;
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(FileSystems); i++)
    {
        if (FileSystems[i].Driver != NULL)
        {
            FileSystems[i].Driver->MajorFunction[IRP_MJ_READ] = FileSystems[i].Read;
            FileSystems[i].Driver->MajorFunction[IRP_MJ_WRITE] = FileSystems[i].Write;
        }
    }

    /* Let everybody out of FailingReadWrite */
    Delay.QuadPart = -500 * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);

    for (i = 0; i < RTL_NUMBER_OF(FileSystems); i++)
    {
        if (FileSystems[i].Driver != NULL)
            ObDereferenceObject(FileSystems[i].Driver);
        FileSystems[i].Driver = NULL;
    }
}

/* The balancer works in the System process */
static
VOID
NTAPI
PageOutThread(
    _In_ PVOID Context)
{
    PPAGE_OUT PageOut = Context;

    if (PageOut->Fail)
        FailThread = PsGetCurrentThread();
    PageOut->Status = PageOutPage(PageOut->Page);
    FailThread = NULL;
}

static
NTSTATUS
PageOutAddress(
    _In_ PVOID Address,
    _In_ BOOLEAN Fail)
{
    PAGE_OUT PageOut;
    PKTHREAD Thread;

    PageOut.Page = (PFN_NUMBER)(MmGetPhysicalAddress(Address).QuadPart >> PAGE_SHIFT);
    PageOut.Fail = Fail;
    PageOut.Status = STATUS_NOT_SUPPORTED;
    Thread = KmtStartThread(PageOutThread, &PageOut);
    KmtFinishThread(Thread, NULL);
    return PageOut.Status;
}

static
ULONG
CountOtherBytes(
    _In_reads_(PAGE_SIZE) volatile UCHAR *View,
    _In_ UCHAR Value)
{
    ULONG i, Bad = 0;

    for (i = 0; i < PAGE_SIZE; i++)
        Bad += (View[i] != Value);
    return Bad;
}

static
NTSTATUS
ReadByte(
    _In_ volatile UCHAR *Address,
    _Out_ PUCHAR Value)
{
    NTSTATUS Status = STATUS_SUCCESS;

    *Value = 0;
    _SEH2_TRY
    {
        *Value = *Address;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    return Status;
}

static
VOID
TestReadError(
    _In_ PUCHAR View)
{
    NTSTATUS Status;
    UCHAR Value;
    ULONG i;

    /* Only the paging file can keep that */
    RtlFillMemory(View, PAGE_SIZE, 0x5A);
    Status = PageOutAddress(View, FALSE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "The page stayed\n"))
        return;

    FailCount = 0;
    HookFileSystems();
    FailThread = PsGetCurrentThread();
    for (i = 0; i < 3; i++)
    {
        Status = ReadByte(View + i, &Value);
        ok_eq_hex(Status, STATUS_IN_PAGE_ERROR);
    }
    FailThread = NULL;
    UnhookFileSystems();
    ok_eq_long(FailCount, 3L);

    /* Nothing is lost if the disk recovers */
    Status = ReadByte(View, &Value);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
        ok_eq_ulong(CountOtherBytes(View, 0x5A), 0LU);
}

/* The page was read from the paging file before and still has its place there */
static
VOID
TestWriteError(
    _In_ PUCHAR View)
{
    NTSTATUS Status;
    ULONG i;

    for (i = 0; i < 3; i++)
    {
        RtlFillMemory(View, PAGE_SIZE, 0xA0 + i);
        FailCount = 0;
        HookFileSystems();
        Status = PageOutAddress(View, TRUE);
        UnhookFileSystems();
        ok(!NT_SUCCESS(Status), "Status = 0x%08lx\n", Status);
        ok_eq_long(FailCount, 1L);

        /* The page has to stay */
        ok_eq_ulong(CountOtherBytes(View, 0xA0 + i), 0LU);
    }

    /* And it can go as soon as the disk recovers */
    Status = PageOutAddress(View, FALSE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(CountOtherBytes(View, 0xA0 + i - 1), 0LU);
}

/* The section of kmtest.exe that all its processes share */
static
PUCHAR
FindSharedPage(VOID)
{
    PUCHAR Base = PsGetProcessSectionBaseAddress(PsGetCurrentProcess());
    PIMAGE_NT_HEADERS NtHeaders = RtlImageNtHeader(Base);
    PIMAGE_SECTION_HEADER Section;
    ULONG i;

    if (NtHeaders == NULL)
        return NULL;

    Section = IMAGE_FIRST_SECTION(NtHeaders);
    for (i = 0; i < NtHeaders->FileHeader.NumberOfSections; i++, Section++)
    {
        if (FlagOn(Section->Characteristics, IMAGE_SCN_MEM_SHARED) &&
            FlagOn(Section->Characteristics, IMAGE_SCN_MEM_WRITE) &&
            Section->Misc.VirtualSize >= PAGE_SIZE)
        {
            return Base + Section->VirtualAddress;
        }
    }
    return NULL;
}

START_TEST(MmPageFileError)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"MmTestPageOutPage");
    UNICODE_STRING FileName = RTL_CONSTANT_STRING(L"\\SystemRoot\\system32\\ntdll.dll");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    HANDLE File, Section;
    PVOID Base = NULL;
    SIZE_T ViewSize = 0;
    ULONG Length = 0;
    PVOID PageFiles;
    PUCHAR SharedPage;
    NTSTATUS Status;

    PageOutPage = (FN_MM_TEST_PAGE_OUT_PAGE *)(ULONG_PTR)MmGetSystemRoutineAddress(&Name);
    if (skip(PageOutPage != NULL, "No MmTestPageOutPage\n"))
        return;

    PageFiles = ExAllocatePoolWithTag(PagedPool, PAGE_SIZE, 'tseT');
    if (skip(PageFiles != NULL, "No memory\n"))
        return;
    Status = ZwQuerySystemInformation(SystemPageFileInformation, PageFiles, PAGE_SIZE, &Length);
    ExFreePoolWithTag(PageFiles, 'tseT');
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status) && Length != 0, "No paging file\n"))
        return;

    InitializeObjectAttributes(&ObjectAttributes, &FileName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenFile(&File, FILE_READ_DATA | SYNCHRONIZE, &ObjectAttributes, &IoStatus,
                        FILE_SHARE_READ | FILE_SHARE_DELETE, FILE_SYNCHRONOUS_IO_NONALERT);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateSection(&Section, SECTION_MAP_READ, &ObjectAttributes, NULL, PAGE_WRITECOPY, SEC_COMMIT, File);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ZwClose(File);
    if (!NT_SUCCESS(Status))
        return;
    Status = ZwMapViewOfSection(Section, ZwCurrentProcess(), &Base, 0, 0, NULL, &ViewSize, ViewUnmap, 0,
                                PAGE_WRITECOPY);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ZwClose(Section);
    if (!NT_SUCCESS(Status))
        return;

    /* The process gets a copy of the page of its own */
    TestReadError((PUCHAR)Base + PAGE_SIZE);
    TestWriteError((PUCHAR)Base + PAGE_SIZE);

    ZwUnmapViewOfSection(ZwCurrentProcess(), Base);

    SharedPage = FindSharedPage();
    if (!skip(SharedPage != NULL, "No shared section\n"))
    {
        TestReadError(SharedPage);
        TestWriteError(SharedPage);
    }
}
