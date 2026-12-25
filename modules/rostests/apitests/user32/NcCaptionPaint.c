/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that the caption is not painted over the client area
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define CLIENT_COLOR RGB(12, 200, 34)
#define WINDOW_CX    300
#define WINDOW_CY    200

/* What a program with its own title bar does: 0 = the default frame,
 * 1 = only the caption belongs to the client area, 2 = the whole window */
static int s_Mode;

static LRESULT CALLBACK WndProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    if (Msg == WM_NCCALCSIZE && s_Mode && wParam)
    {
        NCCALCSIZE_PARAMS *Params = (NCCALCSIZE_PARAMS *)lParam;
        LONG Top = Params->rgrc[0].top;

        if (s_Mode == 1)
        {
            DefWindowProcW(hWnd, Msg, wParam, lParam);
            Params->rgrc[0].top = Top;
        }
        return 0;
    }
    return DefWindowProcW(hWnd, Msg, wParam, lParam);
}

static void PumpMessages(void)
{
    DWORD End = GetTickCount() + 100;
    MSG Msg;

    while (GetTickCount() < End)
    {
        while (PeekMessageW(&Msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Msg);
        Sleep(10);
    }
}

/* Give the whole window one color, returns FALSE if that did not work */
static BOOL FillWindow(HWND hWnd)
{
    HBRUSH hBrush = CreateSolidBrush(CLIENT_COLOR);
    RECT Rect = { 0, 0, WINDOW_CX, WINDOW_CY };
    HDC hdc = GetWindowDC(hWnd);
    BOOL Ret;

    FillRect(hdc, &Rect, hBrush);
    Ret = GetPixel(hdc, WINDOW_CX / 2, 10) == CLIENT_COLOR &&
          GetPixel(hdc, WINDOW_CX - 15, 12) == CLIENT_COLOR &&
          GetPixel(hdc, WINDOW_CX / 2, WINDOW_CY / 2) == CLIENT_COLOR;
    ReleaseDC(hWnd, hdc);
    DeleteObject(hBrush);
    return Ret;
}

/* Count the changed pixels of the caption: in the client area and outside of it */
static void CountChanged(HWND hWnd, int *Inside, int *Outside)
{
    RECT Window, Client;
    COLORREF Color;
    HDC hdc;
    int x, y;

    GetWindowRect(hWnd, &Window);
    GetClientRect(hWnd, &Client);
    MapWindowPoints(hWnd, NULL, (POINT *)&Client, 2);
    OffsetRect(&Client, -Window.left, -Window.top);

    *Inside = *Outside = 0;
    hdc = GetWindowDC(hWnd);
    for (y = 0; y < 24; y++)
    {
        for (x = 0; x < WINDOW_CX; x++)
        {
            POINT Point = { x, y };

            Color = GetPixel(hdc, x, y);
            if (Color == CLIENT_COLOR)
                continue;
            if (PtInRect(&Client, Point))
                ++*Inside;
            else
                ++*Outside;
        }
    }
    ReleaseDC(hWnd, hdc);
}

static void Test_Mode(int Mode)
{
    static const char * const Names[] =
        { "WM_SETTEXT", "WM_SETICON", "WM_NCACTIVATE 0", "WM_NCACTIVATE 1", "SC_CLOSE" };
    int i, Inside, Outside;
    HWND hWnd;

    s_Mode = Mode;
    hWnd = CreateWindowExW(WS_EX_TOPMOST, L"NcCaptionPaint", L"Title", WS_OVERLAPPEDWINDOW,
                           50, 50, WINDOW_CX, WINDOW_CY, NULL, NULL, NULL, NULL);
    ok(hWnd != NULL, "No window, error %lu\n", GetLastError());
    if (!hWnd)
        return;
    /* The first WM_NCCALCSIZE comes with wParam FALSE */
    SetWindowPos(hWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    PumpMessages();

    for (i = 0; i < (int)_countof(Names); i++)
    {
        /* This also checks that the clipping of the last painting is gone */
        ok(FillWindow(hWnd), "Mode %d, %s: could not fill the window\n", Mode, Names[i]);

        switch (i)
        {
            case 0: SetWindowTextW(hWnd, L"Another title"); break;
            case 1: SendMessageW(hWnd, WM_SETICON, ICON_SMALL, (LPARAM)LoadIconW(NULL, (LPCWSTR)IDI_ERROR)); break;
            case 2: SendMessageW(hWnd, WM_NCACTIVATE, FALSE, 0); break;
            case 3: SendMessageW(hWnd, WM_NCACTIVATE, TRUE, 0); break;
            case 4: EnableMenuItem(GetSystemMenu(hWnd, FALSE), SC_CLOSE, MF_BYCOMMAND | MF_GRAYED); break;
        }
        GdiFlush();
        CountChanged(hWnd, &Inside, &Outside);

        /* Without desktop composition Windows paints over the client area */
        ok(Inside == 0 || broken(GetNTVersion() < _WIN32_WINNT_WIN8),
           "Mode %d, %s: %d pixels of the client area changed\n", Mode, Names[i], Inside);
        /* The default frame is still painted */
        if (Mode == 0)
            ok(Outside > 100, "Mode %d, %s: %d pixels of the frame changed\n", Mode, Names[i], Outside);
    }

    DestroyWindow(hWnd);
    PumpMessages();
}

START_TEST(NcCaptionPaint)
{
    WNDCLASSW Class = { 0 };
    int Mode;

    Class.lpfnWndProc = WndProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.lpszClassName = L"NcCaptionPaint";
    ok(RegisterClassW(&Class) != 0, "No class, error %lu\n", GetLastError());

    for (Mode = 0; Mode < 3; Mode++)
        Test_Mode(Mode);
}
