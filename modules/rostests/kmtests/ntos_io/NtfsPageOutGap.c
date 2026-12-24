/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the page-out of a mapped page far beyond the valid data length of an NTFS file
 */

#include <kmt_test.h>
#include "NtfsKmt.h"

/*
 * What lies between the valid data length and a page that is written has to
 * become zero on the disk. The pager works with the last free pages of the
 * system, so one page-out must not zero (and cache) a large gap; it may take
 * several. What was on the clusters before must never show up in the file,
 * and no page of the view may get lost.
 */

typedef LONG NTAPI FN_MM_TEST_PAGE_OUT_SEGMENT_OFFSET(PVOID, LONGLONG);

#define FILE_LENGTH     (32 * 1024 * 1024)
#define CHUNK           (1024 * 1024)
#define MAX_STEP        (4 * 1024 * 1024)
#define GARBAGE         0xCC

static const ULONG PageOffset[] =
{
    5 * 1024 * 1024,                    /* at the start of a chunk */
    17 * 1024 * 1024 + 3 * PAGE_SIZE,   /* in the middle of one */
    FILE_LENGTH - PAGE_SIZE
};

typedef struct _PAGE_OUT_GAP
{
    FN_MM_TEST_PAGE_OUT_SEGMENT_OFFSET *PageOut;
    PFILE_OBJECT FileObject;
    LONGLONG Offset;
    LONG Result;
} PAGE_OUT_GAP, *PPAGE_OUT_GAP;

/* The balancer works in the System process */
static
VOID
NTAPI
PageOutThread(
    _In_ PVOID Context)
{
    PPAGE_OUT_GAP Gap = Context;

    Gap->Result = Gap->PageOut(Gap->FileObject->SectionObjectPointer->DataSectionObject, Gap->Offset);
}

static
UCHAR
PageValue(
    _In_ ULONG Offset)
{
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(PageOffset); i++)
    {
        if (Offset >= PageOffset[i] && Offset < PageOffset[i] + PAGE_SIZE)
            return (UCHAR)(0x51 + i);
    }
    return 0;
}

static
VOID
CheckContents(
    _In_ PCWSTR Path,
    _In_ ULONG Options,
    _Out_writes_bytes_(CHUNK) PUCHAR Buffer)
{
    ULONG Offset, i, Bad = 0, FirstBad = 0;
    ULONG_PTR Read;
    HANDLE Handle;
    NTSTATUS Status;

    Status = NtfsKmtOpen(&Handle, Path, GENERIC_READ, FILE_NON_DIRECTORY_FILE | Options);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    for (Offset = 0; Offset < FILE_LENGTH; Offset += CHUNK)
    {
        Status = NtfsKmtRead(Handle, Offset, Buffer, CHUNK, &Read);
        if (Status != STATUS_SUCCESS || Read != CHUNK)
        {
            ok(FALSE, "Read at %lx: 0x%08lx, %Iu bytes\n", Offset, Status, Read);
            break;
        }
        for (i = 0; i < CHUNK; i++)
        {
            if (Buffer[i] != PageValue(Offset + i) && Bad++ == 0)
                FirstBad = Offset + i;
        }
    }
    ok(Bad == 0, "Options %lx: %lu wrong bytes, the first at %lx\n", Options, Bad, FirstBad);
    ZwClose(Handle);
}

/* Counts the old bytes on the cluster of the last page of the file */
static
VOID
CheckGarbage(
    _In_ HANDLE Handle,
    _In_ WCHAR DriveLetter,
    _Out_writes_bytes_(CHUNK) PUCHAR Buffer)
{
    STARTING_VCN_INPUT_BUFFER Input;
    PRETRIEVAL_POINTERS_BUFFER Runs = (PRETRIEVAL_POINTERS_BUFFER)Buffer;
    LONGLONG Lcn;
    ULONG_PTR Read;
    ULONG i, Old = 0;
    HANDLE Volume;
    NTSTATUS Status;

    /* The test volume has clusters of one page */
    Input.StartingVcn.QuadPart = (FILE_LENGTH - PAGE_SIZE) / PAGE_SIZE;
    Status = NtfsKmtFsctl(Handle, FSCTL_GET_RETRIEVAL_POINTERS, &Input, sizeof(Input), Buffer, CHUNK, NULL);
    if (!NT_SUCCESS(Status) || Runs->ExtentCount == 0)
    {
        trace("No retrieval pointers: 0x%08lx\n", Status);
        return;
    }
    Lcn = Runs->Extents[0].Lcn.QuadPart + Input.StartingVcn.QuadPart - Runs->StartingVcn.QuadPart;
    Status = NtfsKmtOpenVolume(DriveLetter, GENERIC_READ, &Volume);
    if (!NT_SUCCESS(Status))
    {
        trace("No volume: 0x%08lx\n", Status);
        return;
    }
    Status = NtfsKmtRead(Volume, Lcn * PAGE_SIZE, Buffer, PAGE_SIZE, &Read);
    ZwClose(Volume);
    for (i = 0; NT_SUCCESS(Status) && i < PAGE_SIZE; i++)
        Old += (Buffer[i] == GARBAGE);
    trace("Cluster %I64x of the new file: 0x%08lx, %lu old bytes\n", Lcn, Status, Old);
}

