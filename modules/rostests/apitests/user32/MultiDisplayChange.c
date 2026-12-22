/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test display mode changes, and displays leaving and joining
 *              the desktop, on a desktop of several displays
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

typedef struct _FIND_MONITOR
{
    PCWSTR pszDevice;
    RECT rcMonitor;
    UINT cMonitors;
    BOOL bFound;
} FIND_MONITOR;

static BOOL CALLBACK
FindMonitorProc(HMONITOR hMonitor, HDC hdc, LPRECT prc, LPARAM lParam)
{
    FIND_MONITOR *pFind = (FIND_MONITOR *)lParam;
    MONITORINFOEXW Info;

    pFind->cMonitors++;
    ZeroMemory(&Info, sizeof(Info));
    Info.cbSize = sizeof(Info);
    if (GetMonitorInfoW(hMonitor, (MONITORINFO *)&Info) &&
        pFind->pszDevice && !lstrcmpiW(Info.szDevice, pFind->pszDevice))
    {
        pFind->rcMonitor = Info.rcMonitor;
        pFind->bFound = TRUE;
    }
    return TRUE;
}

/* The monitor of a display, and how many monitors there are */
static BOOL
FindMonitor(PCWSTR pszDevice, RECT *prc, UINT *pcMonitors)
{
    FIND_MONITOR Find;

    ZeroMemory(&Find, sizeof(Find));
    Find.pszDevice = pszDevice;
    EnumDisplayMonitors(NULL, NULL, FindMonitorProc, (LPARAM)&Find);
    if (prc)
        *prc = Find.rcMonitor;
    if (pcMonitors)
        *pcMonitors = Find.cMonitors;
    return Find.bFound;
}

static DWORD
GetDeviceStateFlags(PCWSTR pszDevice)
{
    DISPLAY_DEVICEW dd;
    DWORD iDev;

    for (iDev = 0; ; iDev++)
    {
        ZeroMemory(&dd, sizeof(dd));
        dd.cb = sizeof(dd);
        if (!EnumDisplayDevicesW(NULL, iDev, &dd, 0))
            return 0;
        if (!lstrcmpiW(dd.DeviceName, pszDevice))
            return dd.StateFlags;
    }
}

/* What is drawn on the screen at a point can be read back there */
static void
CheckScreenPixel(int x, int y, const char *pszWhat)
{
    HDC hdc = GetDC(NULL);
    COLORREF cr = RGB(0x12, 0x34, 0x56), crOld, crRead;

    ok(hdc != NULL, "%s: GetDC(NULL) failed\n", pszWhat);
    if (!hdc)
        return;

    crOld = GetPixel(hdc, x, y);
    ok(crOld != CLR_INVALID, "%s: GetPixel(%d,%d) is CLR_INVALID\n", pszWhat, x, y);
    SetPixel(hdc, x, y, cr);
    crRead = GetPixel(hdc, x, y);
    ok(crRead == cr, "%s: pixel (%d,%d) is 0x%06lx, expected 0x%06lx\n", pszWhat, x, y, crRead, cr);
    SetPixel(hdc, x, y, crOld);
    ReleaseDC(NULL, hdc);
}

static void
CheckDesktop(UINT cMonitors, const char *pszWhat)
{
    RECT rcVirtual, rc;
    HDC hdc;

    ok(GetSystemMetrics(SM_CMONITORS) == (int)cMonitors, "%s: SM_CMONITORS %d, expected %u\n",
       pszWhat, GetSystemMetrics(SM_CMONITORS), cMonitors);

    SetRect(&rcVirtual,
            GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
            GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
            GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN));

    /* As on Windows, the desktop window reports the primary monitor, not the
     * virtual screen (winetest user32 sysparams.c test_dpi_mapping) */
    GetWindowRect(GetDesktopWindow(), &rc);
    ok(rc.left == 0 && rc.top == 0 &&
       rc.right == GetSystemMetrics(SM_CXSCREEN) && rc.bottom == GetSystemMetrics(SM_CYSCREEN),
       "%s: desktop window %s, virtual screen %s\n",
       pszWhat, wine_dbgstr_rect(&rc), wine_dbgstr_rect(&rcVirtual));

    /* The virtual screen covers the primary monitor */
    ok(rcVirtual.left <= 0 && rcVirtual.top <= 0 &&
       rcVirtual.right >= GetSystemMetrics(SM_CXSCREEN) && rcVirtual.bottom >= GetSystemMetrics(SM_CYSCREEN),
       "%s: virtual screen %s\n", pszWhat, wine_dbgstr_rect(&rcVirtual));

    /* The screen DC reports the primary display */
    hdc = GetDC(NULL);
    ok(GetDeviceCaps(hdc, HORZRES) == GetSystemMetrics(SM_CXSCREEN), "%s: HORZRES %d, SM_CXSCREEN %d\n",
       pszWhat, GetDeviceCaps(hdc, HORZRES), GetSystemMetrics(SM_CXSCREEN));
    ok(GetDeviceCaps(hdc, VERTRES) == GetSystemMetrics(SM_CYSCREEN), "%s: VERTRES %d, SM_CYSCREEN %d\n",
       pszWhat, GetDeviceCaps(hdc, VERTRES), GetSystemMetrics(SM_CYSCREEN));
    ReleaseDC(NULL, hdc);

    CheckScreenPixel(10, 10, pszWhat);
}

