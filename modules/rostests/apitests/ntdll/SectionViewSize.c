/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the size of views of a section that is smaller than its file
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

START_TEST(SectionViewSize)
{
    WCHAR TempPath[MAX_PATH], Path[MAX_PATH];
    LARGE_INTEGER MaximumSize, Offset;
    HANDLE File, Section, WholeFile;
    NTSTATUS Status;
    SIZE_T ViewSize;
    PVOID Base;

    GetTempPathW(_countof(TempPath), TempPath);
    GetTempFileNameW(TempPath, L"svs", 0, Path);
    File = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    SetFilePointer(File, 0x8000, NULL, FILE_BEGIN);
    ok(SetEndOfFile(File), "SetEndOfFile failed: %lu\n", GetLastError());

    /* Another section has all of the file */
    Status = NtCreateSection(&WholeFile, SECTION_ALL_ACCESS, NULL, NULL, PAGE_READONLY, SEC_COMMIT, File);
    ok(Status == STATUS_SUCCESS, "NtCreateSection failed: 0x%lx\n", Status);

    MaximumSize.QuadPart = 0x3452;
    Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, &MaximumSize, PAGE_READONLY, SEC_COMMIT, File);
    ok(Status == STATUS_SUCCESS, "NtCreateSection failed: 0x%lx\n", Status);

#define MAP(Size, Expected) do { \
        Base = NULL; Offset.QuadPart = 0; ViewSize = (Size); \
        Status = NtMapViewOfSection(Section, NtCurrentProcess(), &Base, 0, 0, &Offset, &ViewSize, ViewShare, 0, PAGE_READONLY); \
        ok(Status == (Expected), "Size 0x%x: status 0x%lx\n", (Size), Status); \
        if (NT_SUCCESS(Status)) \
        { \
            ok(ViewSize == 0x4000, "Size 0x%x: the view has 0x%Ix\n", (Size), ViewSize); \
            NtUnmapViewOfSection(NtCurrentProcess(), Base); \
        } \
    } while (0)

    MAP(0, STATUS_SUCCESS);
    MAP(0x3452, STATUS_SUCCESS);
    MAP(0x3453, STATUS_INVALID_VIEW_SIZE);
    MAP(0x8000, STATUS_INVALID_VIEW_SIZE);

    NtClose(Section);
    NtClose(WholeFile);
    CloseHandle(File);
}
