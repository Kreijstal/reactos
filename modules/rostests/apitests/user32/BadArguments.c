/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     System calls that get arguments no caller should pass must fail, and nothing else
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

typedef ULONG_PTR (NTAPI *FN_NtUserGetCPD)(HWND, ULONG, ULONG_PTR);
typedef BOOL (NTAPI *FN_NtUserGetClassInfo)(HINSTANCE, PVOID, LPWNDCLASSEXW, LPWSTR *, BOOL);

static
FARPROC
GetSystemCall(PCSTR Name)
{
    FARPROC Function = GetProcAddress(LoadLibraryW(L"win32u.dll"), Name);

    if (!Function)
        skip("%s is not available\n", Name);
    return Function;
}

static
VOID
TestGetCPD(HWND hWnd)
{
    FN_NtUserGetCPD pNtUserGetCPD = (FN_NtUserGetCPD)GetSystemCall("NtUserGetCPD");
    ULONG Flags;

    if (!pNtUserGetCPD)
        return;

    /* 0x20, 0x40 and 0x80 tell what to do with the window, 0x10 is for a class */
    for (Flags = 0; Flags < 0x20; Flags++)
        ok(pNtUserGetCPD(hWnd, Flags, 0x12340000 + Flags) == 0, "Flags 0x%lx\n", Flags);
    ok(pNtUserGetCPD(hWnd, 0xFFFF0000, 0x12340000) == 0, "Accepted\n");
    ok(pNtUserGetCPD(hWnd, 0x22, 0x12345678) != 0, "Refused\n");
}

static
VOID
TestGetClassInfo(VOID)
{
    FN_NtUserGetClassInfo pNtUserGetClassInfo = (FN_NtUserGetClassInfo)GetSystemCall("NtUserGetClassInfo");
    WNDCLASSEXW Class = { sizeof(Class) };
    struct { USHORT Length, MaximumLength; PWCHAR Buffer; } Name;
    PWCHAR Buffer;

    if (!pNtUserGetClassInfo)
        return;

    ok(!pNtUserGetClassInfo(NULL, (PVOID)(ULONG_PTR)0x10, &Class, NULL, FALSE), "Accepted\n");
    ok(!pNtUserGetClassInfo(NULL, NULL, &Class, NULL, FALSE), "Accepted\n");

    /* There is no room for the termination */
    Buffer = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 0x10000);
    memset(Buffer, 'A', 0xFFFE);
    Name.Length = Name.MaximumLength = 0xFFFE;
    Name.Buffer = Buffer;
    ok(!pNtUserGetClassInfo(NULL, &Name, &Class, NULL, FALSE), "Accepted\n");
    HeapFree(GetProcessHeap(), 0, Buffer);
}

static
VOID
TestGetDCEx(HWND hWnd)
{
    HGDIOBJ hObject;
    HRGN hRgn;
    HDC hdc;
    UINT i;

    /* A clip region that does not exist or is something else */
    for (i = 0; i < 2; i++)
    {
        hObject = i ? (HGDIOBJ)CreateSolidBrush(RGB(1, 2, 3)) : (HGDIOBJ)(ULONG_PTR)0x1234;
        hdc = GetDCEx(hWnd, (HRGN)hObject, DCX_CACHE | DCX_EXCLUDERGN);
        if (hdc)
            ReleaseDC(hWnd, hdc);
        hdc = GetDCEx(hWnd, (HRGN)hObject, DCX_CACHE | DCX_INTERSECTRGN);
        if (hdc)
            ReleaseDC(hWnd, hdc);
        if (i)
            ok(DeleteObject(hObject), "The brush is gone\n");
    }

    /* A region that goes away while the DC uses it */
    hRgn = CreateRectRgn(0, 0, 5, 5);
    hdc = GetDCEx(hWnd, hRgn, DCX_CACHE | DCX_EXCLUDERGN | DCX_KEEPCLIPRGN);
    ok(hdc != NULL, "GetDCEx failed\n");
    ok(DeleteObject(hRgn), "DeleteObject failed\n");
    ShowWindow(hWnd, SW_SHOW);
    MoveWindow(hWnd, 10, 10, 30, 30, TRUE);
    SetPixel(hdc, 1, 1, RGB(0, 0, 0));
    ReleaseDC(hWnd, hdc);

    /* These need a window */
    hdc = GetDCEx(NULL, NULL, DCX_CACHE | DCX_INTERSECTUPDATE);
    ok(hdc != NULL, "GetDCEx failed\n");
    ReleaseDC(NULL, hdc);
    hdc = GetDCEx(NULL, (HRGN)1, DCX_CACHE | DCX_INTERSECTRGN);
    ok(hdc != NULL, "GetDCEx failed\n");
    ReleaseDC(NULL, hdc);
}

/* A thread that waits in the kernel for the mouse has to end with its process */
static
VOID
TestDragDetect(VOID)
{
    STARTUPINFOA StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION Info;
    CHAR Path[MAX_PATH], CommandLine[MAX_PATH + 40];

    GetModuleFileNameA(NULL, Path, _countof(Path));
    sprintf(CommandLine, "\"%s\" BadArguments drag", Path);
    if (!CreateProcessA(Path, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &Info))
    {
        skip("CreateProcess failed: %lu\n", GetLastError());
        return;
    }

    ok(WaitForSingleObject(Info.hProcess, 2000) == WAIT_TIMEOUT, "The process did not wait\n");
    ok(TerminateProcess(Info.hProcess, 1), "TerminateProcess failed: %lu\n", GetLastError());
    ok(WaitForSingleObject(Info.hProcess, 5000) == WAIT_OBJECT_0, "The process does not end\n");
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
}

START_TEST(BadArguments)
{
    char **argv;
    HWND hWnd;
    POINT pt = { 5, 5 };

    hWnd = CreateWindowW(L"EDIT", L"", WS_POPUP, 0, 0, 20, 20, NULL, NULL, NULL, NULL);
    if (winetest_get_mainargs(&argv) >= 3)
    {
        DragDetect(hWnd, pt);
        return;
    }

    TestGetClassInfo();
    TestGetCPD(hWnd);
    TestGetDCEx(hWnd);
    DestroyWindow(hWnd);
    TestDragDetect();
}
