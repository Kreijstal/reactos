/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for SetClassLongPtr with the icons of a class
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

START_TEST(SetClassLongPtr)
{
    WNDCLASSW Class = { 0 };
    HICON Icon;
    HWND Window;
    ULONG_PTR Old;

    Class.lpfnWndProc = DefWindowProcW;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.lpszClassName = L"SetClassLongPtrTest";
    ok(RegisterClassW(&Class) != 0, "RegisterClassW failed: %lu\n", GetLastError());

    Window = CreateWindowW(Class.lpszClassName, L"Title", WS_OVERLAPPEDWINDOW,
                           0, 0, 100, 100, NULL, NULL, Class.hInstance, NULL);
    ok(Window != NULL, "CreateWindowW failed: %lu\n", GetLastError());
    if (!Window)
        return;

    Icon = CopyIcon(LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION));
    ok(Icon != NULL, "CopyIcon failed: %lu\n", GetLastError());

    ok(GetClassLongPtrW(Window, GCLP_HICON) == 0, "The class has an icon\n");
    ok(GetClassLongPtrW(Window, GCLP_HICONSM) == 0, "The class has a small icon\n");

    Old = SetClassLongPtrW(Window, GCLP_HICONSM, (LONG_PTR)Icon);
    ok(Old == 0, "Old small icon is %p\n", (PVOID)Old);
    ok(GetClassLongPtrW(Window, GCLP_HICONSM) == (ULONG_PTR)Icon, "Wrong small icon\n");
    ok(GetClassLongPtrA(Window, GCLP_HICONSM) == (ULONG_PTR)Icon, "Wrong small icon\n");

    /* There is no big icon to make a new small one from */
    SetLastError(0xdeadbeef);
    Old = SetClassLongPtrW(Window, GCLP_HICONSM, 0);
    ok(Old == (ULONG_PTR)Icon, "Old small icon is %p, expected %p\n", (PVOID)Old, Icon);
    ok(GetLastError() == 0xdeadbeef, "Last error is %lu\n", GetLastError());
    ok(GetClassLongPtrW(Window, GCLP_HICONSM) == 0, "The small icon is still there\n");

    ok(GetClassLongPtrW(Window, GCLP_HMODULE) == (ULONG_PTR)Class.hInstance, "Wrong module\n");

    DestroyWindow(Window);
    DestroyIcon(Icon);
    ok(UnregisterClassW(Class.lpszClassName, Class.hInstance), "UnregisterClassW failed\n");
}
