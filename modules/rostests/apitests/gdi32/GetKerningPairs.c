/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for GetKerningPairs
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define GET_WORD(pb) ((WORD)(((pb)[0] << 8) | (pb)[1]))

/* Finds a pair in the 'kern' table of the font */
static BOOL FindPair(const BYTE *pbKern, DWORD cbKern, WORD First, WORD Second, SHORT *pValue)
{
    UINT i, cPairs = GET_WORD(pbKern + 4 + 6);
    const BYTE *pb = pbKern + 4 + 14;

    for (i = 0; i < cPairs && pb + 6 <= pbKern + cbKern; ++i, pb += 6)
    {
        if (GET_WORD(pb) == First && GET_WORD(pb + 2) == Second)
        {
            *pValue = (SHORT)GET_WORD(pb + 4);
            return TRUE;
        }
    }
    return FALSE;
}

static void Test_Font(HDC hdc, LPCWSTR pszFace, LONG Em, LONG Width)
{
    static BYTE s_Kern[65536];
    OUTLINETEXTMETRICW otm;
    LPKERNINGPAIR pkp;
    DWORD cbKern, cPairs, i, cWrong = 0, cOrder = 0, cMissing = 0;
    HFONT hFont;
    HGDIOBJ hOld;
    WCHAR ch;
    WORD First, Second;
    SHORT Value = 0;
    LONG Expected, Diff;

    hFont = CreateFontW(-Em, Width, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, 0, pszFace);
    hOld = SelectObject(hdc, hFont);
    ZeroMemory(&otm, sizeof(otm));
    otm.otmSize = sizeof(otm);
    ok(GetOutlineTextMetricsW(hdc, sizeof(otm), &otm) != 0, "GetOutlineTextMetricsW failed\n");
    cbKern = GetFontData(hdc, 'nrek', 0, s_Kern, sizeof(s_Kern));
    if (cbKern == GDI_ERROR || GET_WORD(s_Kern + 2) != 1)
    {
        skip("%S has no kern table with one part\n", pszFace);
        SelectObject(hdc, hOld);
        DeleteObject(hFont);
        return;
    }

    cPairs = GetKerningPairsW(hdc, 0, NULL);
    ok(cPairs > 100 && cPairs <= GET_WORD(s_Kern + 4 + 6), "%S: %lu pairs, %u in the font\n",
       pszFace, cPairs, GET_WORD(s_Kern + 4 + 6));
    pkp = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (cPairs + 1) * sizeof(*pkp));

    /* A small buffer gets a part of them, and nothing behind it is written */
    ok_long(GetKerningPairsW(hdc, cPairs / 2, pkp), cPairs / 2);
    ok(pkp[cPairs / 2].wFirst == 0, "Written behind the buffer\n");
    ok_long(GetKerningPairsW(hdc, 1, pkp), 1);
    ok_long(GetKerningPairsW(hdc, cPairs + 1, pkp), cPairs);

    for (i = 0; i < cPairs; ++i)
    {
        ch = pkp[i].wFirst;
        GetGlyphIndicesW(hdc, &ch, 1, &First, GGI_MARK_NONEXISTING_GLYPHS);
        ch = pkp[i].wSecond;
        GetGlyphIndicesW(hdc, &ch, 1, &Second, GGI_MARK_NONEXISTING_GLYPHS);
        if (!FindPair(s_Kern, cbKern, First, Second, &Value))
        {
            if (cMissing++ < 3)
                ok(FALSE, "%S: pair U+%04X U+%04X is not in the font\n", pszFace, pkp[i].wFirst, pkp[i].wSecond);
            continue;
        }

        /* The width of the font scales it */
        Expected = MulDiv(Value, Em, otm.otmEMSquare);
        if (Width)
            Expected = MulDiv(Expected, Width * 2, Em); /* only the sign, and a large part of it */
        Diff = pkp[i].iKernAmount - Expected;
        if (Width ? ((Expected > 5 && pkp[i].iKernAmount <= 0) || (Expected < -5 && pkp[i].iKernAmount >= 0))
                  : (Diff < -1 || Diff > 1))
        {
            if (cWrong++ < 3)
                ok(FALSE, "%S %ld: U+%04X U+%04X got %d, expected %ld\n", pszFace, Em,
                   pkp[i].wFirst, pkp[i].wSecond, pkp[i].iKernAmount, Expected);
        }
        if ((LONG)Em == (LONG)otm.otmEMSquare && !Width && pkp[i].iKernAmount != Value)
            cOrder++;
    }
    ok(cMissing == 0, "%S %ld: %lu of %lu pairs are not in the font\n", pszFace, Em, cMissing, cPairs);
    ok(cWrong == 0, "%S %ld: %lu of %lu pairs are wrong\n", pszFace, Em, cWrong, cPairs);
    ok(cOrder == 0, "%S %ld: %lu of %lu pairs are not the exact value\n", pszFace, Em, cOrder, cPairs);

    HeapFree(GetProcessHeap(), 0, pkp);
    SelectObject(hdc, hOld);
    DeleteObject(hFont);
}

static LONG GetAmount(HDC hdc, WCHAR First, WCHAR Second)
{
    static KERNINGPAIR s_Pairs[4096];
    DWORD i, cPairs = GetKerningPairsW(hdc, _countof(s_Pairs), s_Pairs);

    for (i = 0; i < cPairs; ++i)
    {
        if (s_Pairs[i].wFirst == First && s_Pairs[i].wSecond == Second)
            return s_Pairs[i].iKernAmount;
    }
    return MAXLONG;
}

/* The amounts are those of the font of the DC, not of the last one that was used */
static void Test_Size(HDC hdc)
{
    HFONT hSmall = CreateFontW(-20, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, 0, L"Tahoma");
    HFONT hLarge = CreateFontW(-1000, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, 0, L"Tahoma");
    HGDIOBJ hOld = SelectObject(hdc, hSmall);
    TEXTMETRICW tm;
    LONG Small, Large;

    GetTextMetricsW(hdc, &tm);
    SelectObject(hdc, hLarge);
    Large = GetAmount(hdc, L'A', L'V');
    SelectObject(hdc, hSmall);
    Small = GetAmount(hdc, L'A', L'V');
    ok(Large < -20 && Large > -200, "Large is %ld\n", Large);
    ok(Small <= 0 && Small >= -3, "Small is %ld\n", Small);

    SelectObject(hdc, hOld);
    DeleteObject(hLarge);
    DeleteObject(hSmall);
}

START_TEST(GetKerningPairs)
{
    HDC hdc = CreateCompatibleDC(NULL);
    KERNINGPAIR kp;

    Test_Font(hdc, L"Tahoma", 2048, 0);
    Test_Font(hdc, L"Tahoma", 100, 0);
    Test_Font(hdc, L"Tahoma", 16, 0);
    Test_Font(hdc, L"Tahoma", 1000, 200);
    Test_Font(hdc, L"Arial", 2048, 0);
    Test_Font(hdc, L"Times New Roman", 2048, 0);
    Test_Size(hdc);

    SetLastError(0xdeadbeef);
    ok_long(GetKerningPairsW(hdc, 0, &kp), 0);
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);

    DeleteDC(hdc);
}
