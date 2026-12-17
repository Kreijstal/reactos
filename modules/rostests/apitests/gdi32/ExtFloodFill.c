/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for ExtFloodFill
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#define CX 64
#define CY 48
#define RED   RGB(255, 0, 0)
#define GREEN RGB(0, 255, 0)
#define BLUE  RGB(0, 0, 255)

static HDC CreateDibDC(HBITMAP *phbmp, PULONG *ppulBits)
{
    BITMAPINFO bmi = { { sizeof(BITMAPINFOHEADER), CX, -CY, 1, 32, BI_RGB } };
    HDC hdc = CreateCompatibleDC(NULL);

    *phbmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, (PVOID *)ppulBits, NULL, 0);
    ok(*phbmp != NULL, "CreateDIBSection failed\n");
    SelectObject(hdc, *phbmp);
    return hdc;
}

static void Frame(HDC hdc, int left, int top, int right, int bottom, COLORREF color)
{
    HBRUSH hbr = CreateSolidBrush(color);
    RECT rc = { left, top, right, bottom };

    FrameRect(hdc, &rc, hbr);
    DeleteObject(hbr);
}

static ULONG Rgb(COLORREF color)
{
    /* COLORREF to a 32bpp BI_RGB pixel */
    return (GetRValue(color) << 16) | (GetGValue(color) << 8) | GetBValue(color);
}

/* Count the pixels of a color in a rectangle of the DIB */
static int CountColor(PULONG pulBits, int left, int top, int right, int bottom, COLORREF color)
{
    int x, y, n = 0;

    for (y = top; y < bottom; y++)
        for (x = left; x < right; x++)
            n += ((pulBits[y * CX + x] & 0xFFFFFF) == Rgb(color));
    return n;
}

static void Test_Memory(void)
{
    HBITMAP hbmp;
    PULONG pulBits;
    HDC hdc = CreateDibDC(&hbmp, &pulBits);
    RECT rcAll = { 0, 0, CX, CY };
    HBRUSH hbrGreen = CreateSolidBrush(GREEN);
    HRGN hrgn;
    BOOL ret;

    SelectObject(hdc, hbrGreen);

    /* FLOODFILLBORDER fills up to the border: the inside of a frame, nothing outside */
    FillRect(hdc, &rcAll, GetStockObject(WHITE_BRUSH));
    Frame(hdc, 10, 10, 30, 30, RED);
    ret = ExtFloodFill(hdc, 20, 20, RED, FLOODFILLBORDER);
    ok(ret == TRUE, "FLOODFILLBORDER returned %d\n", ret);
    ok_int(CountColor(pulBits, 11, 11, 29, 29, GREEN), 18 * 18);
    ok_int(CountColor(pulBits, 10, 10, 30, 30, RED), 20 * 20 - 18 * 18);
    ok_int(CountColor(pulBits, 0, 0, CX, CY, GREEN), 18 * 18);

    /* The start pixel has the border colour: nothing to fill */
    ret = ExtFloodFill(hdc, 10, 10, RED, FLOODFILLBORDER);
    ok(ret == FALSE, "FLOODFILLBORDER on the border returned %d\n", ret);

    /* FLOODFILLSURFACE fills the connected area of that colour, the outside of the frame here */
    ret = ExtFloodFill(hdc, 0, 0, RGB(255, 255, 255), FLOODFILLSURFACE);
    ok(ret == TRUE, "FLOODFILLSURFACE returned %d\n", ret);
    ok_int(CountColor(pulBits, 0, 0, CX, CY, GREEN), CX * CY - (20 * 20 - 18 * 18));

    /* The start pixel does not have the surface colour */
    ret = ExtFloodFill(hdc, 10, 10, RGB(255, 255, 255), FLOODFILLSURFACE);
    ok(ret == FALSE, "FLOODFILLSURFACE on another colour returned %d\n", ret);

    /* The fill stays inside the clip region, not its bounding box */
    FillRect(hdc, &rcAll, GetStockObject(WHITE_BRUSH));
    hrgn = CreateRectRgn(0, 0, 20, 10);
    {
        HRGN hrgn2 = CreateRectRgn(30, 20, 50, 40);
        CombineRgn(hrgn, hrgn, hrgn2, RGN_OR);
        DeleteObject(hrgn2);
    }
    SelectClipRgn(hdc, hrgn);
    ret = ExtFloodFill(hdc, 5, 5, RGB(255, 255, 255), FLOODFILLSURFACE);
    ok(ret == TRUE, "clipped FLOODFILLSURFACE returned %d\n", ret);
    ok_int(CountColor(pulBits, 0, 0, CX, CY, GREEN), 20 * 10);
    ok_int(CountColor(pulBits, 0, 0, 20, 10, GREEN), 20 * 10);

    /* Outside the clip region: fails */
    ret = ExtFloodFill(hdc, 25, 5, RGB(255, 255, 255), FLOODFILLSURFACE);
    ok(ret == FALSE, "FLOODFILLSURFACE outside the clip region returned %d\n", ret);
    SelectClipRgn(hdc, NULL);
    DeleteObject(hrgn);

    /* The start point is in logical coordinates */
    FillRect(hdc, &rcAll, GetStockObject(WHITE_BRUSH));
    Frame(hdc, 40, 5, 60, 25, RED);
    SetViewportOrgEx(hdc, 40, 5, NULL);
    ret = ExtFloodFill(hdc, 10, 10, RED, FLOODFILLBORDER);
    SetViewportOrgEx(hdc, 0, 0, NULL);
    ok(ret == TRUE, "FLOODFILLBORDER with a viewport origin returned %d\n", ret);
    ok_int(CountColor(pulBits, 0, 0, CX, CY, GREEN), 18 * 18);

    DeleteDC(hdc);
    DeleteObject(hbmp);
    DeleteObject(hbrGreen);
}

