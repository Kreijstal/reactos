/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for ExtTextOut
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define CX 400
#define CY 400

BOOL WINAPI GetTextExtentExPointWPri(HDC hdc, LPCWSTR lpwsz, INT cwc, INT dxMax, LPINT pcCh, LPINT pdxOut, LPSIZE psize);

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
    UINT i, j, cch, Scale;

    for (j = 0; j < 3; ++j)
    {
        Scale = (j == 0) ? 1 : 2;
        if (Scale == 2)
        {
            SetGraphicsMode(s_hdc, (j == 1) ? GM_ADVANCED : GM_COMPATIBLE);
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

/* With ETO_CLIPPED the pixels in the rectangle are the same as without, and the others are not changed */
static void Test_Clipped(void)
{
    static const WCHAR s_Text[] = L"Wj Text fj";
    static const INT s_Dx[] = { 260, -200, 10, 30, 30, -100, 30, 10, 30, 30 };
    static const RECT s_Rects[] =
    {
        { 0, 0, CX, CY },
        { 110, 0, CX, CY },     /* left */
        { 0, 200, CX, CY },     /* top */
        { 0, 0, 170, CY },      /* right */
        { 0, 0, CX, 200 },      /* bottom */
        { 110, 185, 205, 215 }, /* all sides */
        { 131, 201, 132, 202 }, /* one pixel */
        { 0, 0, 20, 20 },       /* no text in it */
        { 150, 0, 150, CY },    /* empty */
    };
    static const BYTE s_Qualities[] = { NONANTIALIASED_QUALITY, ANTIALIASED_QUALITY, CLEARTYPE_QUALITY };
    static const LONG s_Angles[] = { 0, 300, 1800 };
    HFONT hFont;
    HGDIOBJ hFontOld;
    HRGN hRgn, hRgn2;
    POINT pt, ptClipped;
    UINT i, c, x, y, cOutside, cInside, cch = lstrlenW(s_Text);
    BOOL Lines, Opaque, UseDx, Complex;

    C_ASSERT(_countof(s_Dx) == _countof(s_Text) - 1);

    hRgn = CreateRectRgn(0, 0, 160, CY);
    hRgn2 = CreateRectRgn(180, 190, CX, CY);
    CombineRgn(hRgn, hRgn, hRgn2, RGN_OR);
    DeleteObject(hRgn2);
    SetBkColor(s_hdc, RGB(0, 255, 255));

    for (c = 0; c < _countof(s_Qualities) * _countof(s_Angles) * 16; ++c)
    {
        Lines = (c & 1) != 0;
        Opaque = (c & 2) != 0;
        UseDx = (c & 4) != 0;
        Complex = (c & 8) != 0;
        hFont = MakeFont(48, s_Qualities[(c / 16) % _countof(s_Qualities)],
                         s_Angles[c / 16 / _countof(s_Qualities)], Lines);
        hFontOld = SelectObject(s_hdc, hFont);
        SetBkMode(s_hdc, Opaque ? OPAQUE : TRANSPARENT);
        SetTextAlign(s_hdc, TA_UPDATECP);
        SelectClipRgn(s_hdc, Complex ? hRgn : NULL);

        Clear();
        MoveToEx(s_hdc, 100, 170, NULL);
        ok(ExtTextOutW(s_hdc, 0, 0, 0, NULL, s_Text, cch, UseDx ? s_Dx : NULL), "ExtTextOutW failed\n");
        GetCurrentPositionEx(s_hdc, &pt);
        Save();

        for (i = 0; i < _countof(s_Rects); ++i)
        {
            Clear();
            MoveToEx(s_hdc, 100, 170, NULL);
            ok(ExtTextOutW(s_hdc, 0, 0, ETO_CLIPPED, &s_Rects[i], s_Text, cch, UseDx ? s_Dx : NULL),
               "ExtTextOutW failed\n");
            GetCurrentPositionEx(s_hdc, &ptClipped);
            GdiFlush();

            cOutside = cInside = 0;
            for (y = 0; y < CY; ++y)
            {
                for (x = 0; x < CX; ++x)
                {
                    POINT ptPixel = { x, y };
                    DWORD Pixel = s_pBits[y * CX + x] & 0xFFFFFF;

                    if (!PtInRect(&s_Rects[i], ptPixel))
                        cOutside += (Pixel != 0xFFFFFF);
                    else
                        cInside += (Pixel != (s_Saved[y * CX + x] & 0xFFFFFF));
                }
            }
            ok(cOutside == 0, "Case %u, rect %u: %u pixels were drawn outside\n", c, i, cOutside);
            ok(cInside == 0, "Case %u, rect %u: %u pixels are wrong inside\n", c, i, cInside);
            ok(ptClipped.x == pt.x && ptClipped.y == pt.y,
               "Case %u, rect %u: Position is %ld,%ld, expected %ld,%ld\n",
               c, i, ptClipped.x, ptClipped.y, pt.x, pt.y);
        }

        SelectObject(s_hdc, hFontOld);
        DeleteObject(hFont);
    }

    SelectClipRgn(s_hdc, NULL);
    DeleteObject(hRgn);
    SetTextAlign(s_hdc, 0);
    SetBkMode(s_hdc, TRANSPARENT);
    SetBkColor(s_hdc, RGB(255, 255, 255));
}

typedef struct _INK
{
    INT Left, Right;    /* Box of the pixels that are not white */
    UINT cColored;      /* Pixels that are not gray */
    ULONGLONG Sum;      /* Sum of the darkness of the three channels */
} INK;

static void DrawInk(LONG Height, BYTE Quality, INK *pInk)
{
    HFONT hFont = MakeFont(Height, Quality, 0, FALSE);
    HGDIOBJ hFontOld = SelectObject(s_hdc, hFont);
    UINT x, y;

    Clear();
    ok(TextOutW(s_hdc, 40, 100, L"Him W/o", 7), "TextOutW failed\n");
    GdiFlush();

    pInk->Left = CX;
    pInk->Right = -1;
    pInk->cColored = 0;
    pInk->Sum = 0;
    for (y = 0; y < CY; ++y)
    {
        for (x = 0; x < CX; ++x)
        {
            DWORD Pixel = s_pBits[y * CX + x] & 0xFFFFFF;
            BYTE r = (BYTE)(Pixel >> 16), g = (BYTE)(Pixel >> 8), b = (BYTE)Pixel;

            if (Pixel == 0xFFFFFF)
                continue;
            pInk->Left = min(pInk->Left, (INT)x);
            pInk->Right = max(pInk->Right, (INT)x);
            pInk->cColored += (r != g || g != b);
            pInk->Sum += 3 * 255 - r - g - b;
        }
    }

    SelectObject(s_hdc, hFontOld);
    DeleteObject(hFont);
}

/* ClearType text has colored edges, but the same size and weight as gray text */
static void Test_ClearType(void)
{
    /* The font may have monochrome bitmaps for smaller sizes */
    static const LONG s_Heights[] = { 24, 31, 48, 80 };
    UINT i, x, cWrong;
    INK Gray, Color;

    for (i = 0; i < _countof(s_Heights); ++i)
    {
        DrawInk(s_Heights[i], ANTIALIASED_QUALITY, &Gray);
        SystemParametersInfoW(SPI_SETFONTSMOOTHINGORIENTATION, 0, UlongToPtr(FE_FONTSMOOTHINGORIENTATIONRGB), 0);
        DrawInk(s_Heights[i], CLEARTYPE_QUALITY, &Color);
        Save();

        ok(Gray.cColored == 0, "Height %ld: %u pixels of gray text are colored\n", s_Heights[i], Gray.cColored);
        ok(Color.cColored != 0, "Height %ld: ClearType text is not colored\n", s_Heights[i]);
        ok(abs(Color.Left - Gray.Left) <= 2 && abs(Color.Right - Gray.Right) <= 2,
           "Height %ld: ClearType text is at %d-%d, gray text at %d-%d\n",
           s_Heights[i], Color.Left, Color.Right, Gray.Left, Gray.Right);
        ok(Color.Sum * 100 >= Gray.Sum * 85 && Color.Sum * 100 <= Gray.Sum * 115,
           "Height %ld: ClearType text has %lu%% of the darkness of gray text\n",
           s_Heights[i], Gray.Sum ? (ULONG)(Color.Sum * 100 / Gray.Sum) : 0);

        /* On a BGR panel red and blue are exchanged */
        SystemParametersInfoW(SPI_SETFONTSMOOTHINGORIENTATION, 0, UlongToPtr(FE_FONTSMOOTHINGORIENTATIONBGR), 0);
        DrawInk(s_Heights[i], CLEARTYPE_QUALITY, &Color);
        for (x = cWrong = 0; x < CX * CY; ++x)
        {
            DWORD Pixel = s_Saved[x];
            Pixel = ((Pixel >> 16) & 0xFF) | (Pixel & 0xFF00) | ((Pixel & 0xFF) << 16);
            cWrong += (Pixel != (s_pBits[x] & 0xFFFFFF));
        }
        ok(cWrong == 0, "Height %ld: %u pixels are wrong for a BGR panel\n", s_Heights[i], cWrong);
    }
}

/* A surrogate pair is one character, and one half of it is also a character */
static void Test_Surrogates(void)
{
    static const WCHAR s_Texts[][6] =
    {
        L"A\xD83D",              /* the second half is missing */
        L"\xD83D",
        L"\xD83D" L"A",
        L"\xDE00" L"A",          /* the first half is missing */
        L"\xD83D\xD83D\xDE00",
        L"A\xD83D\xDE00" L"B",
    };
    static const INT s_PairDx[] = { 30, 40, 0 }, s_PairDx2[] = { 30, 0, 40 };
    HFONT hFont = MakeFont(30, DEFAULT_QUALITY, 0, FALSE);
    HGDIOBJ hFontOld = SelectObject(s_hdc, hFont);
    SIZE size, sizeA, sizeHalf;
    INT x, y, Left, Right, Fit, Widths[6];
    POINT pt;
    UINT i, cch;

    SetTextAlign(s_hdc, 0);
    GetTextExtentPoint32W(s_hdc, L"A", 1, &sizeA);
    ok(GetTextExtentPoint32W(s_hdc, L"\xD83D", 1, &sizeHalf), "GetTextExtentPoint32W failed\n");
    ok(sizeHalf.cx > 0, "The width is %ld\n", sizeHalf.cx);
    GetTextExtentPoint32W(s_hdc, L"\xD83D" L"A", 2, &size);
    ok_long(size.cx, sizeHalf.cx + sizeA.cx);
    GetTextExtentPoint32W(s_hdc, L"A\xD83D", 2, &size);
    ok_long(size.cx, sizeHalf.cx + sizeA.cx);

    /* Both halves have the same width in the array. This function does not use Uniscribe. */
    FillMemory(Widths, sizeof(Widths), 0xCD);
    Fit = -1;
    ok(GetTextExtentExPointWPri(s_hdc, L"A\xD83D\xDE00", 3, 10000, &Fit, Widths, &size), "GetTextExtentExPointWPri failed\n");
    ok_int(Fit, 3);
    ok_int(Widths[0], sizeA.cx);
    ok_int(Widths[1], size.cx);
    ok_int(Widths[2], size.cx);

    SetBkColor(s_hdc, RGB(0, 255, 255));
    SetBkMode(s_hdc, OPAQUE);
    for (i = 0; i < _countof(s_Texts); ++i)
    {
        cch = lstrlenW(s_Texts[i]);
        GetTextExtentPoint32W(s_hdc, s_Texts[i], cch, &size);

        /* The background is as wide as the text */
        Clear();
        SetTextAlign(s_hdc, TA_RIGHT | TA_UPDATECP);
        MoveToEx(s_hdc, 200, 60, NULL);
        ok(TextOutW(s_hdc, 0, 0, s_Texts[i], cch), "%u: TextOutW failed\n", i);
        GetCurrentPositionEx(s_hdc, &pt);
        GdiFlush();
        ok(pt.x == 200 - size.cx && pt.y == 60, "%u: Position is %ld,%ld, expected %ld,60\n", i, pt.x, pt.y, 200 - size.cx);
        Left = CX;
        Right = -1;
        for (y = 0; y < CY; ++y)
        {
            for (x = 0; x < CX; ++x)
            {
                if ((s_pBits[y * CX + x] & 0xFFFFFF) == 0x00FFFF)
                {
                    Left = min(Left, x);
                    Right = max(Right, x);
                }
            }
        }
        ok(Left == 200 - size.cx && Right == 199, "%u: Background is %d-%d, expected %ld-199\n", i, Left, Right, 200 - size.cx);
    }
    SetBkMode(s_hdc, TRANSPARENT);
    SetBkColor(s_hdc, RGB(255, 255, 255));

    /* A pair takes the space of both halves */
    SetTextAlign(s_hdc, TA_UPDATECP);
    MoveToEx(s_hdc, 50, 60, NULL);
    ok(ExtTextOutW(s_hdc, 0, 0, 0, NULL, L"A\xD83D\xDE00", 3, s_PairDx), "ExtTextOutW failed\n");
    GetCurrentPositionEx(s_hdc, &pt);
    ok_long(pt.x, 120);
    MoveToEx(s_hdc, 50, 60, NULL);
    ok(ExtTextOutW(s_hdc, 0, 0, 0, NULL, L"A\xD83D\xDE00", 3, s_PairDx2), "ExtTextOutW failed\n");
    GetCurrentPositionEx(s_hdc, &pt);
    ok_long(pt.x, 120);

    SetTextAlign(s_hdc, 0);
    SelectObject(s_hdc, hFontOld);
    DeleteObject(hFont);
}

/* The kerning of the font is not used when the distances are given */
static void Test_KerningWithDx(void)
{
    static const PCSTR s_Fonts[] = { "Tahoma", "Arial", "Times New Roman", "Verdana", "Trebuchet MS", "Courier New", "DejaVu Sans" };
    static const PCWSTR s_Pairs[] = { L"AV", L"To", L"AT", L"VA", L"LT", L"Yo", L"P.", L"WA", L"Ta" };
    static const INT s_Dx[] = { 70, 70 };
    HFONT hFont;
    HGDIOBJ hFontOld;
    SIZE size, size0, size1;
    UINT i, j, cTested = 0;

    for (i = 0; i < _countof(s_Fonts); ++i)
    {
        hFont = CreateFontA(-60, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, OUT_TT_ONLY_PRECIS, 0, 0, 0, s_Fonts[i]);
        hFontOld = SelectObject(s_hdc, hFont);
        for (j = 0; j < _countof(s_Pairs); ++j)
        {
            GetTextExtentPoint32W(s_hdc, &s_Pairs[j][0], 1, &size0);
            GetTextExtentPoint32W(s_hdc, &s_Pairs[j][1], 1, &size1);
            GetTextExtentPoint32W(s_hdc, s_Pairs[j], 2, &size);
            if (abs(size.cx - size0.cx - size1.cx) < 2)
                continue; /* no kerning */

            ++cTested;
            Clear();
            SetTextAlign(s_hdc, 0);
            ok(ExtTextOutW(s_hdc, 60, 60, 0, NULL, s_Pairs[j], 2, s_Dx), "ExtTextOutW failed\n");
            Save();
            ok(CountDrawn(s_pBits) > 20, "%s: Nothing was drawn\n", s_Fonts[i]);

            Clear();
            SetTextAlign(s_hdc, TA_RIGHT);
            ok(ExtTextOutW(s_hdc, 200, 60, 0, NULL, s_Pairs[j], 2, s_Dx), "ExtTextOutW failed\n");
            GdiFlush();
            ok(memcmp(s_pBits, s_Saved, sizeof(s_Saved)) == 0, "%s: '%S' with kerning %ld is at another place\n",
               s_Fonts[i], s_Pairs[j], size.cx - size0.cx - size1.cx);
        }
        SelectObject(s_hdc, hFontOld);
        DeleteObject(hFont);
    }
    if (!cTested)
        skip("No font with kerning found\n");
    SetTextAlign(s_hdc, 0);
}

/* Get the box of everything that is not white */
static void GetBox(RECT *prc)
{
    INT x, y;

    GdiFlush();
    SetRect(prc, CX, CY, 0, 0);
    for (y = 0; y < CY; ++y)
    {
        for (x = 0; x < CX; ++x)
        {
            if ((s_pBits[y * CX + x] & 0xFFFFFF) == 0xFFFFFF)
                continue;
            prc->left = min(prc->left, x);
            prc->right = max(prc->right, x + 1);
            prc->top = min(prc->top, y);
            prc->bottom = max(prc->bottom, y + 1);
        }
    }
}

/* Some fonts have bitmaps for small sizes, which must not be used for rotated text */
static void Test_SmallRotated(void)
{
    HFONT hFont;
    HGDIOBJ hFontOld;
    RECT rc;
    LONG Height;

    for (Height = 8; Height <= 20; ++Height)
    {
        hFont = MakeFont(Height, NONANTIALIASED_QUALITY, 900, FALSE);
        hFontOld = SelectObject(s_hdc, hFont);
        Clear();
        ok(TextOutW(s_hdc, 200, 200, L"|", 1), "TextOutW failed\n");
        GetBox(&rc);
        ok(rc.right - rc.left >= Height * 2 / 3 && rc.bottom - rc.top <= 3,
           "Height %ld: The glyph is not rotated: %ld,%ld-%ld,%ld\n", Height, rc.left, rc.top, rc.right, rc.bottom);
        SelectObject(s_hdc, hFontOld);
        DeleteObject(hFont);
    }
}

/* The distances follow the direction of the text */
static void Test_RotatedDx(void)
{
    static const INT s_Dx[] = { 100, 60 }, s_DxDy[] = { 100, 30, 60, 0 };
    HFONT hFont = MakeFont(30, DEFAULT_QUALITY, 900, FALSE);
    HGDIOBJ hFontOld = SelectObject(s_hdc, hFont);
    POINT pt;

    SetTextAlign(s_hdc, TA_UPDATECP);
    Clear();
    MoveToEx(s_hdc, 200, 300, NULL);
    ok(ExtTextOutW(s_hdc, 0, 0, 0, NULL, L"AB", 2, s_Dx), "ExtTextOutW failed\n");
    GetCurrentPositionEx(s_hdc, &pt);
    ok(abs(pt.x - 200) <= 1 && abs(pt.y - 140) <= 1, "Position is %ld,%ld, expected 200,140\n", pt.x, pt.y);

    MoveToEx(s_hdc, 200, 300, NULL);
    ok(ExtTextOutW(s_hdc, 0, 0, ETO_PDY, NULL, L"AB", 2, s_DxDy), "ExtTextOutW failed\n");
    GetCurrentPositionEx(s_hdc, &pt);
    ok(abs(pt.x - 170) <= 1 && abs(pt.y - 140) <= 1, "Position is %ld,%ld, expected 170,140\n", pt.x, pt.y);

    SetTextAlign(s_hdc, 0);
    SelectObject(s_hdc, hFontOld);
    DeleteObject(hFont);
}

/* The two functions for the metrics return the same logical units with any scale */
static void Test_OutlineTextMetrics(void)
{
    static const SIZE s_Viewports[] = { { 1, 1 }, { 2, 2 }, { 1, 2 }, { 2, 1 }, { 3, -3 } };
    HFONT hFont = MakeFont(60, DEFAULT_QUALITY, 0, FALSE);
    HGDIOBJ hFontOld = SelectObject(s_hdc, hFont);
    OUTLINETEXTMETRICW otm, otmUnscaled;
    TEXTMETRICW tm;
    UINT i, Mode;

    ok(GetOutlineTextMetricsW(s_hdc, sizeof(otmUnscaled), &otmUnscaled) != 0, "GetOutlineTextMetricsW failed\n");
    for (i = 0; i < _countof(s_Viewports) * 2; ++i)
    {
        Mode = (i & 1) ? GM_ADVANCED : GM_COMPATIBLE;
        SetGraphicsMode(s_hdc, Mode);
        SetMapMode(s_hdc, MM_ANISOTROPIC);
        SetViewportExtEx(s_hdc, s_Viewports[i / 2].cx, s_Viewports[i / 2].cy, NULL);

        ok(GetTextMetricsW(s_hdc, &tm), "GetTextMetricsW failed\n");
        ok(GetOutlineTextMetricsW(s_hdc, sizeof(otm), &otm) != 0, "GetOutlineTextMetricsW failed\n");
        ok(tm.tmHeight == otm.otmTextMetrics.tmHeight && tm.tmAscent == otm.otmTextMetrics.tmAscent &&
           tm.tmDescent == otm.otmTextMetrics.tmDescent,
           "%u: Height is %ld, expected %ld\n", i, otm.otmTextMetrics.tmHeight, tm.tmHeight);
        ok(tm.tmAveCharWidth == otm.otmTextMetrics.tmAveCharWidth && tm.tmMaxCharWidth == otm.otmTextMetrics.tmMaxCharWidth,
           "%u: Average width is %ld, expected %ld\n", i, otm.otmTextMetrics.tmAveCharWidth, tm.tmAveCharWidth);
        ok(otm.otmAscent == otmUnscaled.otmAscent && otm.otmsUnderscoreSize == otmUnscaled.otmsUnderscoreSize &&
           otm.otmptSubscriptSize.y == otmUnscaled.otmptSubscriptSize.y,
           "%u: Ascent is %d, expected %d\n", i, otm.otmAscent, otmUnscaled.otmAscent);
    }

    SetMapMode(s_hdc, MM_TEXT);
    SetGraphicsMode(s_hdc, GM_COMPATIBLE);
    SelectObject(s_hdc, hFontOld);
    DeleteObject(hFont);
}

/* In GM_COMPATIBLE the size of the text follows the scale of the vertical axis, and it is always upright */
static void Test_MapMode(void)
{
    static const struct { INT WindowX, WindowY, ViewportX, ViewportY; } s_Modes[] =
    {
        { 1, 1, 2, 2 },
        { 2, 2, 1, 1 },
        { 1, 1, 1, 2 },
        { 1, 1, 2, 1 },
        { 1, 1, 2, -2 },
        { 1, 1, -1, 1 },
        { 100, 100, 150, 250 },
    };
    static const LONG s_Heights[] = { 24, 60 };
    static const WCHAR s_Text[] = L"HxH";
    static const INT s_Dx[] = { 30, 20, 10 };
    HFONT hFont;
    HGDIOBJ hFontOld;
    TEXTMETRICW tm, tmScaled;
    RECT rc, rcScaled;
    SIZE size, sizeScaled;
    POINT pt;
    INT Width, WidthScaled, Extents[3];
    ABC abc, abcScaled;
    double ScaleX, ScaleY, Ratio;
    UINT i, j;

    for (j = 0; j < _countof(s_Heights); ++j)
    {
        hFont = MakeFont(s_Heights[j], ANTIALIASED_QUALITY, 0, FALSE);
        hFontOld = SelectObject(s_hdc, hFont);
        SetTextAlign(s_hdc, TA_BASELINE);
        Clear();
        ok(TextOutW(s_hdc, 20, 200, s_Text, 3), "TextOutW failed\n");
        GetBox(&rc);
        GetTextExtentPoint32W(s_hdc, s_Text, 3, &size);
        GetTextMetricsW(s_hdc, &tm);
        GetCharWidth32W(s_hdc, L'H', L'H', &Width);
        GetCharABCWidthsW(s_hdc, L'H', L'H', &abc);

        for (i = 0; i < _countof(s_Modes); ++i)
        {
            SetMapMode(s_hdc, MM_ANISOTROPIC);
            SetWindowExtEx(s_hdc, s_Modes[i].WindowX, s_Modes[i].WindowY, NULL);
            SetViewportExtEx(s_hdc, s_Modes[i].ViewportX, s_Modes[i].ViewportY, NULL);
            ScaleX = abs(s_Modes[i].ViewportX) / (double)s_Modes[i].WindowX;
            ScaleY = abs(s_Modes[i].ViewportY) / (double)s_Modes[i].WindowY;
            Ratio = ScaleY / ScaleX;

            /* What is measured is in logical units */
            GetTextExtentPoint32W(s_hdc, s_Text, 3, &sizeScaled);
            ok(abs((INT)(size.cx * Ratio + 0.5) - sizeScaled.cx) <= 1 && sizeScaled.cy == size.cy,
               "%u,%u: Size is %ld,%ld, unscaled %ld,%ld\n", j, i, sizeScaled.cx, sizeScaled.cy, size.cx, size.cy);
            GetTextExtentExPointW(s_hdc, s_Text, 3, 0, NULL, Extents, &sizeScaled);
            ok_int(Extents[2], sizeScaled.cx);
            GetTextMetricsW(s_hdc, &tmScaled);
            ok_long(tmScaled.tmHeight, tm.tmHeight);
            ok(abs((INT)(tm.tmAveCharWidth * Ratio + 0.5) - tmScaled.tmAveCharWidth) <= 1,
               "%u,%u: Average width is %ld, unscaled %ld\n", j, i, tmScaled.tmAveCharWidth, tm.tmAveCharWidth);
            GetCharWidth32W(s_hdc, L'H', L'H', &WidthScaled);
            ok(abs((INT)(Width * Ratio + 0.5) - WidthScaled) <= 1,
               "%u,%u: Width is %d, unscaled %d\n", j, i, WidthScaled, Width);
            GetCharABCWidthsW(s_hdc, L'H', L'H', &abcScaled);
            ok(abs((INT)(abc.abcB * Ratio + 0.5) - (INT)abcScaled.abcB) <= 1,
               "%u,%u: B width is %u, unscaled %u\n", j, i, abcScaled.abcB, abc.abcB);

            /* What is drawn is in pixels */
            pt.x = 20;
            pt.y = 200;
            DPtoLP(s_hdc, &pt, 1);
            SetTextAlign(s_hdc, TA_BASELINE | TA_UPDATECP);
            MoveToEx(s_hdc, pt.x, pt.y, NULL);
            LPtoDP(s_hdc, &pt, 1);
            Clear();
            ok(TextOutW(s_hdc, 0, 0, s_Text, 3), "TextOutW failed\n");
            GetBox(&rcScaled);
            ok(abs((INT)((rc.bottom - rc.top) * ScaleY + 0.5) - (rcScaled.bottom - rcScaled.top)) <= 2 &&
               abs((INT)((rc.right - rc.left) * ScaleY + 0.5) - (rcScaled.right - rcScaled.left)) <= 4,
               "%u,%u: Box is %ld,%ld-%ld,%ld, unscaled %ld,%ld-%ld,%ld\n", j, i,
               rcScaled.left, rcScaled.top, rcScaled.right, rcScaled.bottom, rc.left, rc.top, rc.right, rc.bottom);
            ok(abs(rcScaled.bottom - pt.y) <= 1, "%u,%u: The bottom is %ld, not at the baseline %ld\n", j, i, rcScaled.bottom, pt.y);

            /* The position moves by the width */
            GetCurrentPositionEx(s_hdc, &pt);
            LPtoDP(s_hdc, &pt, 1);
            ok(abs(pt.x - 20 - (INT)(size.cx * ScaleY + 0.5)) <= 3,
               "%u,%u: Position is %ld, unscaled width %ld\n", j, i, pt.x, size.cx);

            /* Distances are scaled like the horizontal axis */
            pt.x = 20;
            pt.y = 200;
            DPtoLP(s_hdc, &pt, 1);
            MoveToEx(s_hdc, pt.x, pt.y, NULL);
            ok(ExtTextOutW(s_hdc, 0, 0, 0, NULL, s_Text, 3, s_Dx), "ExtTextOutW failed\n");
            GetCurrentPositionEx(s_hdc, &pt);
            LPtoDP(s_hdc, &pt, 1);
            ok(abs(pt.x - 20 - (INT)(60 * ScaleX + 0.5)) <= 3, "%u,%u: Position with distances is %ld\n", j, i, pt.x);
            SetTextAlign(s_hdc, TA_BASELINE);
            SetMapMode(s_hdc, MM_TEXT);
        }
        SetTextAlign(s_hdc, 0);
        SelectObject(s_hdc, hFontOld);
        DeleteObject(hFont);
    }
}

/* The distance for the kerning follows the direction of the text too */
static void Test_RotatedKerning(void)
{
    static const PCWSTR s_Pairs[] = { L"AV", L"To", L"AT", L"VA", L"LT", L"Yo", L"P.", L"WA", L"Ta" };
    HFONT hFont;
    HGDIOBJ hFontOld;
    SIZE size;
    POINT pt;
    UINT i, f;

    for (f = 0; f < 3; ++f)
    {
        hFont = CreateFontA(-100, 0, 900, 900, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, OUT_TT_ONLY_PRECIS, 0, 0, 0,
                            f == 0 ? "Tahoma" : f == 1 ? "Arial" : "Times New Roman");
        hFontOld = SelectObject(s_hdc, hFont);
        SetTextAlign(s_hdc, TA_UPDATECP);
        for (i = 0; i < _countof(s_Pairs); ++i)
        {
            GetTextExtentPoint32W(s_hdc, s_Pairs[i], 2, &size);
            MoveToEx(s_hdc, 200, 300, NULL);
            ok(TextOutW(s_hdc, 0, 0, s_Pairs[i], 2), "TextOutW failed\n");
            GetCurrentPositionEx(s_hdc, &pt);
            ok(abs(pt.x - 200) <= 1 && abs(pt.y - (300 - size.cx)) <= 1,
               "Font %u, %S: Position is %ld,%ld, expected 200,%ld\n", f, s_Pairs[i], pt.x, pt.y, 300 - size.cx);
        }
        SetTextAlign(s_hdc, 0);
        SelectObject(s_hdc, hFontOld);
        DeleteObject(hFont);
    }
}

START_TEST(ExtTextOut)
{
    BITMAPINFO bmi;
    HBITMAP hbm;
    HGDIOBJ hbmOld;
    BOOL bSmoothing = FALSE;
    UINT uType = 0, uOrientation = 0;

    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = CX;
    bmi.bmiHeader.biHeight = -CY;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;

    SystemParametersInfoW(SPI_GETFONTSMOOTHING, 0, &bSmoothing, 0);
    SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0, &uType, 0);
    SystemParametersInfoW(SPI_GETFONTSMOOTHINGORIENTATION, 0, &uOrientation, 0);
    SystemParametersInfoW(SPI_SETFONTSMOOTHING, TRUE, NULL, 0);
    SystemParametersInfoW(SPI_SETFONTSMOOTHINGTYPE, 0, UlongToPtr(FE_FONTSMOOTHINGCLEARTYPE), 0);

    s_hdc = CreateCompatibleDC(NULL);
    hbm = CreateDIBSection(s_hdc, &bmi, DIB_RGB_COLORS, (PVOID *)&s_pBits, NULL, 0);
    ok(hbm != NULL, "CreateDIBSection failed\n");
    if (hbm)
    {
        hbmOld = SelectObject(s_hdc, hbm);
        SetBkMode(s_hdc, TRANSPARENT);
        Test_Surrogates();
    Test_KerningWithDx();
    Test_SmallRotated();
    Test_RotatedKerning();
    Test_RotatedDx();
    Test_OutlineTextMetrics();
    Test_MapMode();
    Test_UpdateCP_Position();
        Test_UpdateCP_AfterSpace();
        Test_UpdateCP_Rotated();
        Test_Clipped();
        Test_ClearType();
        SelectObject(s_hdc, hbmOld);
        DeleteObject(hbm);
    }
    DeleteDC(s_hdc);

    SystemParametersInfoW(SPI_SETFONTSMOOTHING, bSmoothing, NULL, 0);
    SystemParametersInfoW(SPI_SETFONTSMOOTHINGTYPE, 0, UlongToPtr(uType), 0);
    SystemParametersInfoW(SPI_SETFONTSMOOTHINGORIENTATION, 0, UlongToPtr(uOrientation), 0);
}
