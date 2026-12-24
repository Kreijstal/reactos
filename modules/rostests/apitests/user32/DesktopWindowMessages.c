/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for messages that concern the parent, sent to the desktop window
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "precomp.h"

/* The desktop window has no parent. The default window procedure must cope with that. */
static void Send(HWND hwnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    DWORD_PTR dwResult = 0xdead;
    LRESULT ret;

    ret = SendMessageTimeoutW(hwnd, Msg, wParam, lParam, SMTO_NORMAL, 5000, &dwResult);
    ok(ret != 0, "Message 0x%x (wParam 0x%Ix) was not answered, error %lu\n", Msg, wParam, GetLastError());
    ok(IsWindow(hwnd), "The desktop window is gone after message 0x%x\n", Msg);
}

START_TEST(DesktopWindowMessages)
{
    HWND hwnd = GetDesktopWindow();
    HELPINFO hi = { sizeof(hi), HELPINFO_WINDOW };
    RECT rcBefore, rcAfter;

    ok(GetAncestor(hwnd, GA_PARENT) == NULL, "The desktop window has a parent\n");
    ok(GetAncestor(hwnd, GA_ROOT) == NULL, "The desktop window has a root\n");
    GetWindowRect(hwnd, &rcBefore);

    Send(hwnd, WM_APPCOMMAND, (WPARAM)hwnd, MAKELPARAM(0, FAPPCOMMAND_MOUSE | APPCOMMAND_BROWSER_BACKWARD));
    Send(hwnd, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON1), MAKELPARAM(1, 1));
    Send(hwnd, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON2), MAKELPARAM(1, 1));
    Send(hwnd, WM_NCXBUTTONUP, MAKEWPARAM(HTCLIENT, XBUTTON1), MAKELPARAM(1, 1));
    hi.hItemHandle = hwnd;
    Send(hwnd, WM_HELP, 0, (LPARAM)&hi);

    /* Alt+F4 closes the root of the window */
    Send(hwnd, WM_SYSKEYDOWN, VK_F4, MAKELPARAM(1, KF_ALTDOWN));

    /* Alt and F10 open the menu of the root of the window */
    Send(hwnd, WM_SYSKEYDOWN, VK_MENU, MAKELPARAM(1, KF_ALTDOWN));
    Send(hwnd, WM_SYSKEYUP, VK_MENU, MAKELPARAM(1, KF_UP));
    Send(hwnd, WM_KEYDOWN, VK_F10, 1);
    Send(hwnd, WM_KEYUP, VK_F10, MAKELPARAM(1, KF_UP));

    ok(GetWindow(hwnd, GW_ENABLEDPOPUP) == NULL, "The desktop window has an enabled popup\n");

    GetWindowRect(hwnd, &rcAfter);
    ok(EqualRect(&rcBefore, &rcAfter), "The desktop window was moved or resized\n");
}
