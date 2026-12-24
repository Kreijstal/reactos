/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that the pages of a deleted file go with its last view
 */

#include <kmt_test.h>
#include "NtfsKmt.h"

/*
 * The last handle deletes the file while a view of it is still there. The
 * data stays for the view. Once that is gone too nobody can get at the pages
 * any more, so they must not keep taking up memory.
 */

#define FILE_LENGTH     (64 * 1024 * 1024)
#define FILE_PAGES      (FILE_LENGTH / PAGE_SIZE)

static
LONG
AvailablePages(VOID)
{
    PSYSTEM_PERFORMANCE_INFORMATION Info;
    ULONG Length = PAGE_SIZE;
    LONG Pages = 0;
    NTSTATUS Status;

    Info = ExAllocatePoolWithTag(NonPagedPool, Length, 'vDtN');
    if (Info == NULL)
        return 0;
    RtlZeroMemory(Info, Length);
    Status = ZwQuerySystemInformation(SystemPerformanceInformation, Info, Length, &Length);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
        Pages = (LONG)Info->AvailablePages;
    ExFreePoolWithTag(Info, 'vDtN');
    return Pages;
}

static
VOID
TestView(
    _In_ PCWSTR Path,
    _In_ BOOLEAN CloseSectionFirst)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE Handle, Section = NULL;
    PUCHAR View = NULL;
    SIZE_T ViewSize = 0;
    LARGE_INTEGER Size, Delay;
    ULONG i, Bad = 0;
    LONG Before, Mapped, After = 0;
    NTSTATUS Status;

    trace("The section goes %s the view\n", CloseSectionFirst ? "before" : "after");
    NtfsKmtDelete(Path);
    Status = NtfsKmtCreate(&Handle, NULL, Path, GENERIC_READ | GENERIC_WRITE | DELETE,
                           FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_DELETE_ON_CLOSE, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Size.QuadPart = FILE_LENGTH;
    Status = ZwCreateSection(&Section, SECTION_MAP_READ | SECTION_MAP_WRITE, &ObjectAttributes, &Size,
                             PAGE_READWRITE, SEC_COMMIT, Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        ZwClose(Handle);
        return;
    }
    Status = ZwMapViewOfSection(Section, ZwCurrentProcess(), (PVOID *)&View, 0, 0, NULL, &ViewSize, ViewUnmap, 0,
                                PAGE_READWRITE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        ZwClose(Section);
        ZwClose(Handle);
        return;
    }

    Before = AvailablePages();
    for (i = 0; i < FILE_PAGES; i++)
        *(PULONG)(View + i * PAGE_SIZE) = i + 1;

    if (CloseSectionFirst)
        ZwClose(Section);
    ZwClose(Handle);

    /* The file is gone, its data is not */
    for (i = 0; i < FILE_PAGES; i++)
        Bad += (*(PULONG)(View + i * PAGE_SIZE) != i + 1);
    ok_eq_ulong(Bad, 0UL);
    Mapped = AvailablePages();

    Status = ZwUnmapViewOfSection(ZwCurrentProcess(), View);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!CloseSectionFirst)
        ZwClose(Section);

    /* Something else may use a few pages meanwhile */
    Delay.QuadPart = -100 * 1000 * 10;
    for (i = 0; i < 100; i++)
    {
        After = AvailablePages();
        if (After - Mapped > FILE_PAGES * 3 / 4)
            break;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    trace("Available pages: %ld before, %ld with the view, %ld after %lu ms\n", Before, Mapped, After, i * 100);
    if (!skip(Before - Mapped > FILE_PAGES * 3 / 4, "The pages did not stay in memory\n"))
        ok(After - Mapped > FILE_PAGES * 3 / 4, "Only %ld of %d pages are back\n", After - Mapped, FILE_PAGES);
}

START_TEST(NtfsDeletedView)
{
    WCHAR Root[MAX_PATH], Path[MAX_PATH];

    if (!NtfsKmtFindVolume(Root, NULL))
        return;
    NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Root, L"KMT_NTFS_DELETEDVIEW.bin");
    TestView(Path, TRUE);
    TestView(Path, FALSE);
}
