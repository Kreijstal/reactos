/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for measuring and drawing text with very large fonts
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"
#include <ndk/exfuncs.h>

#define MAX_POOL_GROWTH (8 * 1024 * 1024)
#define MAX_TIME        20000 /* ms */

#define REF_HEIGHT      400
#define REF_CX          700
#define REF_CY          700
#define ORIGIN          300 /* Position of the baseline origin in the reference bitmap */
#define VIEW            64

static ULONG_PTR s_PoolStart;
static DWORD s_dwStart;

static ULONG_PTR GetPagedPool(void)
{
    static BYTE Buffer[sizeof(SYSTEM_PERFORMANCE_INFORMATION) + 256];
    SYSTEM_BASIC_INFORMATION Basic;
    NTSTATUS Status;

    Status = NtQuerySystemInformation(SystemBasicInformation, &Basic, sizeof(Basic), NULL);
    ok_ntstatus(Status, STATUS_SUCCESS);
    Status = NtQuerySystemInformation(SystemPerformanceInformation, Buffer, sizeof(Buffer), NULL);
    ok_ntstatus(Status, STATUS_SUCCESS);
    return (ULONG_PTR)((PSYSTEM_PERFORMANCE_INFORMATION)Buffer)->PagedPoolPages * Basic.PageSize;
}

/* The rest of the tests is not run when a limit is exceeded, they would only freeze the system */
static BOOL CheckLimits(const char *What, LONG Height)
{
    LONG_PTR Growth = (LONG_PTR)(GetPagedPool() - s_PoolStart);
    DWORD dwTime = GetTickCount() - s_dwStart;

    ok(Growth < MAX_POOL_GROWTH, "%s, height %ld: paged pool grew by %ld KB\n",
       What, Height, (LONG)(Growth / 1024));
    ok(dwTime < MAX_TIME, "%s, height %ld: %lu ms\n", What, Height, dwTime);
    return Growth < MAX_POOL_GROWTH && dwTime < MAX_TIME;
}

static void TraceUsage(const char *What)
{
    trace("%s: %lu ms, paged pool grew by %ld KB\n", What, GetTickCount() - s_dwStart,
          (LONG)((LONG_PTR)(GetPagedPool() - s_PoolStart) / 1024));
}

static HFONT MakeFont(LONG Height, LONG Weight, BOOL Italic, BYTE Quality, LONG Escapement)
{
    LOGFONTW lf;

    ZeroMemory(&lf, sizeof(lf));
    lf.lfHeight = -Height;
    lf.lfWeight = Weight;
    lf.lfItalic = Italic;
    lf.lfQuality = Quality;
    lf.lfEscapement = lf.lfOrientation = Escapement;
    lf.lfCharSet = ANSI_CHARSET;
    lf.lfOutPrecision = OUT_TT_ONLY_PRECIS;
    StringCchCopyW(lf.lfFaceName, _countof(lf.lfFaceName), L"Tahoma");
    return CreateFontIndirectW(&lf);
}

#define ok_scaled(Value, Ref, Scale, Error) \
    ok(abs((Value) - (Ref) * (Scale)) <= (Error), \
       "height %ld, weight %ld: " #Value " is %ld, expected about %ld\n", \
       Height, Weight, (LONG)(Value), (LONG)((Ref) * (Scale)))

