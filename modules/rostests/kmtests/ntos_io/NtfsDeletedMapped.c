/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     A deleted file's mapped pages must not reach the file that reuses its record
 */

#include <kmt_test.h>
#include "NtfsKmt.h"

/*
 * A view of a file can outlive the file: a section created on a handle whose
 * file is then deleted keeps its pages, and its dirty pages are still written
 * back through the deleted file's file object once the view is flushed or goes.
 * By then the file's MFT record is free and may already hold another file. The
 * write-back must not land in that file, which is what Chromium's mapped
 * BrowserMetrics .pma did to a DLL copied after it was deleted: the DLL's first
 * 180 clusters held the histogram data at the very offsets of the .pma.
 *
 * The test dirties a view of a file, deletes the file, creates files until one
 * takes the freed record and fills it, then unmaps the view and flushes the
 * deleted file's section, as the modified page writer would. The new file
 * must read back what was written to it.
 */

#define FILE_PAGES      64
#define FILE_BYTES      (FILE_PAGES * PAGE_SIZE)
#define MAX_CANDIDATES  64
#define SEED_NEW        0x5EED0B
#define VIEW_MARKER(Page) (0xDE1E7EDu ^ (ULONG)(Page))

START_TEST(NtfsDeletedMapped)
{
    WCHAR Root[MAX_PATH], Dir[MAX_PATH], OldPath[MAX_PATH], NewPath[MAX_PATH];
    HANDLE Old = NULL, New = NULL, Section = NULL;
    HANDLE Candidates[MAX_CANDIDATES];
    PFILE_OBJECT OldFileObject = NULL;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    FILE_DISPOSITION_INFORMATION Disposition = { TRUE };
    PUCHAR Buffer = NULL, View = NULL;
    SIZE_T ViewSize = 0, Bad;
    ULONGLONG OldId, NewId = 0;
    ULONG Page, Count = 0, i;
    ULONG_PTR Done;
    NTSTATUS Status;

    RtlZeroMemory(Candidates, sizeof(Candidates));
    if (!NtfsKmtFindVolume(Root, NULL))
        return;
    Status = NtfsKmtPrepareDirectory(Root, L"KMT_NTFS_DELETED_MAPPED", Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    NtfsKmtJoin(OldPath, RTL_NUMBER_OF(OldPath), Dir, L"old.bin");

    Buffer = NtfsKmtAlloc(FILE_BYTES);
    ok(Buffer != NULL, "Out of memory\n");
    if (Buffer == NULL)
        goto Cleanup;

    /* The file to be deleted, with real clusters and valid data */
    Status = NtfsKmtCreate(&Old, NULL, OldPath, GENERIC_READ | GENERIC_WRITE | DELETE,
                           FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           FILE_CREATE, FILE_NON_DIRECTORY_FILE, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    RtlFillMemory(Buffer, FILE_BYTES, 0x0D);
    Status = NtfsKmtWrite(Old, 0, Buffer, FILE_BYTES, &Done);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = NtfsKmtFlush(Old);
    ok_eq_hex(Status, STATUS_SUCCESS);
    OldId = NtfsKmtQueryFileId(Old);
    ok(OldId != 0, "No file ID\n");

    /* Delete it with the handle, then map it through that handle */
    Status = NtfsKmtSetInfo(Old, &Disposition, sizeof(Disposition), FileDispositionInformation);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateSection(&Section, SECTION_MAP_READ | SECTION_MAP_WRITE | SECTION_QUERY,
                             &ObjectAttributes, NULL, PAGE_READWRITE, SEC_COMMIT, Old);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        Section = NULL;
        goto Cleanup;
    }
    Status = ZwMapViewOfSection(Section, ZwCurrentProcess(), (PVOID *)&View, 0, 0, NULL,
                                &ViewSize, ViewUnmap, 0, PAGE_READWRITE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        View = NULL;
        goto Cleanup;
    }
    ok(ViewSize >= FILE_BYTES, "View is %Iu bytes\n", ViewSize);

    /* Dirty every page */
    KmtStartSeh()
        for (Page = 0; Page < FILE_PAGES; Page++)
            *(volatile ULONG *)(View + Page * PAGE_SIZE) = VIEW_MARKER(Page);
    KmtEndSeh(STATUS_SUCCESS);

    /* The section keeps the file object, as Mm does to write its pages back */
    Status = ObReferenceObjectByHandle(Old, 0, *IoFileObjectType, KernelMode,
                                       (PVOID *)&OldFileObject, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        OldFileObject = NULL;
        goto Cleanup;
    }

    /* The last handle goes: the file is deleted and its record freed */
    ZwClose(Old);
    Old = NULL;
    Status = NtfsKmtOpen(&Old, OldPath, GENERIC_READ, FILE_NON_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_OBJECT_NAME_NOT_FOUND);
    if (NT_SUCCESS(Status))
    {
        ZwClose(Old);
        Old = NULL;
        goto Cleanup;
    }
    Old = NULL;

    /* Create files until one takes the freed record. Keep the others open,
     * so that each new one has to take another record. */
    for (i = 0; i < MAX_CANDIDATES; i++)
    {
        WCHAR Name[32];

        RtlStringCchPrintfW(Name, RTL_NUMBER_OF(Name), L"new%02lu.bin", i);
        NtfsKmtJoin(NewPath, RTL_NUMBER_OF(NewPath), Dir, Name);
        Status = NtfsKmtCreate(&Candidates[i], NULL, NewPath, GENERIC_READ | GENERIC_WRITE | DELETE,
                               FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               FILE_CREATE, FILE_NON_DIRECTORY_FILE, NULL, 0, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
        {
            Candidates[i] = NULL;
            break;
        }
        Count = i + 1;
        NewId = NtfsKmtQueryFileId(Candidates[i]);
        if ((NewId & 0xFFFFFFFFFFFFULL) == (OldId & 0xFFFFFFFFFFFFULL))
        {
            New = Candidates[i];
            Candidates[i] = NULL;
            break;
        }
    }
    ok(New != NULL, "None of %lu new files took the deleted file's record %I64u\n",
       Count, OldId & 0xFFFFFFFFFFFFULL);
    if (New == NULL)
        goto Cleanup;
    ok(NewId != OldId, "The reused record kept its sequence number (%I64x)\n", NewId);
    trace("Record %I64u reused by %S, file ID %I64x -> %I64x\n",
          OldId & 0xFFFFFFFFFFFFULL, NewPath, OldId, NewId);

    NtfsKmtFillPattern(Buffer, FILE_BYTES, SEED_NEW, 0);
    Status = NtfsKmtWrite(New, 0, Buffer, FILE_BYTES, &Done);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = NtfsKmtFlush(New);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ZwClose(New);
    New = NULL;

    /* Now the deleted file's pages are written back: the view goes, which
     * leaves them dirty in the section, and the section is flushed */
    KmtStartSeh()
        for (Page = 0, Bad = 0; Page < FILE_PAGES; Page++)
            if (*(volatile ULONG *)(View + Page * PAGE_SIZE) != VIEW_MARKER(Page))
                Bad++;
    KmtEndSeh(STATUS_SUCCESS);
    ok(Bad == 0, "%Iu of %u pages of the view lost their change\n", Bad, FILE_PAGES);
    Status = ZwUnmapViewOfSection(ZwCurrentProcess(), View);
    ok_eq_hex(Status, STATUS_SUCCESS);
    View = NULL;
    RtlZeroMemory(&IoStatus, sizeof(IoStatus));
    CcFlushCache(OldFileObject->SectionObjectPointer, NULL, 0, &IoStatus);
    ok_eq_hex(IoStatus.Status, STATUS_SUCCESS);
    ZwClose(Section);
    Section = NULL;
    ObDereferenceObject(OldFileObject);
    OldFileObject = NULL;

    /* The new file still holds what was written to it, on disk too */
    Status = NtfsKmtOpen(&New, NewPath, GENERIC_READ,
                         FILE_NON_DIRECTORY_FILE | FILE_NO_INTERMEDIATE_BUFFERING);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        New = NULL;
        goto Cleanup;
    }
    RtlZeroMemory(Buffer, FILE_BYTES);
    Status = NtfsKmtRead(New, 0, Buffer, FILE_BYTES, &Done);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Done, FILE_BYTES);
    Bad = NtfsKmtCheckPattern(Buffer, FILE_BYTES, SEED_NEW, 0);
    ok(Bad == (SIZE_T)-1, "The new file differs at offset 0x%Ix (%02x %02x %02x %02x): the deleted file's view was written into it\n",
       Bad, Bad != (SIZE_T)-1 ? Buffer[Bad] : 0, Bad != (SIZE_T)-1 ? Buffer[Bad + 1] : 0,
       Bad != (SIZE_T)-1 ? Buffer[Bad + 2] : 0, Bad != (SIZE_T)-1 ? Buffer[Bad + 3] : 0);

Cleanup:
    if (View)
        ZwUnmapViewOfSection(ZwCurrentProcess(), View);
    if (Section)
        ZwClose(Section);
    if (OldFileObject)
        ObDereferenceObject(OldFileObject);
    if (Old)
        ZwClose(Old);
    if (New)
        ZwClose(New);
    for (i = 0; i < MAX_CANDIDATES; i++)
        if (Candidates[i])
            ZwClose(Candidates[i]);
    NtfsKmtFree(Buffer);
    NtfsKmtDeleteTree(Dir);
}
