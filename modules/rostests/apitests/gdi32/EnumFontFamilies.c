/*
 * PROJECT:         ReactOS API tests
 * LICENSE:         LGPLv2.1+ - See COPYING.LIB in the top level directory
 * PURPOSE:         Test for EnumFontFamilies[Ex]
 * PROGRAMMERS:     Thomas Faber <thomas.faber@reactos.org>
 */

#include "precomp.h"

static BYTE ContextContinue;
static BYTE ContextStop;

static int EnumProcCalls;
static ENUMLOGFONTA LastFontA;
static ENUMLOGFONTW LastFontW;

typedef int WRAP_ENUM_FONT_FAMILIES(_In_ HDC, _In_ PCWSTR, _In_ PVOID, _In_ LPARAM);
typedef WRAP_ENUM_FONT_FAMILIES *PWRAP_ENUM_FONT_FAMILIES;

static
int
WrapEnumFontFamiliesA(
    _In_ HDC hdc,
    _In_ PCWSTR Family,
    _In_ PVOID EnumProc,
    _In_ LPARAM lParam)
{
    char FamilyA[100];
    WideCharToMultiByte(CP_ACP, 0, Family, -1, FamilyA, sizeof(FamilyA), NULL, NULL);
    return EnumFontFamiliesA(hdc, FamilyA, EnumProc, lParam);
}

static
int
WrapEnumFontFamiliesW(
    _In_ HDC hdc,
    _In_ PCWSTR Family,
    _In_ PVOID EnumProc,
    _In_ LPARAM lParam)
{
    return EnumFontFamiliesW(hdc, Family, EnumProc, lParam);
}

static
int
WrapEnumFontFamiliesExA(
    _In_ HDC hdc,
    _In_ PCWSTR Family,
    _In_ PVOID EnumProc,
    _In_ LPARAM lParam)
{
    LOGFONTA lf;

    ZeroMemory(&lf, sizeof(lf));
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfPitchAndFamily = 0;
    WideCharToMultiByte(CP_ACP, 0, Family, -1, lf.lfFaceName, sizeof(lf.lfFaceName), NULL, NULL);
    return EnumFontFamiliesExA(hdc, &lf, EnumProc, lParam, 0);
}

static
int
WrapEnumFontFamiliesExW(
    _In_ HDC hdc,
    _In_ PCWSTR Family,
    _In_ PVOID EnumProc,
    _In_ LPARAM lParam)
{
    LOGFONTW lf;

    ZeroMemory(&lf, sizeof(lf));
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfPitchAndFamily = 0;
    StringCbCopyW(lf.lfFaceName, sizeof(lf.lfFaceName), Family);
    return EnumFontFamiliesExW(hdc, &lf, EnumProc, lParam, 0);
}

static
int
CALLBACK
EnumProcA(
    _In_ const LOGFONTA *elf,
    _In_ const TEXTMETRICA *ntm,
    _In_ DWORD FontType,
    _In_ LPARAM lParam)
{
    EnumProcCalls++;

    ok(lParam == (LPARAM)&ContextContinue ||
       lParam == (LPARAM)&ContextStop,
       "Context is %p, expected %p or %p\n",
       (PVOID)lParam, &ContextContinue, &ContextStop);

    LastFontA = *(ENUMLOGFONTA *)elf;
    return lParam == (LPARAM)&ContextContinue ? 7 : 0;
}

static
int
CALLBACK
EnumProcW(
    _In_ const LOGFONTW *elf,
    _In_ const TEXTMETRICW *ntm,
    _In_ DWORD FontType,
    _In_ LPARAM lParam)
{
    EnumProcCalls++;

    ok(lParam == (LPARAM)&ContextContinue ||
       lParam == (LPARAM)&ContextStop,
       "Context is %p, expected %p or %p\n",
       (PVOID)lParam, &ContextContinue, &ContextStop);

    LastFontW = *(ENUMLOGFONTW *)elf;
    return lParam == (LPARAM)&ContextContinue ? 7 : 0;
}

