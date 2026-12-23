/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for ExtTextOut
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define CX 400
#define CY 400

static HDC s_hdc;
static DWORD *s_pBits;
static DWORD s_Saved[CX * CY];

static HFONT MakeFont(LONG Height, BYTE Quality, LONG Escapement, BOOL Lines)
{
    LOGFONTW lf;

    ZeroMemory(&lf, sizeof(lf));
    lf.lfHeight = -Height;
    lf.lfUnderline = lf.lfStrikeOut = Lines;
    lf.lfQuality = Quality;
    lf.lfEscapement = lf.lfOrientation = Escapement;
    lf.lfCharSet = ANSI_CHARSET;
    lf.lfOutPrecision = OUT_TT_ONLY_PRECIS;
    StringCchCopyW(lf.lfFaceName, _countof(lf.lfFaceName), L"Tahoma");
    return CreateFontIndirectW(&lf);
}

static void Clear(void)
{
    GdiFlush();
    FillMemory(s_pBits, CX * CY * sizeof(DWORD), 0xFF);
}

static void Save(void)
{
    GdiFlush();
    CopyMemory(s_Saved, s_pBits, sizeof(s_Saved));
}

static UINT CountDrawn(const DWORD *pBits)
{
    UINT i, c = 0;

    for (i = 0; i < CX * CY; ++i)
        c += ((pBits[i] & 0xFFFFFF) != 0xFFFFFF);
    return c;
}

/* TA_UPDATECP must move the position by the width of the text */
static void Test_UpdateCP_Position(void)
{
    static const WCHAR * const s_Texts[] = { L"A", L" ", L"A ", L" A", L"A B  C", L"\x00A0", L"j", L"" };
    HFONT hFont = MakeFont(30, DEFAULT_QUALITY, 0, FALSE);
    HGDIOBJ hFontOld = SelectObject(s_hdc, hFont);
    POINT pt;
    SIZE size;
    UINT i, cch, Scale;

    for (Scale = 1; Scale <= 2; ++Scale)
    {
        if (Scale == 2)
        {
            SetGraphicsMode(s_hdc, GM_ADVANCED);
            SetMapMode(s_hdc, MM_ANISOTROPIC);
            SetWindowExtEx(s_hdc, 1, 1, NULL);
            SetViewportExtEx(s_hdc, 2, 2, NULL);
        }

        for (i = 0; i < _countof(s_Texts); ++i)
        {
            cch = lstrlenW(s_Texts[i]);
            GetTextExtentPoint32W(s_hdc, s_Texts[i], cch, &size);
            if (cch == 0)
                size.cx = 0;

            SetTextAlign(s_hdc, TA_UPDATECP);
            MoveToEx(s_hdc, 50, 60, NULL);
            ok(TextOutW(s_hdc, 0, 0, s_Texts[i], cch), "TextOutW failed\n");
            GetCurrentPositionEx(s_hdc, &pt);
            ok(abs(pt.x - (50 + size.cx)) <= (LONG)Scale - 1 && pt.y == 60,
               "Scale %u, text %u: Position is %ld,%ld, expected %ld,60\n", Scale, i, pt.x, pt.y, 50 + size.cx);

            SetTextAlign(s_hdc, TA_UPDATECP | TA_RIGHT);
            MoveToEx(s_hdc, 150, 60, NULL);
            ok(TextOutW(s_hdc, 0, 0, s_Texts[i], cch), "TextOutW failed\n");
            GetCurrentPositionEx(s_hdc, &pt);
            ok(abs(pt.x - (150 - size.cx)) <= (LONG)Scale - 1 && pt.y == 60,
               "Scale %u, text %u: Position is %ld,%ld, expected %ld,60\n", Scale, i, pt.x, pt.y, 150 - size.cx);

            SetTextAlign(s_hdc, TA_UPDATECP | TA_CENTER);
            MoveToEx(s_hdc, 100, 60, NULL);
            ok(TextOutW(s_hdc, 0, 0, s_Texts[i], cch), "TextOutW failed\n");
            GetCurrentPositionEx(s_hdc, &pt);
            ok(pt.x == 100 && pt.y == 60,
               "Scale %u, text %u: Position is %ld,%ld, expected 100,60\n", Scale, i, pt.x, pt.y);
        }
    }

    SetMapMode(s_hdc, MM_TEXT);
    SetGraphicsMode(s_hdc, GM_COMPATIBLE);
    SetTextAlign(s_hdc, 0);
    SelectObject(s_hdc, hFontOld);
    DeleteObject(hFont);
}

