/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for USER functions that need a handle when the process may have no more
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The functions have to fail then, without stopping the system and without
 * losing objects. A number can be given on the command line to run only one
 * of the subtests. GdiHandleLimit in gdi32_apitest does the same for GDI.
 */

#include "precomp.h"
#include <winreg.h>
#include <imm.h>

static HACCEL s_Objects[65536];
static UINT s_Count;

static HACCEL CreateObject(void)
{
    ACCEL Accel = { FVIRTKEY, VK_F24, 1 };

    return CreateAcceleratorTableW(&Accel, 1);
}

static void UseUpHandles(void)
{
    while (s_Count < _countof(s_Objects))
    {
        s_Objects[s_Count] = CreateObject();
        if (!s_Objects[s_Count])
            break;
        ++s_Count;
    }
}

static void FreeHandles(void)
{
    while (s_Count)
        DestroyAcceleratorTable(s_Objects[--s_Count]);
}

static DWORD GetHandleCount(DWORD Type)
{
    return GetGuiResources(GetCurrentProcess(), Type);
}

static BOOL RunChild(void)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32];
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    DWORD ExitCode = 1;

    GetModuleFileNameW(NULL, Path, _countof(Path));
    _snwprintf(CommandLine, _countof(CommandLine), L"\"%s\" UserHandleLimit child", Path);
    if (!CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return FALSE;
    WaitForSingleObject(pi.hProcess, 30000);
    GetExitCodeProcess(pi.hProcess, &ExitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ExitCode == 0;
}

static void Test_Quota(void)
{
    DWORD Quota = 10000, Size = sizeof(Quota), Error, Before, Count;
    HACCEL haccel;
    HKEY hKey;
    BOOL bChild;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Windows",
                      0, KEY_READ, &hKey) == ERROR_SUCCESS)
    {
        RegQueryValueExW(hKey, L"USERProcessHandleQuota", NULL, NULL, (LPBYTE)&Quota, &Size);
        RegCloseKey(hKey);
    }
    Quota = min(max(Quota, 200), 18000);

    Before = GetHandleCount(GR_USEROBJECTS);
    UseUpHandles();
    SetLastError(0xdeadbeef);
    haccel = CreateObject();
    Error = GetLastError();
    Count = GetHandleCount(GR_USEROBJECTS);
    /* This limits only the process */
    bChild = RunChild();
    FreeHandles();

    ok(haccel == NULL, "There are more handles\n");
    ok(Error == ERROR_NO_MORE_USER_HANDLES, "Error is %lu\n", Error);
    ok(Count == Quota, "The process had %lu handles, the quota is %lu\n", Count, Quota);
    ok(bChild, "Another process got no handles\n");
    Count = GetHandleCount(GR_USEROBJECTS);
    ok(Count == Before, "There were %lu objects, now %lu\n", Before, Count);
}

/* Another thread that activates a window can still use the destroyed one until it
 * gets the answers to its messages from us. So give it some time to get there. */
static DWORD WaitForHandleCount(DWORD Flags, DWORD Expected)
{
    DWORD Count;
    MSG msg;
    UINT i;

    for (i = 0; ; ++i)
    {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
        Count = GetHandleCount(Flags);
        if (Count == Expected || i == 100)
            return Count;
        Sleep(10);
    }
}

/* Calls the function with more and more handles until it works */
static void TestFunction(BOOL (*Function)(void), UINT MinFree, DWORD ExpectedError)
{
    DWORD User, Gdi, After, Error;
    UINT Free;
    BOOL Ret = Function();

    /* It can create objects that stay */
    ok(Ret, "Failed with enough handles, error %lu\n", GetLastError());
    WaitForHandleCount(GR_USEROBJECTS, 0);
    Gdi = GetHandleCount(GR_GDIOBJECTS);
    User = GetHandleCount(GR_USEROBJECTS);
    UseUpHandles();
    for (Free = 0; Free < 20 && s_Count; ++Free)
    {
        UINT i;

        /* Twice, because the second call can find what the first has lost */
        for (i = 0; i < 2; ++i)
        {
            SetLastError(0xdeadbeef);
            Ret = Function();
            Error = GetLastError();
            After = WaitForHandleCount(GR_USEROBJECTS, User + s_Count) - s_Count;
            ok(After == User, "%u handles: there were %lu objects, now %lu\n", Free, User, After);
            User = After;
            After = WaitForHandleCount(GR_GDIOBJECTS, Gdi);
            ok(After == Gdi, "%u handles: there were %lu GDI objects, now %lu\n", Free, Gdi, After);
            Gdi = After;
        }
        if (Ret)
            break;
        if (ExpectedError)
            ok(Error == ExpectedError, "%u handles: error is %lu\n", Free, Error);
        DestroyAcceleratorTable(s_Objects[--s_Count]);
    }
    FreeHandles();
    ok(Free >= MinFree && Free < 20, "Worked with %u handles\n", Free);
    ok(Function(), "Failed with enough handles, error %lu\n", GetLastError());
}

