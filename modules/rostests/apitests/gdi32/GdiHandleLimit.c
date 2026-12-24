/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for GDI functions that need a handle when there is none left
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The functions have to fail then, without stopping the system and without
 * losing objects. A number can be given on the command line to run only one
 * of the subtests.
 */

#include "precomp.h"
#include <winreg.h>

static HDC s_hdc;
static HGDIOBJ s_Objects[65536];
static UINT s_Count;

/* Leave only the given number of handles */
static void UseUpHandles(UINT Free)
{
    while (s_Count < _countof(s_Objects))
    {
        s_Objects[s_Count] = CreateBitmap(1, 1, 1, 1, NULL);
        if (!s_Objects[s_Count])
            break;
        ++s_Count;
    }

    while (Free-- && s_Count)
        DeleteObject(s_Objects[--s_Count]);
}

static void FreeHandles(void)
{
    while (s_Count)
        DeleteObject(s_Objects[--s_Count]);
}

static DWORD GetHandleCount(void)
{
    return GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
}

static void MakePath(void)
{
    POINT pt[4] = { { 10, 10 }, { 20, 40 }, { 60, 40 }, { 80, 10 } };

    ok_int(BeginPath(s_hdc), TRUE);
    ok_int(MoveToEx(s_hdc, 5, 5, NULL), TRUE);
    ok_int(LineTo(s_hdc, 50, 5), TRUE);
    ok_int(LineTo(s_hdc, 50, 50), TRUE);
    ok_int(PolyBezier(s_hdc, pt, 4), TRUE);
    ok_int(EndPath(s_hdc), TRUE);
}

/* The DC still has to be usable */
static void CheckDC(void)
{
    AbortPath(s_hdc);
    MakePath();
    ok_int(StrokePath(s_hdc), TRUE);
    AbortPath(s_hdc);
}

static void Test_BeginPath(void)
{
    BOOL Ret;

    AbortPath(s_hdc);
    UseUpHandles(0);
    Ret = BeginPath(s_hdc);
    FreeHandles();
    ok_int(Ret, FALSE);
    ok_int(EndPath(s_hdc), FALSE);
    CheckDC();
}

typedef BOOL (WINAPI *PATH_FUNCTION)(HDC);

static BOOL WINAPI DoSelectClipPath(HDC hdc)
{
    return SelectClipPath(hdc, RGN_COPY);
}

static BOOL WINAPI DoPathToRegion(HDC hdc)
{
    HRGN hrgn = PathToRegion(hdc);

    DeleteObject(hrgn);
    return hrgn != NULL;
}

static void Test_PathFunction(PATH_FUNCTION Function, UINT MaxFree)
{
    DWORD Before, After;
    UINT Free;
    BOOL Ret;

    CheckDC();
    Before = GetHandleCount();
    for (Free = 0; Free <= MaxFree; ++Free)
    {
        MakePath();
        UseUpHandles(Free);
        Ret = Function(s_hdc);
        FreeHandles();
        ok(Ret == FALSE, "%u handles: Ret is %d\n", Free, Ret);
        AbortPath(s_hdc);
        After = GetHandleCount();
        ok(After == Before, "%u handles: there were %lu objects, now %lu\n", Free, Before, After);
    }

    CheckDC();
    MakePath();
    ok_int(Function(s_hdc), TRUE);
    SelectClipRgn(s_hdc, NULL);
    CheckDC();
}

static void Test_FillPath(void) { Test_PathFunction(FillPath, 0); }
static void Test_StrokePath(void) { Test_PathFunction(StrokePath, 0); }
static void Test_StrokeAndFillPath(void) { Test_PathFunction(StrokeAndFillPath, 0); }
static void Test_SelectClipPath(void) { Test_PathFunction(DoSelectClipPath, 0); }
static void Test_PathToRegion(void) { Test_PathFunction(DoPathToRegion, 1); }
static void Test_FlattenPath(void) { Test_PathFunction(FlattenPath, 0); }
static void Test_WidenPath(void) { Test_PathFunction(WidenPath, 1); }

static void Test_SaveDC(void)
{
    DWORD Before, After;
    UINT Free;
    INT Level;

    /* The saved DC and its path need a handle each. The DC does not
     * belong to the process afterwards, so it does not count then. */
    MakePath();
    Before = GetHandleCount();
    for (Free = 0; Free < 2; ++Free)
    {
        UseUpHandles(Free);
        Level = SaveDC(s_hdc);
        FreeHandles();
        ok(Level == (INT)Free, "%u handles: Level is %d\n", Free, Level);
        if (Level)
            ok_int(RestoreDC(s_hdc, Level), TRUE);
        After = GetHandleCount();
        ok(After == Before, "%u handles: there were %lu objects, now %lu\n", Free, Before, After);
    }

    ok_int(SaveDC(s_hdc), 1);
    ok_int(RestoreDC(s_hdc, 1), TRUE);
    ok_int(StrokePath(s_hdc), TRUE);
    CheckDC();
}

