/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Regions and paths too large to handle must fail or end, not stop the system
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

static
VOID
TestRoundRect(VOID)
{
    static const INT Sizes[][4] =
    {
        /* right, bottom, ellipse width and height */
        { 0x7FFFFFF0, 0x7FFFFFF0, 0x7FFFFFF0, 0x7FFFFFF0 },
        { 100, 0x7FFFFFF0, 100, 0x7FFFFFF0 },
        { 0x40000000, 9, 0x40000000, 9 },
        { 0x00FFFFFF, 7, 0x00FFFFFF, 7 },
        { 100001, 100001, 100001, 100001 },
        { 50, 40, 21, 11 },
    };
    HRGN hRgn;
    RECT rc;
    UINT i;

    for (i = 0; i < _countof(Sizes); i++)
    {
        hRgn = CreateRoundRectRgn(0, 0, Sizes[i][0], Sizes[i][1], Sizes[i][2], Sizes[i][3]);
        if (i >= 4)
            ok(hRgn != NULL, "%u: no region\n", i);
        if (!hRgn)
            continue;

        ok(GetRgnBox(hRgn, &rc) != ERROR, "%u: GetRgnBox failed\n", i);
        ok(DeleteObject(hRgn), "%u: DeleteObject failed\n", i);
    }
}

/* Every call makes the path several times larger */
static
VOID
WidenForever(VOID)
{
    LOGBRUSH Brush = { BS_SOLID, 0, 0 };
    HDC hdc = CreateCompatibleDC(NULL);
    UINT i;

    SelectObject(hdc, ExtCreatePen(PS_GEOMETRIC | PS_ENDCAP_ROUND | PS_JOIN_ROUND, 9, &Brush, 0, NULL));
    BeginPath(hdc);
    MoveToEx(hdc, 0, 0, NULL);
    for (i = 0; i < 100; i++)
        LineTo(hdc, (i * 37) % 101, (i * 53) % 97);
    EndPath(hdc);
    while (WidenPath(hdc))
        ;
    Sleep(INFINITE);
}

static
VOID
TestWidenPath(VOID)
{
    STARTUPINFOA StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION Info;
    CHAR Path[MAX_PATH], CommandLine[MAX_PATH + 40];

    GetModuleFileNameA(NULL, Path, _countof(Path));
    sprintf(CommandLine, "\"%s\" HugeShapes widen", Path);
    if (!CreateProcessA(Path, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &Info))
    {
        skip("CreateProcess failed: %lu\n", GetLastError());
        return;
    }

    Sleep(4000);
    ok(TerminateProcess(Info.hProcess, 1), "TerminateProcess failed: %lu\n", GetLastError());
    ok(WaitForSingleObject(Info.hProcess, 5000) == WAIT_OBJECT_0, "The process does not end\n");
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
}

START_TEST(HugeShapes)
{
    char **argv;

    if (winetest_get_mainargs(&argv) >= 3)
    {
        WidenForever();
        return;
    }

    TestRoundRect();
    TestWidenPath();
}