/* A mode of the display other than the current one, in its colour depth */
static BOOL
FindOtherMode(PCWSTR pszDevice, const DEVMODEW *pdmCurrent, DEVMODEW *pdm)
{
    DWORD iMode;
    BOOL bFound = FALSE;

    for (iMode = 0; ; iMode++)
    {
        DEVMODEW dm;

        ZeroMemory(&dm, sizeof(dm));
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsW(pszDevice, iMode, &dm))
            break;
        if (dm.dmBitsPerPel != pdmCurrent->dmBitsPerPel ||
            (dm.dmPelsWidth == pdmCurrent->dmPelsWidth && dm.dmPelsHeight == pdmCurrent->dmPelsHeight) ||
            dm.dmPelsWidth < 640 || dm.dmPelsHeight < 480)
        {
            continue;
        }

        /* Prefer 800x600, which every adapter has */
        if (!bFound || (dm.dmPelsWidth == 800 && dm.dmPelsHeight == 600))
        {
            *pdm = dm;
            bFound = TRUE;
        }
    }

    return bFound;
}

static void
TestModeChange(PCWSTR pszSecondary, const DEVMODEW *pdmOrig, const RECT *prcOrig)
{
    DEVMODEW dm;
    RECT rc;
    UINT cMonitors;
    LONG lRet;
    int i;

    if (!FindOtherMode(pszSecondary, pdmOrig, &dm))
    {
        skip("'%ls' has no other mode\n", pszSecondary);
        return;
    }

    for (i = 0; i < 2; i++)
    {
        /* The display changes its mode, the desktop gets a surface of its new size */
        dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
        lRet = ChangeDisplaySettingsExW(pszSecondary, &dm, NULL, 0, NULL);
        ok(lRet == DISP_CHANGE_SUCCESSFUL, "Mode change %d: ChangeDisplaySettingsEx(%lux%lu) returned %ld\n",
           i, dm.dmPelsWidth, dm.dmPelsHeight, lRet);
        ok(FindMonitor(pszSecondary, &rc, &cMonitors), "Mode change %d: no monitor for '%ls'\n", i, pszSecondary);
        ok(cMonitors == 2, "Mode change %d: %u monitors\n", i, cMonitors);
        ok(rc.right - rc.left == (LONG)dm.dmPelsWidth && rc.bottom - rc.top == (LONG)dm.dmPelsHeight,
           "Mode change %d: monitor %s, expected %lux%lu\n", i, wine_dbgstr_rect(&rc), dm.dmPelsWidth, dm.dmPelsHeight);
        CheckDesktop(2, "after the mode change");
        CheckScreenPixel(rc.left + 10, rc.top + 10, "secondary after the mode change");

        /* And back */
        lRet = ChangeDisplaySettingsExW(pszSecondary, (DEVMODEW *)pdmOrig, NULL, 0, NULL);
        ok(lRet == DISP_CHANGE_SUCCESSFUL, "Mode change %d: restoring returned %ld\n", i, lRet);
        ok(FindMonitor(pszSecondary, &rc, &cMonitors), "Mode change %d: no monitor for '%ls'\n", i, pszSecondary);
        ok(EqualRect(&rc, prcOrig), "Mode change %d: monitor %s, expected %s\n",
           i, wine_dbgstr_rect(&rc), wine_dbgstr_rect(prcOrig));
        CheckDesktop(2, "after restoring the mode");
        CheckScreenPixel(rc.left + 10, rc.top + 10, "secondary after restoring the mode");
    }
}

