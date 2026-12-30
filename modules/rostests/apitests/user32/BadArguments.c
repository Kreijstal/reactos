/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     System calls that get arguments no caller should pass must fail, and nothing else
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

typedef ULONG_PTR (NTAPI *FN_NtUserGetCPD)(HWND, ULONG, ULONG_PTR);
typedef BOOL (NTAPI *FN_NtUserGetClassInfo)(HINSTANCE, PVOID, LPWNDCLASSEXW, LPWSTR *, BOOL);
typedef DWORD (NTAPI *FN_NtUserPaintMenuBar)(HWND, HDC, ULONG, ULONG, ULONG, BOOL);
typedef ATOM (NTAPI *FN_NtUserRegisterClassExWOW)(WNDCLASSEXW *, PVOID, PVOID, PVOID, DWORD, DWORD, LPDWORD);
typedef HHOOK (NTAPI *FN_NtUserSetWindowsHookEx)(HINSTANCE, PVOID, DWORD, INT, HOOKPROC, BOOL);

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

static
VOID
TestRegisterClass(VOID)
{
    FN_NtUserRegisterClassExWOW pRegisterClass;
    WNDCLASSEXW Class = { sizeof(Class) };
    struct { USHORT Length, MaximumLength; PCWSTR Buffer; } Name, Bad, Menu;
    struct { LPSTR pszClientAnsiMenuName; LPWSTR pwszClientUnicodeMenuName; PVOID pusMenuName; } MenuName;
    ATOM Atom;

    pRegisterClass = (FN_NtUserRegisterClassExWOW)GetSystemCall("NtUserRegisterClassExWOW");
    if (!pRegisterClass)
        return;

    Class.lpfnWndProc = DefWindowProcW;
    Class.hInstance = GetModuleHandleW(NULL);
    ZeroMemory(&Menu, sizeof(Menu));
    ZeroMemory(&MenuName, sizeof(MenuName));
    MenuName.pusMenuName = &Menu;
    Name.Buffer = L"BadArguments class";
    Name.Length = (USHORT)(wcslen(Name.Buffer) * sizeof(WCHAR));
    Name.MaximumLength = Name.Length + sizeof(WCHAR);
    ZeroMemory(&Bad, sizeof(Bad));

    /* Neither a name nor an atom */
    SetLastError(0xdeadbeef);
    Atom = pRegisterClass(&Class, &Bad, &Name, &MenuName, 0, 0, NULL);
    ok(Atom == 0, "Registered\n");
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
    Atom = pRegisterClass(&Class, &Name, &Bad, &MenuName, 0, 0, NULL);
    ok(Atom == 0, "Registered\n");

    /* An odd menu name */
    Menu.Buffer = L"Menu";
    SetLastError(0xdeadbeef);
    Atom = pRegisterClass(&Class, &Name, &Name, &MenuName, 0, 0, NULL);
    ok(Atom == 0, "Registered\n");
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
    Menu.Buffer = NULL;

    Atom = pRegisterClass(&Class, &Name, &Name, &MenuName, 0, 0, NULL);
    ok(Atom != 0, "Not registered: %lu\n", GetLastError());
    UnregisterClassW(Name.Buffer, Class.hInstance);
}

static
LRESULT
CALLBACK
HookProc(INT Code, WPARAM wParam, LPARAM lParam)
{
    return CallNextHookEx(NULL, Code, wParam, lParam);
}

static
VOID
TestSetWindowsHookEx(VOID)
{
    FN_NtUserSetWindowsHookEx pSetWindowsHookEx;
    struct { USHORT Length, MaximumLength; PWCHAR Buffer; } Name = { 0, 0, NULL };
    HHOOK hHook;

    pSetWindowsHookEx = (FN_NtUserSetWindowsHookEx)GetSystemCall("NtUserSetWindowsHookEx");
    if (!pSetWindowsHookEx)
        return;

    hHook = pSetWindowsHookEx(GetModuleHandleW(NULL), &Name, GetCurrentThreadId(), WH_GETMESSAGE, HookProc, FALSE);
    ok(hHook == NULL, "A module without a name was accepted\n");
    if (hHook)
        UnhookWindowsHookEx(hHook);
}

