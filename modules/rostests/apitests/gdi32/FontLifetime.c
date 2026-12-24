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

/* The metrics of a glyph do not depend on the font that was used before */
static void Test_GlyphOutline_Size(HDC hdc)
{
    static const MAT2 mat2 = { { 0, 1 }, { 0, 0 }, { 0, 0 }, { 0, 1 } };
    static const LONG s_Heights[] = { -8, -40, -200, -1000 };
    GLYPHMETRICS gm, gmFirst = { 0 };
    TEXTMETRICW tm;
    HFONT hFont, hOther;
    HGDIOBJ hOld;
    UINT i;

    hFont = CreateFontW(-40, 80, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, 0, L"Tahoma");
    hOld = SelectObject(hdc, hFont);
    for (i = 0; i < _countof(s_Heights); ++i)
    {
        hOther = CreateFontW(s_Heights[i], 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, 0, L"Tahoma");
        SelectObject(hdc, hFont);
        GetTextMetricsW(hdc, &tm);
        ok_long(tm.tmAveCharWidth, 80);
        ok(GetGlyphOutlineW(hdc, L'M', GGO_METRICS, &gmFirst, 0, NULL, &mat2) != GDI_ERROR, "failed\n");

        SelectObject(hdc, hOther);
        GetTextMetricsW(hdc, &tm);

        SelectObject(hdc, hFont);
        ok(GetGlyphOutlineW(hdc, L'M', GGO_METRICS, &gm, 0, NULL, &mat2) != GDI_ERROR, "failed\n");
        ok(memcmp(&gm, &gmFirst, sizeof(gm)) == 0,
           "Height %ld: box %u x %u, origin %ld,%ld, advance %d; expected %u x %u, %ld,%ld, %d\n", s_Heights[i],
           gm.gmBlackBoxX, gm.gmBlackBoxY, gm.gmptGlyphOrigin.x, gm.gmptGlyphOrigin.y, gm.gmCellIncX,
           gmFirst.gmBlackBoxX, gmFirst.gmBlackBoxY, gmFirst.gmptGlyphOrigin.x, gmFirst.gmptGlyphOrigin.y,
           gmFirst.gmCellIncX);

        SelectObject(hdc, hOld);
        DeleteObject(hOther);
    }
    DeleteObject(hFont);
}

typedef struct _THREADDATA
{
    LONG Height;
    LONG cCalls;
    LONG cWrong;
    LONG Wrong;
} THREADDATA;

static volatile LONG s_bStop;

static DWORD WINAPI MetricsThread(LPVOID pParam)
{
    THREADDATA *pData = pParam;
    BYTE First[4096], Buffer[4096];
    LPOUTLINETEXTMETRICW potm = (LPOUTLINETEXTMETRICW)Buffer;
    HDC hdc = CreateCompatibleDC(NULL);
    HFONT hFont;
    HGDIOBJ hOld;
    UINT cb, cTries = 0;

    hFont = CreateFontW(pData->Height, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, 0, L"Tahoma");
    hOld = SelectObject(hdc, hFont);

    /* The height of the em square is known, the rest is compared with a good call */
    do
    {
        cb = GetOutlineTextMetricsW(hdc, sizeof(First), (LPOUTLINETEXTMETRICW)First);
        potm = (LPOUTLINETEXTMETRICW)First;
    } while (cb && ++cTries < 10000 && potm->otmTextMetrics.tmHeight - potm->otmTextMetrics.tmInternalLeading != -pData->Height);
    potm = (LPOUTLINETEXTMETRICW)Buffer;

    while (!s_bStop)
    {
        memset(Buffer, 0, sizeof(Buffer));
        cb = GetOutlineTextMetricsW(hdc, sizeof(Buffer), potm);
        pData->cCalls++;
        if (potm->otmrcFontBox.right != ((LPOUTLINETEXTMETRICW)First)->otmrcFontBox.right ||
            potm->otmTextMetrics.tmHeight != ((LPOUTLINETEXTMETRICW)First)->otmTextMetrics.tmHeight ||
            potm->otmTextMetrics.tmAveCharWidth != ((LPOUTLINETEXTMETRICW)First)->otmTextMetrics.tmAveCharWidth)
        {
            pData->cWrong++;
            pData->Wrong = potm->otmTextMetrics.tmAveCharWidth;
        }
    }

    SelectObject(hdc, hOld);
    DeleteObject(hFont);
    DeleteDC(hdc);
    return 0;
}

/* Threads that use the same font at other sizes do not see each other */
static void Test_Metrics_Threads(void)
{
    static THREADDATA s_Data[] = { { -20 }, { -100 }, { -300 }, { -1000 } };
    HANDLE hThreads[_countof(s_Data)];
    UINT i;

    s_bStop = FALSE;
    for (i = 0; i < _countof(s_Data); ++i)
        hThreads[i] = CreateThread(NULL, 0, MetricsThread, &s_Data[i], 0, NULL);
    Sleep(5000);
    s_bStop = TRUE;
    ok_long(WaitForMultipleObjects(_countof(hThreads), hThreads, TRUE, 20000), WAIT_OBJECT_0);
    for (i = 0; i < _countof(s_Data); ++i)
    {
        CloseHandle(hThreads[i]);
        ok(s_Data[i].cCalls > 100, "Only %ld calls\n", s_Data[i].cCalls);
        ok(s_Data[i].cWrong == 0, "Height %ld: %ld of %ld calls got wrong metrics, last tmAveCharWidth %ld\n",
           s_Data[i].Height, s_Data[i].cWrong, s_Data[i].cCalls, s_Data[i].Wrong);
    }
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
    if (!Only || Only == 3) Test_GlyphOutline_Size(hdc);
    if (!Only || Only == 4) Test_Metrics_Threads();

    SelectObject(hdc, hbmOld);
    DeleteObject(hbm);
    DeleteDC(hdc);
    ReleaseDC(NULL, hdcScreen);
}