static void
PumpMessages(void)
{
    MSG msg;

    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
}

static void
RegisterTestClass(void)
{
    WNDCLASSW wc;

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hbrBackground = GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = L"MultiDisplayChange";
    RegisterClassW(&wc);
}

/* A plain window at a place on the screen */
static HWND
CreateTestWindow(int x, int y)
{
    RegisterTestClass();
    return CreateWindowExW(0, L"MultiDisplayChange", L"MultiDisplayChange", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                           x, y, 200, 150, NULL, NULL, GetModuleHandleW(NULL), NULL);
}

/* The window lies entirely in the work area of a monitor */
static BOOL
IsOnMonitor(HWND hwnd)
{
    MONITORINFO mi;
    RECT rc, rcInter;
    HMONITOR hmon;

    GetWindowRect(hwnd, &rc);
    hmon = MonitorFromRect(&rc, MONITOR_DEFAULTTONULL);
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!hmon || !GetMonitorInfoW(hmon, &mi))
        return FALSE;
    return IntersectRect(&rcInter, &rc, &mi.rcWork) && EqualRect(&rcInter, &rc);
}

static void
TestDetachAttach(PCWSTR pszSecondary, const DEVMODEW *pdmOrig, const RECT *prcOrig)
{
    DEVMODEW dm;
    RECT rc;
    UINT cMonitors;
    LONG lRet;
    int i;

    for (i = 0; i < 2; i++)
    {
        HWND hwndPrimary, hwndSecondary;
        RECT rcPrimary, rcSecondary, rcBefore;

        /* A window on each display */
        hwndPrimary = CreateTestWindow(100, 100);
        hwndSecondary = CreateTestWindow(prcOrig->left + 100, prcOrig->top + 100);
        ok(hwndPrimary && hwndSecondary, "Detach %d: CreateWindowEx failed\n", i);
        PumpMessages();
        GetWindowRect(hwndPrimary, &rcPrimary);
        GetWindowRect(hwndSecondary, &rcSecondary);

        /* Take the display off the desktop: no size, saved, applied later (KB 308216) */
        ZeroMemory(&dm, sizeof(dm));
        dm.dmSize = sizeof(dm);
        dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT;
        lRet = ChangeDisplaySettingsExW(pszSecondary, &dm, NULL, CDS_UPDATEREGISTRY | CDS_NORESET, NULL);
        ok(lRet == DISP_CHANGE_SUCCESSFUL, "Detach %d: ChangeDisplaySettingsEx returned %ld\n", i, lRet);

        /* Nothing changed yet */
        ok(GetSystemMetrics(SM_CMONITORS) == 2, "Detach %d: SM_CMONITORS %d before the change is applied\n",
           i, GetSystemMetrics(SM_CMONITORS));

        lRet = ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL);
        ok(lRet == DISP_CHANGE_SUCCESSFUL, "Detach %d: applying returned %ld\n", i, lRet);

        ok(!FindMonitor(pszSecondary, NULL, &cMonitors), "Detach %d: '%ls' still has a monitor\n", i, pszSecondary);
        ok(cMonitors == 1, "Detach %d: %u monitors\n", i, cMonitors);
        ok(!(GetDeviceStateFlags(pszSecondary) & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP),
           "Detach %d: '%ls' is still attached (flags 0x%lx)\n", i, pszSecondary, GetDeviceStateFlags(pszSecondary));
        ok(GetSystemMetrics(SM_CXVIRTUALSCREEN) == GetSystemMetrics(SM_CXSCREEN) &&
           GetSystemMetrics(SM_CYVIRTUALSCREEN) == GetSystemMetrics(SM_CYSCREEN),
           "Detach %d: virtual screen %dx%d, screen %dx%d\n", i,
           GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN),
           GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
        CheckDesktop(1, "one display");

        /* As on Windows, the window of the display that left moves onto the
         * primary display, with its size; the other window stays */
        PumpMessages();
        GetWindowRect(hwndPrimary, &rcBefore);
        ok(EqualRect(&rcBefore, &rcPrimary), "Detach %d: the window on the primary moved from %s to %s\n",
           i, wine_dbgstr_rect(&rcPrimary), wine_dbgstr_rect(&rcBefore));
        GetWindowRect(hwndSecondary, &rcBefore);
        ok(IsOnMonitor(hwndSecondary), "Detach %d: the window of the display that left is at %s\n",
           i, wine_dbgstr_rect(&rcBefore));
        ok(rcBefore.right - rcBefore.left == rcSecondary.right - rcSecondary.left &&
           rcBefore.bottom - rcBefore.top == rcSecondary.bottom - rcSecondary.top,
           "Detach %d: the window of the display that left is %s, was %s\n",
           i, wine_dbgstr_rect(&rcBefore), wine_dbgstr_rect(&rcSecondary));
        DestroyWindow(hwndPrimary);
        DestroyWindow(hwndSecondary);

        /* And put it back where it was, in its mode */
        dm = *pdmOrig;
        dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
        dm.dmPosition.x = prcOrig->left;
        dm.dmPosition.y = prcOrig->top;
        lRet = ChangeDisplaySettingsExW(pszSecondary, &dm, NULL, CDS_UPDATEREGISTRY | CDS_NORESET, NULL);
        ok(lRet == DISP_CHANGE_SUCCESSFUL, "Attach %d: ChangeDisplaySettingsEx returned %ld\n", i, lRet);
        ok(GetSystemMetrics(SM_CMONITORS) == 1, "Attach %d: SM_CMONITORS %d before the change is applied\n",
           i, GetSystemMetrics(SM_CMONITORS));

        lRet = ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL);
        ok(lRet == DISP_CHANGE_SUCCESSFUL, "Attach %d: applying returned %ld\n", i, lRet);

        ok(FindMonitor(pszSecondary, &rc, &cMonitors), "Attach %d: no monitor for '%ls'\n", i, pszSecondary);
        ok(cMonitors == 2, "Attach %d: %u monitors\n", i, cMonitors);
        ok(EqualRect(&rc, prcOrig), "Attach %d: monitor %s, expected %s\n",
           i, wine_dbgstr_rect(&rc), wine_dbgstr_rect(prcOrig));
        ok(GetDeviceStateFlags(pszSecondary) & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP,
           "Attach %d: '%ls' is not attached (flags 0x%lx)\n", i, pszSecondary, GetDeviceStateFlags(pszSecondary));
        CheckDesktop(2, "two displays");
        CheckScreenPixel(rc.left + 10, rc.top + 10, "secondary after joining");
        CheckScreenPixel(rc.right - 10, rc.bottom - 10, "secondary after joining");
    }
}

