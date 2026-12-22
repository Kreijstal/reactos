/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Drawing through the DC of one display of a desktop of several
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * CreateDC("\\\\.\\DISPLAY2") gives a DC on that display alone. What is
 * drawn through it is on the screen, so a DC of the whole desktop reads it
 * back, as on Windows. win32k draws a desktop of several displays into one
 * surface of its own and copied only that to the displays: a draw through a
 * display's DC was not in it, the screen DC read the old pixels (bug 1818).
 * Needs two displays.
 */

#include "precomp.h"

static
BOOL
FindSecondDisplay(
    _Out_writes_(32) PWSTR DeviceName,
    _Out_ POINT *Position,
    _Out_ SIZE *Size)
{
    DISPLAY_DEVICEW Device;
    DEVMODEW Mode;
    DWORD i;

    for (i = 0; ; i++)
    {
        Device.cb = sizeof(Device);
        if (!EnumDisplayDevicesW(NULL, i, &Device, 0))
            return FALSE;
        if (!(Device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
            (Device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE))
        {
            continue;
        }

        ZeroMemory(&Mode, sizeof(Mode));
        Mode.dmSize = sizeof(Mode);
        if (!EnumDisplaySettingsExW(Device.DeviceName, ENUM_CURRENT_SETTINGS, &Mode, 0))
            continue;

        lstrcpynW(DeviceName, Device.DeviceName, 32);
        Position->x = Mode.dmPosition.x;
        Position->y = Mode.dmPosition.y;
        Size->cx = Mode.dmPelsWidth;
        Size->cy = Mode.dmPelsHeight;
        return TRUE;
    }
}

START_TEST(MultiDisplayDC)
{
    WCHAR DeviceName[32];
    POINT Position, Center;
    SIZE Size;
    RECT Rect;
    HDC hdcDisplay, hdcScreen;
    HBRUSH hbr;
    COLORREF Color, Screen, Display;
    INT i;

    if (GetSystemMetrics(SM_CMONITORS) < 2 || !FindSecondDisplay(DeviceName, &Position, &Size))
    {
        skip("Needs a desktop on two displays\n");
        return;
    }
    trace("%S at %ld,%ld, %ldx%ld\n", DeviceName, Position.x, Position.y, Size.cx, Size.cy);

    hdcDisplay = CreateDCW(DeviceName, NULL, NULL, NULL);
    ok(hdcDisplay != NULL, "CreateDCW(%S) failed\n", DeviceName);
    hdcScreen = GetDC(NULL);
    ok(hdcScreen != NULL, "GetDC(NULL) failed\n");
    if (!hdcDisplay || !hdcScreen)
        goto Cleanup;

    /* Two colours, so that the second draw is not the colour already there */
    for (i = 0; i < 2; i++)
    {
        Color = i ? RGB(0x56, 0x78, 0x9A) : RGB(0x12, 0x34, 0xAB);

        /* Display coordinates, the middle of the display */
        SetRect(&Rect, Size.cx / 2 - 40, Size.cy / 2 - 30, Size.cx / 2 + 40, Size.cy / 2 + 30);
        hbr = CreateSolidBrush(Color);
        ok(FillRect(hdcDisplay, &Rect, hbr), "FillRect failed\n");
        DeleteObject(hbr);
        GdiFlush();

        Display = GetPixel(hdcDisplay, Size.cx / 2, Size.cy / 2);
        ok(Display == Color, "%d: display DC reads 0x%06lx, expected 0x%06lx\n", i, Display, Color);

        /* The same pixel on the desktop */
        Center.x = Position.x + Size.cx / 2;
        Center.y = Position.y + Size.cy / 2;
        Screen = GetPixel(hdcScreen, Center.x, Center.y);
        ok(Screen == Color, "%d: screen DC reads 0x%06lx at %ld,%ld, expected 0x%06lx\n",
           i, Screen, Center.x, Center.y, Color);

        /* Drawing on the desktop next to it must not take it away */
        SetPixel(hdcScreen, Center.x + 39, Center.y + 29, Color);
        GdiFlush();
        Display = GetPixel(hdcDisplay, Size.cx / 2 - 20, Size.cy / 2 - 20);
        ok(Display == Color, "%d: display DC reads 0x%06lx after a desktop draw, expected 0x%06lx\n",
           i, Display, Color);
    }

Cleanup:
    if (hdcScreen)
        ReleaseDC(NULL, hdcScreen);
    if (hdcDisplay)
        DeleteDC(hdcDisplay);
    RedrawWindow(NULL, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}
