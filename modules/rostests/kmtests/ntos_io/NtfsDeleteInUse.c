/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     A file cannot be deleted while a section or a view maps its data
 */

#include <kmt_test.h>
#include "NtfsKmt.h"

/*
 * Like on Windows (ntdll:file test_file_disposition_information), setting
 * the delete disposition fails with STATUS_CANNOT_DELETE while a section
 * object of the file's data exists, or a view of it is mapped after its
 * section was closed. The cache manager's own section does not count: a file
 * written through the cache can be deleted. The pages of a mapping that
 * outlived its file were written back into the clusters of the file that got
 * them next.
 */

static
VOID
SetDelete(
    _In_ HANDLE Handle,
    _In_ BOOLEAN Delete,
    _In_ NTSTATUS Expected,
    _In_ PCSTR What)
{
    FILE_DISPOSITION_INFORMATION Disposition;
    NTSTATUS Status;

    Disposition.DeleteFile = Delete;
    Status = NtfsKmtSetInfo(Handle, &Disposition, sizeof(Disposition), FileDispositionInformation);
    ok(Status == Expected, "%s: delete=%u returned 0x%lx, expected 0x%lx\n", What, Delete, Status, Expected);
}

static
NTSTATUS
CreateSection(
    _In_ HANDLE Handle,
    _Out_ PHANDLE Section)
{
    OBJECT_ATTRIBUTES ObjectAttributes;

    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    return ZwCreateSection(Section, SECTION_MAP_READ | SECTION_QUERY, &ObjectAttributes, NULL,
                           PAGE_READONLY, SEC_COMMIT, Handle);
}

static
VOID
Exists(
    _In_ PCWSTR Path,
    _In_ BOOLEAN Expected,
    _In_ PCSTR What)
{
    HANDLE Handle;
    NTSTATUS Status;

    Status = NtfsKmtOpen(&Handle, Path, FILE_READ_ATTRIBUTES, FILE_NON_DIRECTORY_FILE);
    if (NT_SUCCESS(Status))
        ZwClose(Handle);
    ok(NT_SUCCESS(Status) == Expected, "%s: open returned 0x%lx\n", What, Status);
}

START_TEST(NtfsDeleteInUse)
{
    WCHAR Root[MAX_PATH], Dir[MAX_PATH], Path[MAX_PATH];
    UCHAR Data[PAGE_SIZE];
    HANDLE Handle = NULL, Section = NULL;
    PVOID View = NULL;
    SIZE_T ViewSize;
    NTSTATUS Status;

    if (!NtfsKmtFindVolume(Root, NULL))
    {
        skip(FALSE, "No writable NTFS volume\n");
        return;
    }
    Status = NtfsKmtPrepareDirectory(Root, L"KMT_NTFS_DELETE_IN_USE", Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Dir, L"mapped.bin");
    RtlFillMemory(Data, sizeof(Data), 0x5A);

    /* An open section object */
    Status = NtfsKmtCreateFileWithData(Path, Data, sizeof(Data));
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = NtfsKmtOpen(&Handle, Path, GENERIC_READ | DELETE, FILE_NON_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = CreateSection(Handle, &Section);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        Section = NULL;
        goto Cleanup;
    }
    SetDelete(Handle, FALSE, STATUS_SUCCESS, "Section");
    SetDelete(Handle, TRUE, STATUS_CANNOT_DELETE, "Section");
    ZwClose(Section);
    Section = NULL;
    ZwClose(Handle);
    Handle = NULL;
    Exists(Path, TRUE, "Section");

    /* A view whose section was closed */
    Status = NtfsKmtOpen(&Handle, Path, GENERIC_READ | DELETE, FILE_NON_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = CreateSection(Handle, &Section);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        Section = NULL;
        goto Cleanup;
    }
    ViewSize = 0;
    Status = ZwMapViewOfSection(Section, ZwCurrentProcess(), &View, 0, 0, NULL, &ViewSize,
                                ViewUnmap, 0, PAGE_READONLY);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        View = NULL;
        goto Cleanup;
    }
    ZwClose(Section);
    Section = NULL;
    SetDelete(Handle, TRUE, STATUS_CANNOT_DELETE, "View");

    /* Gone with the view */
    ZwUnmapViewOfSection(ZwCurrentProcess(), View);
    View = NULL;
    SetDelete(Handle, TRUE, STATUS_SUCCESS, "Unmapped");
    ZwClose(Handle);
    Handle = NULL;
    Exists(Path, FALSE, "Unmapped");

    /* The cache manager's section is not in the way */
    Status = NtfsKmtCreate(&Handle, NULL, Path, GENERIC_READ | GENERIC_WRITE | DELETE,
                           FILE_ATTRIBUTE_NORMAL, 0, FILE_CREATE, FILE_NON_DIRECTORY_FILE,
                           NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        Handle = NULL;
        goto Cleanup;
    }
    Status = NtfsKmtWrite(Handle, 0, Data, sizeof(Data), NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = NtfsKmtRead(Handle, 0, Data, sizeof(Data), NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    SetDelete(Handle, TRUE, STATUS_SUCCESS, "Cached");
    ZwClose(Handle);
    Handle = NULL;
    Exists(Path, FALSE, "Cached");

Cleanup:
    if (View)
        ZwUnmapViewOfSection(ZwCurrentProcess(), View);
    if (Section)
        ZwClose(Section);
    if (Handle)
        ZwClose(Handle);
    NtfsKmtDeleteTree(Dir);
}