/* A display leaves and joins the desktop without the registry: the change
 * applies at once and lasts until the registry settings apply again */
static void
TestDynamicDetachAttach(PCWSTR pszSecondary, const DEVMODEW *pdmOrig, const RECT *prcOrig)
{
    DEVMODEW dm;
    RECT rc;
    UINT cMonitors;
    LONG lRet;

    /* Leaves now */
    ZeroMemory(&dm, sizeof(dm));
    dm.dmSize = sizeof(dm);
    dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT;
    lRet = ChangeDisplaySettingsExW(pszSecondary, &dm, NULL, 0, NULL);
    ok(lRet == DISP_CHANGE_SUCCESSFUL, "Dynamic detach: ChangeDisplaySettingsEx returned %ld\n", lRet);
    ok(!FindMonitor(pszSecondary, NULL, &cMonitors), "Dynamic detach: '%ls' still has a monitor\n", pszSecondary);
    ok(cMonitors == 1, "Dynamic detach: %u monitors\n", cMonitors);
    ok(!(GetDeviceStateFlags(pszSecondary) & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP),
       "Dynamic detach: '%ls' is still attached (flags 0x%lx)\n", pszSecondary, GetDeviceStateFlags(pszSecondary));
    CheckDesktop(1, "dynamic detach");

    /* The registry still has it on the desktop: applying it brings it back */
    lRet = ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL);
    ok(lRet == DISP_CHANGE_SUCCESSFUL, "Registry after dynamic detach: applying returned %ld\n", lRet);
    ok(FindMonitor(pszSecondary, &rc, &cMonitors), "Registry after dynamic detach: no monitor for '%ls'\n", pszSecondary);
    ok(cMonitors == 2, "Registry after dynamic detach: %u monitors\n", cMonitors);
    ok(EqualRect(&rc, prcOrig), "Registry after dynamic detach: monitor %s, expected %s\n",
       wine_dbgstr_rect(&rc), wine_dbgstr_rect(prcOrig));

    /* Leaves, then joins now, in a mode and at a place of its own */
    lRet = ChangeDisplaySettingsExW(pszSecondary, &dm, NULL, 0, NULL);
    ok(lRet == DISP_CHANGE_SUCCESSFUL, "Dynamic detach 2: ChangeDisplaySettingsEx returned %ld\n", lRet);
    ok(!FindMonitor(pszSecondary, NULL, &cMonitors) && cMonitors == 1, "Dynamic detach 2: %u monitors\n", cMonitors);

    dm = *pdmOrig;
    dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    dm.dmPosition.x = prcOrig->left;
    dm.dmPosition.y = prcOrig->top;
    lRet = ChangeDisplaySettingsExW(pszSecondary, &dm, NULL, 0, NULL);
    ok(lRet == DISP_CHANGE_SUCCESSFUL, "Dynamic attach: ChangeDisplaySettingsEx returned %ld\n", lRet);
    ok(FindMonitor(pszSecondary, &rc, &cMonitors), "Dynamic attach: no monitor for '%ls'\n", pszSecondary);
    ok(cMonitors == 2, "Dynamic attach: %u monitors\n", cMonitors);
    ok(EqualRect(&rc, prcOrig), "Dynamic attach: monitor %s, expected %s\n",
       wine_dbgstr_rect(&rc), wine_dbgstr_rect(prcOrig));
    ok(GetDeviceStateFlags(pszSecondary) & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP,
       "Dynamic attach: '%ls' is not attached (flags 0x%lx)\n", pszSecondary, GetDeviceStateFlags(pszSecondary));
    CheckDesktop(2, "dynamic attach");
    CheckScreenPixel(rc.left + 10, rc.top + 10, "secondary after joining dynamically");
}

