/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a page that is locked for I/O is not paged out
 */

#include <kmt_test.h>

typedef NTSTATUS NTAPI FN_MM_TEST_PAGE_OUT_PAGE(PFN_NUMBER);

static FN_MM_TEST_PAGE_OUT_PAGE *PageOutPage;

typedef struct _PAGE_OUT
{
    PFN_NUMBER Page;
    NTSTATUS Status;
} PAGE_OUT, *PPAGE_OUT;

/* The balancer works in the System process */
static
VOID
NTAPI
PageOutThread(
    _In_ PVOID Context)
{
    PPAGE_OUT PageOut = Context;

    PageOut->Status = PageOutPage(PageOut->Page);
}

static
NTSTATUS
TryPageOut(
    _In_ PFN_NUMBER Page)
{
    PAGE_OUT PageOut = { Page, STATUS_NOT_SUPPORTED };
    PKTHREAD Thread = KmtStartThread(PageOutThread, &PageOut);

    KmtFinishThread(Thread, NULL);
    return PageOut.Status;
}

static
PFN_NUMBER
PageOfAddress(
    _In_ PVOID Address)
{
    return (PFN_NUMBER)(MmGetPhysicalAddress(Address).QuadPart >> PAGE_SHIFT);
}

static
SIZE_T
CountBytes(
    _In_reads_bytes_(PAGE_SIZE) volatile UCHAR *Buffer,
    _In_ UCHAR Value)
{
    SIZE_T i, Count = 0;

    for (i = 0; i < PAGE_SIZE; i++)
        Count += (Buffer[i] == Value);
    return Count;
}

/* Private: the process has its own copy of the page of the file */
static
VOID
TestLockedPage(
    _In_ volatile UCHAR *View,
    _In_ BOOLEAN Private)
{
    PMDL Mdl;
    PUCHAR Device;
    PFN_NUMBER Page;
    UCHAR First;
    SIZE_T Same;
    NTSTATUS Status = STATUS_SUCCESS;

    First = View[0];
    if (Private)
        RtlFillMemory((PVOID)View, PAGE_SIZE, 0xAA);
    Same = CountBytes(View, First);

    Mdl = IoAllocateMdl((PVOID)View, PAGE_SIZE, FALSE, FALSE, NULL);
    if (skip(Mdl != NULL, "No MDL\n"))
        return;
    _SEH2_TRY
    {
        MmProbeAndLockPages(Mdl, KernelMode, Private ? IoWriteAccess : IoReadAccess);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        IoFreeMdl(Mdl);
        return;
    }
    Page = MmGetMdlPfnArray(Mdl)[0];
    ok_eq_ulongptr(PageOfAddress((PVOID)View), Page);

    Status = TryPageOut(Page);
    ok(!NT_SUCCESS(Status), "A locked page was paged out (0x%08lx)\n", Status);

    if (Private)
    {
        /* The device writes to the page after that */
        Device = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
        if (!skip(Device != NULL, "No system address\n"))
        {
            RtlFillMemory(Device, PAGE_SIZE, 0x55);
            Same = CountBytes(View, 0x55);
            ok(Same == PAGE_SIZE, "Only %Iu bytes of the device arrived\n", Same);
        }
    }
    else
    {
        ok_eq_size(CountBytes(View, First), Same);
    }
    ok_eq_ulongptr(PageOfAddress((PVOID)View), Page);

    MmUnlockPages(Mdl);
    IoFreeMdl(Mdl);

    if (Private)
    {
        /* Unlocked, it goes to the page file with what the device wrote */
        Status = TryPageOut(Page);
        trace("Unlocked: 0x%08lx\n", Status);
        ok_eq_size(CountBytes(View, 0x55), (SIZE_T)PAGE_SIZE);
    }
}

START_TEST(MmPageOutLocked)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"MmTestPageOutPage");
    UNICODE_STRING FileName = RTL_CONSTANT_STRING(L"\\SystemRoot\\system32\\ntdll.dll");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    HANDLE File, Section;
    PVOID Base = NULL;
    SIZE_T ViewSize = 0;
    NTSTATUS Status;

    PageOutPage = (FN_MM_TEST_PAGE_OUT_PAGE *)(ULONG_PTR)MmGetSystemRoutineAddress(&Name);
    if (skip(PageOutPage != NULL, "No MmTestPageOutPage\n"))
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

    TestLockedPage((PUCHAR)Base + PAGE_SIZE, TRUE);
    TestLockedPage((PUCHAR)Base + 2 * PAGE_SIZE, FALSE);

    ZwUnmapViewOfSection(ZwCurrentProcess(), Base);
}