/* The glyph after a space must be rotated too. It is drawn only once here, since a wrong one may be cached. */
static void Test_UpdateCP_AfterSpace(void)
{
    HFONT hFont = MakeFont(61, DEFAULT_QUALITY, 900, FALSE);
    HGDIOBJ hFontOld = SelectObject(s_hdc, hFont);
    INT x, y, Left = CX, Top = CY, Right = -1, Bottom = -1;
    SIZE size;

    GetTextExtentPoint32W(s_hdc, L"l ", 2, &size);
    Clear();
    SetTextAlign(s_hdc, TA_UPDATECP);
    MoveToEx(s_hdc, CX / 2, CY / 2, NULL);
    ok(TextOutW(s_hdc, 0, 0, L"l |", 3), "TextOutW failed\n");
    SetTextAlign(s_hdc, 0);
    GdiFlush();

    /* The text goes up, so this is the box of the last glyph */
    for (y = 0; y < CY / 2 - size.cx; ++y)
    {
        for (x = 0; x < CX; ++x)
        {
            if ((s_pBits[y * CX + x] & 0xFFFFFF) == 0xFFFFFF)
                continue;
            Left = min(Left, x);
            Right = max(Right, x);
            Top = min(Top, y);
            Bottom = max(Bottom, y);
        }
    }
    ok(Right - Left > 40 && Bottom - Top < 20,
       "The glyph is not rotated: %d,%d-%d,%d\n", Left, Top, Right, Bottom);

    SelectObject(s_hdc, hFontOld);
    DeleteObject(hFont);
}

/* TA_UPDATECP must not change what is drawn, also when the text is rotated and has spaces */
static void Test_UpdateCP_Rotated(void)
{
    static const WCHAR s_Text[] = L"A B\x00A0" L"C";
    static const LONG s_Angles[] = { 0, 450, 900, 1800, 2700, 3300 };
    HFONT hFont;
    HGDIOBJ hFontOld;
    POINT pt;
    SIZE size;
    XFORM xform;
    UINT i, cch = lstrlenW(s_Text);

    for (i = 0; i <= _countof(s_Angles); ++i)
    {
        /* The last one is rotated by the world transformation */
        hFont = MakeFont(37 + i, DEFAULT_QUALITY, i < _countof(s_Angles) ? s_Angles[i] : 0, FALSE);
        hFontOld = SelectObject(s_hdc, hFont);
        GetTextExtentPoint32W(s_hdc, s_Text, cch, &size);
        if (i == _countof(s_Angles))
        {
            SetGraphicsMode(s_hdc, GM_ADVANCED);
            xform.eM11 = xform.eM22 = 0.8f;
            xform.eM12 = 0.6f;
            xform.eM21 = -0.6f;
            xform.eDx = xform.eDy = 0;
            SetWorldTransform(s_hdc, &xform);
        }

        Clear();
        SetTextAlign(s_hdc, TA_UPDATECP);
        MoveToEx(s_hdc, CX / 2, CY / 4, NULL);
        ok(TextOutW(s_hdc, 0, 0, s_Text, cch), "TextOutW failed\n");
        GetCurrentPositionEx(s_hdc, &pt);
        Save();

        Clear();
        SetTextAlign(s_hdc, 0);
        ok(TextOutW(s_hdc, CX / 2, CY / 4, s_Text, cch), "TextOutW failed\n");
        GdiFlush();
        ok(CountDrawn(s_pBits) > 100, "%u: Only %u pixels were drawn\n", i, CountDrawn(s_pBits));
        ok(memcmp(s_pBits, s_Saved, sizeof(s_Saved)) == 0, "%u: The text looks different with TA_UPDATECP\n", i);

        if (i < _countof(s_Angles) && s_Angles[i] == 900)
        {
            ok(abs(pt.x - CX / 2) <= 1 && abs(pt.y - (CY / 4 - size.cx)) <= 1,
               "Position is %ld,%ld, expected %d,%ld\n", pt.x, pt.y, CX / 2, CY / 4 - size.cx);
        }

        if (i == _countof(s_Angles))
        {
            ModifyWorldTransform(s_hdc, NULL, MWT_IDENTITY);
            SetGraphicsMode(s_hdc, GM_COMPATIBLE);
        }
        SelectObject(s_hdc, hFontOld);
        DeleteObject(hFont);
    }
}

START_TEST(ExtTextOut)
{
    BITMAPINFO bmi;
    HBITMAP hbm;
    HGDIOBJ hbmOld;

    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = CX;
    bmi.bmiHeader.biHeight = -CY;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;

    s_hdc = CreateCompatibleDC(NULL);
    hbm = CreateDIBSection(s_hdc, &bmi, DIB_RGB_COLORS, (PVOID *)&s_pBits, NULL, 0);
    ok(hbm != NULL, "CreateDIBSection failed\n");
    if (hbm)
    {
        hbmOld = SelectObject(s_hdc, hbm);
        SetBkMode(s_hdc, TRANSPARENT);
        Test_UpdateCP_Position();
        Test_UpdateCP_AfterSpace();
        Test_UpdateCP_Rotated();
        SelectObject(s_hdc, hbmOld);
        DeleteObject(hbm);
    }
    DeleteDC(s_hdc);
}
