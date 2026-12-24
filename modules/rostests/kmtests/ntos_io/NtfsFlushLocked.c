/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the flush of a mapped file while a device writes to one of its pages
 */

#include <kmt_test.h>
#include "NtfsKmt.h"

/*
 * A read into a view of a file locks the page, and the device writes to it at
 * any time until it is unlocked. A flush in between writes what is there by
 * then; it must not take the page for clean, or the rest is lost when the
 * page leaves memory.
 */

typedef LONG NTAPI FN_MM_TEST_PAGE_OUT_SEGMENT_OFFSET(PVOID, LONGLONG);

#define FILE_LENGTH     (4 * PAGE_SIZE)

typedef struct _PAGE_OUT
{
    FN_MM_TEST_PAGE_OUT_SEGMENT_OFFSET *PageOut;
    PFILE_OBJECT FileObject;
    LONG Result;
} PAGE_OUT, *PPAGE_OUT;

/* The balancer works in the System process */
static
VOID
NTAPI
PageOutThread(
    _In_ PVOID Context)
{
    PPAGE_OUT PageOut = Context;

    PageOut->Result = PageOut->PageOut(PageOut->FileObject->SectionObjectPointer->DataSectionObject, PAGE_SIZE);
}

static
SIZE_T
CountBytes(
    _In_reads_bytes_(PAGE_SIZE) const UCHAR *Buffer,
    _In_ UCHAR Value)
{
    SIZE_T i, Count = 0;

    for (i = 0; i < PAGE_SIZE; i++)
        Count += (Buffer[i] == Value);
    return Count;
}

static
VOID
TestFlush(
    _In_ PCWSTR Path,
    _In_ PPAGE_OUT PageOut,
    _In_ BOOLEAN UnmapFirst,
    _Out_writes_bytes_(FILE_LENGTH) PUCHAR Buffer)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE Handle, Section = NULL;
    PUCHAR View = NULL, Device;
    SIZE_T ViewSize = 0, Same;
    ULONG_PTR Read;
    PMDL Mdl = NULL;
    PKTHREAD Thread;
    NTSTATUS Status;

    trace("The view goes %s the flush\n", UnmapFirst ? "before" : "after");
    RtlFillMemory(Buffer, FILE_LENGTH, 0x11);
    NtfsKmtDelete(Path);
    Status = NtfsKmtCreate(&Handle, NULL, Path, GENERIC_READ | GENERIC_WRITE | DELETE,
                           FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_NO_INTERMEDIATE_BUFFERING, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    PageOut->FileObject = NULL;
    Status = NtfsKmtWrite(Handle, 0, Buffer, FILE_LENGTH, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = ObReferenceObjectByHandle(Handle, 0, *IoFileObjectType, KernelMode, (PVOID *)&PageOut->FileObject, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateSection(&Section, SECTION_MAP_READ | SECTION_MAP_WRITE, &ObjectAttributes, NULL,
                             PAGE_READWRITE, SEC_COMMIT, Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = ZwMapViewOfSection(Section, ZwCurrentProcess(), (PVOID *)&View, 0, 0, NULL, &ViewSize, ViewUnmap, 0,
                                PAGE_READWRITE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    /* A device read into the second page begins */
    Mdl = IoAllocateMdl(View + PAGE_SIZE, PAGE_SIZE, FALSE, FALSE, NULL);
    if (skip(Mdl != NULL, "No MDL\n"))
        goto Cleanup;
    _SEH2_TRY
    {
        MmProbeAndLockPages(Mdl, KernelMode, IoWriteAccess);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Device = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);

    if (UnmapFirst)
        ZwUnmapViewOfSection(ZwCurrentProcess(), View);
    Status = NtfsKmtFlush(Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);

    /* The device writes after the flush */
    if (!skip(Device != NULL, "No system address\n"))
        RtlFillMemory(Device, PAGE_SIZE, 0x55);
    MmUnlockPages(Mdl);
    if (!UnmapFirst)
        ZwUnmapViewOfSection(ZwCurrentProcess(), View);
    View = NULL;

    /* Nobody uses the page now: the pager writes it if it is dirty, and frees it */
    Thread = KmtStartThread(PageOutThread, PageOut);
    KmtFinishThread(Thread, NULL);
    ok_eq_long(PageOut->Result, 0L);

    RtlZeroMemory(Buffer, FILE_LENGTH);
    Status = NtfsKmtRead(Handle, 0, Buffer, FILE_LENGTH, &Read);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Read, FILE_LENGTH);
    ok_eq_size(CountBytes(Buffer, 0x11), (SIZE_T)PAGE_SIZE);
    Same = CountBytes(Buffer + PAGE_SIZE, 0x55);
    ok(Device == NULL || Same == PAGE_SIZE, "Only %Iu bytes of the device are in the file\n", Same);
    ok_eq_size(CountBytes(Buffer + 2 * PAGE_SIZE, 0x11), (SIZE_T)PAGE_SIZE);

Cleanup:
    if (View)
        ZwUnmapViewOfSection(ZwCurrentProcess(), View);
    if (Mdl)
        IoFreeMdl(Mdl);
    if (Section)
        ZwClose(Section);
    if (PageOut->FileObject)
        ObDereferenceObject(PageOut->FileObject);
    ZwClose(Handle);
    NtfsKmtDelete(Path);
}

START_TEST(NtfsFlushLocked)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"MmTestPageOutSegmentOffset");
    WCHAR Root[MAX_PATH], Path[MAX_PATH];
    PAGE_OUT PageOut = { NULL };
    PUCHAR Buffer;

    PageOut.PageOut = (FN_MM_TEST_PAGE_OUT_SEGMENT_OFFSET *)(ULONG_PTR)MmGetSystemRoutineAddress(&Name);
    if (skip(PageOut.PageOut != NULL, "No MmTestPageOutSegmentOffset\n"))
        return;
    if (!NtfsKmtFindVolume(Root, NULL))
        return;
    NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Root, L"KMT_NTFS_FLUSHLOCKED.bin");
    Buffer = NtfsKmtAlloc(FILE_LENGTH);
    if (!Buffer)
        return;
    TestFlush(Path, &PageOut, FALSE, Buffer);
    TestFlush(Path, &PageOut, TRUE, Buffer);
    NtfsKmtFree(Buffer);
}
