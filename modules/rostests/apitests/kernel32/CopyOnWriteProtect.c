/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that shared pages stay copy-on-write after they had no access
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

static void TestPage(PUCHAR Page, PUCHAR Other, DWORD Hidden, DWORD Protect, DWORD Expected, DWORD Written, PCSTR Name)
{
    MEMORY_BASIC_INFORMATION Info;
    DWORD OldProtect;
    UCHAR Value;

    /* Both views have the shared page now */
    Value = *(volatile UCHAR *)Page;
    ok(*(volatile UCHAR *)Other == Value, "%s: the views differ\n", Name);

    ok(VirtualProtect(Page, 1, Hidden, &OldProtect), "%s: error %lu\n", Name, GetLastError());
    ok(VirtualProtect(Page, 1, Protect, &OldProtect), "%s: error %lu\n", Name, GetLastError());
    ok(OldProtect == Hidden, "%s: old protection 0x%lx\n", Name, OldProtect);

    ok(VirtualQuery(Page, &Info, sizeof(Info)) == sizeof(Info), "%s: VirtualQuery failed\n", Name);
    ok(Info.Protect == Expected, "%s: protection 0x%lx before the write\n", Name, Info.Protect);
    ok(*(volatile UCHAR *)Page == Value, "%s: the page changed\n", Name);

    *(volatile UCHAR *)Page = (UCHAR)~Value;
    ok(*(volatile UCHAR *)Page == (UCHAR)~Value, "%s: not written\n", Name);
    ok(*(volatile UCHAR *)Other == Value, "%s: the write reached the other view\n", Name);
    ok(VirtualQuery(Page, &Info, sizeof(Info)) == sizeof(Info), "%s: VirtualQuery failed\n", Name);
    ok(Info.Protect == Written, "%s: protection 0x%lx after the write\n", Name, Info.Protect);

    /* Now the page belongs to this view, which stays so */
    ok(VirtualProtect(Page, 1, Hidden, &OldProtect), "%s: error %lu\n", Name, GetLastError());
    ok(VirtualProtect(Page, 1, Protect, &OldProtect), "%s: error %lu\n", Name, GetLastError());
    ok(VirtualQuery(Page, &Info, sizeof(Info)) == sizeof(Info), "%s: VirtualQuery failed\n", Name);
    ok(Info.Protect == Written, "%s: protection 0x%lx of the copy\n", Name, Info.Protect);
    ok(*(volatile UCHAR *)Page == (UCHAR)~Value, "%s: the copy is lost\n", Name);

    *(volatile UCHAR *)Other = *(volatile UCHAR *)Other;
}

static void TestImage(DWORD Hidden, PCSTR Name)
{
    WCHAR Path[MAX_PATH];
    HANDLE File, Mapping;
    PUCHAR View, Other;
    DWORD OldProtect;

    /* A copy, so that nobody else is hurt */
    GetModuleFileNameW(NULL, Path, _countof(Path));
    File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "%s: CreateFile failed: %lu\n", Name, GetLastError());
    Mapping = CreateFileMappingW(File, NULL, PAGE_READONLY | SEC_IMAGE, 0, 0, NULL);
    ok(Mapping != NULL, "%s: CreateFileMapping failed: %lu\n", Name, GetLastError());
    View = MapViewOfFile(Mapping, FILE_MAP_READ, 0, 0, 0);
    Other = MapViewOfFile(Mapping, FILE_MAP_READ, 0, 0, 0);
    ok(View != NULL && Other != NULL, "%s: MapViewOfFile failed: %lu\n", Name, GetLastError());
    if (View && Other)
    {
        /* The write at the end of the test needs access */
        ok(VirtualProtect(Other, 1, PAGE_READWRITE, &OldProtect), "%s: error %lu\n", Name, GetLastError());
        TestPage(View, Other, Hidden, PAGE_READWRITE, PAGE_WRITECOPY, PAGE_READWRITE, Name);
    }
    if (View) UnmapViewOfFile(View);
    if (Other) UnmapViewOfFile(Other);
    CloseHandle(Mapping);
    CloseHandle(File);
}

static void TestFile(DWORD Hidden, PCSTR Name)
{
    WCHAR TempPath[MAX_PATH], Path[MAX_PATH];
    HANDLE File, Mapping;
    PUCHAR View, Other;
    DWORD Written;

    GetTempPathW(_countof(TempPath), TempPath);
    GetTempFileNameW(TempPath, L"cow", 0, Path);
    File = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(File != INVALID_HANDLE_VALUE, "%s: CreateFile failed: %lu\n", Name, GetLastError());
    ok(WriteFile(File, "original", 8, &Written, NULL), "%s: WriteFile failed: %lu\n", Name, GetLastError());
    Mapping = CreateFileMappingW(File, NULL, PAGE_READWRITE, 0, 0, NULL);
    ok(Mapping != NULL, "%s: CreateFileMapping failed: %lu\n", Name, GetLastError());
    View = MapViewOfFile(Mapping, FILE_MAP_COPY, 0, 0, 0);
    Other = MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, 0);
    ok(View != NULL && Other != NULL, "%s: MapViewOfFile failed: %lu\n", Name, GetLastError());
    if (View && Other)
        TestPage(View, Other, Hidden, PAGE_WRITECOPY, PAGE_WRITECOPY, PAGE_READWRITE, Name);
    if (View) UnmapViewOfFile(View);
    if (Other) UnmapViewOfFile(Other);
    CloseHandle(Mapping);
    CloseHandle(File);
}

START_TEST(CopyOnWriteProtect)
{
    TestImage(PAGE_NOACCESS, "image, no access");
    TestImage(PAGE_READONLY | PAGE_GUARD, "image, guard");
    TestImage(PAGE_READONLY, "image, read only");
    TestFile(PAGE_NOACCESS, "file, no access");
    TestFile(PAGE_READONLY | PAGE_GUARD, "file, guard");
    TestFile(PAGE_READONLY, "file, read only");
}
