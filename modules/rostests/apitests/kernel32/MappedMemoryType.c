/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test which type VirtualQuery reports for each kind of memory
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

static void CheckType(const char *Name, PVOID Address, DWORD Type, DWORD State)
{
    MEMORY_BASIC_INFORMATION Info;

    ZeroMemory(&Info, sizeof(Info));
    ok(Address != NULL, "%s: no memory\n", Name);
    ok(VirtualQuery(Address, &Info, sizeof(Info)) != 0, "%s: error %lu\n", Name, GetLastError());
    ok(Info.Type == Type, "%s: type 0x%lx, expected 0x%lx\n", Name, Info.Type, Type);
    ok(Info.State == State, "%s: state 0x%lx, expected 0x%lx\n", Name, Info.State, State);
}

START_TEST(MappedMemoryType)
{
    WCHAR Path[MAX_PATH];
    HANDLE Mapping, File;
    PVOID View;

    /* A section without a file */
    Mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 0x10000, NULL);
    View = MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, 0);
    CheckType("Committed section", View, MEM_MAPPED, MEM_COMMIT);
    UnmapViewOfFile(View);
    CloseHandle(Mapping);

    Mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE | SEC_RESERVE, 0, 0x10000, NULL);
    View = MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, 0);
    CheckType("Reserved section", View, MEM_MAPPED, MEM_RESERVE);
    UnmapViewOfFile(View);
    CloseHandle(Mapping);

    /* A file */
    GetModuleFileNameW(NULL, Path, _countof(Path));
    File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    Mapping = CreateFileMappingW(File, NULL, PAGE_READONLY, 0, 0, NULL);
    View = MapViewOfFile(Mapping, FILE_MAP_READ, 0, 0, 0);
    CheckType("File", View, MEM_MAPPED, MEM_COMMIT);
    UnmapViewOfFile(View);
    CloseHandle(Mapping);
    CloseHandle(File);

    CheckType("Program", GetModuleHandleW(NULL), MEM_IMAGE, MEM_COMMIT);

    /* Private memory */
    View = VirtualAlloc(NULL, 0x10000, MEM_RESERVE, PAGE_READWRITE);
    CheckType("Reserved memory", View, MEM_PRIVATE, MEM_RESERVE);
    VirtualFree(View, 0, MEM_RELEASE);
    CheckType("Stack", &View, MEM_PRIVATE, MEM_COMMIT);
    CheckType("Heap", GetProcessHeap(), MEM_PRIVATE, MEM_COMMIT);
}
