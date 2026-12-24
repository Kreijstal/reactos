/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for ExtTextOut in a path
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The outline of a text in a path has the same place as the drawn text.
 */

#include "precomp.h"

#define SIZE_X 600
#define SIZE_Y 400

typedef struct _TESTCASE
{
    const char *pszName;
    UINT fAlign;
    INT iMapMode;
    POINT ptWinOrg, ptViewOrg;
    SIZE sizWinExt, sizViewExt;
    INT x, y;           /* logical */
    INT Escapement;
    UINT fOptions;
    INT Dx;             /* 0: none */
    LONG Height;
    BOOL bAdvanced;
    LONG Width;
} TESTCASE;

static const TESTCASE s_Cases[] =
{
    { "plain",            TA_TOP,                 MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 100, 0, 0, 0, -40 },
    { "baseline",         TA_BASELINE,            MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 100, 0, 0, 0, -40 },
    { "bottom",           TA_BOTTOM,              MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 100, 0, 0, 0, -40 },
    { "center",           TA_CENTER,              MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 300, 100, 0, 0, 0, -40 },
    { "right",            TA_RIGHT | TA_BASELINE, MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 500, 100, 0, 0, 0, -40 },
    { "viewport origin",  TA_BASELINE,            MM_TEXT, {0,0}, {90,50}, {0,0}, {0,0}, 100, 100, 0, 0, 0, -40 },
    { "window origin",    TA_BASELINE,            MM_TEXT, {-50,-70}, {0,0}, {0,0}, {0,0}, 100, 100, 0, 0, 0, -40 },
    { "scaled",           TA_BASELINE,            MM_ANISOTROPIC, {0,0}, {0,0}, {100,100}, {200,200}, 50, 60, 0, 0, 0, -20 },
    { "scaled dx",        TA_BASELINE,            MM_ANISOTROPIC, {0,0}, {0,0}, {100,100}, {200,200}, 50, 60, 0, 0, 25, -20 },
    { "scaled dx right",  TA_RIGHT,               MM_ANISOTROPIC, {0,0}, {0,0}, {100,100}, {200,200}, 270, 60, 0, 0, 25, -20 },
    { "dx",               TA_TOP,                 MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 100, 0, 0, 50, -40 },
    { "pdy",              TA_BASELINE,            MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 100, 0, ETO_PDY, 45, -40 },
    { "escapement",       TA_BASELINE,            MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 300, 300, 0, 0, -40 },
    { "escapement top",   TA_TOP,                 MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 300, 300, 0, 0, -40 },
    { "escapement dx",    TA_BASELINE,            MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 300, 300, 0, 50, -40 },
    { "advanced",         TA_BASELINE,            MM_ANISOTROPIC, {0,0}, {0,0}, {100,100}, {200,200}, 50, 60, 0, 0, 0, -20, TRUE },
    { "advanced dx",      TA_BASELINE,            MM_ANISOTROPIC, {0,0}, {0,0}, {100,100}, {200,200}, 50, 60, 0, 0, 25, -20, TRUE },
    { "width",            TA_BASELINE,            MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 100, 0, 0, 0, -40, FALSE, 30 },
    { "scaled width",     TA_BASELINE,            MM_ANISOTROPIC, {0,0}, {0,0}, {100,100}, {200,200}, 50, 60, 0, 0, 0, -20, FALSE, 15 },
    { "advanced width",   TA_BASELINE,            MM_ANISOTROPIC, {0,0}, {0,0}, {100,100}, {200,200}, 50, 60, 0, 0, 0, -20, TRUE, 15 },
    { "current position", TA_BASELINE | TA_UPDATECP, MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 100, 0, 0, 0, -40 },
    { "current position dx", TA_BASELINE | TA_UPDATECP, MM_ANISOTROPIC, {0,0}, {0,0}, {100,100}, {200,200}, 50, 60, 0, 0, 25, -20 },
    { "current position right", TA_BASELINE | TA_UPDATECP | TA_RIGHT, MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 500, 100, 0, 0, 0, -40 },
};

static PULONG s_pBits;
static HDC s_hdc;

static void GetBox(RECT *prc)
{
    INT x, y;

    SetRect(prc, SIZE_X, SIZE_Y, 0, 0);
    GdiFlush();
    for (y = 0; y < SIZE_Y; ++y)
    {
        for (x = 0; x < SIZE_X; ++x)
        {
            /* More than half covered */
            if ((s_pBits[y * SIZE_X + x] & 0xFF) >= 0x80)
                continue;
            prc->left = min(prc->left, x);
            prc->right = max(prc->right, x + 1);
            prc->top = min(prc->top, y);
            prc->bottom = max(prc->bottom, y + 1);
        }
    }
}

static BOOL IsNear(const RECT *prc1, const RECT *prc2)
{
    return abs(prc1->left - prc2->left) <= 2 && abs(prc1->top - prc2->top) <= 2 &&
           abs(prc1->right - prc2->right) <= 2 && abs(prc1->bottom - prc2->bottom) <= 2;
}

