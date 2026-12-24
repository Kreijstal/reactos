/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for fonts that are removed or resized while they are used
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"
#include <ndk/exfuncs.h>

static const WCHAR s_szText[] = L"Hamburgefonstiv";

typedef struct _FONTSTATE
{
    BYTE Otm[4096];
    WCHAR szFace[LF_FACESIZE];
    SIZE Extent;
    DWORD cbData;
    WORD Glyphs[_countof(s_szText) - 1];
} FONTSTATE;

/* The family name in Shadows_Into_Light.ttf */
#define SHADOWS_NAME L"ufaXaAlLOxCUGYJ7KN51UP2Q=="

static HANDLE LoadResourceFont(LPCWSTR pszName)
{
    HMODULE hmod = GetModuleHandleW(NULL);
    HRSRC hRsrc = FindResourceW(hmod, pszName, (LPCWSTR)RT_RCDATA);
    DWORD cFonts = 0;

    ok(hRsrc != NULL, "No resource %S\n", pszName);
    return AddFontMemResourceEx(LockResource(LoadResource(hmod, hRsrc)),
                                SizeofResource(hmod, hRsrc), NULL, &cFonts);
}

static void GetState(HDC hdc, FONTSTATE *pState)
{
    memset(pState, 0, sizeof(*pState));
    ok(GetOutlineTextMetricsW(hdc, sizeof(pState->Otm), (LPOUTLINETEXTMETRICW)pState->Otm) != 0,
       "GetOutlineTextMetricsW failed\n");
    GetTextFaceW(hdc, _countof(pState->szFace), pState->szFace);
    GetTextExtentPoint32W(hdc, s_szText, _countof(s_szText) - 1, &pState->Extent);
    pState->cbData = GetFontData(hdc, 0, 0, NULL, 0);
    GetGlyphIndicesW(hdc, s_szText, _countof(s_szText) - 1, pState->Glyphs, 0);
}

static ULONG GetPagedPoolKb(void)
{
    static BYTE Buffer[sizeof(SYSTEM_PERFORMANCE_INFORMATION) + 256];

    NtQuerySystemInformation(SystemPerformanceInformation, Buffer, sizeof(Buffer), NULL);
    return ((PSYSTEM_PERFORMANCE_INFORMATION)Buffer)->PagedPoolPages * 4;
}

/* A font that is in use stays the same after it is removed */
static void Test_RemovedFont(HDC hdc)
{
    static FONTSTATE Before, After;
    HANDLE hRes, hOther[50];
    HFONT hFont;
    HGDIOBJ hOld;
    UINT i, Round;

    for (Round = 0; Round < 5; ++Round)
    {
        hRes = LoadResourceFont(L"Shadows_Into_Light.ttf");
        ok(hRes != NULL, "The font was not loaded\n");
        hFont = CreateFontW(-40, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, SHADOWS_NAME);
        hOld = SelectObject(hdc, hFont);
        GetState(hdc, &Before);
        ok(wcscmp(Before.szFace, SHADOWS_NAME) == 0, "Face is %S\n", Before.szFace);

        ok(RemoveFontMemResourceEx(hRes), "RemoveFontMemResourceEx failed\n");

        /* Use the memory of the removed font again */
        for (i = 0; i < _countof(hOther); ++i)
            hOther[i] = LoadResourceFont((i & 1) ? L"ExampleFont.ttf" : L"PanosePitchTest.ttf");

        GetState(hdc, &After);
        ok(memcmp(&Before, &After, sizeof(Before)) == 0,
           "Round %u: size %ld, extent %ld, was size %ld, extent %ld\n", Round,
           After.cbData, After.Extent.cx, Before.cbData, Before.Extent.cx);
        ok(TextOutW(hdc, 0, 0, s_szText, _countof(s_szText) - 1), "TextOutW failed\n");

        for (i = 0; i < _countof(hOther); ++i)
            RemoveFontMemResourceEx(hOther[i]);
        SelectObject(hdc, hOld);
        DeleteObject(hFont);
    }

    /* A new font does not find it */
    hFont = CreateFontW(-40, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, SHADOWS_NAME);
    hOld = SelectObject(hdc, hFont);
    GetTextFaceW(hdc, _countof(After.szFace), After.szFace);
    ok(wcscmp(After.szFace, SHADOWS_NAME) != 0, "The removed font was found\n");
    SelectObject(hdc, hOld);
    DeleteObject(hFont);
}

/* The memory of a removed font is freed with its last HFONT */
static void Test_RemovedFont_Leak(HDC hdc)
{
    HANDLE hRes;
    HFONT hFont;
    HGDIOBJ hOld;
    TEXTMETRICW tm;
    ULONG Kb = 0;
    UINT i;

    /* The file has 28 KB */
    for (i = 0; i < 600; ++i)
    {
        if (i == 100)
            Kb = GetPagedPoolKb();
        hRes = LoadResourceFont(L"Shadows_Into_Light.ttf");
        hFont = CreateFontW(-40, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, SHADOWS_NAME);
        hOld = SelectObject(hdc, hFont);
        GetTextMetricsW(hdc, &tm);
        RemoveFontMemResourceEx(hRes);
        SelectObject(hdc, hOld);
        DeleteObject(hFont);
    }
    Kb = GetPagedPoolKb() - Kb;
    ok((LONG)Kb < 5000, "The paged pool grew by %ld KB\n", (LONG)Kb);
}

START_TEST(FontLifetime)
{
    HDC hdcScreen = GetDC(NULL);
    HDC hdc = CreateCompatibleDC(hdcScreen);
    HBITMAP hbm = CreateCompatibleBitmap(hdcScreen, 300, 100);
    HGDIOBJ hbmOld = SelectObject(hdc, hbm);
    char **argv;
    int Only = 0;

    if (winetest_get_mainargs(&argv) >= 3)
        Only = atoi(argv[2]);

    if (!Only || Only == 1) Test_RemovedFont(hdc);
    if (!Only || Only == 2) Test_RemovedFont_Leak(hdc);

    SelectObject(hdc, hbmOld);
    DeleteObject(hbm);
    DeleteDC(hdc);
    ReleaseDC(NULL, hdcScreen);
}
