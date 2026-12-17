/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     OpenGL ICDs and driver escapes on a desktop of several displays
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * On a desktop that spans several displays, GDI sends the OpenGL escapes
 * (QUERYESCSUPPORT of OPENGL_GETINFO, OPENGL_GETINFO, OPENGL_CMD) and
 * WNDOBJ_SETUP of a window's DC to the display driver of the display the
 * window is on. A window on more than one display has no display driver to
 * ask: OPENGL_GETINFO fails, and opengl32 draws in software. Each display
 * here names its ICD through the OpenGLDriver value of its device key.
 */

#include <windows.h>
#include <wingdi.h>
#include <GL/gl.h>
#include <stdio.h>

#include "wine/test.h"

#define OPENGL_GETINFO 4353

/* The generic implementation of opengl32 */
static const char GenericVendor[] = "Brian Paul & ReactOS Developers";

typedef struct
{
    ULONG Version;
    ULONG DriverVersion;
    WCHAR DriverName[MAX_PATH + 1];
} OPENGL_INFO;

#define MAX_TESTED_MONITORS 8

typedef struct
{
    HMONITOR hMonitor;
    RECT rcMonitor;
    WCHAR szDevice[CCHDEVICENAME];
    WCHAR szIcd[64]; /* What the display driver names, empty for none */
} MONITOR_INFO;

static MONITOR_INFO Monitors[MAX_TESTED_MONITORS];
static ULONG MonitorCount;