static
void
TestEnumFontFamilies(
    _In_ HDC hdc,
    _In_ PCWSTR FontName,
    _In_ BOOLEAN ExpectToFind)
{
    const struct
    {
        PWRAP_ENUM_FONT_FAMILIES Wrapper;
        PCSTR Name;
        BOOLEAN Wide;
    } *fun, functions[] =
    {
        { WrapEnumFontFamiliesA,    "EnumFontFamiliesA",    FALSE },
        { WrapEnumFontFamiliesW,    "EnumFontFamiliesW",    TRUE },
        { WrapEnumFontFamiliesExA,  "EnumFontFamiliesExA",  FALSE },
        { WrapEnumFontFamiliesExW,  "EnumFontFamiliesExW",  TRUE },
    };
    const struct
    {
        PVOID Context;
        PCSTR Description;
    } *ctx, contexts[] =
    {
        { &ContextContinue, "Continue" },
        { &ContextStop,     "Stop" },
    };
    int ret;
    DWORD error;
    unsigned iFunction;
    unsigned iContext;

    for (iContext = 0; iContext < _countof(contexts); iContext++)
    {
        ctx = &contexts[iContext];
        for (iFunction = 0; iFunction < _countof(functions); iFunction++)
        {
            fun = &functions[iFunction];
            EnumProcCalls = 0;
            SetLastError(0xdeadbeef);
            ret = fun->Wrapper(hdc,
                               FontName,
                               fun->Wide ? (PVOID)EnumProcW : (PVOID)EnumProcA,
                               (LPARAM)ctx->Context);
            error = GetLastError();
            ok(error == 0xdeadbeef, "[%s, %s, '%ls'] error is %lu\n", fun->Name, ctx->Description, FontName, error);
            if (ExpectToFind)
            {
                if (ctx->Context == &ContextContinue)
                {
                    ok(ret == 7, "[%s, %s, '%ls'] ret is %d, expected 7\n", fun->Name, ctx->Description, FontName, ret);
                    ok(EnumProcCalls >= 1, "[%s, %s, '%ls'] EnumProcCalls is %d\n", fun->Name, ctx->Description, FontName, EnumProcCalls);
                }
                else
                {
                    ok(ret == 0, "[%s, %s, '%ls'] ret is %d, expected 0\n", fun->Name, ctx->Description, FontName, ret);
                    ok(EnumProcCalls == 1, "[%s, %s, '%ls'] EnumProcCalls is %d\n", fun->Name, ctx->Description, FontName, EnumProcCalls);
                }
            }
            else
            {
                ok(ret == 1, "[%s, %s, '%ls'] ret is %d, expected 1\n", fun->Name, ctx->Description, FontName, ret);
                ok(EnumProcCalls == 0, "[%s, %s, '%ls'] EnumProcCalls is %d\n", fun->Name, ctx->Description, FontName, EnumProcCalls);
            }
        }
    }
}

typedef struct
{
    WCHAR Face[LF_FACESIZE];
    WCHAR Script[LF_FACESIZE];
    BYTE CharSet;
    DWORD Type;
} FOUND_FONT;

typedef struct
{
    ULONG Count, Max;
    FOUND_FONT *Fonts;
} FOUND_FONTS;

static
int
CALLBACK
CollectProc(
    _In_ const LOGFONTW *elf,
    _In_ const TEXTMETRICW *ntm,
    _In_ DWORD FontType,
    _In_ LPARAM lParam)
{
    const ENUMLOGFONTEXW *Font = (const ENUMLOGFONTEXW *)elf;
    FOUND_FONTS *Found = (FOUND_FONTS *)lParam;

    if (Found->Count < Found->Max)
    {
        StringCbCopyW(Found->Fonts[Found->Count].Face, sizeof(Found->Fonts[0].Face), elf->lfFaceName);
        StringCbCopyW(Found->Fonts[Found->Count].Script, sizeof(Found->Fonts[0].Script), Font->elfScript);
        Found->Fonts[Found->Count].CharSet = elf->lfCharSet;
        Found->Fonts[Found->Count].Type = FontType;
    }
    Found->Count++;
    return 1;
}

