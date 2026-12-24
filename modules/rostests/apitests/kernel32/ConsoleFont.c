/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for a console with a font that a console cannot use
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"
#include <wingdi.h>
#include <winuser.h>

#define CONSOLE_TITLE L"RosTestConsoleFont"

static void SetValue(HKEY hKey, PCWSTR Name, DWORD Value)
{
    ok_long(RegSetValueExW(hKey, Name, 0, REG_DWORD, (const BYTE *)&Value, sizeof(Value)), ERROR_SUCCESS);
}

static void Test_FaceName(PCWSTR FaceName, DWORD Family)
{
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    WCHAR szPath[MAX_PATH], szCmd[MAX_PATH + 40];
    DWORD ExitCode = ~0;
    HKEY hKey;

    /* The settings of a console are in the key with its title */
    ok_long(RegCreateKeyExW(HKEY_CURRENT_USER, L"Console\\" CONSOLE_TITLE, 0, NULL, 0,
                            KEY_WRITE, NULL, &hKey, NULL), ERROR_SUCCESS);
    ok_long(RegSetValueExW(hKey, L"FaceName", 0, REG_SZ, (const BYTE *)FaceName,
                           (wcslen(FaceName) + 1) * sizeof(WCHAR)), ERROR_SUCCESS);
    SetValue(hKey, L"FontFamily", Family);
    SetValue(hKey, L"FontSize", 12 << 16);
    SetValue(hKey, L"FontWeight", FW_NORMAL);
    RegCloseKey(hKey);

    GetModuleFileNameW(NULL, szPath, _countof(szPath));
    StringCchPrintfW(szCmd, _countof(szCmd), L"\"%s\" ConsoleFont child", szPath);
    si.lpTitle = CONSOLE_TITLE;
    if (CreateProcessW(szPath, szCmd, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, NULL, &si, &pi))
    {
        ok_long(WaitForSingleObject(pi.hProcess, 30000), WAIT_OBJECT_0);
        GetExitCodeProcess(pi.hProcess, &ExitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    ok(ExitCode == 0, "'%S': the exit code is %lu\n", FaceName, ExitCode);

    RegDeleteKeyW(HKEY_CURRENT_USER, L"Console\\" CONSOLE_TITLE);
}

/* Returns 0 when there is a console with a window */
static UINT Child(void)
{
    HANDLE hOut = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              NULL, OPEN_EXISTING, 0, NULL);
    DWORD Written;
    RECT rc;

    if (hOut == INVALID_HANDLE_VALUE)
        return 1;
    if (!WriteConsoleW(hOut, L"Test", 4, &Written, NULL) || Written != 4)
        return 2;
    /* The window makes its font in another thread */
    Sleep(1000);
    if (!GetClientRect(GetConsoleWindow(), &rc) || IsRectEmpty(&rc))
        return 3;
    if (!WriteConsoleW(hOut, L"Test", 4, &Written, NULL) || Written != 4)
        return 4;
    return 0;
}

START_TEST(ConsoleFont)
{
    static const DWORD s_Family[] = { FF_MODERN | TMPF_TRUETYPE | TMPF_VECTOR, FF_MODERN };
    char **argv;
    UINT i;

    if (winetest_get_mainargs(&argv) >= 3)
        ExitProcess(Child());

    for (i = 0; i < _countof(s_Family); ++i)
    {
        Test_FaceName(L"Lucida Console", s_Family[i]);
        Test_FaceName(L"Tahoma", s_Family[i]); /* Not a fixed width font */
        Test_FaceName(L"There is no such font", s_Family[i]);
    }
}