/* Moves a display to a place on the screen, through the registry as Windows does */
static LONG
MoveDisplay(PCWSTR pszSecondary, const DEVMODEW *pdmOrig, LONG x, LONG y)
{
    DEVMODEW dm;
    LONG lRet;

    dm = *pdmOrig;
    dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    dm.dmPosition.x = x;
    dm.dmPosition.y = y;
    lRet = ChangeDisplaySettingsExW(pszSecondary, &dm, NULL, CDS_UPDATEREGISTRY | CDS_NORESET, NULL);
    if (lRet != DISP_CHANGE_SUCCESSFUL)
        return lRet;
    return ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL);
}

/* What is drawn on the screen at a point shows on the display at its own coordinates */
static void
CheckDisplayPixel(PCWSTR pszDevice, int xScreen, int yScreen, int xDisplay, int yDisplay, const char *pszWhat)
{
    HDC hdcScreen = GetDC(NULL), hdcDisplay = CreateDCW(NULL, pszDevice, NULL, NULL);
    COLORREF cr = RGB(0x65, 0x43, 0x21), crOld, crRead;

    ok(hdcDisplay != NULL, "%s: CreateDC(%ls) failed\n", pszWhat, pszDevice);
    if (hdcScreen && hdcDisplay)
    {
        crOld = GetPixel(hdcScreen, xScreen, yScreen);
        SetPixel(hdcScreen, xScreen, yScreen, cr);
        crRead = GetPixel(hdcDisplay, xDisplay, yDisplay);
        ok(crRead == cr, "%s: screen (%d,%d) is 0x%06lx on '%ls' (%d,%d), expected 0x%06lx\n",
           pszWhat, xScreen, yScreen, crRead, pszDevice, xDisplay, yDisplay, cr);
        SetPixel(hdcScreen, xScreen, yScreen, crOld);
    }
    if (hdcDisplay)
        DeleteDC(hdcDisplay);
    if (hdcScreen)
        ReleaseDC(NULL, hdcScreen);
}

/* A display left of or above the primary one: the virtual screen starts at
 * negative coordinates, the primary display stays at (0,0) */