static
VOID
TestPaintMenuBar(VOID)
{
    FN_NtUserPaintMenuBar pPaintMenuBar = (FN_NtUserPaintMenuBar)GetSystemCall("NtUserPaintMenuBar");
    HMENU hMenu;
    HWND hWnd;

    if (!pPaintMenuBar)
        return;

    hMenu = CreateMenu();
    AppendMenuW(hMenu, MF_STRING, 1, L"&One");
    AppendMenuW(hMenu, MF_STRING, 2, L"Two\tTabs");
    hWnd = CreateWindowW(L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 200, 100, NULL, hMenu, NULL, NULL);
    ok(hWnd != NULL, "CreateWindow failed\n");
    pPaintMenuBar(hWnd, (HDC)(ULONG_PTR)0x1234, 0, 0, 0, TRUE);
    pPaintMenuBar(hWnd, NULL, 0, 0, 0, TRUE);
    ok(IsWindow(hWnd), "The window is gone\n");
    DestroyWindow(hWnd);
}

/* The parent of all message-only windows belongs to the system */
static
VOID
TestMessageWindow(VOID)
{
    HWND hWnd, hParent;

    hWnd = CreateWindowW(L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    ok(hWnd != NULL, "CreateWindow failed\n");
    hParent = GetAncestor(hWnd, GA_PARENT);
    ok(hParent != NULL && hParent != GetDesktopWindow(), "Unexpected parent %p\n", hParent);

    PostMessageW(hParent, WM_DESTROY, 0, 0);
    PostMessageW(hParent, WM_CLOSE, 0, 0);
    SendMessageW(hParent, WM_CLOSE, 0, 0);
    Sleep(500);
    ok(IsWindow(hParent), "The parent is gone\n");
    ok(IsWindow(hWnd), "The window is gone\n");
    DestroyWindow(hWnd);

    hWnd = CreateWindowW(L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    ok(hWnd != NULL, "CreateWindow failed\n");
    ok(GetAncestor(hWnd, GA_PARENT) == hParent, "Another parent\n");
    DestroyWindow(hWnd);
}

/* A thread that waits for input in the kernel has to end with its process */
static
VOID
WaitForInput(char Mode)
{
    POINT pt = { 5, 5 };
    HWND hWnd;

    hWnd = CreateWindowW(L"STATIC", L"", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 100, NULL, NULL, NULL, NULL);
    switch (Mode)
    {
        case 'p':
            /* A message that DragDetect does not remove */
            PostMessageW(hWnd, WM_APP, 0, 0);
            /* Fall through */
        case 'd':
            DragDetect(hWnd, pt);
            break;
        case 'm':
            SendMessageW(hWnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
            break;
        case 's':
            SendMessageW(hWnd, WM_SYSCOMMAND, SC_SIZE, 0);
            break;
        case 'r':
            SendMessageW(hWnd, WM_NCRBUTTONDOWN, HTCAPTION, 0);
            break;
    }
}

static
VOID
TestWaitForInput(VOID)
{
    static const char Modes[] = "dpmsr";
    STARTUPINFOA StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION Info[_countof(Modes) - 1];
    FILETIME Creation, Exit, Kernel, User;
    CHAR Path[MAX_PATH], CommandLine[MAX_PATH + 40];
    UINT i;

    GetModuleFileNameA(NULL, Path, _countof(Path));
    for (i = 0; i < _countof(Info); i++)
    {
        sprintf(CommandLine, "\"%s\" BadArguments %c", Path, Modes[i]);
        if (!CreateProcessA(Path, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &Info[i]))
        {
            skip("CreateProcess failed: %lu\n", GetLastError());
            continue;
        }

        ok(WaitForSingleObject(Info[i].hProcess, 2000) == WAIT_TIMEOUT, "%c: the process did not wait\n", Modes[i]);
        ok(GetProcessTimes(Info[i].hProcess, &Creation, &Exit, &Kernel, &User), "GetProcessTimes failed\n");
        ok(Kernel.dwLowDateTime < 1000 * 10000, "%c: %lu ms of processor time\n", Modes[i], Kernel.dwLowDateTime / 10000);
        ok(TerminateProcess(Info[i].hProcess, 1), "TerminateProcess failed: %lu\n", GetLastError());
        ok(WaitForSingleObject(Info[i].hProcess, 3000) == WAIT_OBJECT_0, "%c: the process does not end\n", Modes[i]);
        CloseHandle(Info[i].hThread);
        CloseHandle(Info[i].hProcess);
    }
}

START_TEST(BadArguments)
{
    char **argv;
    HWND hWnd;

    if (winetest_get_mainargs(&argv) >= 3)
    {
        WaitForInput(argv[2][0]);
        return;
    }

    hWnd = CreateWindowW(L"EDIT", L"", WS_POPUP, 0, 0, 20, 20, NULL, NULL, NULL, NULL);
    TestGetClassInfo();
    TestGetCPD(hWnd);
    TestGetDCEx(hWnd);
    TestRegisterClass();
    TestSetWindowsHookEx();
    TestPaintMenuBar();
    TestMessageWindow();
    DestroyWindow(hWnd);
    TestWaitForInput();
}
