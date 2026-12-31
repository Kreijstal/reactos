/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a page that is locked for I/O is not paged out, and stays when its view goes away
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

/* A page without access is still mapped, so it can be paged out like others */
static
VOID
TestHiddenPage(
    _In_ volatile UCHAR *View,
    _In_ BOOLEAN Private)
{
    PVOID Base = (PVOID)View;
    SIZE_T Size = PAGE_SIZE, Same;
    PFN_NUMBER Page;
    ULONG OldProtect;
    UCHAR First;
    NTSTATUS Status;

    if (Private)
        RtlFillMemory((PVOID)View, PAGE_SIZE, 0xAA);
    First = View[0];
    Same = CountBytes(View, First);
    Page = PageOfAddress((PVOID)View);

    Status = ZwProtectVirtualMemory(ZwCurrentProcess(), &Base, &Size, PAGE_NOACCESS, &OldProtect);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = TryPageOut(Page);
    trace("Without access: 0x%08lx\n", Status);
    Status = ZwProtectVirtualMemory(ZwCurrentProcess(), &Base, &Size, PAGE_READONLY, &OldProtect);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_hex(OldProtect, PAGE_NOACCESS);
    ok_eq_size(CountBytes(View, First), Same);
}

typedef enum _VIEW_TYPE
{
    ViewData,           /* a page of the file */
    ViewDataPrivate,    /* the copy of the process */
    ViewImage,
    ViewImagePrivate,
    ViewPageFile,       /* a section without a file */
    ViewMemory,         /* no section at all */
    ViewMax
} VIEW_TYPE;

/* A program can unmap a view, or exit, while a device still works on one of
 * its pages. The page is the device's until it is unlocked. */
static
VOID
TestUnmapLocked(
    _In_ HANDLE File,
    _In_ VIEW_TYPE Type)
{
    static const PCSTR Names[ViewMax] = { "data", "private data", "image", "private image", "page file", "memory" };
    BOOLEAN Image = (Type == ViewImage || Type == ViewImagePrivate);
    BOOLEAN Write = (Type != ViewData && Type != ViewImage);
    OBJECT_ATTRIBUTES ObjectAttributes;
    LARGE_INTEGER MaximumSize;
    HANDLE Section;
    PVOID Base = NULL, ProtectBase;
    SIZE_T ViewSize = 0, Same;
    ULONG OldProtect;
    PUCHAR View, Device;
    PMDL Mdl;
    NTSTATUS Status;

    trace("Unmap with a locked page: %s\n", Names[Type]);
    if (Type == ViewMemory)
    {
        ViewSize = 4 * PAGE_SIZE;
        Status = ZwAllocateVirtualMemory(ZwCurrentProcess(), &Base, 0, &ViewSize, MEM_COMMIT | MEM_RESERVE,
                                         PAGE_READWRITE);
    }
    else
    {
        InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        MaximumSize.QuadPart = 4 * PAGE_SIZE;
        if (Type == ViewPageFile)
            Status = ZwCreateSection(&Section, SECTION_ALL_ACCESS, &ObjectAttributes, &MaximumSize, PAGE_READWRITE,
                                     SEC_COMMIT, NULL);
        else
            Status = ZwCreateSection(&Section, SECTION_MAP_READ | SECTION_MAP_EXECUTE, &ObjectAttributes, NULL,
                                     Image ? PAGE_EXECUTE : PAGE_WRITECOPY, Image ? SEC_IMAGE : SEC_COMMIT, File);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            return;
        Status = ZwMapViewOfSection(Section, ZwCurrentProcess(), &Base, 0, 0, NULL, &ViewSize, ViewUnmap, 0,
                                    Image ? PAGE_EXECUTE_READ : Type == ViewPageFile ? PAGE_READWRITE : PAGE_WRITECOPY);
        ZwClose(Section);
    }
    ok(NT_SUCCESS(Status), "%s: 0x%08lx\n", Names[Type], Status);
    if (!NT_SUCCESS(Status))
        return;

    View = (PUCHAR)Base + PAGE_SIZE;
    if (Type == ViewImagePrivate)
    {
        ProtectBase = View;
        ViewSize = PAGE_SIZE;
        Status = ZwProtectVirtualMemory(ZwCurrentProcess(), &ProtectBase, &ViewSize, PAGE_EXECUTE_WRITECOPY,
                                        &OldProtect);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }
    Mdl = NT_SUCCESS(Status) ? IoAllocateMdl(View, PAGE_SIZE, FALSE, FALSE, NULL) : NULL;
    if (!skip(Mdl != NULL, "No MDL\n"))
    {
        Status = STATUS_SUCCESS;
        _SEH2_TRY
        {
            if (Write)
                RtlFillMemory(View, PAGE_SIZE, 0xAA);
            MmProbeAndLockPages(Mdl, KernelMode, Write ? IoWriteAccess : IoReadAccess);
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
            Mdl = NULL;
        }
    }

    if (Type == ViewMemory)
    {
        ViewSize = 0;
        Status = ZwFreeVirtualMemory(ZwCurrentProcess(), &Base, &ViewSize, MEM_RELEASE);
    }
    else
    {
        Status = ZwUnmapViewOfSection(ZwCurrentProcess(), Base);
    }
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (Mdl == NULL)
        return;

    Device = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
    if (!skip(Device != NULL, "No system address\n") && Write)
    {
        Same = CountBytes(Device, 0xAA);
        ok(Same == PAGE_SIZE, "%s: only %Iu bytes left\n", Names[Type], Same);
        RtlFillMemory(Device, PAGE_SIZE, 0x55);
    }
    MmUnlockPages(Mdl);
    IoFreeMdl(Mdl);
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
    VIEW_TYPE Type;
    NTSTATUS Status;

    PageOutPage = (FN_MM_TEST_PAGE_OUT_PAGE *)(ULONG_PTR)MmGetSystemRoutineAddress(&Name);
    if (skip(PageOutPage != NULL, "No MmTestPageOutPage\n"))
        return;

    InitializeObjectAttributes(&ObjectAttributes, &FileName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenFile(&File, FILE_READ_DATA | FILE_EXECUTE | SYNCHRONIZE, &ObjectAttributes, &IoStatus,
                        FILE_SHARE_READ | FILE_SHARE_DELETE, FILE_SYNCHRONOUS_IO_NONALERT);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateSection(&Section, SECTION_MAP_READ, &ObjectAttributes, NULL, PAGE_WRITECOPY, SEC_COMMIT, File);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        ZwClose(File);
        return;
    }
    Status = ZwMapViewOfSection(Section, ZwCurrentProcess(), &Base, 0, 0, NULL, &ViewSize, ViewUnmap, 0,
                                PAGE_WRITECOPY);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ZwClose(Section);
    if (!NT_SUCCESS(Status))
    {
        ZwClose(File);
        return;
    }

    TestLockedPage((PUCHAR)Base + PAGE_SIZE, TRUE);
    TestLockedPage((PUCHAR)Base + 2 * PAGE_SIZE, FALSE);
    TestHiddenPage((PUCHAR)Base + 3 * PAGE_SIZE, TRUE);
    TestHiddenPage((PUCHAR)Base + 4 * PAGE_SIZE, FALSE);

    ZwUnmapViewOfSection(ZwCurrentProcess(), Base);

    for (Type = 0; Type < ViewMax; Type++)
        TestUnmapLocked(File, Type);
    ZwClose(File);
}
