/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test top-level windows on each monitor of a multi-monitor desktop
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#define MAX_TEST_MONITORS 16

typedef struct _MM_MONITORS
{
    UINT Count;
    MONITORINFOEXW Info[MAX_TEST_MONITORS];
} MM_MONITORS;

static MINMAXINFO s_MinMax;
static UINT s_cMinMax;

static BOOL CALLBACK
MmCollectProc(HMONITOR hMonitor, HDC hdc, LPRECT prc, LPARAM lParam)
{
    MM_MONITORS *pList = (MM_MONITORS *)lParam;

    if (pList->Count < MAX_TEST_MONITORS)
    {
        pList->Info[pList->Count].cbSize = sizeof(pList->Info[0]);
        if (GetMonitorInfoW(hMonitor, (MONITORINFO *)&pList->Info[pList->Count]))
            pList->Count++;
    }
    return TRUE;
}

static LRESULT CALLBACK
MmWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    LRESULT lResult = DefWindowProcW(hwnd, uMsg, wParam, lParam);

    if (uMsg == WM_GETMINMAXINFO)
    {
        s_MinMax = *(MINMAXINFO *)lParam;
        s_cMinMax++;
    }
    return lResult;
}

static HWND
MmCreateWindow(const RECT *prcWork)
{
    return CreateWindowExW(0, L"MmTestWindow", L"MultiMonitorWindows",
                           WS_OVERLAPPEDWINDOW,
                           prcWork->left + 50, prcWork->top + 50, 300, 200,
                           NULL, NULL, GetModuleHandleW(NULL), NULL);
}

static void
MmFlush(void)
{
    MSG msg;

    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
}

static UINT s_uShellHook;
static HWND s_hwndWatched;
static WPARAM s_ShellCode;

static LRESULT CALLBACK
MmShellHookProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    if (uMsg == s_uShellHook && (HWND)lParam == s_hwndWatched &&
        (wParam & ~HSHELL_HIGHBIT) == HSHELL_WINDOWACTIVATED)
    {
        s_ShellCode = wParam;
    }
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

/* A window that covers its monitor is a full-screen (rude) app on any monitor */
static void
TestFullscreen(const MONITORINFOEXW *pMon)
{
    const RECT *prc = &pMon->rcMonitor;
    HWND hwndHook, hwnd;
    DWORD dwStart;

    hwndHook = CreateWindowExW(0, L"MmShellHook", L"", WS_POPUP, 0, 0, 0, 0,
                               NULL, NULL, GetModuleHandleW(NULL), NULL);
    ok(hwndHook != NULL, "%ls: no shell hook window\n", pMon->szDevice);
    if (!hwndHook)
        return;
    ok(RegisterShellHookWindow(hwndHook), "%ls: RegisterShellHookWindow failed\n", pMon->szDevice);

    hwnd = CreateWindowExW(0, L"MmTestWindow", L"MultiMonitorWindows full screen", WS_POPUP,
                           prc->left, prc->top, prc->right - prc->left, prc->bottom - prc->top,
                           NULL, NULL, GetModuleHandleW(NULL), NULL);
    ok(hwnd != NULL, "%ls: CreateWindowEx failed\n", pMon->szDevice);
    s_hwndWatched = hwnd;
    s_ShellCode = 0;
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);

    for (dwStart = GetTickCount(); GetTickCount() - dwStart < 1000 && !s_ShellCode; )
    {
        MmFlush();
        Sleep(10);
    }
    ok(s_ShellCode == HSHELL_RUDEAPPACTIVATED, "%ls: window covering %s activated with shell code 0x%Ix\n",
       pMon->szDevice, wine_dbgstr_rect(prc), s_ShellCode);

    s_hwndWatched = NULL;
    DestroyWindow(hwnd);
    DeregisterShellHookWindow(hwndHook);
    DestroyWindow(hwndHook);
    MmFlush();
}