static void
TestNegativePosition(PCWSTR pszSecondary, const DEVMODEW *pdmOrig, const RECT *prcOrig)
{
    static const struct { int cx, cy; const char *pszWhere; } aPlaces[] =
    {
        { -1,  0, "left of the primary" },
        {  0, -1, "above the primary" },
        { -1, -1, "left of and above the primary" },
    };
    LONG cx = (LONG)pdmOrig->dmPelsWidth, cy = (LONG)pdmOrig->dmPelsHeight;
    static const POINT pt0 = { 0, 0 };
    RECT rc, rcExpected, rcWnd;
    UINT cMonitors, i;
    LONG lRet;
    POINT pt;
    HWND hwnd;

    MONITORINFOEXW miPrimary;

    /* The primary display */
    ZeroMemory(&miPrimary, sizeof(miPrimary));
    miPrimary.cbSize = sizeof(miPrimary);
    ok(GetMonitorInfoW(MonitorFromPoint(pt0, MONITOR_DEFAULTTOPRIMARY), (MONITORINFO *)&miPrimary),
       "GetMonitorInfo failed\n");
    RegisterTestClass();

    for (i = 0; i < ARRAYSIZE(aPlaces); i++)
    {
        const char *pszWhat = aPlaces[i].pszWhere;

        SetRect(&rcExpected, aPlaces[i].cx * cx, aPlaces[i].cy * cy,
                aPlaces[i].cx * cx + cx, aPlaces[i].cy * cy + cy);

        lRet = MoveDisplay(pszSecondary, pdmOrig, rcExpected.left, rcExpected.top);
        ok(lRet == DISP_CHANGE_SUCCESSFUL, "%s: moving the display returned %ld\n", pszWhat, lRet);

        ok(FindMonitor(pszSecondary, &rc, &cMonitors), "%s: no monitor for '%ls'\n", pszWhat, pszSecondary);
        ok(cMonitors == 2, "%s: %u monitors\n", pszWhat, cMonitors);
        ok(EqualRect(&rc, &rcExpected), "%s: monitor %s, expected %s\n",
           pszWhat, wine_dbgstr_rect(&rc), wine_dbgstr_rect(&rcExpected));
        ok(FindMonitor(miPrimary.szDevice, &rc, NULL) && rc.left == 0 && rc.top == 0,
           "%s: primary monitor %s\n", pszWhat, wine_dbgstr_rect(&rc));
        ok(GetSystemMetrics(SM_XVIRTUALSCREEN) == min(0, rcExpected.left) &&
           GetSystemMetrics(SM_YVIRTUALSCREEN) == min(0, rcExpected.top),
           "%s: virtual screen at (%d,%d)\n", pszWhat,
           GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN));
        CheckDesktop(2, pszWhat);

        /* The screen DC is in screen coordinates: (0,0) is the primary display */
        CheckDisplayPixel(miPrimary.szDevice, 10, 10, 10, 10, pszWhat);
        CheckDisplayPixel(pszSecondary, rcExpected.left + 10, rcExpected.top + 10, 10, 10, pszWhat);
        CheckScreenPixel(rcExpected.left + 10, rcExpected.top + 10, pszWhat);

        /* The pointer goes there */
        ok(SetCursorPos(rcExpected.left + 20, rcExpected.top + 30), "%s: SetCursorPos failed\n", pszWhat);
        ok(GetCursorPos(&pt) && pt.x == rcExpected.left + 20 && pt.y == rcExpected.top + 30,
           "%s: pointer at (%ld,%ld)\n", pszWhat, pt.x, pt.y);

        /* Absolute input over the virtual desktop starts at its origin (MSDN MOUSEINPUT) */
        {
            INPUT in = { 0 };
            UINT iTry;

            in.type = INPUT_MOUSE;
            in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
            ok(SendInput(1, &in, sizeof(in)) == 1, "%s: SendInput failed\n", pszWhat);
            for (iTry = 0; iTry < 20; iTry++)
            {
                Sleep(25);
                if (GetCursorPos(&pt) && pt.x == min(0, rcExpected.left) && pt.y == min(0, rcExpected.top))
                    break;
            }
            ok(pt.x == min(0, rcExpected.left) && pt.y == min(0, rcExpected.top),
               "%s: absolute (0,0) put the pointer at (%ld,%ld)\n", pszWhat, pt.x, pt.y);
        }

        /* A window there draws on that display */
        hwnd = CreateWindowExW(WS_EX_TOPMOST, L"MultiDisplayChange", L"", WS_POPUP | WS_VISIBLE,
                               rcExpected.left + 100, rcExpected.top + 100, 100, 80,
                               NULL, NULL, GetModuleHandleW(NULL), NULL);
        ok(hwnd != NULL, "%s: CreateWindowEx failed\n", pszWhat);
        if (hwnd)
        {
            HDC hdc, hdcDisplay;
            RECT rcFill = { 0, 0, 100, 80 };
            HBRUSH hbr = CreateSolidBrush(RGB(0x11, 0x99, 0x55));
            COLORREF cr;

            PumpMessages();
            GetWindowRect(hwnd, &rcWnd);
            ok(rcWnd.left == rcExpected.left + 100 && rcWnd.top == rcExpected.top + 100,
               "%s: window at %s\n", pszWhat, wine_dbgstr_rect(&rcWnd));
            hdc = GetDC(hwnd);
            FillRect(hdc, &rcFill, hbr);
            ReleaseDC(hwnd, hdc);
            hdcDisplay = CreateDCW(NULL, pszSecondary, NULL, NULL);
            cr = GetPixel(hdcDisplay, 150, 140);
            ok(cr == RGB(0x11, 0x99, 0x55), "%s: the window shows 0x%06lx on '%ls'\n", pszWhat, cr, pszSecondary);
            DeleteDC(hdcDisplay);
            DeleteObject(hbr);
            DestroyWindow(hwnd);
        }
    }

    /* And back */
    lRet = MoveDisplay(pszSecondary, pdmOrig, prcOrig->left, prcOrig->top);
    ok(lRet == DISP_CHANGE_SUCCESSFUL, "Restoring the place returned %ld\n", lRet);
    ok(FindMonitor(pszSecondary, &rc, NULL) && EqualRect(&rc, prcOrig), "Restored monitor %s, expected %s\n",
       wine_dbgstr_rect(&rc), wine_dbgstr_rect(prcOrig));
    ok(GetSystemMetrics(SM_XVIRTUALSCREEN) == 0 && GetSystemMetrics(SM_YVIRTUALSCREEN) == 0,
       "Restored virtual screen at (%d,%d)\n", GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN));
    CheckDesktop(2, "restored");
}

