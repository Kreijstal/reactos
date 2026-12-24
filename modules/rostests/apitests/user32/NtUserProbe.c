/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the pointers, handles and sizes passed to USER system calls
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * None of these calls may stop the system or access memory that the caller
 * did not pass. A number can be given on the command line to run only one of
 * the subtests. NtGdiProbe in gdi32_apitest does the same for GDI.
 */

#define WIN32_NO_STATUS
#include <apitest.h>
#include <wingdi.h>
#include <winuser.h>
#include <imm.h>
#include <ddk/immdev.h>
#include <imm32_undoc.h>
#include <ndk/exfuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/rtlfuncs.h>
#include <undocuser.h>
#include <ntuser.h>
#include <dde.h>
#include <callback.h>

/* The top page of the address space is never mapped, on 32 and 64 bit */
#define KERNEL_ADDRESS ((PVOID)(LONG_PTR)-0x1000)

/* Unused memory at the end of the page that the kernel shares with all processes.
 * Only the kernel can write to it at this address. */
#ifdef _WIN64
#define KERNEL_MEMORY ((PVOID)0xFFFFF78000000F00ULL)
#else
#define KERNEL_MEMORY ((PVOID)0xFFDF0F00)
#endif

static PVOID s_pReserved;   /* no memory */

static HWND CreateTestWindow(DWORD style)
{
    return CreateWindowExW(0, L"NtUserProbe", L"Probe", style, 0, 0, 200, 200,
                           NULL, NULL, GetModuleHandleW(NULL), NULL);
}

static void Test_SetScrollInfo(void)
{
    SCROLLINFO si = { sizeof(si), SIF_RANGE, 0, 100 };

    ok_int(NtUserSetScrollInfo(GetDesktopWindow(), SB_VERT, &si, FALSE), 0);
}

static void Test_EnableScrollBar(void)
{
    ok_int(NtUserEnableScrollBar(GetDesktopWindow(), SB_VERT, ESB_ENABLE_BOTH), FALSE);
}

static void Test_SetWindowWord(void)
{
    static const INT s_Index[] = { 0, 2, 0x10000, 0x7FFFFFF0 };
    HWND hwnd = CreateTestWindow(WS_POPUP);
    UINT i;

    for (i = 0; i < _countof(s_Index); ++i)
    {
        SetLastError(0xdeadbeef);
        ok_int(NtUserSetWindowWord(hwnd, s_Index[i], 0), 0);
        ok(GetLastError() == ERROR_INVALID_INDEX, "%x: error %lu\n", s_Index[i], GetLastError());
    }
    DestroyWindow(hwnd);
}