static void TestCase(const TESTCASE *pCase, LPCWSTR pszText)
{
    INT Dx[32], i, c = lstrlenW(pszText);
    RECT rcText, rcPath;
    POINT ptText = { 0, 0 }, ptPath = { 0, 0 };
    HFONT hFont;
    INT iSave = SaveDC(s_hdc);

    for (i = 0; i < c; ++i)
    {
        if (pCase->fOptions & ETO_PDY)
        {
            Dx[2 * i] = pCase->Dx;
            Dx[2 * i + 1] = -10;
        }
        else
        {
            Dx[i] = pCase->Dx;
        }
    }

    hFont = CreateFontW(pCase->Height, pCase->Width, pCase->Escapement, pCase->Escapement, FW_NORMAL, 0, 0, 0,
                        ANSI_CHARSET, 0, 0, NONANTIALIASED_QUALITY, 0, L"Tahoma");
    SelectObject(s_hdc, hFont);
    SetGraphicsMode(s_hdc, pCase->bAdvanced ? GM_ADVANCED : GM_COMPATIBLE);
    SetMapMode(s_hdc, pCase->iMapMode);
    if (pCase->sizWinExt.cx)
    {
        SetWindowExtEx(s_hdc, pCase->sizWinExt.cx, pCase->sizWinExt.cy, NULL);
        SetViewportExtEx(s_hdc, pCase->sizViewExt.cx, pCase->sizViewExt.cy, NULL);
    }
    SetWindowOrgEx(s_hdc, pCase->ptWinOrg.x, pCase->ptWinOrg.y, NULL);
    SetViewportOrgEx(s_hdc, pCase->ptViewOrg.x, pCase->ptViewOrg.y, NULL);
    SetTextAlign(s_hdc, pCase->fAlign);
    SetBkMode(s_hdc, TRANSPARENT);
    SelectObject(s_hdc, GetStockObject(BLACK_BRUSH));

    memset(s_pBits, 0xFF, SIZE_X * SIZE_Y * 4);
    MoveToEx(s_hdc, pCase->x, pCase->y, NULL);
    ok(ExtTextOutW(s_hdc, pCase->x, pCase->y, pCase->fOptions, NULL, pszText, c, pCase->Dx ? Dx : NULL),
       "%s: ExtTextOutW failed\n", pCase->pszName);
    GetCurrentPositionEx(s_hdc, &ptText);
    GetBox(&rcText);
    ok(rcText.left < rcText.right, "%s: no text\n", pCase->pszName);

    memset(s_pBits, 0xFF, SIZE_X * SIZE_Y * 4);
    MoveToEx(s_hdc, pCase->x, pCase->y, NULL);
    ok(BeginPath(s_hdc), "BeginPath failed\n");
    ok(ExtTextOutW(s_hdc, pCase->x, pCase->y, pCase->fOptions, NULL, pszText, c, pCase->Dx ? Dx : NULL),
       "%s: ExtTextOutW failed in a path\n", pCase->pszName);
    GetCurrentPositionEx(s_hdc, &ptPath);
    ok(EndPath(s_hdc), "EndPath failed\n");
    SetPolyFillMode(s_hdc, WINDING);
    ok(FillPath(s_hdc), "FillPath failed\n");
    GetBox(&rcPath);

    ok(IsNear(&rcText, &rcPath), "%s: text at (%s), path at (%s)\n", pCase->pszName,
       wine_dbgstr_rect(&rcText), wine_dbgstr_rect(&rcPath));
    ok(abs(ptText.x - ptPath.x) <= 1 && abs(ptText.y - ptPath.y) <= 1,
       "%s: the position is %ld,%ld, after the path %ld,%ld\n", pCase->pszName,
       ptText.x, ptText.y, ptPath.x, ptPath.y);

    RestoreDC(s_hdc, iSave);
    DeleteObject(hFont);
}

START_TEST(PathExtTextOut)
{
    BITMAPINFO bmi = { { sizeof(BITMAPINFOHEADER), SIZE_X, -SIZE_Y, 1, 32, BI_RGB } };
    static const WCHAR szPair[] = { L'A', 0xD83D, 0xDE00, L'V', 0 };
    static const TESTCASE Surrogates =
        { "surrogates", TA_BASELINE, MM_TEXT, {0,0}, {0,0}, {0,0}, {0,0}, 100, 100, 0, 0, 40, -40 };
    HBITMAP hbm;
    HGDIOBJ hbmOld;
    UINT i;

    s_hdc = CreateCompatibleDC(NULL);
    hbm = CreateDIBSection(s_hdc, &bmi, DIB_RGB_COLORS, (PVOID *)&s_pBits, NULL, 0);
    hbmOld = SelectObject(s_hdc, hbm);

    for (i = 0; i < _countof(s_Cases); ++i)
        TestCase(&s_Cases[i], L"HAVTo");
    TestCase(&Surrogates, szPair);

    SelectObject(s_hdc, hbmOld);
    DeleteObject(hbm);
    DeleteDC(s_hdc);
}