static BOOL DoMenu(void)
{
    HMENU hmenu = CreateMenu();

    return hmenu && DestroyMenu(hmenu);
}

static BOOL DoWindow(void)
{
    HWND hwnd = CreateWindowExW(0, L"UserHandleLimit", L"Limit", WS_POPUP, 0, 0, 50, 50,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);

    return hwnd && DestroyWindow(hwnd);
}

static BOOL DoFrameWindow(void)
{
    HWND hwnd;
    HMENU hmenu = CreateMenu();
    BOOL Ret;

    if (hmenu)
        AppendMenuW(hmenu, MF_STRING, 1, L"Test");
    hwnd = CreateWindowExW(0, L"UserHandleLimit", L"Limit", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                           0, 0, 200, 100, NULL, hmenu, GetModuleHandleW(NULL), NULL);
    if (!hwnd)
    {
        if (hmenu)
            DestroyMenu(hmenu);
        return FALSE;
    }
    Ret = hmenu && GetSystemMenu(hwnd, FALSE);
    EnableMenuItem(GetSystemMenu(hwnd, FALSE), SC_CLOSE, MF_BYCOMMAND | MF_GRAYED);
    UpdateWindow(hwnd);
    SendMessageW(hwnd, WM_NCPAINT, 1, 0);
    return DestroyWindow(hwnd) && Ret;
}

static BOOL DoControl(LPCWSTR Class, DWORD Style)
{
    HWND hwnd, hwndChild;

    hwnd = CreateWindowExW(0, L"UserHandleLimit", L"Limit", WS_POPUP, 0, 0, 200, 100,
                           NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!hwnd)
        return FALSE;
    hwndChild = CreateWindowExW(0, Class, L"Text", WS_CHILD | WS_VISIBLE | Style, 0, 0, 100, 80,
                                hwnd, NULL, GetModuleHandleW(NULL), NULL);
    return DestroyWindow(hwnd) && hwndChild;
}

static BOOL DoEdit(void)
{
    return DoControl(L"Edit", 0);
}

static BOOL DoComboBox(void)
{
    return DoControl(L"ComboBox", CBS_DROPDOWN);
}

static BOOL DoHook(void)
{
    HHOOK hhook = SetWindowsHookExW(WH_KEYBOARD, (HOOKPROC)CallNextHookEx, NULL, GetCurrentThreadId());

    return hhook && UnhookWindowsHookEx(hhook);
}

static VOID CALLBACK EventProc(HWINEVENTHOOK hEvent, DWORD Event, HWND hwnd, LONG idObject,
                               LONG idChild, DWORD idThread, DWORD Time)
{
}

static BOOL DoWinEventHook(void)
{
    HWINEVENTHOOK hhook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_CREATE, NULL, EventProc,
                                          GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);

    return hhook && UnhookWinEvent(hhook);
}

static const BYTE s_Bits[128];

static BOOL DoCursor(void)
{
    HCURSOR hcur = CreateCursor(NULL, 0, 0, 32, 32, s_Bits, s_Bits);

    return hcur && DestroyCursor(hcur);
}

static BOOL DoCopyIcon(void)
{
    static HICON s_hIcon;
    HICON hIcon, hIcon2;

    /* This one stays */
    if (!s_hIcon)
        s_hIcon = CreateIcon(NULL, 32, 32, 1, 1, s_Bits, s_Bits);
    hIcon = CopyIcon(s_hIcon);
    hIcon2 = (HICON)CopyImage(s_hIcon, IMAGE_ICON, 16, 16, 0);
    if (hIcon)
        DestroyIcon(hIcon);
    if (hIcon2)
        DestroyIcon(hIcon2);
    return hIcon && hIcon2;
}

/* The class gets a small icon with the first window, and its handles for the window procedure */
static BOOL DoClass(void)
{
    WNDCLASSEXW wc = { sizeof(wc), 0, DefWindowProcW, 0, 0, GetModuleHandleW(NULL) };
    HWND hwnd;
    BOOL Ret = FALSE;

    wc.lpszClassName = L"UserHandleLimit2";
    wc.hIcon = CreateIcon(NULL, 32, 32, 1, 1, s_Bits, s_Bits);
    if (!wc.hIcon)
        return FALSE;
    if (RegisterClassExW(&wc))
    {
        hwnd = CreateWindowExW(0, wc.lpszClassName, L"Limit", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                               0, 0, 200, 100, NULL, NULL, wc.hInstance, NULL);
        if (hwnd)
        {
            LONG_PTR Proc;

            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)wc.lpfnWndProc);
            Proc = GetWindowLongPtrA(hwnd, GWLP_WNDPROC);
            SetWindowLongPtrA(hwnd, GWLP_WNDPROC, Proc);
            Ret = DestroyWindow(hwnd);
        }
        ok(UnregisterClassW(wc.lpszClassName, wc.hInstance), "The class is in use, error %lu\n", GetLastError());
    }
    DestroyIcon(wc.hIcon);
    return Ret;
}

