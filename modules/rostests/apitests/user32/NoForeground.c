/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for window messages while no thread is in the foreground
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

static HWND CreateFrame(PCWSTR Class, DWORD ExStyle, DWORD Style, HWND Parent, PVOID Param)
{
    HWND hwnd = CreateWindowExW(ExStyle, Class, L"NoForeground", Style | WS_VISIBLE,
                                10, 10, 200, 150, Parent, NULL, GetModuleHandleW(NULL), Param);
    ok(hwnd != NULL, "CreateWindowEx failed: %lu\n", GetLastError());
    return hwnd;
}

static DWORD WINAPI ForegroundThread(PVOID Parameter)
{
    HWND hwnd;

    ok(SetThreadDesktop((HDESK)Parameter), "SetThreadDesktop failed: %lu\n", GetLastError());
    hwnd = CreateFrame(L"static", 0, WS_POPUP, NULL, NULL);
    SetForegroundWindow(hwnd);
    ok(GetForegroundWindow() == hwnd, "The window is not in the foreground\n");
    DestroyWindow(hwnd);
    return 0;
}

static DWORD WINAPI DesktopThread(PVOID Parameter)
{
    CLIENTCREATESTRUCT Client = { NULL, 1 };
    HWND hwndFrame, hwndClient, hwndChild, hwndPopup, hwndTop;
    HANDLE Thread;

    ok(SetThreadDesktop((HDESK)Parameter), "SetThreadDesktop failed: %lu\n", GetLastError());
    ok(SwitchDesktop((HDESK)Parameter), "SwitchDesktop failed: %lu\n", GetLastError());

    /* None of these windows can become active by itself */
    hwndFrame = CreateFrame(L"static", WS_EX_NOACTIVATE, WS_POPUP, NULL, NULL);
    hwndClient = CreateFrame(L"mdiclient", 0, WS_CHILD, hwndFrame, &Client);
    hwndChild = CreateFrame(L"static", WS_EX_MDICHILD, WS_CHILD | WS_CAPTION, hwndClient, NULL);

    /* The last foreground thread ends */
    Thread = CreateThread(NULL, 0, ForegroundThread, Parameter, 0, NULL);
    ok(WaitForSingleObject(Thread, 20000) == WAIT_OBJECT_0, "The thread did not end\n");
    CloseHandle(Thread);
    ok(GetForegroundWindow() == NULL, "There is a foreground window: %p\n", GetForegroundWindow());

    trace("Drawing the frame of an MDI child\n");
    ok(DefWindowProcW(hwndChild, WM_NCPAINT, 1, 0) == 0, "WM_NCPAINT failed\n");
    ok(RedrawWindow(hwndChild, NULL, NULL, RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW),
       "RedrawWindow failed: %lu\n", GetLastError());

    /* A click on a disabled window looks for its popup */
    hwndPopup = CreateFrame(L"static", WS_EX_NOACTIVATE, WS_POPUP, hwndFrame, NULL);
    hwndTop = CreateFrame(L"static", WS_EX_NOACTIVATE | WS_EX_TOPMOST, WS_POPUP, NULL, NULL);
    ok(GetForegroundWindow() == NULL, "There is a foreground window: %p\n", GetForegroundWindow());
    trace("Clicking the owner of a popup\n");
    DefWindowProcW(hwndFrame, WM_SETCURSOR, (WPARAM)hwndFrame, MAKELPARAM(HTERROR, WM_LBUTTONDOWN));
    ok(IsWindow(hwndPopup), "The popup is gone\n");

    DestroyWindow(hwndTop);
    DestroyWindow(hwndFrame);
    return 0;
}

START_TEST(NoForeground)
{
    HDESK hOld, hDesk;
    HANDLE Thread;

    hOld = OpenInputDesktop(0, FALSE, DESKTOP_SWITCHDESKTOP);
    ok(hOld != NULL, "OpenInputDesktop failed: %lu\n", GetLastError());
    hDesk = CreateDesktopW(L"NoForeground", NULL, NULL, 0, GENERIC_ALL, NULL);
    ok(hDesk != NULL, "CreateDesktop failed: %lu\n", GetLastError());
    if (!hOld || !hDesk)
        return;

    Thread = CreateThread(NULL, 0, DesktopThread, hDesk, 0, NULL);
    ok(WaitForSingleObject(Thread, 30000) == WAIT_OBJECT_0, "The thread did not end\n");
    CloseHandle(Thread);

    ok(SwitchDesktop(hOld), "SwitchDesktop failed: %lu\n", GetLastError());
    CloseDesktop(hOld);
    CloseDesktop(hDesk);
}