static BOOL Test_Measure(HDC hdc, LONG Height, LONG Weight, BOOL Italic)
{
    static const WCHAR Text[] = L"The quick brown Fox, 0123.";
    const INT Count = _countof(Text) - 1;
    const LONG Scale = Height / REF_HEIGHT;
    HFONT hRef = MakeFont(REF_HEIGHT, Weight, Italic, DEFAULT_QUALITY, 0);
    HFONT hLarge = MakeFont(Height, Weight, Italic, DEFAULT_QUALITY, 0);
    HGDIOBJ hOld;
    TEXTMETRICW tmRef, tm;
    SIZE sizRef, siz;
    INT i, Fit, WidthRef, Width, DxRef[_countof(Text)], Dx[_countof(Text)];
    ABC abcRef, abc;
    BOOL ret, bContinue;

    hOld = SelectObject(hdc, hRef);
    ok_int(GetTextMetricsW(hdc, &tmRef), TRUE);
    SelectObject(hdc, hLarge);
    ok_int(GetTextMetricsW(hdc, &tm), TRUE);
    ok_scaled(tm.tmHeight, tmRef.tmHeight, Scale, 2 * Scale);
    ok_scaled(tm.tmAscent, tmRef.tmAscent, Scale, Scale);
    ok_scaled(tm.tmDescent, tmRef.tmDescent, Scale, Scale);
    ok_scaled(tm.tmAveCharWidth, tmRef.tmAveCharWidth, Scale, Scale);
    ok_scaled(tm.tmMaxCharWidth, tmRef.tmMaxCharWidth, Scale, Scale);
    bContinue = CheckLimits("GetTextMetrics", Height);

    for (i = 0; i < Count && bContinue; i++)
    {
        SelectObject(hdc, hRef);
        ok_int(GetTextExtentPoint32W(hdc, &Text[i], 1, &sizRef), TRUE);
        ok_int(GetCharWidth32W(hdc, Text[i], Text[i], &WidthRef), TRUE);
        ok_int(GetCharABCWidthsW(hdc, Text[i], Text[i], &abcRef), TRUE);
        SelectObject(hdc, hLarge);
        ok_int(GetCharWidth32W(hdc, Text[i], Text[i], &Width), TRUE);
        ok_scaled(Width, WidthRef, Scale, 2 * Scale);
        ok_int(GetCharABCWidthsW(hdc, Text[i], Text[i], &abc), TRUE);
        ok_scaled(abc.abcA, abcRef.abcA, Scale, 2 * Scale);
        ok_scaled((INT)abc.abcB, (INT)abcRef.abcB, Scale, 3 * Scale);
        ok_scaled(abc.abcC, abcRef.abcC, Scale, 2 * Scale);
        ret = GetTextExtentPoint32W(hdc, &Text[i], 1, &siz);
        ok_int(ret, TRUE);
        ok_scaled(siz.cx, sizRef.cx, Scale, 2 * Scale);
        ok_scaled(siz.cy, sizRef.cy, Scale, 2 * Scale);
        bContinue = CheckLimits("GetTextExtentPoint32", Height);
    }

    if (bContinue)
    {
        SelectObject(hdc, hRef);
        ok_int(GetTextExtentExPointW(hdc, Text, Count, 0x7FFFFFFF, &Fit, DxRef, &sizRef), TRUE);
        ok_int(Fit, Count);
        SelectObject(hdc, hLarge);
        ok_int(GetTextExtentExPointW(hdc, Text, Count, 0x7FFFFFFF, &Fit, Dx, &siz), TRUE);
        ok_int(Fit, Count);
        ok_scaled(siz.cx, sizRef.cx, Scale, Count * Scale);
        for (i = 0; i < Count; i++)
            ok_scaled(Dx[i], DxRef[i], Scale, (i + 2) * Scale);
        bContinue = CheckLimits("GetTextExtentExPoint", Height);
    }

    SelectObject(hdc, hOld);
    DeleteObject(hRef);
    DeleteObject(hLarge);
    return bContinue;
}

static HBITMAP MakeDIB(HDC hdc, LONG cx, LONG cy, PULONG *Bits)
{
    BITMAPINFO bmi;

    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = cx;
    bmi.bmiHeader.biHeight = -cy;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    return CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, (PVOID *)Bits, NULL, 0);
}

/* Whether all the pixels are Color */
static BOOL IsUniform(const ULONG *Bits, LONG Pitch, LONG x0, LONG y0, LONG cx, LONG cy, ULONG Color)
{
    LONG x, y;

    for (y = y0; y < y0 + cy; y++)
    {
        for (x = x0; x < x0 + cx; x++)
        {
            if ((Bits[y * Pitch + x] & 0xFFFFFF) != Color)
                return FALSE;
        }
    }
    return TRUE;
}

/*
 * Draw the text in a small bitmap that shows one place of the large text, and
 * compare it with this place of the text in the reference size.
 */
