/*
 * PROJECT:     ReactOS Kernel - Vista+ APIs
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     DPI functions for user32 and user32_vista.
 * COPYRIGHT:   Copyright 2024 Carl Bialorucki <cbialo2@outlook.com>
 */

#define WIN32_NO_STATUS
#define _INC_WINDOWS
#define COM_NO_WINDOWS_H
#include <windef.h>
#include <wingdi.h>
#include <winuser.h>

HDC APIENTRY
NtUserGetDC(HWND hWnd);

#define NDEBUG
#include <debug.h>

/*
 * @stub
 */
UINT
WINAPI
GetDpiForSystem(VOID)
{
    HDC hDC;
    UINT Dpi;
    hDC = NtUserGetDC(NULL);
    Dpi = GetDeviceCaps(hDC, LOGPIXELSY);
    ReleaseDC(NULL, hDC);
    return Dpi;
}

/*
 * @stub
 */
UINT
WINAPI
GetDpiForWindow(
    _In_ HWND hWnd)
{
    UNIMPLEMENTED_ONCE;
    UNREFERENCED_PARAMETER(hWnd);
    return GetDpiForSystem();
}

BOOL
WINAPI
GetDpiForMonitorInternal(
    _In_  HMONITOR monitor,
    _In_  UINT type,
    _Out_ UINT *x,
    _Out_ UINT *y)
{
    HDC hDC;
    UINT dpiX, dpiY;

    UNREFERENCED_PARAMETER(monitor);

    /* MONITOR_DPI_TYPE: MDT_EFFECTIVE_DPI(0), MDT_ANGULAR_DPI(1), MDT_RAW_DPI(2) */
    if (type > 2 || x == NULL || y == NULL)
        return FALSE;

    /* ReactOS does not virtualize per-monitor DPI, so report the system DPI
     * (LOGPIXELS from the display DC) for every monitor and DPI type. */
    hDC = NtUserGetDC(NULL);
    dpiX = GetDeviceCaps(hDC, LOGPIXELSX);
    dpiY = GetDeviceCaps(hDC, LOGPIXELSY);
    ReleaseDC(NULL, hDC);

    if (dpiX == 0)
        dpiX = USER_DEFAULT_SCREEN_DPI;
    if (dpiY == 0)
        dpiY = USER_DEFAULT_SCREEN_DPI;

    *x = dpiX;
    *y = dpiY;
    return TRUE;
}

/*
 * @stub
 */
BOOL
WINAPI
LogicalToPhysicalPoint(
    _In_ HWND hwnd, 
    _Inout_ POINT *point )
{
    UNIMPLEMENTED;
    return TRUE;
}

/*
 * @implemented
 */
BOOL
WINAPI
PhysicalToLogicalPoint(
    _In_ HWND hwnd,
    _Inout_ POINT *point)
{
    /* ReactOS does not virtualize the DPI: logical and physical are the same */
    UNREFERENCED_PARAMETER(hwnd);
    UNREFERENCED_PARAMETER(point);
    return TRUE;
}

/* MulDiv, which is kernel32's and user32_vista does not import */
static
LONG
ScaleCoordinate(
    _In_ LONG Value,
    _In_ UINT To,
    _In_ UINT From)
{
    LONGLONG Result = (LONGLONG)Value * To;

    Result += (Result >= 0) ? (LONGLONG)(From / 2) : -(LONGLONG)(From / 2);
    return (LONG)(Result / (LONGLONG)From);
}

/* The DPI of the monitor of a window, the physical one */
static
UINT
GetWindowMonitorDpi(
    _In_ HWND hwnd)
{
    UINT x, y;

    if (!GetDpiForMonitorInternal(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), 0, &x, &y))
        return GetDpiForSystem();
    return y;
}

static
BOOL
PointInWindowRect(
    _In_ HWND hwnd,
    _In_ const POINT *point)
{
    RECT rect;

    /* Windows checks the point against the window rect as the thread sees it,
     * edges included */
    if (!GetWindowRect(hwnd, &rect))
        return FALSE;
    return point->x >= rect.left && point->y >= rect.top &&
           point->x <= rect.right && point->y <= rect.bottom;
}

/*
 * @implemented
 */
BOOL
WINAPI
LogicalToPhysicalPointForPerMonitorDPI(
    _In_ HWND hwnd,
    _Inout_ POINT *point)
{
    UINT WindowDpi, MonitorDpi;

    if (!PointInWindowRect(hwnd, point))
        return FALSE;

    WindowDpi = GetDpiForWindow(hwnd);
    MonitorDpi = GetWindowMonitorDpi(hwnd);
    if (WindowDpi != 0 && MonitorDpi != 0 && WindowDpi != MonitorDpi)
    {
        point->x = ScaleCoordinate(point->x, MonitorDpi, WindowDpi);
        point->y = ScaleCoordinate(point->y, MonitorDpi, WindowDpi);
    }
    return TRUE;
}

/*
 * @implemented
 */
BOOL
WINAPI
PhysicalToLogicalPointForPerMonitorDPI(
    _In_ HWND hwnd,
    _Inout_ POINT *point)
{
    UINT WindowDpi, MonitorDpi;

    /* Windows checks against the physical window rect; without DPI
     * virtualization that is the one GetWindowRect returns */
    if (!PointInWindowRect(hwnd, point))
        return FALSE;

    WindowDpi = GetDpiForWindow(hwnd);
    MonitorDpi = GetWindowMonitorDpi(hwnd);
    if (WindowDpi != 0 && MonitorDpi != 0 && WindowDpi != MonitorDpi)
    {
        point->x = ScaleCoordinate(point->x, WindowDpi, MonitorDpi);
        point->y = ScaleCoordinate(point->y, WindowDpi, MonitorDpi);
    }
    return TRUE;
}