/* A display on the desktop moves now to the place given, without the registry.
 * As on Windows (user32_winetest monitor), it then touches the primary
 * display and does not overlap it, moving the least it can to get there. */
static void
TestDynamicPosition(PCWSTR pszSecondary, const DEVMODEW *pdmOrig, const RECT *prcOrig)
{
    LONG cx = (LONG)pdmOrig->dmPelsWidth, cy = (LONG)pdmOrig->dmPelsHeight, cxPrimary;
    static const POINT pt0 = { 0, 0 };
    MONITORINFO miPrimary;
    DEVMODEW dm;
    RECT rc;
    UINT i;
    LONG lRet;
    struct { LONG x, y, xExpected, yExpected; const char *pszWhat; } aPlaces[13];

    ZeroMemory(&miPrimary, sizeof(miPrimary));
    miPrimary.cbSize = sizeof(miPrimary);
    ok(GetMonitorInfoW(MonitorFromPoint(pt0, MONITOR_DEFAULTTOPRIMARY), &miPrimary), "GetMonitorInfo failed\n");
    cxPrimary = miPrimary.rcMonitor.right;

#define PLACE(n, x_, y_, xe, ye, what) \
    aPlaces[n].x = (x_); aPlaces[n].y = (y_); aPlaces[n].xExpected = (xe); aPlaces[n].yExpected = (ye); aPlaces[n].pszWhat = (what)
    PLACE(0, cxPrimary / 2, miPrimary.rcMonitor.bottom, cxPrimary / 2, miPrimary.rcMonitor.bottom, "below, x offset");
    PLACE(1, -cx, miPrimary.rcMonitor.bottom / 2, -cx, miPrimary.rcMonitor.bottom / 2, "left, y offset");
    PLACE(2, cxPrimary / 2, -cy, cxPrimary / 2, -cy, "above, x offset");
    PLACE(3, cxPrimary, miPrimary.rcMonitor.bottom / 2, cxPrimary, miPrimary.rcMonitor.bottom / 2, "right, y offset");
    PLACE(4, 0, miPrimary.rcMonitor.bottom, 0, miPrimary.rcMonitor.bottom, "below");
    PLACE(5, -cx, 0, -cx, 0, "left");
    PLACE(6, 0, -cy, 0, -cy, "above");
    PLACE(7, cxPrimary, 0, cxPrimary, 0, "right");
    PLACE(8, -cx + 1, 0, -cx, 0, "overlapping on the left");
    PLACE(9, cxPrimary + 1, 0, cxPrimary, 0, "with a gap on the right");
    PLACE(10, cxPrimary - 1, 0, cxPrimary, 0, "overlapping on the right");
    PLACE(11, -cx, -cy, -cx, -cy, "corner to corner");
    PLACE(12, -cx - 10, -cy - 10, -cx, -cy, "off the corner");
#undef PLACE

    for (i = 0; i < ARRAYSIZE(aPlaces); i++)
    {
        dm = *pdmOrig;
        dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
        dm.dmPosition.x = aPlaces[i].x;
        dm.dmPosition.y = aPlaces[i].y;
        lRet = ChangeDisplaySettingsExW(pszSecondary, &dm, NULL, CDS_RESET, NULL);
        ok(lRet == DISP_CHANGE_SUCCESSFUL, "%s: ChangeDisplaySettingsEx returned %ld\n", aPlaces[i].pszWhat, lRet);

        ZeroMemory(&dm, sizeof(dm));
        dm.dmSize = sizeof(dm);
        ok(EnumDisplaySettingsW(pszSecondary, ENUM_CURRENT_SETTINGS, &dm), "%s: no current mode\n", aPlaces[i].pszWhat);
        ok(dm.dmPosition.x == aPlaces[i].xExpected && dm.dmPosition.y == aPlaces[i].yExpected,
           "%s: at (%ld,%ld), expected (%ld,%ld)\n", aPlaces[i].pszWhat, dm.dmPosition.x, dm.dmPosition.y,
           aPlaces[i].xExpected, aPlaces[i].yExpected);
        SetRect(&rc, 0, 0, 0, 0);
        ok(FindMonitor(pszSecondary, &rc, NULL) && rc.left == aPlaces[i].xExpected && rc.top == aPlaces[i].yExpected,
           "%s: monitor %s\n", aPlaces[i].pszWhat, wine_dbgstr_rect(&rc));
    }

    /* The registry did not change: applying it puts the display back */
    lRet = ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL);
    ok(lRet == DISP_CHANGE_SUCCESSFUL, "Applying the registry returned %ld\n", lRet);
    ok(FindMonitor(pszSecondary, &rc, NULL) && EqualRect(&rc, prcOrig), "Back to monitor %s, expected %s\n",
       wine_dbgstr_rect(&rc), wine_dbgstr_rect(prcOrig));
    CheckDesktop(2, "dynamic position");
}

