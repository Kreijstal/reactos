/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the lifetime of DirectDraw objects in the kernel
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"
#include <prntfont.h>
#include <ndk/exfuncs.h>
#include <d3dkmthk.h>
#include <ntgdi.h>

/* The lower bits of a handle are an index into the table of the kernel */
#define HANDLE_INDEX(h) ((ULONG)(ULONG_PTR)(h) & 0x1FFFFF)

#define OBJECT_COUNT 1500

static HANDLE CreateDirectDraw(void)
{
    HDC hdc = CreateDCW(L"DISPLAY", NULL, NULL, NULL);
    HANDLE hdd = NtGdiDdCreateDirectDrawObject(hdc);

    DeleteDC(hdc);
    return hdd;
}

static HANDLE CreateSurface(HANDLE hdd)
{
    DD_SURFACE_GLOBAL Global;
    DD_SURFACE_LOCAL Local;
    DD_SURFACE_MORE More;

    ZeroMemory(&Global, sizeof(Global));
    ZeroMemory(&Local, sizeof(Local));
    ZeroMemory(&More, sizeof(More));
    return NtGdiDdCreateSurfaceObject(hdd, NULL, &Local, &More, &Global, TRUE);
}

static BOOL IsDirectDraw(HANDLE hdd)
{
    static DD_HALINFO Info;
    DWORD Flags[3], NumHeaps = 0, NumFourCC = 0;

    return NtGdiDdQueryDirectDrawObject(hdd, &Info, Flags, NULL, NULL, NULL, NULL, &NumHeaps, NULL, &NumFourCC, NULL);
}

static BOOL IsSurface(HANDLE hSurface)
{
    DD_LOCKDATA Lock;

    ZeroMemory(&Lock, sizeof(Lock));
    return NtGdiDdLock(hSurface, &Lock, NULL) == DDHAL_DRIVER_HANDLED;
}

/* Creates objects with a surface each, and returns the highest index */
static ULONG CreateMany(HANDLE *phdd)
{
    ULONG i, Highest = 0;
    HANDLE hSurface;

    for (i = 0; i < OBJECT_COUNT; ++i)
    {
        phdd[i] = CreateDirectDraw();
        hSurface = CreateSurface(phdd[i]);
        if (!phdd[i] || !hSurface)
            return 0;
        Highest = max(Highest, HANDLE_INDEX(phdd[i]));
        Highest = max(Highest, HANDLE_INDEX(hSurface));
    }
    return Highest;
}

static ULONG RunChild(void)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 40];
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    DWORD ExitCode = 0;

    GetModuleFileNameW(NULL, Path, _countof(Path));
    _snwprintf(CommandLine, _countof(CommandLine), L"\"%ls\" DirectDrawObjects child", Path);
    CommandLine[_countof(CommandLine) - 1] = UNICODE_NULL;
    if (!CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    {
        ok(FALSE, "No process, error %lu\n", GetLastError());
        return 0;
    }
    ok_long(WaitForSingleObject(pi.hProcess, 60000), WAIT_OBJECT_0);
    GetExitCodeProcess(pi.hProcess, &ExitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ExitCode;
}

START_TEST(DirectDrawObjects)
{
    static HANDLE ahdd[OBJECT_COUNT];
    HANDLE hdd, hddNew, hSurface, hSurface2, hSurface3;
    ULONG i, First, Second, Failed;
    BOOL NewMode;
    DWORD Count;
    char **argv;

    if (winetest_get_mainargs(&argv) >= 3)
    {
        /* Leave everything behind */
        ExitProcess(CreateMany(ahdd));
    }

    hdd = CreateDirectDraw();
    if (!hdd)
    {
        skip("No DirectDraw object\n");
        return;
    }
    ok_int(IsDirectDraw(hdd), TRUE);

    /* A deleted surface is gone, the others stay */
    hSurface = CreateSurface(hdd);
    hSurface2 = CreateSurface(hdd);
    hSurface3 = CreateSurface(hdd);
    ok(hSurface && hSurface2 && hSurface3, "No surfaces\n");
    ok_int(IsSurface(hSurface2), TRUE);
    ok_int(NtGdiDdDeleteDirectDrawObject(hSurface2), FALSE);
    ok_int(NtGdiDdDeleteSurfaceObject(hdd), FALSE);
    ok_int(NtGdiDdDeleteSurfaceObject(hSurface2), TRUE);
    ok_int(NtGdiDdDeleteSurfaceObject(hSurface2), FALSE);
    ok_int(IsSurface(hSurface), TRUE);
    ok_int(IsSurface(hSurface2), FALSE);
    ok_int(IsSurface(hSurface3), TRUE);

    /* An old handle does not find a new object */
    hSurface2 = CreateSurface(hdd);
    ok_int(NtGdiDdDeleteSurfaceObject(hSurface2), TRUE);
    hSurface3 = CreateSurface(hdd);
    ok_long(HANDLE_INDEX(hSurface3), HANDLE_INDEX(hSurface2));
    ok(hSurface3 != hSurface2, "The handle %p is used again\n", hSurface2);
    ok_int(IsSurface(hSurface2), FALSE);
    ok_int(IsSurface(hSurface3), TRUE);

    /* The desktop DC that this call needs does not stay */
    Count = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    for (i = 0; i < 10; ++i)
        NtGdiDdReenableDirectDrawObject(hdd, &NewMode);
    ok_long(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS), Count);

    /* The surfaces go away with the object */
    ok_int(NtGdiDdDeleteDirectDrawObject(hdd), TRUE);
    ok_int(NtGdiDdDeleteDirectDrawObject(hdd), FALSE);
    ok_int(IsDirectDraw(hdd), FALSE);
    ok_int(IsSurface(hSurface), FALSE);
    ok_int(IsSurface(hSurface3), FALSE);
    ok_int(NtGdiDdDeleteSurfaceObject(hSurface), FALSE);

    /* Create and delete in turn */
    hdd = CreateDirectDraw();
    First = HANDLE_INDEX(hdd);
    ok_int(NtGdiDdDeleteDirectDrawObject(hdd), TRUE);
    for (i = 0, Failed = 0; i < OBJECT_COUNT; ++i)
    {
        hddNew = CreateDirectDraw();
        if (HANDLE_INDEX(hddNew) != First || !NtGdiDdDeleteDirectDrawObject(hddNew))
            Failed++;
    }
    ok_long(Failed, 0);

    /* Create many, and delete them in the same order */
    First = CreateMany(ahdd);
    ok(First != 0, "Not all objects were created\n");
    for (i = 0, Failed = 0; i < OBJECT_COUNT; ++i)
        Failed += !NtGdiDdDeleteDirectDrawObject(ahdd[i]);
    ok_long(Failed, 0);

    /* The next process gets the same places in the table again */
    First = RunChild();
    ok(First != 0, "The child did not create all objects\n");
    Second = RunChild();
    ok(Second == First, "Highest index %lu, then %lu\n", First, Second);
}
