/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the memory that win32k shares with a program for the attributes of its objects
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

typedef HRGN (APIENTRY *FN_NtGdiExtCreateRegion)(LPXFORM, DWORD, LPRGNDATA);

PGDI_TABLE_ENTRY WINAPI GdiQueryTable(VOID);

typedef HBRUSH (APIENTRY *FN_NtGdiCreateDIBBrush)(PVOID, FLONG, UINT, BOOL, BOOL, PVOID);

static HRGN Regions[4000];

static
BOOL
SetMemoryLimit(HANDLE hJob, DWORD Flags)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Info;

    ZeroMemory(&Info, sizeof(Info));
    Info.BasicLimitInformation.LimitFlags = Flags;
    Info.ProcessMemoryLimit = 0x10000;
    return SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &Info, sizeof(Info));
}

/* win32k uses this memory without expecting that it goes away */
static
VOID
TestProtection(VOID)
{
    PGDI_TABLE_ENTRY Table = GdiQueryTable();
    MEMORY_BASIC_INFORMATION Info;
    PVOID Attribute;
    DWORD Protection;
    HRGN hRgn;

    hRgn = CreateRectRgn(1, 2, 30, 40);
    ok(hRgn != NULL, "CreateRectRgn failed\n");
    Attribute = (PVOID)(ULONG_PTR)Table[GDI_HANDLE_GET_INDEX(hRgn)].UserData;
    if (!Attribute || !VirtualQuery(Attribute, &Info, sizeof(Info)))
    {
        skip("The region has no attributes\n");
        DeleteObject(hRgn);
        return;
    }

    ok(!VirtualProtect(Attribute, 1, PAGE_READONLY, &Protection), "The memory is read-only now\n");
    ok(!VirtualProtect(Attribute, 1, PAGE_NOACCESS, &Protection), "The memory is not accessible now\n");
    ok(!VirtualFree(Attribute, 1, MEM_DECOMMIT), "The memory is decommitted now\n");
    ok(!VirtualFree(Info.AllocationBase, 0, MEM_RELEASE), "The memory is free now\n");
    ok(DeleteObject(hRgn), "DeleteObject failed\n");
}

/* No memory for the attributes of another object */
static
VOID
TestNoMemory(VOID)
{
    HANDLE hJob = CreateJobObjectW(NULL, NULL);
    UINT i, Count, Failures = 0;
    HRGN hRgn;

    if (!AssignProcessToJobObject(hJob, GetCurrentProcess()))
    {
        skip("AssignProcessToJobObject failed: %lu\n", GetLastError());
        CloseHandle(hJob);
        return;
    }

    if (!SetMemoryLimit(hJob, JOB_OBJECT_LIMIT_PROCESS_MEMORY))
    {
        skip("SetInformationJobObject failed: %lu\n", GetLastError());
        CloseHandle(hJob);
        return;
    }

    for (Count = 0; Count < _countof(Regions); Count++)
    {
        Regions[Count] = CreateRectRgn(0, 0, 5, 5);
        if (!Regions[Count])
            break;
    }

    /* It stays that way */
    for (i = 0; i < 10; i++)
    {
        hRgn = CreateRectRgn(0, 0, 5, 5);
        if (hRgn)
        {
            Failures++;
            DeleteObject(hRgn);
        }
    }

    for (i = 0; i < Count; i++)
    {
        if (!DeleteObject(Regions[i]))
            Failures++;
    }

    SetMemoryLimit(hJob, 0);
    ok(Count < _countof(Regions), "The limit had no effect\n");
    ok(Failures == 0, "%u failures\n", Failures);

    /* Now there is memory again */
    for (i = 0; i < _countof(Regions); i++)
    {
        Regions[i] = CreateRectRgn(0, 0, 5, 5);
        if (!Regions[i])
            break;
    }
    ok(i == _countof(Regions), "Only %u regions\n", i);
    while (i--)
        DeleteObject(Regions[i]);
    CloseHandle(hJob);
}

static
VOID
TestExtCreateRegion(VOID)
{
    FN_NtGdiExtCreateRegion pNtGdiExtCreateRegion;
#ifdef _WIN64
    LPRGNDATA KernelPointer = (LPRGNDATA)0xFFFFF80000000000ULL;
#else
    LPRGNDATA KernelPointer = (LPRGNDATA)0x80000000;
#endif
    RGNDATA Data = { { sizeof(RGNDATAHEADER), RDH_RECTANGLES, 0, 0, { 0, 0, 0, 0 } } };
    HRGN hRgn;
    DWORD Size;

    pNtGdiExtCreateRegion = (FN_NtGdiExtCreateRegion)GetProcAddress(LoadLibraryW(L"win32u.dll"),
                                                                   "NtGdiExtCreateRegion");
    if (!pNtGdiExtCreateRegion)
    {
        skip("NtGdiExtCreateRegion is not available\n");
        return;
    }

    for (Size = 0; Size < sizeof(RGNDATAHEADER); Size += 4)
    {
        ok(pNtGdiExtCreateRegion(NULL, Size, KernelPointer) == NULL, "%lu: accepted\n", Size);
        ok(pNtGdiExtCreateRegion(NULL, Size, &Data) == NULL, "%lu: accepted\n", Size);
    }
    hRgn = pNtGdiExtCreateRegion(NULL, sizeof(RGNDATAHEADER), &Data);
    ok(hRgn != NULL, "Refused\n");
    DeleteObject(hRgn);
}

static
VOID
TestCreateDIBBrush(VOID)
{
    FN_NtGdiCreateDIBBrush pNtGdiCreateDIBBrush;
    BITMAPINFOHEADER Header = { sizeof(Header), 1, 1, 1, 32, BI_RGB };
    HBRUSH hBrush;
    UINT Size;

    pNtGdiCreateDIBBrush = (FN_NtGdiCreateDIBBrush)GetProcAddress(LoadLibraryW(L"win32u.dll"),
                                                                 "NtGdiCreateDIBBrush");
    if (!pNtGdiCreateDIBBrush)
    {
        skip("NtGdiCreateDIBBrush is not available\n");
        return;
    }

    for (Size = 0; Size <= sizeof(Header); Size += 4)
    {
        hBrush = pNtGdiCreateDIBBrush(&Header, DIB_RGB_COLORS, Size, FALSE, FALSE, &Header);
        ok(hBrush == NULL, "%u: accepted\n", Size);
    }
}

START_TEST(AttributeMemory)
{
    TestExtCreateRegion();
    TestCreateDIBBrush();
    TestNoMemory();
    TestProtection();
}