static void
TestMaximize(const MONITORINFOEXW *pMon, const MONITORINFO *pPrimary)
{
    HWND hwnd;
    RECT rc, rcExpect;
    LONG inc;
    HMONITOR hMon;
    MONITORINFOEXW mi;
    WINDOWPLACEMENT wp;

    hwnd = MmCreateWindow(&pMon->rcWork);
    ok(hwnd != NULL, "%ls: CreateWindowExW failed: %lu\n", pMon->szDevice, GetLastError());
    if (!hwnd)
        return;

    hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    mi.cbSize = sizeof(mi);
    ok(hMon && GetMonitorInfoW(hMon, (MONITORINFO *)&mi) && !wcscmp(mi.szDevice, pMon->szDevice),
       "%ls: the restored window is not on its monitor\n", pMon->szDevice);

    s_cMinMax = 0;
    ShowWindow(hwnd, SW_SHOWMAXIMIZED);
    MmFlush();
    ok(s_cMinMax != 0, "%ls: no WM_GETMINMAXINFO\n", pMon->szDevice);
    ok(IsZoomed(hwnd), "%ls: not maximized\n", pMon->szDevice);

    /* MSDN MINMAXINFO: the message describes the maximized window on the primary
     * monitor, even when the window maximizes onto another monitor */
    inc = -s_MinMax.ptMaxPosition.x;
    ok(inc > 0 && s_MinMax.ptMaxPosition.y == -inc,
       "%ls: ptMaxPosition (%ld,%ld)\n", pMon->szDevice,
       s_MinMax.ptMaxPosition.x, s_MinMax.ptMaxPosition.y);
    ok(s_MinMax.ptMaxSize.x == pPrimary->rcMonitor.right - pPrimary->rcMonitor.left + 2 * inc &&
       s_MinMax.ptMaxSize.y == pPrimary->rcMonitor.bottom - pPrimary->rcMonitor.top + 2 * inc,
       "%ls: ptMaxSize %ldx%ld, primary monitor %ldx%ld, frame %ld\n", pMon->szDevice,
       s_MinMax.ptMaxSize.x, s_MinMax.ptMaxSize.y,
       pPrimary->rcMonitor.right - pPrimary->rcMonitor.left,
       pPrimary->rcMonitor.bottom - pPrimary->rcMonitor.top, inc);

    /* The window maximizes over the work area of its own monitor */
    rcExpect = pMon->rcWork;
    InflateRect(&rcExpect, inc, inc);
    GetWindowRect(hwnd, &rc);
    ok(EqualRect(&rc, &rcExpect), "%ls: maximized to (%ld,%ld)-(%ld,%ld), expected (%ld,%ld)-(%ld,%ld)\n",
       pMon->szDevice, rc.left, rc.top, rc.right, rc.bottom,
       rcExpect.left, rcExpect.top, rcExpect.right, rcExpect.bottom);
    hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    ok(hMon && GetMonitorInfoW(hMon, (MONITORINFO *)&mi) && !wcscmp(mi.szDevice, pMon->szDevice),
       "%ls: the maximized window is not on its monitor\n", pMon->szDevice);

    /* Restore, minimize, then maximize from the minimized state: the window
     * maximizes onto the monitor of its restored position */
    ShowWindow(hwnd, SW_RESTORE);
    ShowWindow(hwnd, SW_MINIMIZE);
    MmFlush();
    ShowWindow(hwnd, SW_SHOWMAXIMIZED);
    MmFlush();
    GetWindowRect(hwnd, &rc);
    ok(EqualRect(&rc, &rcExpect), "%ls: maximized from minimized to (%ld,%ld)-(%ld,%ld), expected (%ld,%ld)-(%ld,%ld)\n",
       pMon->szDevice, rc.left, rc.top, rc.right, rc.bottom,
       rcExpect.left, rcExpect.top, rcExpect.right, rcExpect.bottom);

    /* The restored position is kept on the monitor */
    wp.length = sizeof(wp);
    ok(GetWindowPlacement(hwnd, &wp), "%ls: GetWindowPlacement failed\n", pMon->szDevice);
    ShowWindow(hwnd, SW_RESTORE);
    MmFlush();
    GetWindowRect(hwnd, &rc);
    ok(rc.left == pMon->rcWork.left + 50 && rc.top == pMon->rcWork.top + 50 &&
       rc.right - rc.left == 300 && rc.bottom - rc.top == 200,
       "%ls: restored to (%ld,%ld)-(%ld,%ld)\n", pMon->szDevice, rc.left, rc.top, rc.right, rc.bottom);

    /* A double click on the top edge stretches the window over the height of
     * the work area of its own monitor */
    SendMessageW(hwnd, WM_NCLBUTTONDBLCLK, HTTOP, MAKELPARAM(rc.left + 100, rc.top));
    MmFlush();
    GetWindowRect(hwnd, &rc);
    ok(rc.left == pMon->rcWork.left + 50 && rc.right - rc.left == 300 &&
       labs(rc.top - pMon->rcWork.top) <= inc && labs(rc.bottom - pMon->rcWork.bottom) <= inc,
       "%ls: vertically maximized to (%ld,%ld)-(%ld,%ld), work area (%ld,%ld)-(%ld,%ld)\n",
       pMon->szDevice, rc.left, rc.top, rc.right, rc.bottom,
       pMon->rcWork.left, pMon->rcWork.top, pMon->rcWork.right, pMon->rcWork.bottom);

    DestroyWindow(hwnd);
}

