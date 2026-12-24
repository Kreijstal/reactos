/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a flush and a purge of a whole mapped file reach all of its pages
 */

#include <kmt_test.h>
#include "NtfsKmt.h"

/*
 * Without a range, CcFlushCache and CcPurgeCacheSection are for all of the
 * file, whatever order its pages came into memory in.
 */

#define FILE_LENGTH     (16 * 1024 * 1024)

static const ULONG Ascending[] = { 0, 4 * 1024 * 1024, 12 * 1024 * 1024 };
static const ULONG Descending[] = { 12 * 1024 * 1024, 4 * 1024 * 1024, 0 };

static
VOID
TestOrder(
    _In_ PCWSTR Path,
    _In_reads_(3) const ULONG *Offsets)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE Handle, Section = NULL;
    PFILE_OBJECT FileObject = NULL;
    IO_STATUS_BLOCK IoStatus;
    PUCHAR View = NULL;
    SIZE_T ViewSize = 0;
    LARGE_INTEGER Size;
    NTSTATUS Status;
    BOOLEAN Purged;
    ULONG i;

    trace("First page written at %lu MB\n", Offsets[0] / (1024 * 1024));
    NtfsKmtDelete(Path);
    Status = NtfsKmtCreate(&Handle, NULL, Path, GENERIC_READ | GENERIC_WRITE | DELETE,
                           FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_NO_INTERMEDIATE_BUFFERING, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    Status = ObReferenceObjectByHandle(Handle, 0, *IoFileObjectType, KernelMode, (PVOID *)&FileObject, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Size.QuadPart = FILE_LENGTH;
    Status = ZwCreateSection(&Section, SECTION_MAP_READ | SECTION_MAP_WRITE, &ObjectAttributes, &Size,
                             PAGE_READWRITE, SEC_COMMIT, Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = ZwMapViewOfSection(Section, ZwCurrentProcess(), (PVOID *)&View, 0, 0, NULL, &ViewSize, ViewUnmap, 0,
                                PAGE_READWRITE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    for (i = 0; i < 3; i++)
        View[Offsets[i]] = 0x55;
    ZwUnmapViewOfSection(ZwCurrentProcess(), View);
    ZwClose(Section);
    Section = NULL;

    ok(FileObject->SectionObjectPointer->DataSectionObject != NULL, "The pages are gone already\n");
    RtlZeroMemory(&IoStatus, sizeof(IoStatus));
    CcFlushCache(FileObject->SectionObjectPointer, NULL, 0, &IoStatus);
    ok_eq_hex(IoStatus.Status, STATUS_SUCCESS);
    ok_eq_ulongptr(IoStatus.Information, 3 * PAGE_SIZE);

    /* The section is kept by its pages only */
    Purged = CcPurgeCacheSection(FileObject->SectionObjectPointer, NULL, 0, FALSE);
    ok_bool_true(Purged, "CcPurgeCacheSection returned");
    ok_eq_pointer(FileObject->SectionObjectPointer->DataSectionObject, NULL);

Cleanup:
    if (Section)
        ZwClose(Section);
    if (FileObject)
        ObDereferenceObject(FileObject);
    ZwClose(Handle);
    NtfsKmtDelete(Path);
}

START_TEST(NtfsFlushOrder)
{
    WCHAR Root[MAX_PATH], Path[MAX_PATH];

    if (!NtfsKmtFindVolume(Root, NULL))
        return;
    NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Root, L"KMT_NTFS_FLUSHORDER.bin");
    TestOrder(Path, Ascending);
    TestOrder(Path, Descending);
}
