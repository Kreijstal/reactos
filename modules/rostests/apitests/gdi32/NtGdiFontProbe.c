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

START_TEST(NtGdiFontProbe)
{
    static void (* const s_Tests[])(void) =
    {
        Test_GetGlyphOutline, /* 1 */
    };
    HFONT hFont;
    HGDIOBJ hFontOld;
    char **argv;
    UINT i, Only = 0;

    if (winetest_get_mainargs(&argv) >= 3)
        Only = atoi(argv[2]);

    s_pReserved = VirtualAlloc(NULL, 65536, MEM_RESERVE, PAGE_NOACCESS);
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
    VirtualFree(s_pReserved, 0, MEM_RELEASE);
}
