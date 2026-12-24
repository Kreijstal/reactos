/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for windows that are destroyed again while DestroyWindow destroys them
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

static HWND s_hwndVictim;
static UINT s_uTrigger;
static UINT s_cTriggered, s_cDestroy, s_cNcDestroy;

static LRESULT CALLBACK
VictimProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    if (hwnd == s_hwndVictim)
    {
        if (uMsg == WM_DESTROY)
            s_cDestroy++;
        else if (uMsg == WM_NCDESTROY)
            s_cNcDestroy++;

        if (uMsg == s_uTrigger && !s_cTriggered)
        {
            s_cTriggered++;
            DestroyWindow(hwnd);
        }
    }
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

static HWND
CreateVictim(HWND hwndParent, DWORD dwStyle)
{
    return CreateWindowExW(0, L"DestroyWindowTest", NULL, dwStyle, 0, 0, 50, 50,
                           hwndParent, NULL, GetModuleHandleW(NULL), NULL);
}

/* The parent is destroyed, and the child destroys itself when it gets the message */
static void
Test_Child(UINT uTrigger, BOOL bClipboard)
{
    HWND hwndParent, hwndChild;
    BOOL ret;
    UINT i;

    for (i = 0; i < 20; i++)
    {
        s_hwndVictim = NULL;
        s_uTrigger = uTrigger;
        s_cTriggered = s_cDestroy = s_cNcDestroy = 0;

        hwndParent = CreateVictim(NULL, WS_POPUP);
        ok(hwndParent != NULL, "No parent\n");
        hwndChild = CreateVictim(hwndParent, WS_CHILD);
        ok(hwndChild != NULL, "No child\n");
        if (!hwndParent || !hwndChild)
            return;

        SetActiveWindow(hwndParent);
        SetFocus(hwndChild);
        ok(GetFocus() == hwndChild, "The focus is %p, not %p\n", GetFocus(), hwndChild);

        if (bClipboard)
        {
            ok(OpenClipboard(hwndChild), "OpenClipboard failed\n");
            ok(EmptyClipboard(), "EmptyClipboard failed\n");
            ok(CloseClipboard(), "CloseClipboard failed\n");
            ok(GetClipboardOwner() == hwndChild, "The owner is %p\n", GetClipboardOwner());
        }

        s_hwndVictim = hwndChild;
        ret = DestroyWindow(hwndParent);
        ok(ret, "DestroyWindow failed\n");

        ok(s_cTriggered == 1, "Message 0x%x: %u times\n", uTrigger, s_cTriggered);
        ok(s_cNcDestroy == 1, "Message 0x%x: %u WM_NCDESTROY\n", uTrigger, s_cNcDestroy);
        ok(s_cDestroy >= 1, "Message 0x%x: no WM_DESTROY\n", uTrigger);
        ok(!IsWindow(hwndChild), "Message 0x%x: the child is there\n", uTrigger);
        ok(!IsWindow(hwndParent), "Message 0x%x: the parent is there\n", uTrigger);
        if (bClipboard)
            ok(GetClipboardOwner() == NULL, "The owner is %p\n", GetClipboardOwner());
    }
}

START_TEST(DestroyWindow)
{
    WNDCLASSW wc = { 0 };

    wc.lpfnWndProc = VictimProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"DestroyWindowTest";
    ok(RegisterClassW(&wc) != 0, "RegisterClassW failed\n");

    /* The focus goes to the parent before the child gets WM_DESTROY */
    Test_Child(WM_KILLFOCUS, FALSE);
    Test_Child(WM_KILLFOCUS, TRUE);
    Test_Child(WM_DESTROY, FALSE);
    /* The owner of the clipboard gets this one before WM_DESTROY */
    Test_Child(WM_RENDERALLFORMATS, TRUE);

    UnregisterClassW(L"DestroyWindowTest", GetModuleHandleW(NULL));
}
