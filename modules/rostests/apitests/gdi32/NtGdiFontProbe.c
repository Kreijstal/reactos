/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the pointers and sizes passed to the font system calls
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * None of these calls may stop the system or write to kernel memory. A number
 * can be given on the command line to run only one of the subtests.
 */

#include "precomp.h"
#include <prntfont.h>
#include <ndk/rtlfuncs.h>

#include <ntgdi.h>

/* The top page of the address space is never mapped, on 32 and 64 bit */
#define KERNEL_ADDRESS ((PVOID)(LONG_PTR)-0x1000)

static HDC s_hdc;
static PVOID s_pReserved;   /* no memory */
static PVOID s_pReadOnly;

static void Test_GetGlyphOutline(void)
{
    static const MAT2 mat2 = { { 0, 1 }, { 0, 0 }, { 0, 0 }, { 0, 1 } };
    GLYPHMETRICS gm;
    BYTE Buffer[4096];
    ULONG Size;

    Size = NtGdiGetGlyphOutline(s_hdc, L'A', GGO_BITMAP, &gm, 0, NULL, &mat2, FALSE);
    ok(Size != GDI_ERROR && Size != 0 && Size <= sizeof(Buffer), "Size is %lu\n", Size);

    /* Only the user mode part rejects NULL */
    NtGdiGetGlyphOutline(s_hdc, L'A', GGO_BITMAP, &gm, 0, NULL, NULL, FALSE);

    ok_long(NtGdiGetGlyphOutline(s_hdc, L'A', GGO_BITMAP, &gm, 0, NULL, s_pReserved, FALSE), GDI_ERROR);
    ok_long(NtGdiGetGlyphOutline(s_hdc, L'A', GGO_BITMAP, &gm, 0, NULL, KERNEL_ADDRESS, FALSE), GDI_ERROR);
    ok_long(NtGdiGetGlyphOutline(s_hdc, L'A', GGO_BITMAP, KERNEL_ADDRESS, 0, NULL, &mat2, FALSE), GDI_ERROR);
    ok_long(NtGdiGetGlyphOutline(s_hdc, L'A', GGO_BITMAP, s_pReserved, 0, NULL, &mat2, FALSE), GDI_ERROR);
    ok_long(NtGdiGetGlyphOutline(s_hdc, L'A', GGO_BITMAP, &gm, sizeof(Buffer), KERNEL_ADDRESS, &mat2, FALSE), GDI_ERROR);
    ok_long(NtGdiGetGlyphOutline(s_hdc, L'A', GGO_BITMAP, &gm, sizeof(Buffer), s_pReserved, &mat2, FALSE), GDI_ERROR);
}

static void Test_GetFontData(void)
{
    static BYTE Buffer[150000], Buffer2[sizeof(Buffer)];
    DWORD Size, Part;

    Size = NtGdiGetFontData(s_hdc, 0, 0, NULL, 0);
    ok(Size != GDI_ERROR && Size > sizeof(Buffer), "Size is %lu\n", Size);

    /* Large and small pieces have to match */
    ok_long(NtGdiGetFontData(s_hdc, 0, 0, Buffer, sizeof(Buffer)), sizeof(Buffer));
    for (Part = 0; Part < sizeof(Buffer2); Part += 1000)
        ok_long(NtGdiGetFontData(s_hdc, 0, Part, Buffer2 + Part, 1000), 1000);
    ok(memcmp(Buffer, Buffer2, sizeof(Buffer)) == 0, "The data differs\n");
    ok_long(NtGdiGetFontData(s_hdc, 'daeh', 0, Buffer, sizeof(Buffer)), 54);

    ok_long(NtGdiGetFontData(s_hdc, 0, 0, KERNEL_ADDRESS, 100), GDI_ERROR);
    ok_long(NtGdiGetFontData(s_hdc, 0, 0, s_pReserved, 100), GDI_ERROR);
    ok_long(NtGdiGetFontData(s_hdc, 0, 0, s_pReadOnly, 100), GDI_ERROR);
}

START_TEST(NtGdiFontProbe)
{
    static void (* const s_Tests[])(void) =
    {
        Test_GetGlyphOutline, /* 1 */
        Test_GetFontData,
    };
    HFONT hFont;
    HGDIOBJ hFontOld;
    char **argv;
    UINT i, Only = 0;

    if (winetest_get_mainargs(&argv) >= 3)
        Only = atoi(argv[2]);

    s_pReserved = VirtualAlloc(NULL, 65536, MEM_RESERVE, PAGE_NOACCESS);
    s_pReadOnly = VirtualAlloc(NULL, 4096, MEM_COMMIT, PAGE_READONLY);
    s_hdc = CreateCompatibleDC(NULL);
    hFont = CreateFontA(-20, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, OUT_TT_ONLY_PRECIS, 0, 0, 0, "Tahoma");
    hFontOld = SelectObject(s_hdc, hFont);

    for (i = 0; i < _countof(s_Tests); ++i)
    {
        if (Only == 0 || Only == i + 1)
            s_Tests[i]();
    }

    SelectObject(s_hdc, hFontOld);
    DeleteObject(hFont);
    DeleteDC(s_hdc);
    VirtualFree(s_pReadOnly, 0, MEM_RELEASE);
    VirtualFree(s_pReserved, 0, MEM_RELEASE);
}
