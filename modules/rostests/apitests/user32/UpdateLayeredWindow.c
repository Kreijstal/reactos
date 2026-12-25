/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the position that UpdateLayeredWindow gives a window
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

static void Test_Position(HWND hWnd, HDC hdcMem, const char *Name)
{
    BLENDFUNCTION Blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    POINT Source = { 0, 0 }, Target;
    SIZE Size = { 30, 20 };
    RECT Before, After;
    BOOL Ret;
    int i;

    /* Where it is: it must not move, however often this is done */
    GetWindowRect(hWnd, &Before);
    for (i = 0; i < 3; i++)
    {
        GetWindowRect(hWnd, &After);
        Target.x = After.left;
        Target.y = After.top;
        SetLastError(0xdeadbeef);
        Ret = UpdateLayeredWindow(hWnd, NULL, &Target, &Size, hdcMem, &Source, 0, &Blend, ULW_ALPHA);
        ok(Ret, "%s: UpdateLayeredWindow failed, error %lu\n", Name, GetLastError());
    }
    GetWindowRect(hWnd, &After);
    ok(EqualRect(&Before, &After), "%s: moved from %s to %s\n", Name,
       wine_dbgstr_rect(&Before), wine_dbgstr_rect(&After));

    /* Without a position */
    Ret = UpdateLayeredWindow(hWnd, NULL, NULL, &Size, hdcMem, &Source, 0, &Blend, ULW_ALPHA);
    ok(Ret, "%s: UpdateLayeredWindow failed, error %lu\n", Name, GetLastError());
    GetWindowRect(hWnd, &After);
    ok(EqualRect(&Before, &After), "%s: moved from %s to %s\n", Name,
       wine_dbgstr_rect(&Before), wine_dbgstr_rect(&After));

    /* To another position */
    Target.x = Before.left + 7;
    Target.y = Before.top + 5;
    Ret = UpdateLayeredWindow(hWnd, NULL, &Target, &Size, hdcMem, &Source, 0, &Blend, ULW_ALPHA);
    ok(Ret, "%s: UpdateLayeredWindow failed, error %lu\n", Name, GetLastError());
    GetWindowRect(hWnd, &After);
    OffsetRect(&Before, 7, 5);
    ok(EqualRect(&Before, &After), "%s: expected %s, got %s\n", Name,
       wine_dbgstr_rect(&Before), wine_dbgstr_rect(&After));
}

START_TEST(UpdateLayeredWindow)
{
    BITMAPINFO Info = { { sizeof(BITMAPINFOHEADER), 30, -20, 1, 32, BI_RGB } };
    HWND hParent, hChild, hPopup;
    HBITMAP hBitmap, hOld;
    PVOID Bits;
    HDC hdcMem;

    hdcMem = CreateCompatibleDC(NULL);
    hBitmap = CreateDIBSection(hdcMem, &Info, DIB_RGB_COLORS, &Bits, NULL, 0);
    ok(hBitmap != NULL, "CreateDIBSection failed\n");
    hOld = SelectObject(hdcMem, hBitmap);

    hPopup = CreateWindowExW(WS_EX_LAYERED, L"Static", NULL, WS_POPUP | WS_VISIBLE,
                             60, 50, 30, 20, NULL, NULL, NULL, NULL);
    ok(hPopup != NULL, "CreateWindowEx failed\n");
    Test_Position(hPopup, hdcMem, "popup");
    DestroyWindow(hPopup);

    hParent = CreateWindowExW(0, L"Static", NULL, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                              88, 77, 300, 200, NULL, NULL, NULL, NULL);
    hChild = CreateWindowExW(0, L"Static", NULL, WS_CHILD | WS_VISIBLE,
                             10, 15, 30, 20, hParent, NULL, NULL, NULL);
    ok(hChild != NULL, "CreateWindowEx failed\n");
    SetWindowLongPtrW(hChild, GWL_EXSTYLE, WS_EX_LAYERED);

    /* Before Windows 8 a child window cannot be layered */
    if (GetWindowLongPtrW(hChild, GWL_EXSTYLE) & WS_EX_LAYERED)
        Test_Position(hChild, hdcMem, "child");
    else
        skip("No layered child windows\n");

    DestroyWindow(hParent);
    SelectObject(hdcMem, hOld);
    DeleteObject(hBitmap);
    DeleteDC(hdcMem);
}