/* The OpenGLDriver value of the device key of a display device */
static void
GetDeviceIcd(const WCHAR *Device, WCHAR *Icd, DWORD Chars)
{
    static const WCHAR Machine[] = L"\\Registry\\Machine\\";
    DISPLAY_DEVICEW Adapter;
    DWORD Index, Size, Type;
    HKEY hKey;

    Icd[0] = 0;
    for (Index = 0; ; Index++)
    {
        ZeroMemory(&Adapter, sizeof(Adapter));
        Adapter.cb = sizeof(Adapter);
        if (!EnumDisplayDevicesW(NULL, Index, &Adapter, 0))
            return;
        if (!_wcsicmp(Adapter.DeviceName, Device))
            break;
    }

    if (_wcsnicmp(Adapter.DeviceKey, Machine, wcslen(Machine)) ||
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, Adapter.DeviceKey + wcslen(Machine),
                      0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
    {
        trace("No device key for %ls (%ls)\n", Device, Adapter.DeviceKey);
        return;
    }
    Size = (Chars - 1) * sizeof(WCHAR);
    if (RegQueryValueExW(hKey, L"OpenGLDriver", NULL, &Type, (BYTE *)Icd, &Size) != ERROR_SUCCESS ||
        Type != REG_SZ)
    {
        Size = 0;
    }
    Icd[Size / sizeof(WCHAR)] = 0;
    RegCloseKey(hKey);
}

static BOOL CALLBACK
AddTestMonitor(HMONITOR hMonitor, HDC hdc, LPRECT prc, LPARAM lParam)
{
    MONITORINFOEXW Info;
    MONITOR_INFO *Monitor;

    if (MonitorCount == MAX_TESTED_MONITORS)
        return FALSE;
    Monitor = &Monitors[MonitorCount];
    Info.cbSize = sizeof(Info);
    if (!GetMonitorInfoW(hMonitor, (MONITORINFO *)&Info))
        return TRUE;
    Monitor->hMonitor = hMonitor;
    Monitor->rcMonitor = Info.rcMonitor;
    wcscpy(Monitor->szDevice, Info.szDevice);
    GetDeviceIcd(Info.szDevice, Monitor->szIcd, ARRAYSIZE(Monitor->szIcd));
    trace("Monitor %lu: %ls (%ld,%ld)-(%ld,%ld), ICD '%ls'\n", MonitorCount, Info.szDevice,
          Info.rcMonitor.left, Info.rcMonitor.top, Info.rcMonitor.right, Info.rcMonitor.bottom,
          Monitor->szIcd);
    MonitorCount++;
    return TRUE;
}

static HWND
CreateTestWindow(const RECT *prc)
{
    return CreateWindowExW(WS_EX_TOPMOST, L"MultiMonGL", L"multimon",
                           WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                           prc->left, prc->top, prc->right - prc->left, prc->bottom - prc->top,
                           NULL, NULL, GetModuleHandleW(NULL), NULL);
}

/* A 200x150 window in the middle of a monitor */
static void
MonitorWindowRect(const MONITOR_INFO *Monitor, RECT *prc)
{
    prc->left = (Monitor->rcMonitor.left + Monitor->rcMonitor.right) / 2 - 100;
    prc->top = (Monitor->rcMonitor.top + Monitor->rcMonitor.bottom) / 2 - 75;
    prc->right = prc->left + 200;
    prc->bottom = prc->top + 150;
}

/* The ICD that the driver behind hdc names, or an empty string */
static int
QueryIcd(HDC hdc, WCHAR *Name, DWORD Chars)
{
    OPENGL_INFO Info;
    DWORD Query = OPENGL_GETINFO;
    int Support, Ret;

    Name[0] = 0;
    Support = ExtEscape(hdc, QUERYESCSUPPORT, sizeof(Query), (LPCSTR)&Query, 0, NULL);
    Query = 0; /* OPENGL_GETINFO_DRVNAME */
    ZeroMemory(&Info, sizeof(Info));
    Ret = ExtEscape(hdc, OPENGL_GETINFO, sizeof(Query), (LPCSTR)&Query, sizeof(Info), (LPSTR)&Info);
    if (Ret > 0)
        lstrcpynW(Name, Info.DriverName, Chars);
    trace("QUERYESCSUPPORT %d, OPENGL_GETINFO %d '%ls'\n", Support, Ret, Name);
    return Ret;
}

static void
Test_EscapeOnEachMonitor(void)
{
    WCHAR Name[MAX_PATH + 1];
    ULONG i;

    for (i = 0; i < MonitorCount; i++)
    {
        RECT rc;
        HWND hwnd;
        HDC hdc;
        int Ret;

        MonitorWindowRect(&Monitors[i], &rc);
        hwnd = CreateTestWindow(&rc);
        ok(hwnd != NULL, "Monitor %lu: CreateWindow failed (%lu)\n", i, GetLastError());
        if (!hwnd)
            continue;
        ok(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL) == Monitors[i].hMonitor,
           "Monitor %lu: the window is on another monitor\n", i);
        hdc = GetDC(hwnd);

        Ret = QueryIcd(hdc, Name, ARRAYSIZE(Name));
        if (Monitors[i].szIcd[0])
        {
            /* The escape reached the display driver of this monitor */
            ok(Ret > 0, "Monitor %lu: OPENGL_GETINFO returned %d\n", i, Ret);
            ok(!wcscmp(Name, Monitors[i].szIcd), "Monitor %lu: ICD '%ls', expected '%ls'\n",
               i, Name, Monitors[i].szIcd);
        }
        else
        {
            ok(Ret <= 0, "Monitor %lu: no ICD expected, got '%ls'\n", i, Name);
        }

        ReleaseDC(hwnd, hdc);
        DestroyWindow(hwnd);
    }
}

/* A window that has its own DC and moves to another display: the escapes of
 * that DC go to the display it is on now */
static void
Test_EscapeAfterMove(void)
{
    WCHAR Name[MAX_PATH + 1];
    RECT rc;
    HWND hwnd;
    HDC hdc;
    int Ret;

    if (MonitorCount < 2)
    {
        skip("One display only\n");
        return;
    }

    MonitorWindowRect(&Monitors[0], &rc);
    hwnd = CreateTestWindow(&rc);
    ok(hwnd != NULL, "CreateWindow failed (%lu)\n", GetLastError());
    if (!hwnd)
        return;
    hdc = GetDC(hwnd);
    Ret = QueryIcd(hdc, Name, ARRAYSIZE(Name));
    ok(Ret > 0 && !wcscmp(Name, Monitors[0].szIcd), "Before the move: %d '%ls', expected '%ls'\n",
       Ret, Name, Monitors[0].szIcd);

    MonitorWindowRect(&Monitors[1], &rc);
    ok(SetWindowPos(hwnd, NULL, rc.left, rc.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE),
       "SetWindowPos failed\n");
    ok(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL) == Monitors[1].hMonitor,
       "The window is not on monitor 1\n");
    Ret = QueryIcd(hdc, Name, ARRAYSIZE(Name));
    ok(Ret > 0 && !wcscmp(Name, Monitors[1].szIcd), "After the move: %d '%ls', expected '%ls'\n",
       Ret, Name, Monitors[1].szIcd);

    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
}