static void Test_SetClassLong_WndExtra(void)
{
    WNDCLASSW wc = { 0, DefWindowProcW, 0, 0, GetModuleHandleW(NULL), NULL, NULL, NULL, NULL, L"NtUserProbeExtra" };
    HWND hwnd, hwnd2;

    RegisterClassW(&wc);
    hwnd = CreateWindowW(L"NtUserProbeExtra", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    ok(hwnd != NULL, "No window\n");
    SetLastError(0xdeadbeef);
    ok_long(SetClassLongW(hwnd, GCL_CBWNDEXTRA, -64), 0);
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
    ok_long(GetClassLongW(hwnd, GCL_CBWNDEXTRA), 0);
    SetClassLongW(hwnd, GCL_CBWNDEXTRA, 8);
    ok_long(GetClassLongW(hwnd, GCL_CBWNDEXTRA), 8);
    hwnd2 = CreateWindowW(L"NtUserProbeExtra", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    ok(hwnd2 != NULL, "No window\n");
    DestroyWindow(hwnd2);
    DestroyWindow(hwnd);
    UnregisterClassW(L"NtUserProbeExtra", wc.hInstance);
}

static void Test_GetClassName(void)
{
    HWND hwnd = CreateTestWindow(WS_POPUP);
    UNICODE_STRING us;

    /* The length on input does not matter */
    us.Length = 0;
    us.MaximumLength = 64;
    us.Buffer = KERNEL_ADDRESS;
    ok_int(NtUserGetClassName(hwnd, FALSE, &us), 0);
    DestroyWindow(hwnd);
}

static void Test_ConvertMemHandle(void)
{
    PBYTE pb = VirtualAlloc(NULL, 0x100000, MEM_COMMIT, PAGE_READWRITE);
    HANDLE hMem;
    UINT i;

    /* The size of the object overflows 32 bits */
    for (i = 1; i <= 0x40; ++i)
    {
        hMem = NtUserConvertMemHandle(pb, 0 - i);
        ok(hMem == NULL, "%x: %p\n", 0 - i, hMem);
    }
    hMem = NtUserConvertMemHandle(pb, 0x100000);
    ok(hMem != NULL, "No memory\n");
    VirtualFree(pb, 0, MEM_RELEASE);
}

#define CONVERT_SIZE    (64 * 1024 * 1024)
#define CONVERT_ROUNDS  5
#define CONVERT_CALLS   0x100000

static volatile LONG s_ConvertDone;
static LARGE_INTEGER s_ConvertStart[CONVERT_ROUNDS], s_ConvertEnd[CONVERT_ROUNDS];

static DWORD WINAPI ConvertThread(PVOID Parameter)
{
    HANDLE hMem;
    UINT i;

    for (i = 0; i < CONVERT_ROUNDS; ++i)
    {
        QueryPerformanceCounter(&s_ConvertStart[i]);
        /* The last page is not readable, so this copies everything and then fails */
        hMem = NtUserConvertMemHandle(Parameter, CONVERT_SIZE + 0x1000);
        QueryPerformanceCounter(&s_ConvertEnd[i]);
        ok(hMem == NULL, "%u: %p\n", i, hMem);
        Sleep(10);
    }
    InterlockedExchange(&s_ConvertDone, 1);
    return 0;
}

/* Copying a large block must not keep everybody else out of win32k */
static void Test_ConvertMemHandle_Lock(void)
{
    PBYTE pb = VirtualAlloc(NULL, CONVERT_SIZE + 0x1000, MEM_RESERVE, PAGE_READWRITE);
    PLARGE_INTEGER Times = VirtualAlloc(NULL, CONVERT_CALLS * sizeof(*Times), MEM_COMMIT, PAGE_READWRITE);
    HANDLE hThread;
    ULONG Calls = 0, Middle, i, k;

    if (!pb || !Times || !VirtualAlloc(pb, CONVERT_SIZE, MEM_COMMIT, PAGE_READWRITE))
    {
        skip("No memory\n");
        goto Cleanup;
    }
    memset(pb, 'x', CONVERT_SIZE);

    s_ConvertDone = 0;
    hThread = CreateThread(NULL, 0, ConvertThread, pb, 0, NULL);
    ok(hThread != NULL, "error %lu\n", GetLastError());
    if (!hThread)
        goto Cleanup;

    while (!s_ConvertDone)
    {
        /* The clipboard is not open, so this only takes the lock and fails */
        EmptyClipboard();
        if (Calls < CONVERT_CALLS)
            QueryPerformanceCounter(&Times[Calls++]);
    }
    WaitForSingleObject(hThread, INFINITE);
    CloseHandle(hThread);

    /* Only count the calls from the middle half of each copy: some calls always
     * get in just before the copy starts and just after it ends */
    for (i = 0, Middle = 0; i < CONVERT_ROUNDS; ++i)
    {
        LONGLONG Quarter = (s_ConvertEnd[i].QuadPart - s_ConvertStart[i].QuadPart) / 4;

        for (k = 0; k < Calls; ++k)
        {
            if (Times[k].QuadPart > s_ConvertStart[i].QuadPart + Quarter &&
                Times[k].QuadPart < s_ConvertEnd[i].QuadPart - Quarter)
            {
                ++Middle;
            }
        }
    }
    trace("%lu of %lu calls finished in the middle of a copy\n", Middle, Calls);
    ok(Middle > CONVERT_ROUNDS, "Only %lu calls finished in the middle of a copy\n", Middle);

Cleanup:
    if (Times)
        VirtualFree(Times, 0, MEM_RELEASE);
    if (pb)
        VirtualFree(pb, 0, MEM_RELEASE);
}

static void Test_SetClipboardData_Text(void)
{
    SETCLIPBDATA scd = { FALSE, FALSE };
    GETCLIPBDATA gcd;

    /* win32k uses the values 1 and 2 for formats that it has to synthesize */
    ok_int(OpenClipboard(NULL), TRUE);
    ok_int(EmptyClipboard(), TRUE);
    NtUserSetClipboardData(CF_TEXT, (HANDLE)1, &scd);
    ok(NtUserGetClipboardData(CF_TEXT, &gcd) == NULL, "There is data\n");
    ok_int(EmptyClipboard(), TRUE);
    CloseClipboard();
}

static void Test_SetClipboardData_Private(void)
{
    SETCLIPBDATA scd = { FALSE, FALSE };
    GETCLIPBDATA gcd;

    ok_int(OpenClipboard(NULL), TRUE);
    ok_int(EmptyClipboard(), TRUE);
    NtUserSetClipboardData(CF_PRIVATEFIRST, (HANDLE)2, &scd);
    ok(NtUserGetClipboardData(CF_PRIVATEFIRST, &gcd) == NULL, "There is data\n");
    ok_int(EmptyClipboard(), TRUE);
    CloseClipboard();
}

static void Test_ClipboardOwner(void)
{
    HWINSTA hwinsta = GetProcessWindowStation(), hwinsta2;
    HWND hwnd = CreateTestWindow(WS_POPUP);

    ok_int(OpenClipboard(hwnd), TRUE);
    ok_int(EmptyClipboard(), TRUE);
    CloseClipboard();
    ok(GetClipboardOwner() == hwnd, "Wrong owner\n");

    /* The window belongs to its own window station, not to the current one of the process */
    hwinsta2 = CreateWindowStationW(NULL, 0, WINSTA_ALL_ACCESS, NULL);
    ok(hwinsta2 != NULL, "error %lu\n", GetLastError());
    ok_int(SetProcessWindowStation(hwinsta2), TRUE);
    DestroyWindow(hwnd);
    ok_int(SetProcessWindowStation(hwinsta), TRUE);
    ok(GetClipboardOwner() == NULL, "The window is still the owner\n");

    /* And the other way round */
    hwnd = CreateTestWindow(WS_POPUP);
    ok_int(SetProcessWindowStation(hwinsta2), TRUE);
    if (OpenClipboard(hwnd))
    {
        EmptyClipboard();
        CloseClipboard();
    }
    DestroyWindow(hwnd);
    ok(GetClipboardOwner() == NULL, "The window is still the owner\n");
    ok_int(SetProcessWindowStation(hwinsta), TRUE);
    CloseWindowStation(hwinsta2);
}

static void Test_RegisterRawInputDevices(void)
{
    SetLastError(0xdeadbeef);
    ok_int(NtUserRegisterRawInputDevices(s_pReserved, 1, sizeof(RAWINPUTDEVICE)), FALSE);
    ok_long(GetLastError(), ERROR_NOACCESS);
    ok_int(NtUserRegisterRawInputDevices(KERNEL_ADDRESS, 1, sizeof(RAWINPUTDEVICE)), FALSE);
}

static void Test_GetRawInputBuffer(void)
{
    SetLastError(0xdeadbeef);
    ok_int(NtUserGetRawInputBuffer(NULL, s_pReserved, sizeof(RAWINPUTHEADER)), -1);
    ok_long(GetLastError(), ERROR_NOACCESS);
    ok_int(NtUserGetRawInputBuffer(NULL, KERNEL_ADDRESS, sizeof(RAWINPUTHEADER)), -1);
}

static LRESULT CALLBACK RawInputProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    RAWINPUT ri;
    UINT cb;

    if (msg == WM_INPUT)
    {
        ok_int(NtUserGetRawInputData((HRAWINPUT)lParam, RID_INPUT, NULL, s_pReserved, sizeof(RAWINPUTHEADER)), -1);
        ok_int(NtUserGetRawInputData((HRAWINPUT)lParam, RID_INPUT, &ri, s_pReserved, sizeof(RAWINPUTHEADER)), -1);
        cb = sizeof(ri);
        ok_int(NtUserGetRawInputData((HRAWINPUT)lParam, RID_INPUT, s_pReserved, &cb, sizeof(RAWINPUTHEADER)), -1);
        cb = sizeof(ri);
        ok_int(NtUserGetRawInputData((HRAWINPUT)lParam, RID_INPUT, KERNEL_ADDRESS, &cb, sizeof(RAWINPUTHEADER)), -1);
        cb = sizeof(ri);
        ok(NtUserGetRawInputData((HRAWINPUT)lParam, RID_INPUT, &ri, &cb, sizeof(RAWINPUTHEADER)) != -1, "No data\n");
        ok_long(ri.header.dwType, RIM_TYPEMOUSE);
        SetPropW(hwnd, L"Input", (HANDLE)1);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void Test_GetRawInputData(void)
{
    RAWINPUTDEVICE rid = { 1, 2, 0, NULL };
    HWND hwnd = CreateTestWindow(WS_POPUP | WS_VISIBLE);
    UINT i;
    MSG msg;

    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)RawInputProc);
    SetForegroundWindow(hwnd);
    rid.hwndTarget = hwnd;
    rid.dwFlags = RIDEV_INPUTSINK;
    ok_int(RegisterRawInputDevices(&rid, 1, sizeof(rid)), TRUE);
    for (i = 0; i < 150 && !GetPropW(hwnd, L"Input"); ++i)
    {
        mouse_event(MOUSEEVENTF_MOVE, (i & 1) ? 5 : -5, 1, 0, 0);
        Sleep(20);
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
    }
    ok(GetPropW(hwnd, L"Input") != NULL, "There was no WM_INPUT\n");
    rid.hwndTarget = NULL;
    rid.dwFlags = RIDEV_REMOVE;
    ok_int(RegisterRawInputDevices(&rid, 1, sizeof(rid)), TRUE);
    RemovePropW(hwnd, L"Input");
    DestroyWindow(hwnd);
}

static VOID CALLBACK WinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG object, LONG child, DWORD thread, DWORD time)
{
}