static INT_PTR CALLBACK DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    if (uMsg == WM_INITDIALOG)
        EndDialog(hwnd, 1);
    return FALSE;
}

static BOOL DoDialog(void)
{
    static const struct
    {
        DLGTEMPLATE Template;
        WORD Menu, Class, Title;
    } s_Dialog = { { WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 0, 0, 0, 50, 50 } };

    return DialogBoxIndirectParamW(GetModuleHandleW(NULL), &s_Dialog.Template, NULL, DialogProc, 0) == 1;
}

static LRESULT CALLBACK MenuOwnerProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    /* The menu is open and waits */
    if (uMsg == WM_ENTERIDLE)
        EndMenu();
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

static BOOL DoPopupMenu(void)
{
    HWND hwnd = CreateWindowExW(0, L"UserHandleLimit", L"Limit", WS_POPUP | WS_VISIBLE, 0, 0, 50, 50,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    HMENU hmenu;
    BOOL Ret = FALSE;
    MSG msg;

    if (!hwnd)
        return FALSE;
    hmenu = CreatePopupMenu();
    if (hmenu)
    {
        AppendMenuW(hmenu, MF_STRING, 1, L"Test");
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)MenuOwnerProc);
        Ret = TrackPopupMenu(hmenu, 0, 10, 10, 0, hwnd, NULL);
        DestroyMenu(hmenu);
    }
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
    return DestroyWindow(hwnd) && Ret;
}

static DWORD WINAPI ThreadProc(LPVOID lpParameter)
{
    return DoWindow();
}

/* A new thread needs an input context and an IME window */
static BOOL DoThread(void)
{
    HANDLE hThread = CreateThread(NULL, 0, ThreadProc, NULL, 0, NULL);
    DWORD ExitCode = 0;

    WaitForSingleObject(hThread, 30000);
    GetExitCodeThread(hThread, &ExitCode);
    CloseHandle(hThread);
    return ExitCode;
}

static BOOL DoInputContext(void)
{
    HIMC himc = ImmCreateContext();

    return himc && ImmDestroyContext(himc);
}

static void Test_Menu(void) { TestFunction(DoMenu, 1, ERROR_NO_MORE_USER_HANDLES); }
static void Test_Window(void) { TestFunction(DoWindow, 1, ERROR_NO_MORE_USER_HANDLES); }
static void Test_FrameWindow(void) { TestFunction(DoFrameWindow, 3, 0); }
static void Test_Edit(void) { TestFunction(DoEdit, 2, 0); }
static void Test_ComboBox(void) { TestFunction(DoComboBox, 2, 0); }
static void Test_Hook(void) { TestFunction(DoHook, 1, ERROR_NO_MORE_USER_HANDLES); }
static void Test_WinEventHook(void) { TestFunction(DoWinEventHook, 1, ERROR_NO_MORE_USER_HANDLES); }
static void Test_Cursor(void) { TestFunction(DoCursor, 1, 0); }
static void Test_CopyIcon(void) { TestFunction(DoCopyIcon, 1, 0); }
static void Test_Class(void) { TestFunction(DoClass, 2, 0); }
static void Test_Dialog(void) { TestFunction(DoDialog, 1, 0); }
static void Test_PopupMenu(void) { TestFunction(DoPopupMenu, 2, 0); }
static void Test_Thread(void) { TestFunction(DoThread, 1, 0); }
static void Test_InputContext(void) { TestFunction(DoInputContext, 1, 0); }

