/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that the tables of a loaded keyboard layout are used
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

static void Test_Layout(PCWSTR Name, WORD LangId, UINT Vk, UINT ScanCode, WCHAR Char)
{
    HKL List[64], Layout;
    BOOL Loaded = FALSE;
    BYTE KeyState[256];
    WCHAR Buffer[8];
    int Count, i;

    Count = GetKeyboardLayoutList(ARRAYSIZE(List), List);
    Layout = LoadKeyboardLayoutW(Name, KLF_NOTELLSHELL);
    ok(Layout != NULL, "%S: LoadKeyboardLayoutW failed, error %lu\n", Name, GetLastError());
    if (!Layout)
        return;

    ok(LOWORD(Layout) == LangId, "%S: layout %p\n", Name, Layout);
    ok(MapVirtualKeyExW(Vk, MAPVK_VK_TO_VSC, Layout) == ScanCode, "%S: scan code 0x%x, expected 0x%x\n",
       Name, MapVirtualKeyExW(Vk, MAPVK_VK_TO_VSC, Layout), ScanCode);

    ZeroMemory(KeyState, sizeof(KeyState));
    Buffer[0] = 0;
    i = ToUnicodeEx(Vk, ScanCode, KeyState, Buffer, ARRAYSIZE(Buffer), 0, Layout);
    ok(i == 1 && Buffer[0] == Char, "%S: %d characters, 0x%x\n", Name, i, Buffer[0]);

    for (i = 0; i < Count; i++)
        Loaded |= (List[i] == Layout);
    if (!Loaded)
        UnloadKeyboardLayout(Layout);
}

START_TEST(LoadKeyboardLayout)
{
    Test_Layout(L"00000409", 0x0409, 'Y', 0x15, L'y');
    Test_Layout(L"00000407", 0x0407, 'Y', 0x2C, L'y');
    Test_Layout(L"0000040c", 0x040C, 'A', 0x10, L'a');
}