/* A window on two displays has none to ask; neither has the whole screen */
static void
Test_EscapeSpanning(void)
{
    WCHAR Name[MAX_PATH + 1];
    RECT rc;
    HWND hwnd;
    HDC hdc;
    int Ret;

    if (MonitorCount < 2)
    {
        skip("One display only\n");
        return;
    }

    /* Across the shared edge of the first two monitors */
    if (Monitors[1].rcMonitor.left >= Monitors[0].rcMonitor.right)
    {
        rc.left = Monitors[0].rcMonitor.right - 100;
        rc.top = Monitors[0].rcMonitor.top + 50;
    }
    else
    {
        rc.left = Monitors[1].rcMonitor.right - 100;
        rc.top = Monitors[1].rcMonitor.top + 50;
    }
    rc.right = rc.left + 200;
    rc.bottom = rc.top + 100;

    hwnd = CreateTestWindow(&rc);
    ok(hwnd != NULL, "CreateWindow failed (%lu)\n", GetLastError());
    if (hwnd)
    {
        hdc = GetDC(hwnd);
        Ret = QueryIcd(hdc, Name, ARRAYSIZE(Name));
        ok(Ret <= 0, "Spanning window: OPENGL_GETINFO returned %d '%ls'\n", Ret, Name);
        ReleaseDC(hwnd, hdc);
        DestroyWindow(hwnd);
    }

    hdc = GetDC(NULL);
    Ret = QueryIcd(hdc, Name, ARRAYSIZE(Name));
    ok(Ret <= 0, "Screen DC: OPENGL_GETINFO returned %d '%ls'\n", Ret, Name);
    ReleaseDC(NULL, hdc);
}

static BOOL
ColorNear(COLORREF Color, BYTE r, BYTE g, BYTE b)
{
    return abs(GetRValue(Color) - r) <= 8 && abs(GetGValue(Color) - g) <= 8 &&
           abs(GetBValue(Color) - b) <= 8;
}

