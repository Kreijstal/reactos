/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for GetObjectType with device contexts
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "precomp.h"

/* An answer that is not written shows up as what was on the stack before */
static __declspec(noinline) void FillStack(int Value)
{
    volatile unsigned char Buffer[2048];
    unsigned i;

    for (i = 0; i < sizeof(Buffer); i++)
        Buffer[i] = (unsigned char)Value;
}

START_TEST(GetObjectType)
{
    static const int Values[] = { 0x00, 0x01, 0xff };
    HWND hwnd;
    HDC hdcWindow, hdcScreen, hdcMemory;
    DWORD Type;
    unsigned i;

    hwnd = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    ok(hwnd != NULL, "CreateWindowW failed\n");
    hdcWindow = GetDC(hwnd);
    hdcScreen = GetDC(NULL);
    hdcMemory = CreateCompatibleDC(hdcScreen);

    for (i = 0; i < _countof(Values); i++)
    {
        FillStack(Values[i]);
        Type = GetObjectType(hdcWindow);
        ok(Type == OBJ_DC, "0x%02x: window DC has type %lu\n", Values[i], Type);
        FillStack(Values[i]);
        Type = GetObjectType(hdcScreen);
        ok(Type == OBJ_DC, "0x%02x: screen DC has type %lu\n", Values[i], Type);
        FillStack(Values[i]);
        Type = GetObjectType(hdcMemory);
        ok(Type == OBJ_MEMDC, "0x%02x: memory DC has type %lu\n", Values[i], Type);
    }

    DeleteDC(hdcMemory);
    ReleaseDC(NULL, hdcScreen);
    ReleaseDC(hwnd, hdcWindow);
    DestroyWindow(hwnd);
}
