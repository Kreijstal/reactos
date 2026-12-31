/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test executable copy-on-write views and MEM_RESET past an allocation
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

static void TestView(HANDLE File, PCSTR Name)
{
    MEMORY_BASIC_INFORMATION Info;
    HANDLE Mapping;
    PUCHAR Shared, Copy;

    Mapping = CreateFileMappingW(File, NULL, PAGE_EXECUTE_READWRITE, 0, 0x2000, NULL);
    ok(Mapping != NULL, "%s: CreateFileMapping failed: %lu\n", Name, GetLastError());
    Shared = MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, 0);
    Copy = MapViewOfFile(Mapping, FILE_MAP_COPY | FILE_MAP_EXECUTE, 0, 0, 0);
    ok(Shared != NULL && Copy != NULL, "%s: MapViewOfFile failed: %lu\n", Name, GetLastError());
    if (Shared && Copy)
    {
        ok(VirtualQuery(Copy, &Info, sizeof(Info)) == sizeof(Info), "%s: VirtualQuery failed\n", Name);
        ok(Info.Protect == PAGE_EXECUTE_WRITECOPY, "%s: protection 0x%lx\n", Name, Info.Protect);
        if (Info.Protect == PAGE_EXECUTE_WRITECOPY)
        {
            Shared[0] = 0xC3; /* ret */
            ok(Copy[0] == 0xC3, "%s: got 0x%x\n", Name, Copy[0]);
#if defined(_M_IX86) || defined(_M_AMD64)
            ((void (*)(void))(ULONG_PTR)Copy)();
#endif
            Copy[0] = 0x90;
            Copy[1] = 0xC3;
            ok(Shared[0] == 0xC3 && Shared[1] == 0, "%s: the write was shared\n", Name);
#if defined(_M_IX86) || defined(_M_AMD64)
            ((void (*)(void))(ULONG_PTR)Copy)();
#endif
        }
    }
    if (Copy) UnmapViewOfFile(Copy);
    if (Shared) UnmapViewOfFile(Shared);
    CloseHandle(Mapping);
}

START_TEST(ExecuteCopyView)
{
    WCHAR TempPath[MAX_PATH], Path[MAX_PATH];
    HANDLE File;
    PUCHAR Memory;

    TestView(INVALID_HANDLE_VALUE, "page file");

    GetTempPathW(_countof(TempPath), TempPath);
    GetTempFileNameW(TempPath, L"ecv", 0, Path);
    File = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE, 0, NULL, CREATE_ALWAYS,
                       FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    if (File != INVALID_HANDLE_VALUE)
    {
        TestView(File, "file");
        CloseHandle(File);
    }

    Memory = VirtualAlloc(NULL, 0x10000, MEM_RESERVE, PAGE_NOACCESS);
    ok(Memory != NULL, "VirtualAlloc failed\n");
    ok(VirtualAlloc(Memory + 0x1000, 0x1000, MEM_RESET, PAGE_NOACCESS) == Memory + 0x1000, "MEM_RESET failed\n");
    SetLastError(0xdeadbeef);
    ok(VirtualAlloc(Memory + 0xF000, 0x2000, MEM_RESET, PAGE_NOACCESS) == NULL, "MEM_RESET past the end worked\n");
    ok(GetLastError() == ERROR_INVALID_ADDRESS, "Error %lu\n", GetLastError());
    VirtualFree(Memory, 0, MEM_RELEASE);
}