typedef struct
{
    int c;
    MONITORINFOEXW ami[8];
} MONITORS;

static BOOL CALLBACK MonitorProc(HMONITOR hmon, HDC hdc, LPRECT prc, LPARAM lParam)
{
    MONITORS *pm = (MONITORS *)lParam;

    if (pm->c < ARRAYSIZE(pm->ami))
    {
        pm->ami[pm->c].cbSize = sizeof(pm->ami[0]);
        if (GetMonitorInfoW(hmon, (MONITORINFO *)&pm->ami[pm->c]))
            pm->c++;
    }
    return TRUE;
}

static void PumpMessages(void)
{
    MSG msg;

    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
}

/*
 * A flood fill on the screen must reach every display: GDI paints the area
 * through the driver of the screen surface. On a desktop of several displays
 * that is the multi-display driver; a fill written straight into the desktop
 * surface shows up on no display. Read back through each display's own DC.
 */
static void Test_Displays(void)
{
    MONITORS mons = { 0 };
    WNDCLASSW wc = { 0 };
    int i;

    EnumDisplayMonitors(NULL, NULL, MonitorProc, (LPARAM)&mons);
    ok(mons.c >= 1, "no monitors\n");

    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"ExtFloodFillTest";
    wc.hbrBackground = GetStockObject(WHITE_BRUSH);
    RegisterClassW(&wc);

    for (i = 0; i < mons.c; i++)
    {
        RECT *prcMon = &mons.ami[i].rcMonitor;
        int x = prcMon->left + 40, y = prcMon->top + 40;
        HWND hwnd;
        HDC hdc, hdcDisplay, hdcScreen;
        HBRUSH hbrGreen, hbrBlue;
        BOOL ret;
        COLORREF inside, outside, frame;

        hwnd = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"", WS_POPUP | WS_VISIBLE,
                               x, y, CX, CY, NULL, NULL, wc.hInstance, NULL);
        ok(hwnd != NULL, "monitor %d: CreateWindowEx failed\n", i);
        if (!hwnd)
            continue;
        UpdateWindow(hwnd);
        PumpMessages();

        hdc = GetDC(hwnd);
        Frame(hdc, 8, 8, 40, 40, RED);
        hbrGreen = CreateSolidBrush(GREEN);
        hbrBlue = CreateSolidBrush(BLUE);
        hdcDisplay = CreateDCW(NULL, mons.ami[i].szDevice, NULL, NULL);
        ok(hdcDisplay != NULL, "monitor %d: CreateDC(%ls) failed\n", i, mons.ami[i].szDevice);

        /* On the screen DC, in screen coordinates */
        hdcScreen = GetDC(NULL);
        SelectObject(hdcScreen, hbrGreen);
        ret = ExtFloodFill(hdcScreen, x + 20, y + 20, RGB(255, 255, 255), FLOODFILLSURFACE);
        ok(ret == TRUE, "monitor %d: ExtFloodFill on the screen DC returned %d\n", i, ret);
        GdiFlush();
        ok(GetPixel(hdcScreen, x + 20, y + 20) == GREEN, "monitor %d: screen DC inside 0x%06lx\n",
           i, GetPixel(hdcScreen, x + 20, y + 20));
        ReleaseDC(NULL, hdcScreen);

        /* The display DC sees what is on the display; its origin is the monitor's */
        if (hdcDisplay)
        {
            inside = GetPixel(hdcDisplay, x - prcMon->left + 20, y - prcMon->top + 20);
            frame = GetPixel(hdcDisplay, x - prcMon->left + 8, y - prcMon->top + 8);
            outside = GetPixel(hdcDisplay, x - prcMon->left + 50, y - prcMon->top + 20);
            ok(frame == RED, "monitor %d (%ls): frame 0x%06lx\n", i, mons.ami[i].szDevice, frame);
            ok(inside == GREEN, "monitor %d (%ls): fill did not reach the display: 0x%06lx\n",
               i, mons.ami[i].szDevice, inside);
            ok(outside == RGB(255, 255, 255), "monitor %d (%ls): outside 0x%06lx\n",
               i, mons.ami[i].szDevice, outside);
        }

        /* On the window DC, in client coordinates */
        SelectObject(hdc, hbrBlue);
        ret = ExtFloodFill(hdc, 20, 20, GREEN, FLOODFILLSURFACE);
        ok(ret == TRUE, "monitor %d: ExtFloodFill on the window DC returned %d\n", i, ret);
        GdiFlush();
        ok(GetPixel(hdc, 20, 20) == BLUE, "monitor %d: window DC inside 0x%06lx\n", i, GetPixel(hdc, 20, 20));
        if (hdcDisplay)
        {
            inside = GetPixel(hdcDisplay, x - prcMon->left + 20, y - prcMon->top + 20);
            ok(inside == BLUE, "monitor %d (%ls): window DC fill on the display: 0x%06lx\n",
               i, mons.ami[i].szDevice, inside);
            DeleteDC(hdcDisplay);
        }

        ReleaseDC(hwnd, hdc);
        DeleteObject(hbrGreen);
        DeleteObject(hbrBlue);
        DestroyWindow(hwnd);
    }

    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

START_TEST(ExtFloodFill)
{
    Test_Memory();
    Test_Displays();
}