/* The creation of the last window fails after it has got its handle */
static void Test_OwnerDepth(void)
{
    WNDCLASSW wc = { 0, DefWindowProcW, 0, 0, GetModuleHandleW(NULL), NULL, NULL, NULL, NULL, L"UserHandleLimit3" };
    HWND ahwnd[120], hwnd;
    DWORD Before, After;
    UINT i, Count;

    ok(RegisterClassW(&wc) != 0, "No class\n");
    for (Count = 0; Count < _countof(ahwnd); ++Count)
    {
        ahwnd[Count] = CreateWindowExW(0, L"UserHandleLimit", NULL, WS_POPUP, 0, 0, 10, 10,
                                       Count ? ahwnd[Count - 1] : NULL, NULL, wc.hInstance, NULL);
        if (!ahwnd[Count])
            break;
    }
    ok(Count > 10, "Only %u windows\n", Count);
    for (i = 0; i < 3; ++i)
    {
        Before = GetHandleCount(GR_USEROBJECTS);
        hwnd = CreateWindowExW(0, wc.lpszClassName, L"Child", WS_CHILD, 0, 0, 10, 10,
                               ahwnd[Count - 1], NULL, wc.hInstance, NULL);
        if (hwnd)
            DestroyWindow(hwnd);
        After = GetHandleCount(GR_USEROBJECTS);
        ok(After == Before, "There were %lu objects, now %lu\n", Before, After);
    }
    while (Count)
        DestroyWindow(ahwnd[--Count]);
    ok(UnregisterClassW(wc.lpszClassName, wc.hInstance), "The class is in use, error %lu\n", GetLastError());
}

/* There are handles, but no memory in the heap of the desktop */
static void Test_DesktopHeap(void)
{
    static WCHAR s_Text[0x7000];
    static HWND s_ahwnd[2000];
    DWORD Before, After;
    HWND hwnd, hwndFirst;
    UINT i, cch, Count = 0;
    BOOL Ret;

    Ret = DoFrameWindow();
    ok(Ret, "Failed with enough memory, error %lu\n", GetLastError());
    /* The default IME window of the thread exists as long as there is another window */
    hwndFirst = CreateWindowExW(0, L"UserHandleLimit", L"First", WS_POPUP, 0, 0, 10, 10,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    ok(hwndFirst != NULL, "No window\n");
    Before = WaitForHandleCount(GR_USEROBJECTS, 0);
    for (cch = _countof(s_Text) - 1; cch >= 7; cch /= 2)
    {
        for (i = 0; i < cch; ++i)
            s_Text[i] = L'A';
        s_Text[cch] = UNICODE_NULL;
        while (Count < _countof(s_ahwnd))
        {
            s_ahwnd[Count] = CreateWindowExW(0, L"UserHandleLimit", s_Text, WS_POPUP, 0, 0, 10, 10,
                                             NULL, NULL, GetModuleHandleW(NULL), NULL);
            if (!s_ahwnd[Count])
                break;
            ++Count;
        }
        After = WaitForHandleCount(GR_USEROBJECTS, Before + Count);
        ok(After == Before + Count, "%u: there are %lu objects, not %lu\n", cch, After, Before + Count);
        Before = After - Count;
    }

    /* Get back a little memory each time */
    while (Count)
    {
        Ret = DoFrameWindow();
        After = WaitForHandleCount(GR_USEROBJECTS, Before + Count);
        ok(After == Before + Count, "%u windows: there are %lu objects, not %lu\n", Count, After, Before + Count);
        Before = After - Count;
        if (Ret)
            break;
        DestroyWindow(s_ahwnd[--Count]);
    }
    ok(Count != 0, "All windows are gone\n");
    while (Count)
        DestroyWindow(s_ahwnd[--Count]);
    hwnd = CreateWindowExW(0, L"UserHandleLimit", L"Test", WS_POPUP, 0, 0, 10, 10,
                           NULL, NULL, GetModuleHandleW(NULL), NULL);
    ok(hwnd != NULL, "No window\n");
    DestroyWindow(hwnd);
    DestroyWindow(hwndFirst);
}

START_TEST(UserHandleLimit)
{
    static void (* const s_Tests[])(void) =
    {
        Test_Quota, /* 1 */
        Test_Menu,
        Test_Window,
        Test_FrameWindow,
        Test_Edit,
        Test_ComboBox, /* 6 */
        Test_Hook,
        Test_WinEventHook,
        Test_Cursor,
        Test_CopyIcon,
        Test_Class, /* 11 */
        Test_Dialog,
        Test_PopupMenu,
        Test_Thread,
        Test_InputContext,
        Test_OwnerDepth, /* 16 */
        Test_DesktopHeap,
    };
    WNDCLASSW wc = { 0, DefWindowProcW, 0, 0, GetModuleHandleW(NULL), NULL, NULL, NULL, NULL, L"UserHandleLimit" };
    char **argv;
    UINT i, Only = 0;

    if (winetest_get_mainargs(&argv) >= 3)
    {
        if (!strcmp(argv[2], "child"))
            ExitProcess(!DoMenu());
        Only = atoi(argv[2]);
    }

    RegisterClassW(&wc);
    for (i = 0; i < _countof(s_Tests); ++i)
    {
        if (Only == 0 || Only == i + 1)
        {
            trace("Subtest %u\n", i + 1);
            s_Tests[i]();
        }
    }
    UnregisterClassW(L"UserHandleLimit", wc.hInstance);
}