static
BOOL
CollectFonts(
    _In_ HDC hdc,
    _In_ BYTE CharSet,
    _Out_ FOUND_FONTS *Found)
{
    LOGFONTW lf;

    ZeroMemory(&lf, sizeof(lf));
    lf.lfCharSet = CharSet;
    Found->Count = 0;
    Found->Max = 5000;
    Found->Fonts = malloc(Found->Max * sizeof(*Found->Fonts));
    if (!Found->Fonts)
        return FALSE;
    EnumFontFamiliesExW(hdc, &lf, (FONTENUMPROCW)CollectProc, (LPARAM)Found, 0);
    ok(Found->Count <= Found->Max, "%lu fonts\n", Found->Count);
    Found->Count = min(Found->Count, Found->Max);
    return TRUE;
}

/* The fonts of one character set are those that the list of all fonts has with it */
static
void
TestCharSets(
    _In_ HDC hdc)
{
    FOUND_FONTS All, One;
    BOOL Seen[256] = { FALSE };
    ULONG i, j, Pairs = 0;
    BYTE CharSet;

    if (!CollectFonts(hdc, DEFAULT_CHARSET, &All))
    {
        skip("No memory\n");
        return;
    }
    ok(All.Count != 0, "No fonts\n");

    for (i = 0; i < All.Count; i++)
    {
        /* Each character set of a font has its own script */
        for (j = 0; j < i; j++)
        {
            if (!(All.Fonts[i].Type & All.Fonts[j].Type & TRUETYPE_FONTTYPE) ||
                All.Fonts[i].CharSet == All.Fonts[j].CharSet ||
                _wcsicmp(All.Fonts[i].Face, All.Fonts[j].Face) != 0)
            {
                continue;
            }
            Pairs++;
            ok(wcscmp(All.Fonts[i].Script, All.Fonts[j].Script) != 0,
               "'%ls': character sets %u and %u are both '%ls'\n", All.Fonts[i].Face,
               All.Fonts[i].CharSet, All.Fonts[j].CharSet, All.Fonts[i].Script);
        }

        CharSet = All.Fonts[i].CharSet;
        if (CharSet == DEFAULT_CHARSET || Seen[CharSet])
            continue;
        Seen[CharSet] = TRUE;
        if (!CollectFonts(hdc, CharSet, &One))
            break;
        for (j = 0; j < One.Count; j++)
        {
            ok(One.Fonts[j].CharSet == CharSet, "'%ls' has character set %u, expected %u\n",
               One.Fonts[j].Face, One.Fonts[j].CharSet, CharSet);
        }
        for (j = i; j < All.Count; j++)
        {
            ULONG k;

            if (All.Fonts[j].CharSet != CharSet)
                continue;
            for (k = 0; k < One.Count; k++)
            {
                if (_wcsicmp(One.Fonts[k].Face, All.Fonts[j].Face) == 0)
                    break;
            }
            ok(k < One.Count, "'%ls' is missing for character set %u\n", All.Fonts[j].Face, CharSet);
        }
        free(One.Fonts);
    }
    trace("%lu fonts, %lu pairs of character sets\n", All.Count, Pairs);
    free(All.Fonts);
}

START_TEST(EnumFontFamilies)
{
    HDC hdc;

    hdc = CreateCompatibleDC(NULL);
    if (!hdc)
    {
        skip("No DC\n");
        return;
    }

    TestEnumFontFamilies(hdc, L"ThisFontDoesNotExist", FALSE);
    /* Basic fonts that should be installed */
    TestEnumFontFamilies(hdc, L"MS Sans Serif", TRUE);
    TestEnumFontFamilies(hdc, L"Tahoma", TRUE);
    TestEnumFontFamilies(hdc, L"System", TRUE);
    /* Show case insensitivity */
    TestEnumFontFamilies(hdc, L"tahOmA", TRUE);
    /* Special fonts that we have a hack for in win32k ;) */
    TestEnumFontFamilies(hdc, L"Marlett", TRUE);
    TestEnumFontFamilies(hdc, L"Symbol", TRUE);
    TestEnumFontFamilies(hdc, L"VGA", FALSE);

    TestCharSets(hdc);

    DeleteDC(hdc);
}