static void
TestVirtualScreen(const MM_MONITORS *pList)
{
    RECT rcUnion, rc;
    UINT i;

    SetRectEmpty(&rcUnion);
    for (i = 0; i < pList->Count; i++)
        UnionRect(&rcUnion, &rcUnion, &pList->Info[i].rcMonitor);

    ok(GetSystemMetrics(SM_XVIRTUALSCREEN) == rcUnion.left &&
       GetSystemMetrics(SM_YVIRTUALSCREEN) == rcUnion.top &&
       GetSystemMetrics(SM_CXVIRTUALSCREEN) == rcUnion.right - rcUnion.left &&
       GetSystemMetrics(SM_CYVIRTUALSCREEN) == rcUnion.bottom - rcUnion.top,
       "Virtual screen metrics do not match the monitor union (%ld,%ld)-(%ld,%ld)\n",
       rcUnion.left, rcUnion.top, rcUnion.right, rcUnion.bottom);

    ok(GetClipCursor(&rc), "GetClipCursor failed\n");
    ok(EqualRect(&rc, &rcUnion), "Cursor clip (%ld,%ld)-(%ld,%ld) is not the virtual screen\n",
       rc.left, rc.top, rc.right, rc.bottom);

    /* Like Windows, the desktop window reports the primary monitor, not the
     * virtual screen (winetest user32 sysparams.c test_dpi_mapping) */
    GetWindowRect(GetDesktopWindow(), &rc);
    ok(rc.left == 0 && rc.top == 0 &&
       rc.right == GetSystemMetrics(SM_CXSCREEN) && rc.bottom == GetSystemMetrics(SM_CYSCREEN),
       "Desktop window (%ld,%ld)-(%ld,%ld) is not the primary monitor\n",
       rc.left, rc.top, rc.right, rc.bottom);
}

static void
TestAbsoluteInput(void)
{
    static const struct { LONG dx, dy; BOOL bVirtual; } Tests[] =
    {
        { 0, 0, TRUE }, { 65535, 65535, TRUE }, { 32768, 32768, TRUE },
        { 0, 0, FALSE }, { 65535, 65535, FALSE },
    };
    LONG vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    LONG vcx = GetSystemMetrics(SM_CXVIRTUALSCREEN), vcy = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    LONG cx = GetSystemMetrics(SM_CXSCREEN), cy = GetSystemMetrics(SM_CYSCREEN);
    POINT ptOld, pt;
    UINT i;

    GetCursorPos(&ptOld);
    for (i = 0; i < ARRAYSIZE(Tests); i++)
    {
        INPUT in = { 0 };
        LONG ex, ey;

        in.type = INPUT_MOUSE;
        in.mi.dx = Tests[i].dx;
        in.mi.dy = Tests[i].dy;
        in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE |
                        (Tests[i].bVirtual ? MOUSEEVENTF_VIRTUALDESK : 0);
        ok(SendInput(1, &in, sizeof(in)) == 1, "%u: SendInput failed\n", i);
        MmFlush();
        GetCursorPos(&pt);

        /* MSDN MOUSEINPUT: (0,0) to (65535,65535) map onto the virtual desktop
         * with MOUSEEVENTF_VIRTUALDESK, else onto the primary monitor */
        if (Tests[i].bVirtual)
        {
            ex = vx + MulDiv(Tests[i].dx, vcx, 65536);
            ey = vy + MulDiv(Tests[i].dy, vcy, 65536);
        }
        else
        {
            ex = MulDiv(Tests[i].dx, cx, 65536);
            ey = MulDiv(Tests[i].dy, cy, 65536);
        }
        ok(labs(pt.x - ex) <= 1 && labs(pt.y - ey) <= 1, "%u: cursor at (%ld,%ld), expected (%ld,%ld)\n",
           i, pt.x, pt.y, ex, ey);
    }
    SetCursorPos(ptOld.x, ptOld.y);
}

START_TEST(MultiMonitorWindows)
{
    MM_MONITORS List = { 0 };
    const MONITORINFO *pPrimary = NULL;
    WNDCLASSW wc = { 0 };
    UINT i;

    EnumDisplayMonitors(NULL, NULL, MmCollectProc, (LPARAM)&List);
    ok(List.Count == (UINT)GetSystemMetrics(SM_CMONITORS), "%u monitors, SM_CMONITORS %d\n",
       List.Count, GetSystemMetrics(SM_CMONITORS));
    for (i = 0; i < List.Count; i++)
    {
        if (List.Info[i].dwFlags & MONITORINFOF_PRIMARY)
            pPrimary = (const MONITORINFO *)&List.Info[i];
    }
    ok(pPrimary != NULL, "No primary monitor\n");
    if (!pPrimary)
        return;

    TestVirtualScreen(&List);
    TestAbsoluteInput();

    if (List.Count < 2)
    {
        skip("One monitor only\n");
        return;
    }

    wc.lpfnWndProc = MmWndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"MmTestWindow";
    ok(RegisterClassW(&wc) != 0, "RegisterClassW failed\n");

    wc.lpfnWndProc = MmShellHookProc;
    wc.lpszClassName = L"MmShellHook";
    ok(RegisterClassW(&wc) != 0, "RegisterClassW failed\n");
    s_uShellHook = RegisterWindowMessageW(L"SHELLHOOK");

    for (i = 0; i < List.Count; i++)
    {
        TestMaximize(&List.Info[i], pPrimary);
        TestFullscreen(&List.Info[i]);
    }

    UnregisterClassW(L"MmShellHook", GetModuleHandleW(NULL));
    UnregisterClassW(L"MmTestWindow", GetModuleHandleW(NULL));
}
