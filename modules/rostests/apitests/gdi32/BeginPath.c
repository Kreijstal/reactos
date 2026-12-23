/*
 * PROJECT:         ReactOS api tests
 * LICENSE:         GPL - See COPYING in the top level directory
 * PURPOSE:         Test for BeginPath
 * PROGRAMMERS:     Timo Kreuzer
 */

#include "precomp.h"

void Test_BeginPath()
{
    HDC hdc;
    BOOL ret;

    SetLastError(0);
    ret = BeginPath(0);
    ok(ret == 0, "BeginPath(0) succeeded, ret == %d\n", ret);
    ok(GetLastError() == ERROR_INVALID_HANDLE, "GetLastError() == %ld\n", GetLastError());

    hdc = CreateCompatibleDC(NULL);

    SetLastError(0);
    ret = BeginPath(hdc);
    ok(ret == 1, "BeginPath(hdc) failed, ret == %d\n", ret);
    ok(GetLastError() == 0, "GetLastError() == %ld\n", GetLastError());

    DeleteDC(hdc);

}

/* Text without any characters must not keep the path object alive */
void Test_EmptyText(void)
{
    HDC hdc = CreateCompatibleDC(NULL);
    DWORD cBefore, cAfter;
    POINT apt[2];
    BYTE ajType[2];
    UINT i;

    GdiFlush();
    cBefore = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    for (i = 0; i < 100; ++i)
    {
        ok(BeginPath(hdc), "%u: BeginPath failed\n", i);
        ok(ExtTextOutW(hdc, 0, 0, 0, NULL, L"", 0, NULL), "%u: ExtTextOutW failed\n", i);
        ok(MoveToEx(hdc, 1, 2, NULL), "%u: MoveToEx failed\n", i);
        ok(LineTo(hdc, 3, 4), "%u: LineTo failed\n", i);
        ok(EndPath(hdc), "%u: EndPath failed\n", i);
        ok_int(GetPath(hdc, apt, ajType, _countof(apt)), 2);
        ok(AbortPath(hdc), "%u: AbortPath failed\n", i);
    }
    cAfter = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    ok(cAfter <= cBefore + 5, "The number of GDI objects grew from %lu to %lu\n", cBefore, cAfter);
    DeleteDC(hdc);
}

START_TEST(BeginPath)
{
    Test_BeginPath();
    Test_EmptyText();
}

