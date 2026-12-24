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
#include <ndk/rtlfuncs.h>
#include <undocuser.h>
#include <ntuser.h>

/* The top page of the address space is never mapped, on 32 and 64 bit */
#define KERNEL_ADDRESS ((PVOID)(LONG_PTR)-0x1000)

static PVOID s_pReserved;   /* no memory */

static HWND CreateTestWindow(DWORD style)
{
    return CreateWindowExW(0, L"NtUserProbe", L"Probe", style, 0, 0, 200, 200,
                           NULL, NULL, GetModuleHandleW(NULL), NULL);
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

START_TEST(NtUserProbe)
{
    static void (* const s_Tests[])(void) =
    {
        Test_SetWindowWord,
    };
    WNDCLASSW wc = { 0, DefWindowProcW, 0, 0, GetModuleHandleW(NULL), NULL, NULL, NULL, NULL, L"NtUserProbe" };
    char **argv;
    UINT i, Only = 0;

    if (winetest_get_mainargs(&argv) >= 3)
        Only = atoi(argv[2]);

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