static void Test_SetWinEventHook_Range(void)
{
    HWINEVENTHOOK hhk;
    DWORD dwTime = GetTickCount();

    /* All events after EVENT_MAX. win32k must not count through them, this blocks all other threads. */
    hhk = NtUserSetWinEventHook(0x80000000, 0xFFFFFFFF, NULL, NULL, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
    if (hhk)
        ok_int(NtUserUnhookWinEvent(hhk), TRUE);
    hhk = NtUserSetWinEventHook(EVENT_MIN, 0xFFFFFFFF, NULL, NULL, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
    if (hhk)
        ok_int(NtUserUnhookWinEvent(hhk), TRUE);
    dwTime = GetTickCount() - dwTime;
    ok(dwTime < 500, "It took %lu ms\n", dwTime);
    hhk = NtUserSetWinEventHook(EVENT_MIN, EVENT_MAX, NULL, NULL, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
    ok(hhk != NULL, "No hook\n");
    ok_int(NtUserUnhookWinEvent(hhk), TRUE);
}

static DWORD WINAPI WaitThread(PVOID pv)
{
    return WaitForSingleObject(pv, INFINITE);
}

static void Test_SetWinEventHook_Thread(void)
{
    HANDLE hEvent = CreateEventW(NULL, FALSE, FALSE, NULL), hThread;
    HWINEVENTHOOK hhk;
    DWORD id;

    /* This thread never calls USER, so win32k does not know it */
    hThread = CreateThread(NULL, 0, WaitThread, hEvent, 0, &id);
    hhk = NtUserSetWinEventHook(EVENT_MIN, EVENT_MAX, NULL, NULL, WinEventProc, GetCurrentProcessId(), id, WINEVENT_OUTOFCONTEXT);
    ok(hhk != NULL, "error %lu\n", GetLastError());
    NotifyWinEvent(EVENT_SYSTEM_ALERT, GetDesktopWindow(), OBJID_CLIENT, CHILDID_SELF);
    SetEvent(hEvent);
    WaitForSingleObject(hThread, INFINITE);
    CloseHandle(hThread);
    CloseHandle(hEvent);
    /* The hook belongs to the thread that made it */
    if (hhk)
        ok_int(NtUserUnhookWinEvent(hhk), TRUE);
}

static void Test_RedrawTitle(void)
{
    ok_int((int)NtUserCallTwoParam(0, DC_TEXT, TWOPARAM_ROUTINE_REDRAWTITLE), 0);
    ok_int((int)NtUserCallTwoParam(0x12345678, DC_TEXT, TWOPARAM_ROUTINE_REDRAWTITLE), 0);
}

static void Test_NotifyWinEvent(void)
{
    NtUserCallHwndParam(NULL, (DWORD_PTR)s_pReserved, HWNDPARAM_ROUTINE_ROS_NOTIFYWINEVENT);
    NtUserCallHwndParam(NULL, (DWORD_PTR)KERNEL_ADDRESS, HWNDPARAM_ROUTINE_ROS_NOTIFYWINEVENT);
    ok(TRUE, "\n");
}

static void Test_GetProcessDefaultLayout(void)
{
    DWORD dwLayout = 0xdeadbeef;

    ok_int((int)NtUserCallOneParam((DWORD_PTR)KERNEL_ADDRESS, ONEPARAM_ROUTINE_GETPROCDEFLAYOUT), FALSE);
    ok_int((int)NtUserCallOneParam((DWORD_PTR)KERNEL_MEMORY, ONEPARAM_ROUTINE_GETPROCDEFLAYOUT), FALSE);
    ok_int((int)NtUserCallOneParam((DWORD_PTR)&dwLayout, ONEPARAM_ROUTINE_GETPROCDEFLAYOUT), TRUE);
    ok_long(dwLayout, 0);
}

static HCURSOR CreateEmptyCursor(BOOL Animated)
{
    return (HCURSOR)NtUserCallOneParam(Animated, ONEPARAM_ROUTINE_CREATEEMPTYCUROBJECT);
}

static void Test_DestroyEmptyCursor(void)
{
    HCURSOR hcur = CreateEmptyCursor(TRUE);

    ok(hcur != NULL, "No cursor\n");
    ok_int(NtUserDestroyCursor(hcur, FALSE), TRUE);
}

static void Test_SetEmptyCursor(void)
{
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST, L"NtUserProbe", NULL, WS_POPUP | WS_VISIBLE, 0, 0,
                                GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    HCURSOR hcur = CreateEmptyCursor(TRUE), hcurOld;

    /* The shape of the pointer only changes when it is above a window of the thread */
    SetForegroundWindow(hwnd);
    SetCursorPos(50, 50);
    hcurOld = SetCursor(NULL);
    NtUserSetCursor(hcur);
    ok(TRUE, "\n");
    NtUserSetCursor(hcurOld);
    NtUserDestroyCursor(hcur, FALSE);
    DestroyWindow(hwnd);
}

static void Test_DrawIconEx_Size(void)
{
    HCURSOR hcur = CreateEmptyCursor(FALSE);
    CURSORDATA cd;
    HDC hdc = GetDC(NULL);

    /* Without a color bitmap the mask has both images, so it must be twice as high */
    ZeroMemory(&cd, sizeof(cd));
    cd.rt = (USHORT)(ULONG_PTR)RT_ICON;
    cd.hbmMask = CreateBitmap(32, 32, 1, 1, NULL);
    cd.bpp = 1;
    cd.cx = cd.cy = 32;
    ok(!NtUserSetCursorIconData(hcur, NULL, NULL, &cd), "The mask is too small\n");
    NtUserDrawIconEx(hdc, 0, 0, hcur, 32, 32, 0, NULL, DI_NORMAL, FALSE, NULL);
    ReleaseDC(NULL, hdc);
    NtUserDestroyCursor(hcur, FALSE);
}

static void Test_DrawCaptionTemp_NoWindow(void)
{
    HDC hdc = GetDC(NULL);
    RECT rc = { 0, 0, 0, 0 };

    ok_int(NtUserDrawCaptionTemp(NULL, hdc, &rc, NULL, NULL, NULL, DC_DRAWCAPTIONMD), FALSE);
    ok_int(NtUserDrawCaptionTemp(NULL, hdc, &rc, NULL, NULL, NULL, DC_DRAWFRAMEMD), FALSE);
    ReleaseDC(NULL, hdc);
}

static void Test_DrawCaptionTemp_String(void)
{
    HDC hdc = GetDC(NULL);
    RECT rc = { 0, 0, 100, 20 };
    UNICODE_STRING us;

    us.Length = us.MaximumLength = 20;
    us.Buffer = s_pReserved;
    ok_int(NtUserDrawCaptionTemp(NULL, hdc, &rc, NULL, NULL, &us, DC_TEXT), FALSE);
    ReleaseDC(NULL, hdc);
}

static LRESULT CALLBACK HookProc(int code, WPARAM wParam, LPARAM lParam)
{
    return CallNextHookEx(NULL, code, wParam, lParam);
}

static void Test_SetWindowsHookEx(void)
{
    UNICODE_STRING us;
    HHOOK hhk;

    /* The length is larger than the buffer */
    us.Buffer = L"x";
    us.MaximumLength = 4;
    us.Length = 0xFFFE;
    SetLastError(0xdeadbeef);
    hhk = NtUserSetWindowsHookEx(GetModuleHandleW(NULL), &us, GetCurrentThreadId(), WH_GETMESSAGE, HookProc, FALSE);
    ok(hhk == NULL, "There is a hook\n");
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
    if (hhk)
        NtUserUnhookWindowsHookEx(hhk);
}

static void Test_SystemParametersInfo(void)
{
    static const UINT s_Set[] =
    {
        SPI_SETWORKAREA, SPI_SETNONCLIENTMETRICS, SPI_SETMINIMIZEDMETRICS, SPI_SETICONMETRICS, SPI_SETFILTERKEYS,
        SPI_SETTOGGLEKEYS, SPI_SETMOUSEKEYS, SPI_SETSTICKYKEYS, SPI_SETACCESSTIMEOUT, SPI_SETSERIALKEYS,
        SPI_SETSOUNDSENTRY, SPI_SETHIGHCONTRAST, SPI_SETANIMATION, SPI_SETMOUSE, SPI_SETICONTITLELOGFONT,
        SPI_SETDESKWALLPAPER
    };
    UNICODE_STRING us;
    UINT i;

    /* These were written to without a check of the address */
    ok_int(NtUserSystemParametersInfo(SPI_GETWINARRANGING, 0, KERNEL_MEMORY, 0), FALSE);
    ok_int(NtUserSystemParametersInfo(SPI_GETDOCKMOVING, 0, KERNEL_MEMORY, 0), FALSE);

    /* This would copy kernel memory to the name of the wallpaper */
    us.Length = us.MaximumLength = 8;
    us.Buffer = KERNEL_MEMORY;
    ok_int(NtUserSystemParametersInfo(SPI_SETDESKWALLPAPER, 0, &us, 0), FALSE);

    for (i = 0; i < _countof(s_Set); ++i)
    {
        ok(!NtUserSystemParametersInfo(s_Set[i], 0, KERNEL_ADDRESS, 0), "%u: It worked\n", s_Set[i]);
        SetLastError(0xdeadbeef);
        ok(!NtUserSystemParametersInfo(s_Set[i], 0, s_pReserved, 0), "%u: It worked\n", s_Set[i]);
        ok(GetLastError() == ERROR_NOACCESS, "%u: error %lu\n", s_Set[i], GetLastError());
    }
}

static void Test_BroadcastSystemMessage(void)
{
    static const LPARAM s_Param[] = { 5, 0x10000 };
    BROADCASTPARM parm;
    UINT i;

    /* lParam is not a pointer for this message */
    for (i = 0; i <= _countof(s_Param); ++i)
    {
        ZeroMemory(&parm, sizeof(parm));
        parm.recipients = BSM_ALLDESKTOPS;
        ok_int(NtUserMessageCall(GetDesktopWindow(), WM_APP + 100, 0, i < _countof(s_Param) ? s_Param[i] : (LPARAM)KERNEL_ADDRESS,
                                 (ULONG_PTR)&parm, FNID_BROADCASTSYSTEMMESSAGE, FALSE), TRUE);
    }
}

static void Test_BuildHwndList(void)
{
    HWND ahwnd[4];
    ULONG cHwnd;

    ok(!NT_SUCCESS(NtUserBuildHwndList(NULL, NULL, FALSE, 0, _countof(ahwnd), ahwnd, KERNEL_MEMORY)), "It worked\n");
    ok(!NT_SUCCESS(NtUserBuildHwndList(NULL, NULL, FALSE, 0, _countof(ahwnd), s_pReserved, &cHwnd)), "It worked\n");
    ok(!NT_SUCCESS(NtUserBuildHwndList(NULL, NULL, FALSE, 0, _countof(ahwnd), ahwnd, s_pReserved)), "It worked\n");
}

static void Test_WindowStationName(void)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING us;
    HWINSTA hwinsta;

    ok(NtUserOpenWindowStation(s_pReserved, 0) == NULL, "There is a window station\n");
    ok(NtUserCreateWindowStation(s_pReserved, 0, 0, 0, 0, 0, 0) == NULL, "There is a window station\n");

    /* The object attributes are valid but the name is not */
    InitializeObjectAttributes(&oa, s_pReserved, OBJ_CASE_INSENSITIVE, NULL, NULL);
    ok(NtUserOpenWindowStation(&oa, 0) == NULL, "There is a window station\n");
    ok(NtUserCreateWindowStation(&oa, 0, 0, 0, 0, 0, 0) == NULL, "There is a window station\n");
    oa.ObjectName = KERNEL_ADDRESS;
    hwinsta = NtUserOpenWindowStation(&oa, 0);
    ok(hwinsta == NULL, "There is a window station\n");
    ok(NtUserCreateWindowStation(&oa, 0, 0, 0, 0, 0, 0) == NULL, "There is a window station\n");

    us.Length = us.MaximumLength = 8;
    us.Buffer = KERNEL_ADDRESS;
    oa.ObjectName = &us;
    ok(NtUserOpenWindowStation(&oa, 0) == NULL, "There is a window station\n");
    ok(NtUserCreateWindowStation(&oa, 0, 0, 0, 0, 0, 0) == NULL, "There is a window station\n");
}

static void Test_WindowStationTeb(void)
{
    PTEB Teb = NtCurrentTeb();
    UNICODE_STRING Old = Teb->StaticUnicodeString;
    HWINSTA hwinsta;

    /* win32k makes a name for the new window station in this string, but it must not use this address */
    Teb->StaticUnicodeString.Buffer = KERNEL_MEMORY;
    Teb->StaticUnicodeString.MaximumLength = 0x100;
    hwinsta = CreateWindowStationW(NULL, 0, WINSTA_ALL_ACCESS, NULL);
    ok(hwinsta != NULL, "error %lu\n", GetLastError());
    ok(Teb->StaticUnicodeString.Buffer == Teb->StaticUnicodeBuffer, "Wrong buffer\n");
    ok(((PWCHAR)0x7FFE0F00)[0] == 0, "win32k wrote to the address\n");
    CloseWindowStation(hwinsta);
    Teb->StaticUnicodeString = Old;
}

static void Test_GetMenuItemRect(void)
{
    HWND hwnd = CreateTestWindow(WS_OVERLAPPEDWINDOW);
    HMENU hmenu = CreateMenu();

    AppendMenuW(hmenu, MF_STRING, 1, L"Test");
    SetMenu(hwnd, hmenu);
    ok_int(NtUserGetMenuItemRect(hwnd, hmenu, 0, KERNEL_MEMORY), FALSE);
    ok_int(NtUserGetMenuItemRect(hwnd, hmenu, 0, KERNEL_ADDRESS), FALSE);
    DestroyWindow(hwnd);
}

static void Test_ThunkedMenuItemInfo(void)
{
    MENUITEMINFOW mii = { sizeof(mii), MIIM_ID };
    HMENU hmenu = CreateMenu();

    ok_int(NtUserThunkedMenuItemInfo(hmenu, 0, TRUE, TRUE, &mii, s_pReserved), FALSE);
    DestroyMenu(hmenu);
}

static void Test_MenuWindow(void)
{
    WNDCLASSW wc = { 0, DefWindowProcW, 0, 64, GetModuleHandleW(NULL), NULL, NULL, NULL, NULL, L"NtUserProbeMenu" };
    HWND hwnd;
    LRESULT lResult;

    /* The pointer to the menu is in the extra memory of the window. A program must not set it. */
    RegisterClassW(&wc);
    hwnd = CreateWindowW(L"NtUserProbeMenu", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    SetWindowLongPtrW(hwnd, 0, (LONG_PTR)KERNEL_ADDRESS);
    ok_int(NtUserSetWindowFNID(hwnd, FNID_MENU), FALSE);
    NtUserMessageCall(hwnd, MN_GETHMENU, 0, 0, (ULONG_PTR)&lResult, FNID_MENU, FALSE);
    DestroyWindow(hwnd);

    /* Now win32k sets it */
    hwnd = CreateWindowW(L"NtUserProbeMenu", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    NtUserMessageCall(hwnd, WM_NCCREATE, 0, 0, (ULONG_PTR)&lResult, FNID_MENU, FALSE);
    SetLastError(0xdeadbeef);
    ok(SetWindowLongPtrW(hwnd, 0, (LONG_PTR)KERNEL_ADDRESS) == 0, "The pointer was returned\n");
    ok_long(GetLastError(), ERROR_INVALID_INDEX);
    ok_int(NtUserSetWindowWord(hwnd, 2, 0), 0);
    NtUserMessageCall(hwnd, MN_GETHMENU, 0, 0, (ULONG_PTR)&lResult, FNID_MENU, FALSE);
    DestroyWindow(hwnd);
    UnregisterClassW(L"NtUserProbeMenu", wc.hInstance);
}

static void Test_ComboBoxInfo(void)
{
    WNDCLASSW wc = { 0, DefWindowProcW, 0, 64, GetModuleHandleW(NULL), NULL, NULL, NULL, NULL, L"NtUserProbeCombo" };
    COMBOBOXINFO cbi = { sizeof(cbi) };
    HWND hwnd;

    RegisterClassW(&wc);
    hwnd = CreateWindowW(L"NtUserProbeCombo", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    ok_int(NtUserSetWindowFNID(hwnd, FNID_COMBOBOX), TRUE);
    SetWindowLongPtrW(hwnd, 0, (LONG_PTR)KERNEL_ADDRESS);
    ok_int(NtUserGetComboBoxInfo(hwnd, &cbi), FALSE);
    SetWindowLongPtrW(hwnd, 0, (LONG_PTR)KERNEL_MEMORY);
    ok_int(NtUserGetComboBoxInfo(hwnd, &cbi), FALSE);
    DestroyWindow(hwnd);

    hwnd = CreateWindowW(L"NtUserProbeCombo", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    ok_int(NtUserSetWindowFNID(hwnd, FNID_LISTBOX), TRUE);
    SetWindowLongPtrW(hwnd, 0, (LONG_PTR)KERNEL_MEMORY);
    SetLastError(0xdeadbeef);
    ok_int(NtUserGetListBoxInfo(hwnd), 0);
    ok_long(GetLastError(), ERROR_NOACCESS);
    DestroyWindow(hwnd);
    UnregisterClassW(L"NtUserProbeCombo", wc.hInstance);
}

/* Destroys the window in the first message about its position */
static LRESULT CALLBACK DestroyWndProc(HWND hwnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    if (GetWindowLongPtrW(hwnd, GWLP_USERDATA) &&
        (Msg == WM_SHOWWINDOW || Msg == WM_WINDOWPOSCHANGING || Msg == WM_NCCALCSIZE))
    {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, Msg, wParam, lParam);
}

static HWND CreateDestroyWindow(DWORD Style)
{
    HWND hwnd = CreateTestWindow(Style);

    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)DestroyWndProc);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 1);
    return hwnd;
}

static void Test_MinMaximize(void)
{
    HWND hwnd = CreateTestWindow(WS_OVERLAPPEDWINDOW);

    NtUserMinMaximize(hwnd, SW_SHOWNORMAL, FALSE);
    ok_int(IsWindowVisible(hwnd), TRUE);
    DestroyWindow(hwnd);

    hwnd = CreateDestroyWindow(WS_OVERLAPPEDWINDOW);
    NtUserMinMaximize(hwnd, SW_SHOWNORMAL, FALSE);
    ok(!IsWindow(hwnd), "There is a window\n");
}

static void Test_SetWindowRgn(void)
{
    HWND hwnd = CreateTestWindow(WS_POPUP | WS_VISIBLE);

    ok_int(NtUserSetWindowRgn(hwnd, CreateRectRgn(0, 0, 50, 50), TRUE), 1);
    DestroyWindow(hwnd);

    hwnd = CreateDestroyWindow(WS_POPUP | WS_VISIBLE);
    NtUserSetWindowRgn(hwnd, CreateRectRgn(0, 0, 50, 50), TRUE);
    ok(!IsWindow(hwnd), "There is a window\n");
}

static void Test_DesktopWindowProc(void)
{
    HWND hwnd = CreateTestWindow(WS_POPUP | WS_VISIBLE);
    LRESULT lResult;

    NtUserMessageCall(hwnd, WM_DISPLAYCHANGE, 0, 0, (ULONG_PTR)&lResult, FNID_DESKTOP, FALSE);
    ok(IsWindow(hwnd), "No window\n");
    DestroyWindow(hwnd);

    hwnd = CreateDestroyWindow(WS_POPUP | WS_VISIBLE);
    NtUserMessageCall(hwnd, WM_DISPLAYCHANGE, 0, 0, (ULONG_PTR)&lResult, FNID_DESKTOP, FALSE);
    ok(!IsWindow(hwnd), "There is a window\n");
}

static void Test_ToUnicodeEx(void)
{
    BYTE KeyState[256] = {0};
    WCHAR awc[8];

    ok_int(NtUserToUnicodeEx('A', 0, KeyState, awc, 0, 0, NULL), 0);
    ok_int(NtUserToUnicodeEx('A', 0, KeyState, awc, -1, 0, NULL), 0);
    ok_int(NtUserToUnicodeEx('A', 0, KeyState, awc, 0x80000000, 0, NULL), 0);
    ok_int(NtUserToUnicodeEx('A', 0, KeyState, awc, _countof(awc), 0, NULL), 1);
    ok_int(awc[0], 'a');
    ok_int(awc[1], 0);
}

static void Test_CursorFrame(void)
{
    HCURSOR hcur = CreateEmptyCursor(TRUE), hcurFrame;
    CURSORDATA cd, cdFrame[2];
    DWORD aicur[2] = { 0, 1 }, Steps;
    INT ajifRate[2] = { 10, 10 }, Rate;
    UINT i;

    ZeroMemory(&cdFrame, sizeof(cdFrame));
    for (i = 0; i < 2; ++i)
    {
        cdFrame[i].rt = (USHORT)(ULONG_PTR)RT_CURSOR;
        cdFrame[i].hbmMask = CreateBitmap(32, 64, 1, 1, NULL);
        cdFrame[i].bpp = 1;
        cdFrame[i].cx = cdFrame[i].cy = 32;
    }
    ZeroMemory(&cd, sizeof(cd));
    cd.rt = (USHORT)(ULONG_PTR)RT_CURSOR;
    cd.CURSORF_flags = CURSORF_ACON;
    cd.cpcur = cd.cicur = 2;
    cd.aspcur = cdFrame;
    cd.aicur = aicur;
    cd.ajifRate = ajifRate;
    ok_int(NtUserSetCursorIconData(hcur, NULL, NULL, &cd), TRUE);

    /* The frames belong to the cursor */
    hcurFrame = NtUserGetCursorFrameInfo(hcur, 1, &Rate, &Steps);
    ok(hcurFrame != NULL && hcurFrame != hcur, "The frame is %p\n", hcurFrame);
    ok_int(NtUserDestroyCursor(hcurFrame, FALSE), FALSE);
    ok_int(NtUserDestroyCursor(hcurFrame, TRUE), FALSE);
    ok(NtUserGetCursorFrameInfo(hcurFrame, 0, &Rate, &Steps) == hcurFrame, "The frame is gone\n");
    ok_int(NtUserDestroyCursor(hcur, FALSE), TRUE);
    ok(NtUserGetCursorFrameInfo(hcurFrame, 0, &Rate, &Steps) == NULL, "There is still a frame\n");
}

static void Test_ThunkedMenuInfo(void)
{
    HWND hwnd = CreateTestWindow(WS_OVERLAPPEDWINDOW);
    HMENU hmenu = GetSystemMenu(hwnd, FALSE);
    PVOID Buffer[32];
    LPMENUINFO pmi = (LPMENUINFO)Buffer;
    UINT i;

    ok(hmenu != NULL, "No menu\n");
    /* There are no fields after dwMenuData. They must not change the menu, which has pointers. */
    for (i = 0; i <= sizeof(Buffer); ++i)
    {
        UINT j;

        if (i == sizeof(MENUINFO))
            continue;
        for (j = 0; j < _countof(Buffer); ++j)
            Buffer[j] = KERNEL_ADDRESS;
        pmi->cbSize = i;
        pmi->fMask = 0;
        SetLastError(0xdeadbeef);
        ok(NtUserThunkedMenuInfo(hmenu, pmi) == FALSE, "%u: no failure\n", i);
        ok(GetLastError() == ERROR_INVALID_PARAMETER, "%u: error %lu\n", i, GetLastError());
    }
    /* This paints the buttons of the window of the menu */
    EnableMenuItem(hmenu, SC_CLOSE, MF_BYCOMMAND | MF_GRAYED);
    EnableMenuItem(hmenu, SC_CLOSE, MF_BYCOMMAND | MF_ENABLED);
    DestroyWindow(hwnd);
}

static void Test_ThunkedMenuItemInfo_Text(void)
{
    static const UINT s_cch[] = { 4, 0x7FFF, 0x10000, 0x7FFFFFFF };
    MENUITEMINFOW mii = { sizeof(mii), MIIM_STRING };
    HMENU hmenu = CreateMenu();
    UNICODE_STRING us;
    WCHAR Buffer[16];
    UINT i;

    AppendMenuW(hmenu, MF_STRING, 1, L"Old");
    RtlInitUnicodeString(&us, L"Test");
    for (i = 0; i < _countof(s_cch); ++i)
    {
        /* The text comes from the string */
        mii.dwTypeData = KERNEL_ADDRESS;
        mii.cch = s_cch[i];
        ok(NtUserThunkedMenuItemInfo(hmenu, 0, TRUE, FALSE, &mii, &us) == TRUE, "%x: failed\n", s_cch[i]);
        Buffer[0] = UNICODE_NULL;
        ok_int(GetMenuStringW(hmenu, 0, Buffer, _countof(Buffer), MF_BYPOSITION), 4);
        ok_wstr(Buffer, L"Test");
        ok(NtUserThunkedMenuItemInfo(hmenu, 0, TRUE, TRUE, &mii, &us) == TRUE, "%x: failed\n", s_cch[i]);
    }
    DestroyMenu(hmenu);
}

static void Test_MenuItemData(void)
{
    /* A pointer fits */
    const ULONG_PTR Data = (ULONG_PTR)0x123456789ABCDEF0ULL;
    MENUITEMINFOW mii = { sizeof(mii), MIIM_DATA | MIIM_ID };
    HMENU hmenu = CreateMenu();

    mii.dwItemData = Data;
    ok_int(InsertMenuItemW(hmenu, 0, TRUE, &mii), TRUE);
    mii.dwItemData = 0;
    ok_int(GetMenuItemInfoW(hmenu, 0, TRUE, &mii), TRUE);
    ok(mii.dwItemData == Data, "Got %p\n", (PVOID)mii.dwItemData);
    mii.dwItemData = ~Data;
    ok_int(SetMenuItemInfoW(hmenu, 0, TRUE, &mii), TRUE);
    mii.dwItemData = 0;
    ok_int(GetMenuItemInfoW(hmenu, 0, TRUE, &mii), TRUE);
    ok(mii.dwItemData == ~Data, "Got %p\n", (PVOID)mii.dwItemData);
    DestroyMenu(hmenu);
}

static void Test_EnumDisplayMonitors(void)
{
    HMONITOR ahMonitor[64];
    RECTL arc[64];
    PBYTE pb;
    INT i, iCount;

    memset(ahMonitor, 0xAA, sizeof(ahMonitor));
    memset(arc, 0xAA, sizeof(arc));
    iCount = NtUserEnumDisplayMonitors(NULL, NULL, ahMonitor, (PRECT)arc, 64);
    ok(iCount > 0 && iCount < 64, "Got %d\n", iCount);
    if (iCount <= 0 || iCount >= 64)
        return;

    /* Nothing is written behind the last monitor */
    pb = (PBYTE)&ahMonitor[iCount];
    for (i = 0; pb + i < (PBYTE)(ahMonitor + 64) && pb[i] == 0xAA; ++i) ;
    ok(pb + i == (PBYTE)(ahMonitor + 64), "Handles: %x at %d\n", pb[i], i);
    pb = (PBYTE)&arc[iCount];
    for (i = 0; pb + i < (PBYTE)(arc + 64) && pb[i] == 0xAA; ++i) ;
    ok(pb + i == (PBYTE)(arc + 64), "Rectangles: %x at %d\n", pb[i], i);

    /* The sizes of the buffers overflow 32 bits */
    ok_int(NtUserEnumDisplayMonitors(NULL, NULL, ahMonitor, (PRECT)arc, 0x40000001), iCount);
}

static void TestTail(LPCWSTR Name, LPCWSTR String, UINT cch)
{
    UINT i = 0;

    while (i < cch && String[i])
        ++i;
    while (i < cch && !String[i])
        ++i;
    ok(i == cch, "%s: %x at %u\n", wine_dbgstr_w(Name), i < cch ? String[i] : 0, i);
}

static void Test_EnumDisplayDevices(void)
{
    DISPLAY_DEVICEW dd;
    UNICODE_STRING us;
    UINT i;

    /* The rest of the strings is not memory of the kernel */
    for (i = 0; i < 2; ++i)
    {
        memset(&dd, 0, sizeof(dd));
        dd.cb = sizeof(dd);
        RtlInitUnicodeString(&us, L"\\\\.\\DISPLAY1");
        ok_int(NtUserEnumDisplayDevices(i ? &us : NULL, 0, &dd, 0), TRUE);
        TestTail(L"DeviceName", dd.DeviceName, _countof(dd.DeviceName));
        TestTail(L"DeviceString", dd.DeviceString, _countof(dd.DeviceString));
        TestTail(L"DeviceID", dd.DeviceID, _countof(dd.DeviceID));
        TestTail(L"DeviceKey", dd.DeviceKey, _countof(dd.DeviceKey));
    }
    ok_int(NtUserEnumDisplayDevices(KERNEL_ADDRESS, 0, &dd, 0), FALSE);
    us.Buffer = KERNEL_ADDRESS;
    ok_int(NtUserEnumDisplayDevices(&us, 0, &dd, 0), FALSE);
    ok_int(NtUserEnumDisplayDevices(NULL, 0, KERNEL_ADDRESS, 0), FALSE);
}

static void Test_SetSystemCursor(void)
{
    HWND hwnd = CreateTestWindow(WS_POPUP);
    HCURSOR hcur = LoadCursorW(NULL, MAKEINTRESOURCEW(32515)); /* IDC_CROSS */

    /* This one is in the list of shared cursors of the process */
    ok(hcur != NULL, "No cursor\n");
    SetSystemCursor(hcur, 32515); /* OCR_CROSS */
    SetSystemCursor(hcur, 32513); /* OCR_IBEAM */
    hcur = LoadCursorW(NULL, MAKEINTRESOURCEW(32515));
    ok(hcur != NULL, "No cursor\n");
    SetCursor(hcur);
    ok(SetCursor(NULL) == hcur, "Wrong cursor\n");
    DestroyWindow(hwnd);
}

static void Test_FindExistingCursorIcon(void)
{
    HCURSOR hcur = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); /* IDC_ARROW */
    FINDEXISTINGCURICONPARAM param = { FALSE, 0, 0 };
    UNICODE_STRING usModule, usResource = { 0, 0, MAKEINTRESOURCEW(32512) };
    WCHAR Module[MAX_PATH];

    GetModuleFileNameW(GetModuleHandleW(L"user32.dll"), Module, _countof(Module));
    RtlInitUnicodeString(&usModule, Module);
    ok(NtUserFindExistingCursorIcon(&usModule, &usResource, &param) == hcur, "Not found\n");
    SetLastError(0xdeadbeef);
    ok(NtUserFindExistingCursorIcon(&usModule, &usResource, s_pReserved) == NULL, "Found\n");
    ok_long(GetLastError(), ERROR_NOACCESS);
}

static void Test_SecuredTeb(void)
{
    PVOID Teb = NtCurrentTeb();
    DWORD dwOld;

    /* win32k writes to the TEB of all threads that have a queue, without SEH */
    ok_int(VirtualProtect(Teb, 0x1000, PAGE_READONLY, &dwOld), FALSE);
    ok_int(VirtualFree(Teb, 0x1000, MEM_DECOMMIT), FALSE);
    ok_int(VirtualFree(Teb, 0, MEM_RELEASE), FALSE);
}

static void Test_AcceleratorAlignment(void)
{
    struct { DWORD Align; WORD Pad; ACCEL Accel[2]; } In = { 0, 0, { { FVIRTKEY, 'A', 1 }, { FVIRTKEY, 'B', 2 } } }, Out;
    HACCEL haccel;

    /* The members of ACCEL are not larger than a WORD */
    ok_int((ULONG_PTR)In.Accel & 3, 2);
    haccel = CreateAcceleratorTableW(In.Accel, 2);
    ok(haccel != NULL, "No table, error %lu\n", GetLastError());
    if (!haccel)
        return;
    ZeroMemory(&Out, sizeof(Out));
    ok_int(CopyAcceleratorTableW(haccel, Out.Accel, 2), 2);
    ok_int(Out.Accel[1].key, 'B');
    ok_int(Out.Accel[1].cmd, 2);
    DestroyAcceleratorTable(haccel);
}

static void Test_DestroySubMenu(void)
{
    HMENU hmenu, hmenuSub, hmenuSub2;
    MENUITEMINFOW mii = { sizeof(mii), MIIM_SUBMENU };
    DWORD Before, After;
    UINT i, iCase;

    for (iCase = 0; iCase < 5; ++iCase)
    {
        Before = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
        for (i = 0; i < 50; ++i)
        {
            hmenu = CreateMenu();
            hmenuSub = CreatePopupMenu();
            ok_int(AppendMenuW(hmenuSub, MF_STRING, 1, L"Item"), TRUE);
            ok_int(AppendMenuW(hmenu, MF_POPUP, (UINT_PTR)hmenuSub, L"Menu"), TRUE);
            switch (iCase)
            {
                case 0: /* Destroyed while it is a submenu */
                    ok_int(DestroyMenu(hmenuSub), TRUE);
                    break;
                case 1: /* DeleteMenu destroys the submenu */
                    ok_int(DeleteMenu(hmenu, 0, MF_BYPOSITION), TRUE);
                    break;
                case 2: /* RemoveMenu doesn't */
                    ok_int(RemoveMenu(hmenu, 0, MF_BYPOSITION), TRUE);
                    ok_int(IsMenu(hmenuSub), TRUE);
                    ok_int(DestroyMenu(hmenuSub), TRUE);
                    break;
                case 3: /* Destroyed before another submenu takes its place */
                    ok_int(DestroyMenu(hmenuSub), TRUE);
                    hmenuSub2 = mii.hSubMenu = CreatePopupMenu();
                    ok_int(SetMenuItemInfoW(hmenu, 0, TRUE, &mii), TRUE);
                    ok(GetSubMenu(hmenu, 0) == hmenuSub2, "Wrong submenu\n");
                    break;
                case 4: /* Destroyed with its menu */
                    break;
            }
            ok_int(IsMenu(hmenuSub), iCase == 4);
            ok_int(DestroyMenu(hmenu), TRUE);
            ok_int(IsMenu(hmenu), FALSE);
            ok_int(IsMenu(hmenuSub), FALSE);
        }
        After = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
        ok(After == Before, "Case %u: there were %lu objects, now %lu\n", iCase, Before, After);
    }
}

typedef NTSTATUS (NTAPI *PCALLBACK)(PVOID, ULONG);

static PVOID s_pResult;
static ULONG s_cbResult;
static LONG s_cCalls;

static NTSTATUS NTAPI BadCallback(PVOID Arguments, ULONG ArgumentLength)
{
    ++s_cCalls;
    return NtCallbackReturn(s_pResult, s_cbResult, STATUS_SUCCESS);
}

/* The program can replace these functions, so it chooses the address of the result */
static void Test_CallbackResult(void)
{
    PVOID *ppTable = (PVOID *)&NtCurrentPeb()->KernelCallbackTable, pOldTable = *ppTable;
    PCALLBACK Table[USER32_CALLBACK_COUNT];
    WNDCLASSW wc = { 0, DefWindowProcW, 0, 0, GetModuleHandleW(NULL), NULL, NULL, NULL, L"NoMenu", L"NtUserProbeMenu" };
    HWND hwnd, hwndOther;
    UINT i;

    ok(RegisterClassW(&wc) != 0, "No class\n");
    hwndOther = CreateTestWindow(WS_POPUP);

    for (i = 0; i < 4; ++i)
    {
        s_pResult = (i == 0) ? NULL : (i == 1) ? s_pReserved : (i == 2) ? KERNEL_ADDRESS : (PVOID)Table;
        s_cbResult = (i == 3) ? 0 : 0x1000;
        s_cCalls = 0;

        CopyMemory(Table, pOldTable, USER32_CALLBACK_COUNT * sizeof(PVOID));
        Table[USER32_CALLBACK_LOADMENU] = BadCallback;
        Table[USER32_CALLBACK_COPYIMAGE] = BadCallback;
        *ppTable = Table;
        hwnd = CreateWindowW(wc.lpszClassName, L"Test", WS_OVERLAPPEDWINDOW, 0, 0, 200, 200, NULL, NULL, wc.hInstance, NULL);
        /* This one makes the small icon */
        SetClassLongPtrW(hwndOther, GCLP_HICONSM, 0);
        SetClassLongPtrW(hwndOther, GCLP_HICON, (LONG_PTR)LoadIconW(NULL, MAKEINTRESOURCEW(32512)));
        *ppTable = pOldTable;

        ok(s_cCalls > 0, "%u: no callback\n", i);
        ok(hwnd != NULL, "%u: no window\n", i);
        ok(GetMenu(hwnd) == NULL, "%u: there is a menu\n", i);
        DestroyWindow(hwnd);
        SetClassLongPtrW(hwndOther, GCLP_HICON, 0);
    }
    DestroyWindow(hwndOther);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

static LRESULT CALLBACK DdeWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    if (uMsg == WM_DDE_DATA)
    {
        UINT_PTR uLo = 1, uHi = 1;

        UnpackDDElParam(uMsg, lParam, &uLo, &uHi);
        PostQuitMessage(uLo == 0 && uHi == 0 ? 123 : 124);
    }
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

/* A process that receives one DDE message and exits with 123 */
static void DdeProcess(void)
{
    WNDCLASSW wc = { 0, DdeWindowProc, 0, 0, GetModuleHandleW(NULL), NULL, NULL, NULL, NULL, L"NtUserProbeDde" };
    MSG msg;

    RegisterClassW(&wc);
    CreateWindowW(wc.lpszClassName, L"Dde", WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    SetTimer(NULL, 0, 20000, NULL);
    while (GetMessageW(&msg, NULL, 0, 0))
    {
        if (msg.message == WM_TIMER && !msg.hwnd)
            ExitProcess(1);
        DispatchMessageW(&msg);
    }
    ExitProcess((UINT)msg.wParam);
}

/* A server that has no data answers WM_DDE_DATA without a memory block */
static void Test_DdeDataWithoutBlock(void)
{
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    HWND hwnd, hwndDde = NULL;
    char **argv, CommandLine[MAX_PATH + 32];
    DWORD dwExit = 0;
    UINT i;

    winetest_get_mainargs(&argv);
    sprintf(CommandLine, "\"%s\" NtUserProbe dde", argv[0]);
    if (!CreateProcessA(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    {
        ok(FALSE, "No process, error %lu\n", GetLastError());
        return;
    }
    for (i = 0; i < 100 && !hwndDde; ++i)
    {
        Sleep(100);
        hwndDde = FindWindowW(L"NtUserProbeDde", NULL);
    }
    ok(hwndDde != NULL, "No window\n");
    hwnd = CreateTestWindow(WS_POPUP);
    ok_int(PostMessageW(hwndDde, WM_DDE_DATA, (WPARAM)hwnd, PackDDElParam(WM_DDE_DATA, 0, 0)), TRUE);
    ok_long(WaitForSingleObject(pi.hProcess, 30000), WAIT_OBJECT_0);
    GetExitCodeProcess(pi.hProcess, &dwExit);
    ok_long(dwExit, 123);
    DestroyWindow(hwnd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

static LRESULT CALLBACK StyleWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    if (uMsg == WM_STYLECHANGING)
        DestroyWindow(hwnd);
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

static void Test_DestroyInStyleChanging(void)
{
    static const INT s_Index[] = { GWL_EXSTYLE, GWL_STYLE };
    HWND hwnd;
    UINT i;

    for (i = 0; i < _countof(s_Index); ++i)
    {
        hwnd = CreateTestWindow(WS_POPUP);
        ok(hwnd != NULL, "No window\n");
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)StyleWindowProc);
        ok_long(SetWindowLongW(hwnd, s_Index[i], WS_POPUP), 0);
        ok_int(IsWindow(hwnd), FALSE);
    }
}

START_TEST(NtUserProbe)
{
    static void (* const s_Tests[])(void) =
    {
        Test_SetScrollInfo, /* 1 */
        Test_EnableScrollBar,
        Test_SetWindowWord,
        Test_SetClassLong_WndExtra,
        Test_GetClassName,
        Test_ConvertMemHandle, /* 6 */
        Test_SetClipboardData_Text,
        Test_SetClipboardData_Private,
        Test_ClipboardOwner,
        Test_RegisterRawInputDevices,
        Test_GetRawInputBuffer, /* 11 */
        Test_GetRawInputData,
        Test_SetWinEventHook_Range,
        Test_SetWinEventHook_Thread,
        Test_RedrawTitle,
        Test_NotifyWinEvent, /* 16 */
        Test_GetProcessDefaultLayout,
        Test_DestroyEmptyCursor,
        Test_SetEmptyCursor,
        Test_DrawIconEx_Size,
        Test_DrawCaptionTemp_NoWindow, /* 21 */
        Test_DrawCaptionTemp_String,
        Test_SetWindowsHookEx,
        Test_SystemParametersInfo,
        Test_BroadcastSystemMessage,
        Test_BuildHwndList, /* 26 */
        Test_WindowStationName,
        Test_WindowStationTeb,
        Test_GetMenuItemRect,
        Test_ThunkedMenuItemInfo,
        Test_MenuWindow, /* 31 */
        Test_ComboBoxInfo,
        Test_MinMaximize,
        Test_SetWindowRgn,
        Test_DesktopWindowProc,
        Test_ToUnicodeEx, /* 36 */
        Test_CursorFrame,
        Test_ThunkedMenuInfo,
        Test_ThunkedMenuItemInfo_Text,
        Test_MenuItemData,
        Test_EnumDisplayMonitors, /* 41 */
        Test_EnumDisplayDevices,
        Test_SetSystemCursor,
        Test_FindExistingCursorIcon,
        Test_SecuredTeb,
        Test_AcceleratorAlignment,
        Test_DestroySubMenu,
        Test_CallbackResult,
        Test_DdeDataWithoutBlock,
        Test_DestroyInStyleChanging, /* 50 */
        Test_ConvertMemHandle_Lock,
    };
    WNDCLASSW wc = { 0, DefWindowProcW, 0, 0, GetModuleHandleW(NULL), NULL, NULL, NULL, NULL, L"NtUserProbe" };
    char **argv;
    UINT i, Only = 0;

    if (winetest_get_mainargs(&argv) >= 3)
    {
        if (!strcmp(argv[2], "dde"))
            DdeProcess();
        Only = atoi(argv[2]);
    }

    s_pReserved = VirtualAlloc(NULL, 65536, MEM_RESERVE, PAGE_NOACCESS);
    RegisterClassW(&wc);

    for (i = 0; i < _countof(s_Tests); ++i)
    {
        if (Only == 0 || Only == i + 1)
            s_Tests[i]();
    }

    UnregisterClassW(L"NtUserProbe", wc.hInstance);
    VirtualFree(s_pReserved, 0, MEM_RELEASE);
}