START_TEST(MultiDisplayChange)
{
    DISPLAY_DEVICEW dd;
    WCHAR szSecondary[CCHDEVICENAME] = L"";
    DEVMODEW dmOrig;
    RECT rcOrig;
    DWORD iDev;

    for (iDev = 0; ; iDev++)
    {
        ZeroMemory(&dd, sizeof(dd));
        dd.cb = sizeof(dd);
        if (!EnumDisplayDevicesW(NULL, iDev, &dd, 0))
            break;
        if ((dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
            !(dd.StateFlags & (DISPLAY_DEVICE_PRIMARY_DEVICE | DISPLAY_DEVICE_MIRRORING_DRIVER)))
        {
            lstrcpynW(szSecondary, dd.DeviceName, ARRAYSIZE(szSecondary));
            break;
        }
    }

    if (!szSecondary[0] || GetSystemMetrics(SM_CMONITORS) < 2)
    {
        skip("The desktop has a single display\n");
        return;
    }

    ZeroMemory(&dmOrig, sizeof(dmOrig));
    dmOrig.dmSize = sizeof(dmOrig);
    ok(EnumDisplaySettingsW(szSecondary, ENUM_CURRENT_SETTINGS, &dmOrig), "No current mode for '%ls'\n", szSecondary);
    dmOrig.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    ok(FindMonitor(szSecondary, &rcOrig, NULL), "No monitor for '%ls'\n", szSecondary);
    trace("Secondary '%ls' %lux%lux%lu at %s\n", szSecondary, dmOrig.dmPelsWidth, dmOrig.dmPelsHeight,
          dmOrig.dmBitsPerPel, wine_dbgstr_rect(&rcOrig));

    CheckDesktop(2, "at start");
    TestModeChange(szSecondary, &dmOrig, &rcOrig);
    TestDetachAttach(szSecondary, &dmOrig, &rcOrig);
    TestDynamicDetachAttach(szSecondary, &dmOrig, &rcOrig);
    TestNegativePosition(szSecondary, &dmOrig, &rcOrig);
    TestDynamicPosition(szSecondary, &dmOrig, &rcOrig);
}
