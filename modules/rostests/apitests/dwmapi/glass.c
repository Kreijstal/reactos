/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Alpha presentation on a non-layered popup with client glass
 */

#include <apitest.h>
#include <dwmapi.h>

static HRESULT (WINAPI *EnableBlur)(HWND, const DWM_BLURBEHIND *);
static HRESULT (WINAPI *ExtendFrame)(HWND, const MARGINS *);
static HRESULT (WINAPI *Flush)(void);

static void
CheckPixel(HWND Popup, INT X, COLORREF Expected)
{
    POINT Point = { X, 6 };
    HDC Screen = GetDC(NULL);
    COLORREF Pixel;
    ClientToScreen(Popup, &Point);
    Pixel = GetPixel(Screen, Point.x, Point.y);
    ReleaseDC(NULL, Screen);
    ok(Pixel == Expected, "x=%d: got %#lx, expected %#lx\n", X, Pixel, Expected);
}

static void
Present(HWND Popup, HDC Source, INT X, INT Width)
{
    HDC Target = GetDC(Popup);
    ok(BitBlt(Target, X, 0, Width, 16, Source, X, 0, SRCCOPY), "BitBlt failed\n");
    GdiFlush();
    ReleaseDC(Popup, Target);
    Flush();
}

START_TEST(glass)
{
    HMODULE Dwm = LoadLibraryW(L"dwmapi.dll");
    WNDCLASSW Class = {0};
    HWND Background, Popup, Child;
    BITMAPINFO Info = {{0}};
    DWORD *Pixels;
    HBITMAP Bitmap, Old;
    HDC Dc, Source;
    DWM_BLURBEHIND Blur = { DWM_BB_ENABLE, TRUE, NULL, FALSE };
    MARGINS Margins = {-1, -1, -1, -1};
    RECT Rect = {0, 0, 128, 80};
    RECT Damage = {6, 0, 15, 16};
    PAINTSTRUCT Paint;
    HRESULT hr;
    INT x, y;
    const COLORREF Color = RGB(200, 120, 40);

    if (!Dwm)
    {
        skip("No dwmapi.dll\n");
        return;
    }
    EnableBlur = (void *)GetProcAddress(Dwm, "DwmEnableBlurBehindWindow");
    ExtendFrame = (void *)GetProcAddress(Dwm, "DwmExtendFrameIntoClientArea");
    Flush = (void *)GetProcAddress(Dwm, "DwmFlush");
    if (!EnableBlur || !ExtendFrame || !Flush)
    {
        skip("Missing DWM functions\n");
        FreeLibrary(Dwm);
        return;
    }
    Class.lpfnWndProc = DefWindowProcW;
    Class.lpszClassName = L"GlassTest";
    Class.hInstance = GetModuleHandleW(NULL);
    RegisterClassW(&Class);
    Background = CreateWindowExW(WS_EX_TOPMOST, Class.lpszClassName, NULL, WS_POPUP,
                                 60, 60, 128, 80, NULL, NULL, Class.hInstance, NULL);
    Popup = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            Class.lpszClassName, NULL, WS_POPUP, 80, 80, 64, 16,
                            Background, NULL, Class.hInstance, NULL);
    Child = CreateWindowW(L"STATIC", NULL, WS_CHILD, 0, 0, 5, 5, Popup, NULL, NULL, NULL);
    ok(Background && Popup && Child, "Failed to create windows\n");
    if (!Background || !Popup || !Child)
        goto cleanup;

    ok(FAILED(EnableBlur(Child, &Blur)), "Accepted child window\n");
    ok(FAILED(EnableBlur(NULL, &Blur)), "Accepted invalid window\n");
    ShowWindow(Background, SW_SHOWNOACTIVATE);
    UpdateWindow(Background);
    Dc = GetDC(Background);
    if (GetDeviceCaps(Dc, BITSPIXEL) != 32)
    {
        skip("Requires a 32-bit display\n");
        ReleaseDC(Background, Dc);
        goto cleanup;
    }
    SetBkColor(Dc, Color);
    ExtTextOutW(Dc, 0, 0, ETO_OPAQUE, &Rect, NULL, 0, NULL);
    Source = CreateCompatibleDC(Dc);
    Info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    Info.bmiHeader.biWidth = 64;
    Info.bmiHeader.biHeight = -16;
    Info.bmiHeader.biPlanes = 1;
    Info.bmiHeader.biBitCount = 32;
    Bitmap = CreateDIBSection(Dc, &Info, DIB_RGB_COLORS, (void **)&Pixels, NULL, 0);
    ReleaseDC(Background, Dc);
    ok(Bitmap && Source, "Failed to allocate source bitmap\n");
    if (!Bitmap || !Source)
        goto free_bitmap;
    Old = SelectObject(Source, Bitmap);
    for (y = 0; y < 16; ++y)
        for (x = 0; x < 64; ++x)
            Pixels[y * 64 + x] = x < 16 ? 0 : x < 32 ? 0x80100000 : 0xff000000;
    GdiFlush();
    Flush();
    CheckPixel(Popup, 4, Color);
    hr = ExtendFrame(Popup, &Margins);
    ok(hr == S_OK, "ExtendFrame returned %#lx\n", hr);
    ShowWindow(Popup, SW_SHOWNOACTIVATE);
    UpdateWindow(Popup);
    Present(Popup, Source, 0, 64);
    CheckPixel(Popup, 4, Color);
    CheckPixel(Popup, 20, RGB(116, 60, 20));
    CheckPixel(Popup, 40, RGB(0, 0, 0));
    Present(Popup, Source, 16, 16);
    CheckPixel(Popup, 20, RGB(116, 60, 20));

    /* A browser repaints a translucent shadow through a clipped paint DC. */
    for (y = 0; y < 16; ++y)
        for (x = 0; x < 16; ++x)
            Pixels[y * 64 + x] = 0x29090a0b;
    InvalidateRect(Popup, &Damage, FALSE);
    Dc = BeginPaint(Popup, &Paint);
    ok(StretchBlt(Dc, 0, 0, 16, 16, Source, 0, 0, 16, 16, SRCCOPY),
       "StretchBlt failed\n");
    GdiFlush();
    EndPaint(Popup, &Paint);
    Flush();
    CheckPixel(Popup, 4, Color);
    CheckPixel(Popup, 8, RGB(177, 111, 45));
    for (y = 0; y < 16; ++y)
        for (x = 0; x < 16; ++x)
            Pixels[y * 64 + x] = 0;

    ZeroMemory(&Margins, sizeof(Margins));
    Margins.cxLeftWidth = 8;
    ok(ExtendFrame(Popup, &Margins) == S_OK, "Set left margin failed\n");
    Present(Popup, Source, 0, 64);
    CheckPixel(Popup, 4, Color);
    CheckPixel(Popup, 12, 0);

    ok(EnableBlur(Popup, &Blur) == S_OK, "Enable failed\n");
    ZeroMemory(&Margins, sizeof(Margins));
    ok(ExtendFrame(Popup, &Margins) == S_OK, "Reset frame failed\n");
    Present(Popup, Source, 0, 64);
    CheckPixel(Popup, 12, Color);
    CheckPixel(Popup, 20, RGB(116, 60, 20));

    /* A region update must not implicitly disable blur. The caller owns it. */
    Blur.dwFlags = DWM_BB_BLURREGION;
    Blur.hRgnBlur = CreateRectRgn(0, 0, 8, 16);
    ok(EnableBlur(Popup, &Blur) == S_OK, "Set region failed\n");
    DeleteObject(Blur.hRgnBlur);
    Blur.hRgnBlur = NULL;
    Present(Popup, Source, 0, 64);
    CheckPixel(Popup, 4, Color);
    CheckPixel(Popup, 12, 0);

    /* Hiding the popup must discard the old backdrop. */
    ShowWindow(Popup, SW_HIDE);
    UpdateWindow(Background);
    Dc = GetDC(Background);
    SetBkColor(Dc, RGB(30, 60, 90));
    ExtTextOutW(Dc, 0, 0, ETO_OPAQUE, &Rect, NULL, 0, NULL);
    ReleaseDC(Background, Dc);
    GdiFlush();
    Flush();
    ShowWindow(Popup, SW_SHOWNOACTIVATE);
    UpdateWindow(Popup);
    Present(Popup, Source, 0, 64);
    CheckPixel(Popup, 4, RGB(30, 60, 90));
    CheckPixel(Popup, 12, 0);

    ok(EnableBlur(Popup, &Blur) == S_OK, "Clear region failed\n");
    Present(Popup, Source, 0, 64);
    CheckPixel(Popup, 12, RGB(30, 60, 90));
    Blur.dwFlags = DWM_BB_ENABLE;
    Blur.fEnable = FALSE;
    ok(EnableBlur(Popup, &Blur) == S_OK, "Disable failed\n");
    Present(Popup, Source, 0, 64);
    CheckPixel(Popup, 4, 0);
    SelectObject(Source, Old);
free_bitmap:
    DeleteObject(Bitmap);
    DeleteDC(Source);
cleanup:
    DestroyWindow(Popup);
    DestroyWindow(Background);
    UnregisterClassW(Class.lpszClassName, Class.hInstance);
    FreeLibrary(Dwm);
}