static void Test_RestoreDC(void)
{
    DWORD Before, After;

    AbortPath(s_hdc);
    Before = GetHandleCount();
    MakePath();
    ok_int(SaveDC(s_hdc), 1);
    ok_int(AbortPath(s_hdc), TRUE);

    /* The path cannot be created again */
    UseUpHandles(0);
    RestoreDC(s_hdc, 1);
    FreeHandles();

    AbortPath(s_hdc);
    After = GetHandleCount();
    ok(After == Before, "There were %lu objects, now %lu\n", Before, After);
    ok_int(SaveDC(s_hdc), 1);
    ok_int(RestoreDC(s_hdc, 1), TRUE);
    CheckDC();
}

static void Test_WideLine(UINT Function)
{
    POINT pt[3] = { { 10, 10 }, { 20, 40 }, { 60, 40 } };
    DWORD Before, After;
    BOOL Ret[2];
    UINT i;

    AbortPath(s_hdc);
    Before = GetHandleCount();
    for (i = 0; i < 2; ++i)
    {
        if (i == 0)
            UseUpHandles(0);
        MoveToEx(s_hdc, 5, 5, NULL);
        switch (Function)
        {
            case 0: Ret[i] = LineTo(s_hdc, 60, 60); break;
            case 1: Ret[i] = Polyline(s_hdc, pt, 3); break;
            case 2: Ret[i] = Polygon(s_hdc, pt, 3); break;
            default: Ret[i] = Rectangle(s_hdc, 10, 10, 50, 50); break;
        }
        GdiFlush();
        if (i == 0)
            FreeHandles();
    }

    /* Drawing lines may work without a handle, but not stop the system */
    trace("Ret is %d without handles\n", Ret[0]);
    ok_int(Ret[1], TRUE);
    After = GetHandleCount();
    ok(After == Before, "There were %lu objects, now %lu\n", Before, After);
    CheckDC();
}

static void Test_LineTo(void) { Test_WideLine(0); }
static void Test_Polyline(void) { Test_WideLine(1); }
static void Test_Polygon(void) { Test_WideLine(2); }
static void Test_Rectangle(void) { Test_WideLine(3); }

/* One process cannot use up all handles of the system */
static void Test_Quota(void)
{
    DWORD Quota = 10000, Size = sizeof(Quota);
    HKEY hKey;
    HDC hdc;

    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Windows",
                       0, KEY_QUERY_VALUE, &hKey))
    {
        RegQueryValueExW(hKey, L"GDIProcessHandleQuota", NULL, NULL, (PBYTE)&Quota, &Size);
        RegCloseKey(hKey);
    }

    UseUpHandles(0);
    ok_long(GetHandleCount(), Quota);
    hdc = CreateCompatibleDC(NULL);
    ok(hdc == NULL, "There is a DC\n");
    ok_long(GetHandleCount(), Quota);

    /* After one object is deleted there is one handle */
    DeleteObject(s_Objects[--s_Count]);
    ok_long(GetHandleCount(), Quota - 1);
    hdc = CreateCompatibleDC(NULL);
    ok(hdc != NULL, "There is no DC\n");
    DeleteDC(hdc);
    FreeHandles();
    CheckDC();
}

START_TEST(GdiHandleLimit)
{
    static void (* const s_Tests[])(void) =
    {
        Test_BeginPath, /* 1 */
        Test_FillPath,
        Test_StrokePath,
        Test_StrokeAndFillPath,
        Test_SelectClipPath,
        Test_PathToRegion, /* 6 */
        Test_FlattenPath,
        Test_WidenPath,
        Test_SaveDC,
        Test_RestoreDC,
        Test_LineTo, /* 11 */
        Test_Polyline,
        Test_Polygon,
        Test_Rectangle,
        Test_Quota,
    };
    LOGBRUSH lb = { BS_SOLID, RGB(255, 0, 0), 0 };
    HBITMAP hbm;
    HPEN hPen;
    HGDIOBJ hbmOld, hPenOld;
    char **argv;
    UINT i, Only = 0;

    if (winetest_get_mainargs(&argv) >= 3)
        Only = atoi(argv[2]);

    s_hdc = CreateCompatibleDC(NULL);
    hbm = CreateBitmap(100, 100, 1, 32, NULL);
    hPen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_FLAT | PS_JOIN_BEVEL, 6, &lb, 0, NULL);
    ok(s_hdc && hbm && hPen, "No objects\n");
    hbmOld = SelectObject(s_hdc, hbm);
    hPenOld = SelectObject(s_hdc, hPen);

    for (i = 0; i < _countof(s_Tests); ++i)
    {
        if (Only == 0 || Only == i + 1)
            s_Tests[i]();
    }

    SelectObject(s_hdc, hPenOld);
    SelectObject(s_hdc, hbmOld);
    DeleteObject(hPen);
    DeleteObject(hbm);
    DeleteDC(s_hdc);
}
