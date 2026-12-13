/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Visible region of a retained DC after a partial repaint.
 */

#include "precomp.h"

static void
TestRetainedDC(UINT style)
{
    WNDCLASSW cls = {0};
    HWND hwnd;
    HDC dc, paint;
    PAINTSTRUCT ps;
    RECT update = {0, 0, 16, 16};
    RECT outside = {32, 32, 48, 48};

    cls.style = style;
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(NULL);
    cls.lpszClassName = L"EndPaintTest";
    if (!RegisterClassW(&cls))
    {
        ok(0, "RegisterClass failed: %lu\n", GetLastError());
        return;
    }

    hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, cls.lpszClassName,
                           NULL, WS_POPUP | WS_VISIBLE, 40, 40, 80, 80,
                           NULL, NULL, cls.hInstance, NULL);
    ok(hwnd != NULL, "CreateWindow failed: %lu\n", GetLastError());
    if (!hwnd)
        goto cleanup;

    UpdateWindow(hwnd);
    dc = GetDC(hwnd);
    ok(dc != NULL, "GetDC failed: %lu\n", GetLastError());
    if (dc)
    {
        ok(IntersectClipRect(dc, 0, 0, 64, 64) != ERROR, "IntersectClipRect failed\n");
        ok(PtVisible(dc, 32, 32), "Expected visible client area, style %#x\n", style);
        ok(InvalidateRect(hwnd, &update, FALSE), "InvalidateRect failed\n");
        paint = BeginPaint(hwnd, &ps);
        ok(paint == dc, "Expected retained DC for style %#x\n", style);
        ok(PtVisible(paint, 8, 8), "Paint rectangle invisible, style %#x\n", style);
        ok(!PtVisible(paint, 32, 32), "Missing paint clip, style %#x\n", style);
        ok(!RectVisible(paint, &outside), "Paint clip excludes no area, style %#x\n", style);
        ok(EndPaint(hwnd, &ps), "EndPaint failed\n");

        /* Clients such as WGL use the retained handle without another GetDC.
         * EndPaint must remove the update clip and retain the application clip. */
        ok(PtVisible(dc, 32, 32), "Paint clip survived EndPaint, style %#x\n", style);
        ok(RectVisible(dc, &outside), "Client area still clipped, style %#x\n", style);
        ok(!PtVisible(dc, 72, 72), "Lost application clip, style %#x\n", style);
        ReleaseDC(hwnd, dc);
    }
    DestroyWindow(hwnd);

cleanup:
    UnregisterClassW(cls.lpszClassName, cls.hInstance);
}

START_TEST(EndPaint)
{
    TestRetainedDC(CS_OWNDC);
    TestRetainedDC(CS_CLASSDC);
}
