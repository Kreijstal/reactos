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

/* The handle of a layout with an id of its own has the top bit set */
static void Test_LayoutWithId(void)
{
    HKL Old, Layout;

    Layout = LoadKeyboardLayoutW(L"00010409", KLF_NOTELLSHELL);
    ok(Layout == (HKL)(LONG_PTR)(LONG)0xF0020409, "layout %p, error %lu\n", Layout, GetLastError());
    if (!Layout)
        return;

    SetLastError(0xdeadbeef);
    Old = ActivateKeyboardLayout(Layout, 0);
    ok(Old != NULL, "ActivateKeyboardLayout failed, error %lu\n", GetLastError());
    ok(GetKeyboardLayout(0) == Layout, "layout %p, expected %p\n", GetKeyboardLayout(0), Layout);
    ok(VkKeyScanExW(L'y', Layout) == 'Y', "key 0x%x\n", VkKeyScanExW(L'y', Layout));

    if (Old && Old != Layout)
        ok(ActivateKeyboardLayout(Old, 0) == Layout, "Wrong previous layout\n");
    if (Old != Layout)
        ok(UnloadKeyboardLayout(Layout), "UnloadKeyboardLayout failed, error %lu\n", GetLastError());
}

START_TEST(LoadKeyboardLayout)
{
    Test_Layout(L"00000409", 0x0409, 'Y', 0x15, L'y');
    Test_Layout(L"00000407", 0x0407, 'Y', 0x2C, L'y');
    Test_Layout(L"0000040c", 0x040C, 'A', 0x10, L'a');
    Test_Layout(L"00010409", 0x0409, 'Y', 0x14, L'y');
    Test_LayoutWithId();
}
