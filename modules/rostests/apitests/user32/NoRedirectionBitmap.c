/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for layered child windows with WS_EX_NOREDIRECTIONBITMAP
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define PARENT_COLOR RGB(255, 0, 0)
#define CHILD_COLOR  RGB(0, 0, 255)
#define NEW_COLOR    RGB(0, 255, 0)

static void PumpMessages(void)
{
    DWORD End = GetTickCount() + 300;
    MSG Msg;

    while (GetTickCount() < End)
    {
        while (PeekMessageW(&Msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Msg);
        Sleep(10);
    }
}

static COLORREF PixelAt(HWND hWnd, int x, int y)
{
    POINT Point = { x, y };
    COLORREF Color;
    HDC hdc;

    ClientToScreen(hWnd, &Point);
    hdc = GetDC(NULL);
    Color = GetPixel(hdc, Point.x, Point.y);
    ReleaseDC(NULL, hdc);
    return Color;
}

static void Test_Child(DWORD ExStyle, DWORD ParentStyle, BOOL Shown)
{
    HBRUSH hBrush = CreateSolidBrush(NEW_COLOR);
    RECT Rect = { 0, 0, 100, 100 };
    POINT Point = { 40, 40 };
    HWND hParent, hChild, hFound;
    COLORREF Color;
    HDC hdc;

    hParent = CreateWindowExW(WS_EX_TOPMOST, L"NoRedirectionParent", NULL, WS_POPUP | WS_VISIBLE | ParentStyle,
                              50, 50, 100, 100, NULL, NULL, NULL, NULL);
    ok(hParent != NULL, "No parent, error %lu\n", GetLastError());
    hChild = CreateWindowExW(ExStyle, L"NoRedirectionChild", NULL, WS_CHILD, 20, 20, 50, 50, hParent, NULL, NULL, NULL);
    if (!hChild)
    {
        skip("No window with style 0x%lx, error %lu\n", ExStyle, GetLastError());
        goto Exit;
    }
    PumpMessages();
    SetWindowPos(hChild, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (ExStyle & WS_EX_LAYERED)
        SetLayeredWindowAttributes(hChild, 0, 255, LWA_ALPHA);
    PumpMessages();

    Color = PixelAt(hParent, 10, 10);
    ok(Color == PARENT_COLOR, "0x%lx: got 0x%06lx beside the child\n", ExStyle, Color);
    Color = PixelAt(hParent, 40, 40);
    ok(Color == (Shown ? CHILD_COLOR : PARENT_COLOR), "0x%lx: got 0x%06lx at the child\n", ExStyle, Color);

    /* It gets the input in both cases */
    ClientToScreen(hParent, &Point);
    hFound = WindowFromPoint(Point);
    ok(hFound == hChild, "0x%lx: found %p, expected %p\n", ExStyle, hFound, hChild);

    /* Its own drawing */
    hdc = GetDC(hChild);
    FillRect(hdc, &Rect, hBrush);
    ReleaseDC(hChild, hdc);
    GdiFlush();
    PumpMessages();
    Color = PixelAt(hParent, 40, 40);
    ok(Color == (Shown ? NEW_COLOR : PARENT_COLOR), "0x%lx: got 0x%06lx after drawing\n", ExStyle, Color);

    /* The drawing of the window below it */
    if (ParentStyle & WS_CLIPCHILDREN)
    {
        InvalidateRect(hChild, NULL, TRUE);
        PumpMessages();
        hdc = GetDC(hParent);
        FillRect(hdc, &Rect, hBrush);
        ReleaseDC(hParent, hdc);
        GdiFlush();
        PumpMessages();
        Color = PixelAt(hParent, 40, 40);
        ok(Color == (Shown ? CHILD_COLOR : NEW_COLOR), "0x%lx: got 0x%06lx after drawing below\n", ExStyle, Color);
    }

Exit:
    DestroyWindow(hParent);
    DeleteObject(hBrush);
    PumpMessages();
}

START_TEST(NoRedirectionBitmap)
{
    BOOL HasStyle = GetNTVersion() >= _WIN32_WINNT_WIN8;
    WNDCLASSW Class = { 0 };

    Class.lpfnWndProc = DefWindowProcW;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.hbrBackground = CreateSolidBrush(PARENT_COLOR);
    Class.lpszClassName = L"NoRedirectionParent";
    RegisterClassW(&Class);
    Class.hbrBackground = CreateSolidBrush(CHILD_COLOR);
    Class.lpszClassName = L"NoRedirectionChild";
    RegisterClassW(&Class);

    Test_Child(0, 0, TRUE);
    Test_Child(0, WS_CLIPCHILDREN, TRUE);
    /* Before Windows 8 the style means nothing */
    Test_Child(WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP, 0, !HasStyle);
    Test_Child(WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP, WS_CLIPCHILDREN, !HasStyle);
}
