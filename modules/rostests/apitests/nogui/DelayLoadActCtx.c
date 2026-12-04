/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A delay-loaded DLL resolves in its importer's activation context
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * setupapi.dll asks for the common controls version 6 in its own manifest
 * (resource 2) and loads comctl32.dll only when it needs it, for the class
 * image list.  Like with a static import, that must be version 6 even though
 * this test executable has no manifest and runs in the default context.
 */

#include <apitest.h>
#include <winreg.h>
#include <winuser.h>
#include <setupapi.h>
#include <psapi.h>

static
BOOL
IsCommonControlsV6(
    _In_ PCWSTR Path)
{
    WCHAR Lower[MAX_PATH];

    lstrcpynW(Lower, Path, ARRAYSIZE(Lower));
    _wcslwr(Lower);
    return (wcsstr(Lower, L"\\winsxs\\") != NULL) &&
           (wcsstr(Lower, L"common-controls") != NULL) &&
           (wcsstr(Lower, L"_6.0.") != NULL);
}

START_TEST(DelayLoadActCtx)
{
    SP_CLASSIMAGELIST_DATA ImageListData;
    HMODULE Modules[512];
    WCHAR Path[MAX_PATH];
    DWORD cbNeeded, i;
    ULONG Count = 0, CountV6 = 0;
    HMODULE hUser32;

    /* The class image list is made with the common controls */
    hUser32 = LoadLibraryW(L"user32.dll");
    if (hUser32 == NULL)
    {
        skip("No Windows GUI subsystem\n");
        return;
    }
    FreeLibrary(hUser32);

    ok(GetModuleHandleW(L"comctl32.dll") == NULL, "comctl32.dll is already loaded\n");

    ImageListData.cbSize = sizeof(ImageListData);
    if (!SetupDiGetClassImageList(&ImageListData))
    {
        ok(FALSE, "SetupDiGetClassImageList failed with error %lu\n", GetLastError());
        return;
    }

    ok(EnumProcessModules(GetCurrentProcess(), Modules, sizeof(Modules), &cbNeeded),
       "EnumProcessModules failed with error %lu\n", GetLastError());
    for (i = 0; i < min(cbNeeded, sizeof(Modules)) / sizeof(Modules[0]); i++)
    {
        if (!GetModuleFileNameW(Modules[i], Path, ARRAYSIZE(Path)))
            continue;
        if (_wcsicmp(wcsrchr(Path, L'\\') ? wcsrchr(Path, L'\\') + 1 : Path, L"comctl32.dll") != 0)
            continue;
        Count++;
        if (IsCommonControlsV6(Path))
            CountV6++;
        else
            trace("Loaded %S\n", Path);
    }

    ok(Count == 1, "%lu comctl32.dll loaded\n", Count);
    ok(CountV6 == 1, "The common controls version 6 are not loaded\n");

    SetupDiDestroyClassImageList(&ImageListData);
}
