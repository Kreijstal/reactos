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

    /* The desktop window covers the virtual screen */
    GetWindowRect(GetDesktopWindow(), &rc);
    ok(EqualRect(&rc, &rcVirtual), "%s: desktop window %s, virtual screen %s\n",
       pszWhat, wine_dbgstr_rect(&rc), wine_dbgstr_rect(&rcVirtual));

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

/* A plain window at a place on the screen */
static HWND
CreateTestWindow(int x, int y)
{
    WNDCLASSW wc;

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hbrBackground = GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = L"MultiDisplayChange";
    RegisterClassW(&wc);

    return CreateWindowExW(0, wc.lpszClassName, L"MultiDisplayChange", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                           x, y, 200, 150, NULL, NULL, wc.hInstance, NULL);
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
}