/* A GL window on each monitor, each cleared to its own color, all at once */
static void
Test_GlOnEachMonitor(void)
{
    static const BYTE Colors[MAX_TESTED_MONITORS][3] =
    {
        {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0},
        {255, 0, 255}, {0, 255, 255}, {128, 0, 0}, {0, 128, 0}
    };
    HWND ahwnd[MAX_TESTED_MONITORS] = {0};
    HDC ahdc[MAX_TESTED_MONITORS] = {0};
    HGLRC ahglrc[MAX_TESTED_MONITORS] = {0};
    PIXELFORMATDESCRIPTOR pfd = {0}, actual;
    HDC hdcScreen;
    ULONG i;

    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    pfd.iLayerType = PFD_MAIN_PLANE;

    for (i = 0; i < MonitorCount; i++)
    {
        const char *Vendor, *Renderer;
        RECT rc;
        int Format;

        MonitorWindowRect(&Monitors[i], &rc);
        ahwnd[i] = CreateTestWindow(&rc);
        ok(ahwnd[i] != NULL, "Monitor %lu: CreateWindow failed\n", i);
        if (!ahwnd[i])
            continue;
        UpdateWindow(ahwnd[i]);
        ahdc[i] = GetDC(ahwnd[i]);

        Format = ChoosePixelFormat(ahdc[i], &pfd);
        ok(Format > 0, "Monitor %lu: ChoosePixelFormat failed\n", i);
        if (Format <= 0 || !DescribePixelFormat(ahdc[i], Format, sizeof(actual), &actual))
            continue;
        if (Monitors[i].szIcd[0])
            ok(!(actual.dwFlags & PFD_GENERIC_FORMAT),
               "Monitor %lu: format %d is the generic one (flags 0x%lx)\n", i, Format, actual.dwFlags);
        ok(SetPixelFormat(ahdc[i], Format, &actual), "Monitor %lu: SetPixelFormat failed\n", i);
        ahglrc[i] = wglCreateContext(ahdc[i]);
        ok(ahglrc[i] != NULL, "Monitor %lu: wglCreateContext failed (%lu)\n", i, GetLastError());
        if (!ahglrc[i] || !wglMakeCurrent(ahdc[i], ahglrc[i]))
        {
            ok(0, "Monitor %lu: wglMakeCurrent failed\n", i);
            continue;
        }

        Vendor = (const char *)glGetString(GL_VENDOR);
        Renderer = (const char *)glGetString(GL_RENDERER);
        trace("Monitor %lu: GL_VENDOR '%s', GL_RENDERER '%s'\n", i,
              Vendor ? Vendor : "(null)", Renderer ? Renderer : "(null)");
        if (Monitors[i].szIcd[0])
            ok(Vendor && strcmp(Vendor, GenericVendor) != 0,
               "Monitor %lu: the generic implementation draws, not ICD '%ls'\n", i, Monitors[i].szIcd);

        glViewport(0, 0, 200, 150);
        glClearColor(Colors[i][0] / 255.0f, Colors[i][1] / 255.0f, Colors[i][2] / 255.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glFinish();
        ok(SwapBuffers(ahdc[i]), "Monitor %lu: SwapBuffers failed\n", i);
        wglMakeCurrent(NULL, NULL);
    }

    /* Every window shows its color where it is on the desktop */
    GdiFlush();
    hdcScreen = GetDC(NULL);
    for (i = 0; i < MonitorCount; i++)
    {
        RECT rc;
        POINT apt[3];
        ULONG j;

        if (!ahglrc[i])
            continue;
        GetWindowRect(ahwnd[i], &rc);
        apt[0].x = (rc.left + rc.right) / 2;
        apt[0].y = (rc.top + rc.bottom) / 2;
        apt[1].x = rc.left + 5;
        apt[1].y = rc.top + 5;
        apt[2].x = rc.right - 6;
        apt[2].y = rc.bottom - 6;
        for (j = 0; j < ARRAYSIZE(apt); j++)
        {
            COLORREF Screen = GetPixel(hdcScreen, apt[j].x, apt[j].y);
            ok(ColorNear(Screen, Colors[i][0], Colors[i][1], Colors[i][2]),
               "Monitor %lu: screen at (%ld,%ld) is 0x%06lx, expected 0x%02x%02x%02x\n",
               i, apt[j].x, apt[j].y, Screen, Colors[i][2], Colors[i][1], Colors[i][0]);
        }
    }
    ReleaseDC(NULL, hdcScreen);

    for (i = 0; i < MonitorCount; i++)
    {
        if (ahglrc[i])
            wglDeleteContext(ahglrc[i]);
        if (ahdc[i])
            ReleaseDC(ahwnd[i], ahdc[i]);
        if (ahwnd[i])
            DestroyWindow(ahwnd[i]);
    }
}

START_TEST(multimon)
{
    WNDCLASSW wc = {0};

    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hbrBackground = GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = L"MultiMonGL";
    ok(RegisterClassW(&wc) != 0, "RegisterClass failed\n");

    EnumDisplayMonitors(NULL, NULL, AddTestMonitor, 0);
    trace("%lu monitors, SM_CMONITORS %d\n", MonitorCount, GetSystemMetrics(SM_CMONITORS));
    ok(MonitorCount >= 1, "No monitor\n");

    Test_EscapeOnEachMonitor();
    Test_EscapeAfterMove();
    Test_EscapeSpanning();
    Test_GlOnEachMonitor();

    UnregisterClassW(L"MultiMonGL", GetModuleHandleW(NULL));
}
