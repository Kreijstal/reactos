/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that the monitors of the desktop match its display devices
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#define MAX_TEST_MONITORS 16

typedef struct _TEST_MONITOR
{
    HMONITOR hMonitor;
    RECT rcEnum;
    MONITORINFOEXW Info;
} TEST_MONITOR;

typedef struct _TEST_MONITOR_LIST
{
    UINT Count;
    TEST_MONITOR Monitors[MAX_TEST_MONITORS];
} TEST_MONITOR_LIST;

static BOOL CALLBACK
CollectMonitorProc(HMONITOR hMonitor, HDC hdc, LPRECT prc, LPARAM lParam)
{
    TEST_MONITOR_LIST *pList = (TEST_MONITOR_LIST *)lParam;

    ok(hdc == NULL, "Monitor %u: hdc is %p\n", pList->Count, hdc);
    if (pList->Count < MAX_TEST_MONITORS)
    {
        pList->Monitors[pList->Count].hMonitor = hMonitor;
        pList->Monitors[pList->Count].rcEnum = *prc;
    }
    pList->Count++;
    return TRUE;
}

static BOOL
RectsOverlap(const RECT *prc1, const RECT *prc2)
{
    RECT rc;
    return IntersectRect(&rc, prc1, prc2);
}

START_TEST(DisplayMonitors)
{
    static TEST_MONITOR_LIST List;
    DISPLAY_DEVICEW dd;
    WCHAR szAttached[MAX_TEST_MONITORS][CCHDEVICENAME];
    BOOL bMonitorOfDevice[MAX_TEST_MONITORS];
    UINT cAttached = 0, cPrimary = 0, iDev, i, j;
    RECT rcUnion, rc;
    POINT pt;
    DEVMODEW dm;
    INT cMetric;

    /* The display devices that are part of the desktop */
    for (iDev = 0; ; iDev++)
    {
        ZeroMemory(&dd, sizeof(dd));
        dd.cb = sizeof(dd);
        if (!EnumDisplayDevicesW(NULL, iDev, &dd, 0))
            break;

        trace("Device %u: '%ls' '%ls' flags 0x%lx\n",
              iDev, dd.DeviceName, dd.DeviceString, dd.StateFlags);

        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
            (dd.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER))
        {
            continue;
        }

        if (cAttached < MAX_TEST_MONITORS)
        {
            lstrcpynW(szAttached[cAttached], dd.DeviceName, CCHDEVICENAME);
            bMonitorOfDevice[cAttached] = FALSE;
        }
        cAttached++;
    }
    ok(cAttached >= 1, "No display device is attached to the desktop\n");
    if (cAttached > MAX_TEST_MONITORS)
    {
        skip("%u attached display devices, only %u supported\n", cAttached, MAX_TEST_MONITORS);
        return;
    }

    /* The monitors of the desktop */
    ok(EnumDisplayMonitors(NULL, NULL, CollectMonitorProc, (LPARAM)&List), "EnumDisplayMonitors failed\n");
    trace("%u attached display devices, %u monitors\n", cAttached, List.Count);

    cMetric = GetSystemMetrics(SM_CMONITORS);
    ok(List.Count == (UINT)cMetric, "EnumDisplayMonitors found %u monitors, SM_CMONITORS is %d\n",
       List.Count, cMetric);
    ok(List.Count == cAttached, "EnumDisplayMonitors found %u monitors for %u attached display devices\n",
       List.Count, cAttached);
    if (List.Count == 0 || List.Count > MAX_TEST_MONITORS)
        return;

    SetRectEmpty(&rcUnion);
    for (i = 0; i < List.Count; i++)
    {
        TEST_MONITOR *pMon = &List.Monitors[i];

        pMon->Info.cbSize = sizeof(pMon->Info);
        ok(GetMonitorInfoW(pMon->hMonitor, (LPMONITORINFO)&pMon->Info),
           "Monitor %u: GetMonitorInfoW failed with %lu\n", i, GetLastError());

        trace("Monitor %u: %p '%ls' (%ld,%ld)-(%ld,%ld) work (%ld,%ld)-(%ld,%ld) flags 0x%lx\n",
              i, pMon->hMonitor, pMon->Info.szDevice,
              pMon->Info.rcMonitor.left, pMon->Info.rcMonitor.top,
              pMon->Info.rcMonitor.right, pMon->Info.rcMonitor.bottom,
              pMon->Info.rcWork.left, pMon->Info.rcWork.top,
              pMon->Info.rcWork.right, pMon->Info.rcWork.bottom,
              pMon->Info.dwFlags);

        ok(EqualRect(&pMon->rcEnum, &pMon->Info.rcMonitor),
           "Monitor %u: enumerated as (%ld,%ld)-(%ld,%ld), GetMonitorInfo says (%ld,%ld)-(%ld,%ld)\n",
           i, pMon->rcEnum.left, pMon->rcEnum.top, pMon->rcEnum.right, pMon->rcEnum.bottom,
           pMon->Info.rcMonitor.left, pMon->Info.rcMonitor.top,
           pMon->Info.rcMonitor.right, pMon->Info.rcMonitor.bottom);
        ok(!IsRectEmpty(&pMon->Info.rcMonitor), "Monitor %u: empty rect\n", i);
        ok(pMon->Info.rcWork.left >= pMon->Info.rcMonitor.left &&
           pMon->Info.rcWork.top >= pMon->Info.rcMonitor.top &&
           pMon->Info.rcWork.right <= pMon->Info.rcMonitor.right &&
           pMon->Info.rcWork.bottom <= pMon->Info.rcMonitor.bottom,
           "Monitor %u: work area outside the monitor\n", i);

        if (pMon->Info.dwFlags & MONITORINFOF_PRIMARY)
        {
            cPrimary++;
            ok(pMon->Info.rcMonitor.left == 0 && pMon->Info.rcMonitor.top == 0,
               "Primary monitor %u is at (%ld,%ld), expected (0,0)\n",
               i, pMon->Info.rcMonitor.left, pMon->Info.rcMonitor.top);
            ok(pMon->Info.rcMonitor.right == GetSystemMetrics(SM_CXSCREEN) &&
               pMon->Info.rcMonitor.bottom == GetSystemMetrics(SM_CYSCREEN),
               "Primary monitor %u is %ldx%ld, SM_CXSCREEN/SM_CYSCREEN %dx%d\n",
               i, pMon->Info.rcMonitor.right, pMon->Info.rcMonitor.bottom,
               GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
            pt.x = pt.y = 0;
            ok(MonitorFromPoint(pt, MONITOR_DEFAULTTONULL) == pMon->hMonitor,
               "The monitor at (0,0) is not the primary one\n");
            ok(MonitorFromWindow(NULL, MONITOR_DEFAULTTOPRIMARY) == pMon->hMonitor,
               "MONITOR_DEFAULTTOPRIMARY did not return the primary monitor\n");
        }

        /* Each monitor shows one attached display device */
        for (j = 0; j < cAttached; j++)
        {
            if (lstrcmpiW(szAttached[j], pMon->Info.szDevice) == 0)
                break;
        }
        ok(j < cAttached, "Monitor %u shows '%ls', which is not an attached display device\n",
           i, pMon->Info.szDevice);
        if (j < cAttached)
        {
            ok(!bMonitorOfDevice[j], "Display device '%ls' has more than one monitor\n", szAttached[j]);
            bMonitorOfDevice[j] = TRUE;

            /* The current mode of the device is the size and position of its monitor */
            ZeroMemory(&dm, sizeof(dm));
            dm.dmSize = sizeof(dm);
            ok(EnumDisplaySettingsW(pMon->Info.szDevice, ENUM_CURRENT_SETTINGS, &dm),
               "EnumDisplaySettingsW('%ls') failed\n", pMon->Info.szDevice);
            ok((LONG)dm.dmPelsWidth == pMon->Info.rcMonitor.right - pMon->Info.rcMonitor.left &&
               (LONG)dm.dmPelsHeight == pMon->Info.rcMonitor.bottom - pMon->Info.rcMonitor.top,
               "'%ls' runs %lux%lu, its monitor is %ldx%ld\n", pMon->Info.szDevice,
               dm.dmPelsWidth, dm.dmPelsHeight,
               pMon->Info.rcMonitor.right - pMon->Info.rcMonitor.left,
               pMon->Info.rcMonitor.bottom - pMon->Info.rcMonitor.top);
            ok((dm.dmFields & DM_POSITION) &&
               dm.dmPosition.x == pMon->Info.rcMonitor.left &&
               dm.dmPosition.y == pMon->Info.rcMonitor.top,
               "'%ls' is at (%ld,%ld) (fields 0x%lx), its monitor at (%ld,%ld)\n",
               pMon->Info.szDevice, dm.dmPosition.x, dm.dmPosition.y, dm.dmFields,
               pMon->Info.rcMonitor.left, pMon->Info.rcMonitor.top);
        }

        /* Monitors do not overlap */
        for (j = 0; j < i; j++)
        {
            ok(!RectsOverlap(&pMon->Info.rcMonitor, &List.Monitors[j].Info.rcMonitor),
               "Monitors %u and %u overlap\n", j, i);
            ok(pMon->hMonitor != List.Monitors[j].hMonitor, "Monitors %u and %u have the same handle\n", j, i);
        }

        /* A point or rectangle on a monitor belongs to that monitor */
        pt.x = (pMon->Info.rcMonitor.left + pMon->Info.rcMonitor.right) / 2;
        pt.y = (pMon->Info.rcMonitor.top + pMon->Info.rcMonitor.bottom) / 2;
        ok(MonitorFromPoint(pt, MONITOR_DEFAULTTONULL) == pMon->hMonitor,
           "MonitorFromPoint(%ld,%ld) did not return monitor %u\n", pt.x, pt.y, i);
        pt.x = pMon->Info.rcMonitor.right - 1;
        pt.y = pMon->Info.rcMonitor.bottom - 1;
        ok(MonitorFromPoint(pt, MONITOR_DEFAULTTONULL) == pMon->hMonitor,
           "MonitorFromPoint(%ld,%ld) did not return monitor %u\n", pt.x, pt.y, i);
        ok(MonitorFromRect(&pMon->Info.rcMonitor, MONITOR_DEFAULTTONULL) == pMon->hMonitor,
           "MonitorFromRect did not return monitor %u\n", i);

        UnionRect(&rcUnion, &rcUnion, &pMon->Info.rcMonitor);
    }

    ok(cPrimary == 1, "%u primary monitors\n", cPrimary);
    for (j = 0; j < cAttached; j++)
        ok(bMonitorOfDevice[j], "Attached display device '%ls' has no monitor\n", szAttached[j]);

    /* The virtual screen is the union of the monitors */
    SetRect(&rc,
            GetSystemMetrics(SM_XVIRTUALSCREEN),
            GetSystemMetrics(SM_YVIRTUALSCREEN),
            GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
            GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN));
    ok(EqualRect(&rc, &rcUnion),
       "Virtual screen (%ld,%ld)-(%ld,%ld), union of monitors (%ld,%ld)-(%ld,%ld)\n",
       rc.left, rc.top, rc.right, rc.bottom,
       rcUnion.left, rcUnion.top, rcUnion.right, rcUnion.bottom);

    /* Like Windows, the desktop window reports the primary monitor, not the
     * virtual screen (winetest user32 sysparams.c test_dpi_mapping) */
    ok(GetWindowRect(GetDesktopWindow(), &rc), "GetWindowRect failed\n");
    ok(rc.left == 0 && rc.top == 0 &&
       rc.right == GetSystemMetrics(SM_CXSCREEN) && rc.bottom == GetSystemMetrics(SM_CYSCREEN),
       "Desktop window (%ld,%ld)-(%ld,%ld), primary monitor %dx%d\n",
       rc.left, rc.top, rc.right, rc.bottom,
       GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));

    /* Nothing is outside of the virtual screen */
    pt.x = rcUnion.right + 100;
    pt.y = rcUnion.bottom + 100;
    ok(MonitorFromPoint(pt, MONITOR_DEFAULTTONULL) == NULL,
       "A point outside the virtual screen has a monitor\n");

    /* All monitors intersect the virtual screen rectangle */
    ZeroMemory(&List, sizeof(List));
    ok(EnumDisplayMonitors(NULL, &rcUnion, CollectMonitorProc, (LPARAM)&List),
       "EnumDisplayMonitors with the virtual screen failed\n");
    ok(List.Count == (UINT)cMetric, "%u monitors intersect the virtual screen, SM_CMONITORS is %d\n",
       List.Count, cMetric);
}