static BOOL
Test_Draw(HDC hdc, LONG Height, LONG Weight, BOOL Italic, BYTE Quality, LONG Escapement, BOOL Transform)
{
    /* R has straight, slanted and curved edges; the lines of a W are longer than 32768 pixels at 64000 */
    const WCHAR *Text = (Height > 40000) ? L"W" : L"R";
    const LONG Scale = Height / REF_HEIGHT;
    const LONG Margin = VIEW / 2 / Scale + 3; /* The view, and some pixels for rounding */
    HFONT hRef = MakeFont(REF_HEIGHT, Weight, Italic,
                          Quality == NONANTIALIASED_QUALITY ? Quality : ANTIALIASED_QUALITY, Escapement);
    HFONT hLarge = MakeFont(Transform ? REF_HEIGHT : Height, Weight, Italic, Quality, Escapement);
    HBITMAP hbmRef, hbmView;
    HGDIOBJ hOldFont, hOldBitmap;
    PULONG RefBits, Bits;
    LONG x, y, OldAlign, Black = 0, White = 0, Wrong = 0;
    XFORM xform = { (FLOAT)Scale, 0, 0, (FLOAT)Scale, 0, 0 }, identity = { 1, 0, 0, 1, 0, 0 };
    BOOL ret, bContinue = TRUE;

    hbmRef = MakeDIB(hdc, REF_CX, REF_CY, &RefBits);
    hbmView = MakeDIB(hdc, VIEW, VIEW, &Bits);
    ok(hbmRef && hbmView, "No bitmaps\n");
    if (!hbmRef || !hbmView)
        return FALSE;

    OldAlign = SetTextAlign(hdc, TA_BASELINE | TA_LEFT);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(0, 0, 0));

    hOldFont = SelectObject(hdc, hRef);
    hOldBitmap = SelectObject(hdc, hbmRef);
    FillMemory(RefBits, REF_CX * REF_CY * sizeof(ULONG), 0xFF);
    ok_int(ExtTextOutW(hdc, ORIGIN, Escapement ? 400 : 500, 0, NULL, Text, 1, NULL), TRUE);
    GdiFlush();

    SelectObject(hdc, hLarge);
    SelectObject(hdc, hbmView);
    for (y = Margin; y < REF_CY - Margin && bContinue; y += 37)
    {
        for (x = Margin; x < REF_CX - Margin && bContinue; x += 37)
        {
            const LONG OriginY = Escapement ? 400 : 500;
            ULONG Color = RefBits[y * REF_CX + x] & 0xFFFFFF;

            /* Skip the places near an edge */
            if (!IsUniform(RefBits, REF_CX, x - Margin, y - Margin, 2 * Margin + 1, 2 * Margin + 1, Color))
                continue;

            FillMemory(Bits, VIEW * VIEW * sizeof(ULONG), 0xFF);
            if (Transform)
            {
                SetGraphicsMode(hdc, GM_ADVANCED);
                xform.eDx = (FLOAT)((ORIGIN - x) * Scale + VIEW / 2);
                xform.eDy = (FLOAT)((OriginY - y) * Scale + VIEW / 2);
                ok_int(SetWorldTransform(hdc, &xform), TRUE);
                ret = ExtTextOutW(hdc, 0, 0, 0, NULL, Text, 1, NULL);
                SetWorldTransform(hdc, &identity);
                SetGraphicsMode(hdc, GM_COMPATIBLE);
            }
            else
            {
                ret = ExtTextOutW(hdc,
                                  (ORIGIN - x) * Scale + VIEW / 2,
                                  (OriginY - y) * Scale + VIEW / 2,
                                  0, NULL, Text, 1, NULL);
            }
            ok_int(ret, TRUE);
            GdiFlush();

            if (Color)
                White++;
            else
                Black++;
            if (!IsUniform(Bits, VIEW, 0, 0, VIEW, VIEW, Color))
                Wrong++;
            bContinue = CheckLimits("ExtTextOut", Height);
        }
    }

    ok(Black >= 5, "height %ld: only %ld places inside of the glyph\n", Height, Black);
    ok(White >= 50, "height %ld: only %ld places outside of the glyph\n", Height, White);
    ok(Wrong == 0, "height %ld, weight %ld, italic %d, quality %d, escapement %ld, transform %d: "
       "%ld of %ld places are wrong\n",
       Height, Weight, Italic, Quality, Escapement, Transform, Wrong, Black + White);

    SetTextAlign(hdc, OldAlign);
    SelectObject(hdc, hOldFont);
    SelectObject(hdc, hOldBitmap);
    DeleteObject(hRef);
    DeleteObject(hLarge);
    DeleteObject(hbmRef);
    DeleteObject(hbmView);
    return bContinue;
}

