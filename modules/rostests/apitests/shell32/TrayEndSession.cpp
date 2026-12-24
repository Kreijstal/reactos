/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for WM_ENDSESSION in the taskbar
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

/*
 * The shell runs the commands of the RunOnce key before it creates the desktop
 * window. A session can end at that time, so the taskbar must be able to handle
 * WM_ENDSESSION with and without a desktop window. Start this test from the
 * RunOnce key to test the second case.
 */

#include "shelltest.h"

static BOOL CALLBACK CloseBoxProc(HWND hWnd, LPARAM lParam)
{
    WCHAR szClass[16];

    if (GetClassNameW(hWnd, szClass, _countof(szClass)) && !lstrcmpW(szClass, L"#32770") &&
        GetDlgItem(hWnd, IDIGNORE))
    {
        ++*(int *)lParam;
        PostMessageW(hWnd, WM_COMMAND, IDIGNORE, 0);
    }
    return TRUE;
}

START_TEST(TrayEndSession)
{
    HWND hwndTray = FindWindowW(L"Shell_TrayWnd", NULL);
    DWORD_PTR dwResult = 0xdead;
    LRESULT ret;
    int nBoxes = 0;

    if (!hwndTray)
    {
        skip("There is no taskbar\n");
        return;
    }
    trace("The desktop window is %p\n", FindWindowW(L"Progman", NULL));

    ret = SendMessageTimeoutW(hwndTray, WM_ENDSESSION, TRUE, ENDSESSION_LOGOFF,
                              SMTO_NORMAL, 5000, &dwResult);
    ok(ret != 0, "The taskbar did not answer WM_ENDSESSION, error %lu\n", GetLastError());
    ok(dwResult == 0, "dwResult is %Iu\n", dwResult);

    /* An assertion in the shell shows a message box. Close it, so that the shell can go on. */
    EnumThreadWindows(GetWindowThreadProcessId(hwndTray, NULL), CloseBoxProc, (LPARAM)&nBoxes);
    ok(nBoxes == 0, "The taskbar shows %d message boxes\n", nBoxes);
}
