/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Memory never lies above the highest address of a program
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

static PVOID MaxAddress;

static VOID CheckRange(const char *What, PVOID Address, SIZE_T Size)
{
    MEMORY_BASIC_INFORMATION Info;

    ok(Address != NULL, "%s failed, error %lu\n", What, GetLastError());
    if (!Address)
        return;

    ok((ULONG_PTR)Address + Size - 1 <= (ULONG_PTR)MaxAddress, "%s: %p ends above %p\n", What, Address, MaxAddress);
    ok(VirtualQuery(Address, &Info, sizeof(Info)) == sizeof(Info), "%s: no information about %p, error %lu\n",
       What, Address, GetLastError());
}

START_TEST(HighestAddress)
{
    SYSTEM_INFO SystemInfo;
    WCHAR Path[MAX_PATH];
    HANDLE File, Section;
    PVOID Views[16];
    PVOID Address;
    ULONG i;

    GetSystemInfo(&SystemInfo);
    MaxAddress = SystemInfo.lpMaximumApplicationAddress;

    Address = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT | MEM_TOP_DOWN, PAGE_READWRITE);
    CheckRange("Allocation", Address, 0x10000);
    if (Address)
        VirtualFree(Address, 0, MEM_RELEASE);

    /* The memory of a section */
    Section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 0x10000, NULL);
    ok(Section != NULL, "No section, error %lu\n", GetLastError());
    for (i = 0; i < _countof(Views); i++)
    {
        Views[i] = MapViewOfFile(Section, FILE_MAP_WRITE, 0, 0, 0);
        CheckRange("Section view", Views[i], 0x10000);
    }
    for (i = 0; i < _countof(Views); i++)
        UnmapViewOfFile(Views[i]);
    CloseHandle(Section);

    /* A file, first as data and then as an image */
    GetModuleFileNameW(GetModuleHandleW(L"kernel32.dll"), Path, _countof(Path));
    File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "Can't open %S, error %lu\n", Path, GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;

    Section = CreateFileMappingW(File, NULL, PAGE_READONLY, 0, 0, NULL);
    ok(Section != NULL, "No section, error %lu\n", GetLastError());
    for (i = 0; i < _countof(Views); i++)
    {
        Views[i] = MapViewOfFile(Section, FILE_MAP_READ, 0, 0, 0x10000);
        CheckRange("File view", Views[i], 0x10000);
    }
    for (i = 0; i < _countof(Views); i++)
        UnmapViewOfFile(Views[i]);
    CloseHandle(Section);

    Section = CreateFileMappingW(File, NULL, PAGE_READONLY | SEC_IMAGE, 0, 0, NULL);
    ok(Section != NULL, "No section, error %lu\n", GetLastError());
    for (i = 0; i < _countof(Views); i++)
    {
        Views[i] = MapViewOfFile(Section, FILE_MAP_READ, 0, 0, 0);
        CheckRange("Image view", Views[i], 0x1000);
    }
    for (i = 0; i < _countof(Views); i++)
        UnmapViewOfFile(Views[i]);
    CloseHandle(Section);
    CloseHandle(File);
}