/* The edges of a glyph are the same whether it is seen at once or in parts */
static BOOL Test_Clip(HDC hdc, BYTE Quality)
{
    const LONG Height = 3000, cx = 2500, cy = 600;
    HFONT hFont = MakeFont(Height, FW_NORMAL, FALSE, Quality, 0);
    HBITMAP hbmFull, hbmPart;
    HGDIOBJ hOldFont, hOldBitmap;
    PULONG FullBits, PartBits;
    LONG x, Diff = 0, i;
    RECT rc;

    hbmFull = MakeDIB(hdc, cx, cy, &FullBits);
    hbmPart = MakeDIB(hdc, cx, cy, &PartBits);
    ok(hbmFull && hbmPart, "No bitmaps\n");
    if (!hbmFull || !hbmPart)
        return FALSE;
    FillMemory(FullBits, cx * cy * sizeof(ULONG), 0xFF);
    FillMemory(PartBits, cx * cy * sizeof(ULONG), 0xFF);

    SetBkMode(hdc, TRANSPARENT);
    hOldFont = SelectObject(hdc, hFont);
    hOldBitmap = SelectObject(hdc, hbmFull);
    ok_int(TextOutW(hdc, 0, -1500, L"S", 1), TRUE);
    SelectObject(hdc, hbmPart);
    for (x = 0; x < cx; x += 501)
    {
        SetRect(&rc, x, 0, min(x + 501, cx), cy);
        IntersectClipRect(hdc, rc.left, rc.top, rc.right, rc.bottom);
        ok_int(TextOutW(hdc, 0, -1500, L"S", 1), TRUE);
        SelectClipRgn(hdc, NULL);
    }
    GdiFlush();

    for (i = 0; i < cx * cy; i++)
        Diff += (FullBits[i] != PartBits[i]);
    /* The monochrome rasterizer rounds a line that it cuts at an edge, which may move some pixels */
    ok(Diff <= (Quality == NONANTIALIASED_QUALITY ? 16 : 0), "quality %d: %ld pixels differ\n", Quality, Diff);
    ok(!IsUniform(FullBits, cx, 0, 0, cx, cy, 0xFFFFFF), "Nothing was drawn\n");

    SelectObject(hdc, hOldFont);
    SelectObject(hdc, hOldBitmap);
    DeleteObject(hFont);
    DeleteObject(hbmFull);
    DeleteObject(hbmPart);
    return CheckLimits("TextOut", Height);
}

/* The size of the bitmap does not fit in 32 bits */
static void Test_GlyphOutline(HDC hdc)
{
    static const MAT2 mat2 = { { 0, 3 }, { 0, 0 }, { 0, 0 }, { 0, 3 } };
    HFONT hFont = MakeFont(40000, FW_NORMAL, FALSE, DEFAULT_QUALITY, 0);
    HGDIOBJ hOld = SelectObject(hdc, hFont);
    GLYPHMETRICS gm;
    DWORD ret;

    ret = GetGlyphOutlineW(hdc, L'W', GGO_GRAY8_BITMAP, &gm, 0, NULL, &mat2);
    ok(ret == GDI_ERROR, "ret is %lu\n", ret);

    SelectObject(hdc, hOld);
    DeleteObject(hFont);
}

static void RunTests(HDC hdc)
{
    static const LONG Heights[] = { 20000, 40000, 64000, 2000 };
    INT i;

    for (i = 0; i < _countof(Heights); i++)
    {
        if (!Test_Measure(hdc, Heights[i], FW_NORMAL, FALSE) ||
            !Test_Measure(hdc, Heights[i], FW_BOLD, TRUE))
        {
            return;
        }
    }
    TraceUsage("measured");

    for (i = 0; i < _countof(Heights); i++)
    {
        if (!Test_Draw(hdc, Heights[i], FW_NORMAL, FALSE, DEFAULT_QUALITY, 0, FALSE) ||
            !Test_Draw(hdc, Heights[i], FW_NORMAL, FALSE, NONANTIALIASED_QUALITY, 0, FALSE) ||
            !Test_Draw(hdc, Heights[i], FW_NORMAL, FALSE, CLEARTYPE_QUALITY, 0, FALSE) ||
            !Test_Draw(hdc, Heights[i], FW_BOLD, TRUE, ANTIALIASED_QUALITY, 0, FALSE) ||
            !Test_Draw(hdc, Heights[i], FW_NORMAL, FALSE, ANTIALIASED_QUALITY, 300, FALSE) ||
            !Test_Draw(hdc, Heights[i], FW_NORMAL, FALSE, ANTIALIASED_QUALITY, 0, TRUE))
        {
            return;
        }
    }

    TraceUsage("drawn");

    if (!Test_Clip(hdc, ANTIALIASED_QUALITY) || !Test_Clip(hdc, NONANTIALIASED_QUALITY))
        return;

    Test_GlyphOutline(hdc);
}

START_TEST(LargeFont)
{
    HDC hdc = CreateCompatibleDC(NULL);

    ok(hdc != NULL, "No DC\n");
    if (!hdc)
        return;

    s_PoolStart = GetPagedPool();
    s_dwStart = GetTickCount();
    RunTests(hdc);
    TraceUsage("done");

    DeleteDC(hdc);
}