START_TEST(NtfsPageOutGap)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"MmTestPageOutSegmentOffset");
    WCHAR Root[MAX_PATH], Path[MAX_PATH], DriveLetter;
    OBJECT_ATTRIBUTES ObjectAttributes;
    FILE_END_OF_FILE_INFORMATION EndOfFile;
    PFSRTL_COMMON_FCB_HEADER Header;
    PAGE_OUT_GAP Gap = { NULL };
    HANDLE Handle = NULL, Section = NULL;
    PUCHAR Buffer, View = NULL;
    SIZE_T ViewSize = 0;
    LONGLONG Before, Step, MaxStep = 0;
    ULONG i, Calls;
    PKTHREAD Thread;
    NTSTATUS Status;

    Gap.PageOut = (FN_MM_TEST_PAGE_OUT_SEGMENT_OFFSET *)(ULONG_PTR)MmGetSystemRoutineAddress(&Name);
    if (skip(Gap.PageOut != NULL, "No MmTestPageOutSegmentOffset\n"))
        return;
    if (!NtfsKmtFindVolume(Root, &DriveLetter))
        return;
    NtfsKmtJoin(Path, RTL_NUMBER_OF(Path), Root, L"KMT_NTFS_PAGEOUTGAP.bin");
    Buffer = NtfsKmtAlloc(CHUNK);
    if (!Buffer)
        return;

    /* Leave something on the clusters, then give them to the file again */
    NtfsKmtDelete(Path);
    Status = NtfsKmtCreate(&Handle, NULL, Path, GENERIC_READ | GENERIC_WRITE | DELETE,
                           FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           FILE_CREATE, FILE_NON_DIRECTORY_FILE, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    RtlFillMemory(Buffer, CHUNK, GARBAGE);
    for (i = 0; i < FILE_LENGTH && NT_SUCCESS(Status); i += CHUNK)
        Status = NtfsKmtWrite(Handle, i, Buffer, CHUNK, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = NtfsKmtFlush(Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    EndOfFile.EndOfFile.QuadPart = 0;
    Status = NtfsKmtSetInfo(Handle, &EndOfFile, sizeof(EndOfFile), FileEndOfFileInformation);
    ok_eq_hex(Status, STATUS_SUCCESS);
    EndOfFile.EndOfFile.QuadPart = FILE_LENGTH;
    Status = NtfsKmtSetInfo(Handle, &EndOfFile, sizeof(EndOfFile), FileEndOfFileInformation);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    CheckGarbage(Handle, DriveLetter, Buffer);

    Status = ObReferenceObjectByHandle(Handle, 0, *IoFileObjectType, KernelMode, (PVOID *)&Gap.FileObject, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        Gap.FileObject = NULL;
        goto Cleanup;
    }
    Header = Gap.FileObject->FsContext;
    ok_eq_longlong(Header->ValidDataLength.QuadPart, 0LL);

    /* Three pages, through a view that is gone when they are paged out */
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateSection(&Section, SECTION_MAP_READ | SECTION_MAP_WRITE, &ObjectAttributes, NULL,
                             PAGE_READWRITE, SEC_COMMIT, Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        Section = NULL;
        goto Cleanup;
    }
    Status = ZwMapViewOfSection(Section, ZwCurrentProcess(), (PVOID *)&View, 0, 0, NULL, &ViewSize, ViewUnmap, 0,
                                PAGE_READWRITE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    for (i = 0; i < RTL_NUMBER_OF(PageOffset); i++)
        RtlFillMemory(View + PageOffset[i], PAGE_SIZE, PageValue(PageOffset[i]));
    ZwUnmapViewOfSection(ZwCurrentProcess(), View);

    /* The last one first */
    Gap.Offset = PageOffset[RTL_NUMBER_OF(PageOffset) - 1];
    Gap.Result = 1;
    for (Calls = 0; Calls < 256 && Gap.Result == 1; Calls++)
    {
        Before = Header->ValidDataLength.QuadPart;
        Thread = KmtStartThread(PageOutThread, &Gap);
        KmtFinishThread(Thread, NULL);
        Step = Header->ValidDataLength.QuadPart - Before;
        MaxStep = max(MaxStep, Step);
        if (Gap.Result == 1 && Step <= 0)
        {
            ok(FALSE, "Call %lu got no further than %I64x\n", Calls, Before);
            break;
        }
    }
    trace("%lu page-outs, up to %I64d bytes each\n", Calls, MaxStep);
    ok_eq_long(Gap.Result, 0L);
    ok(MaxStep <= MAX_STEP, "One page-out moved the valid data length by %I64d bytes\n", MaxStep);
    ok_eq_longlong(Header->ValidDataLength.QuadPart, (LONGLONG)FILE_LENGTH);

    ZwClose(Section);
    Section = NULL;
    Status = NtfsKmtFlush(Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    CheckContents(Path, 0, Buffer);
    CheckContents(Path, FILE_NO_INTERMEDIATE_BUFFERING, Buffer);

Cleanup:
    if (Section)
        ZwClose(Section);
    if (Gap.FileObject)
        ObDereferenceObject(Gap.FileObject);
    if (Handle)
    {
        FILE_DISPOSITION_INFORMATION Disposition = { TRUE };
        NtfsKmtSetInfo(Handle, &Disposition, sizeof(Disposition), FileDispositionInformation);
        ZwClose(Handle);
    }
    NtfsKmtFree(Buffer);
}
