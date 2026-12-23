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
#include <ndk/exfuncs.h>
#include <ndk/rtlfuncs.h>

#define LANGPACK /* for NtGdiGetRealizationInfo */
#include <ntgdi.h>
#include <gditools.h>

/* The top page of the address space is never mapped, on 32 and 64 bit */
#define KERNEL_ADDRESS ((PVOID)(LONG_PTR)-0x1000)

static HDC s_hdc;
static PVOID s_pReserved;   /* no memory */
static PVOID s_pReadOnly;
static PVOID s_pReadWrite;

static ULONG_PTR GetPagedPool(void)
{
    static BYTE Buffer[sizeof(SYSTEM_PERFORMANCE_INFORMATION) + 256];
    NTSTATUS Status;

    Status = NtQuerySystemInformation(SystemPerformanceInformation, Buffer, sizeof(Buffer), NULL);
    ok_ntstatus(Status, STATUS_SUCCESS);
    return (ULONG_PTR)((PSYSTEM_PERFORMANCE_INFORMATION)Buffer)->PagedPoolPages * 4096;
}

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

static BOOL GetFontPath(PUNICODE_STRING NtPath)
{
    WCHAR szPath[MAX_PATH];

    GetWindowsDirectoryW(szPath, _countof(szPath));
    StringCchCatW(szPath, _countof(szPath), L"\\Fonts\\tahoma.ttf");
    return RtlDosPathNameToNtPathName_U(szPath, NtPath, NULL, NULL);
}

static void Test_GetFontResourceInfo_Length(void)
{
    UNICODE_STRING NtPath;
    DWORD Size;

    if (!GetFontPath(&NtPath))
        return;

    Size = 0;
    ok_int(NtGdiGetFontResourceInfoInternalW(NtPath.Buffer, NtPath.Length / sizeof(WCHAR) + 1, 1, 0, &Size, NULL, 0), TRUE);
    ok_long(Size, sizeof(DWORD));

    /* No characters, and as many that the size in bytes overflows */
    Size = 0;
    ok_int(NtGdiGetFontResourceInfoInternalW(NtPath.Buffer, 0, 1, 0, &Size, NULL, 0), FALSE);
    ok_int(NtGdiGetFontResourceInfoInternalW(NtPath.Buffer, 0x80000000, 1, 0, &Size, NULL, 0), FALSE);
    ok_int(NtGdiGetFontResourceInfoInternalW(NtPath.Buffer, 0x80000001, 1, 0, &Size, NULL, 0), FALSE);
    ok_int(NtGdiGetFontResourceInfoInternalW(s_pReserved, 20, 1, 0, &Size, NULL, 0), FALSE);
    ok_int(NtGdiGetFontResourceInfoInternalW(KERNEL_ADDRESS, 20, 1, 0, &Size, NULL, 0), FALSE);
    ok_int(NtGdiGetFontResourceInfoInternalW(NtPath.Buffer, NtPath.Length / sizeof(WCHAR) + 1, 1, 0, KERNEL_ADDRESS, NULL, 0), FALSE);
    RtlFreeUnicodeString(&NtPath);
}

/* The two mappings of the shared user data */
#ifdef _WIN64
#define SHARED_DATA_KERNEL ((PBYTE)0xFFFFF78000000000ULL)
#else
#define SHARED_DATA_KERNEL ((PBYTE)0xFFDF0000)
#endif
#define SHARED_DATA_USER ((PBYTE)0x7FFE0000)
#define SHARED_DATA_OFFSET 0xFF0

static void Test_GetFontResourceInfo_Buffer(void)
{
    volatile DWORD *pUserView = (volatile DWORD *)(SHARED_DATA_USER + SHARED_DATA_OFFSET);
    UNICODE_STRING NtPath;
    DWORD Size, Before;

    if (!GetFontPath(&NtPath))
        return;

    /* The two sizes do not agree, and the pointer is only valid for the smaller one.
     * The end of the shared user data is not used, and visible here. */
    Before = *pUserView;
    Size = sizeof(DWORD);
    NtGdiGetFontResourceInfoInternalW(NtPath.Buffer, NtPath.Length / sizeof(WCHAR) + 1, 1, 0, &Size,
                                      SHARED_DATA_KERNEL + SHARED_DATA_OFFSET, 0);
    ok(*pUserView == Before, "Kernel memory was changed from %lx to %lx\n", Before, *pUserView);
    RtlFreeUnicodeString(&NtPath);
}

static void Test_GetFontResourceInfo_HugeBuffer(void)
{
    UNICODE_STRING NtPath;
    DWORD Size, Data = 0;

    if (!GetFontPath(&NtPath))
        return;

    /* A buffer that no pool can hold */
    Size = 0xFFFFFFF0;
    NtGdiGetFontResourceInfoInternalW(NtPath.Buffer, NtPath.Length / sizeof(WCHAR) + 1, 1, sizeof(Data), &Size, &Data, 0);
    RtlFreeUnicodeString(&NtPath);
}

static DWORD WINAPI CharsetThread(LPVOID lpParameter)
{
    return NtGdiGetTextCharsetInfo(s_hdc, NULL, 0);
}

static void Test_GetTextCharsetInfo(void)
{
    HANDLE hThread;
    DWORD dwExpected, dwRet = ~0;

    dwExpected = NtGdiGetTextCharsetInfo(s_hdc, NULL, 0);
    ok_long(NtGdiGetTextCharsetInfo(s_hdc, KERNEL_ADDRESS, 0), DEFAULT_CHARSET);
    ok_long(NtGdiGetTextCharsetInfo(s_hdc, s_pReserved, 0), DEFAULT_CHARSET);

    /* The DC must not stay locked */
    hThread = CreateThread(NULL, 0, CharsetThread, NULL, 0, NULL);
    ok_long(WaitForSingleObject(hThread, 5000), WAIT_OBJECT_0);
    GetExitCodeThread(hThread, &dwRet);
    ok_long(dwRet, dwExpected);
    CloseHandle(hThread);
}

static void Test_CharWidth_Wrap(void)
{
    INT Widths[60], One, i;
    ABC Abc[40], OneAbc;
    UINT FirstChar = 0xFFFFFFFE, cWrong = 0;

    /* The last character number overflows. The result may not be some old memory. */
    FillMemory(Widths, sizeof(Widths), 0xCD);
    if (NtGdiGetCharWidthW(s_hdc, FirstChar, _countof(Widths), NULL, GCW_NOFLOAT, Widths))
    {
        for (i = 0; i < _countof(Widths); ++i)
        {
            NtGdiGetCharWidthW(s_hdc, FirstChar + i, 1, NULL, GCW_NOFLOAT, &One);
            cWrong += (Widths[i] != One);
        }
    }
    ok(cWrong == 0, "%u widths are wrong\n", cWrong);

    cWrong = 0;
    FillMemory(Abc, sizeof(Abc), 0xCD);
    if (NtGdiGetCharABCWidthsW(s_hdc, FirstChar, _countof(Abc), NULL, GCABCW_NOFLOAT, Abc))
    {
        for (i = 0; i < _countof(Abc); ++i)
        {
            NtGdiGetCharABCWidthsW(s_hdc, FirstChar + i, 1, NULL, GCABCW_NOFLOAT, &OneAbc);
            cWrong += (memcmp(&Abc[i], &OneAbc, sizeof(OneAbc)) != 0);
        }
    }
    ok(cWrong == 0, "%u ABC widths are wrong\n", cWrong);
}

/* A glyph that does not exist ends the measuring. The rest may not be some old memory. */
static void Test_GetTextExtent_BadGlyph(void)
{
    WORD Indices[300];
    INT Widths[_countof(Indices)], i;
    SIZE size;
    UINT cWrong = 0;

    for (i = 0; i < _countof(Indices); ++i)
        Indices[i] = (i < 2) ? 40 : 0xFFFE;
    FillMemory(Widths, sizeof(Widths), 0xCD);
    size.cx = 0;
    if (NtGdiGetTextExtentExW(s_hdc, (PCWCH)Indices, _countof(Indices), 0, NULL, (PULONG)Widths, &size, GTEF_INDICES))
    {
        for (i = 0; i < _countof(Widths); ++i)
            cWrong += (Widths[i] <= 0 || Widths[i] > size.cx);
    }
    ok(cWrong == 0, "%u widths are wrong\n", cWrong);
}

static volatile LONG s_bStop;

static DWORD WINAPI ProtectThread(LPVOID lpParameter)
{
    DWORD dwOld;

    while (!s_bStop)
    {
        VirtualProtect(s_pReadWrite, 4096, PAGE_READONLY, &dwOld);
        VirtualProtect(s_pReadWrite, 4096, PAGE_READWRITE, &dwOld);
    }
    return 0;
}

/* The buffer can become invalid at any time */
static void Test_GetTextFace_Race(void)
{
    HANDLE hThread;
    DWORD dwStart = GetTickCount();
    UINT cGood = 0, cBad = 0;

    s_bStop = FALSE;
    hThread = CreateThread(NULL, 0, ProtectThread, NULL, 0, NULL);
    while (GetTickCount() - dwStart < 2000)
    {
        if (NtGdiGetTextFaceW(s_hdc, 3, s_pReadWrite, FALSE) == 3)
            ++cGood;
        else
            ++cBad;
    }
    s_bStop = TRUE;
    WaitForSingleObject(hThread, INFINITE);
    CloseHandle(hThread);
    trace("%u calls succeeded, %u failed\n", cGood, cBad);
    ok(cGood != 0, "No call succeeded\n");
    ok_long(NtGdiGetTextFaceW(s_hdc, 3, s_pReadWrite, FALSE), 3);
    ok(lstrcmpW(s_pReadWrite, L"Ta") == 0, "Wrong name %S\n", (PWSTR)s_pReadWrite);
}

/* Names that are rejected must not leave memory behind */
static void Test_AddFontResource_Leak(void)
{
    static WCHAR Names[30000];
    ULONG_PTR Start;
    LONG Growth;
    UINT i;

    for (i = 0; i < _countof(Names); ++i)
        Names[i] = L'x';
    NtGdiAddFontResourceW(Names, _countof(Names), 1, 0, 0, NULL);

    Start = GetPagedPool();
    for (i = 0; i < 500; ++i)
    {
        ok_int(NtGdiAddFontResourceW(Names, _countof(Names), 1, 0, 0, NULL), 0);
        ok_int(NtGdiRemoveFontResourceW(Names, _countof(Names), 1, 0, 0, NULL), 0);
    }
    Growth = (LONG)((LONG_PTR)(GetPagedPool() - Start) / 1024);
    ok(Growth < 4096, "Paged pool grew by %ld KB\n", Growth);
}

/* The attributes of a DC are in user memory, so the font in there can be anything */
static void Test_InvalidFont(UINT i)
{
    PDC_ATTR pdcattr = GdiGetHandleUserData(s_hdc);
    PVOID hFontOld;
    WCHAR Face[LF_FACESIZE];
    REALIZATION_INFO ri;
    BYTE Buffer[256];

    ok(pdcattr != NULL, "No DC attributes\n");
    if (!pdcattr)
        return;

    hFontOld = (PVOID)(ULONG_PTR)pdcattr->hlfntNew;
    ok(hFontOld == GetCurrentObject(s_hdc, OBJ_FONT), "Wrong font %p\n", hFontOld);
    pdcattr->hlfntNew = (PVOID)(ULONG_PTR)0x0A0ABEEF;
    if (i == 0)
        ok_int(NtGdiGetTextFaceW(s_hdc, _countof(Face), Face, FALSE), 0);
    if (i == 1)
        ok_int(NtGdiGetRealizationInfo(s_hdc, &ri, NULL), FALSE);
    if (i == 2)
        ok_long(NtGdiGetFontUnicodeRanges(s_hdc, NULL), 0);
    NtGdiGetCharWidthW(s_hdc, L'A', 1, NULL, GCW_NOFLOAT, Buffer);
    NtGdiGetCharABCWidthsW(s_hdc, L'A', 1, NULL, GCABCW_NOFLOAT, Buffer);
    NtGdiGetFontData(s_hdc, 0, 0, NULL, 0);
    NtGdiGetTextCharsetInfo(s_hdc, NULL, 0);
    NtGdiGetTextExtent(s_hdc, L"A", 1, (PSIZE)Buffer, 0);
    NtGdiGetGlyphIndicesW(s_hdc, L"A", 1, (PWORD)Buffer, 0);
    NtGdiGetKerningPairs(s_hdc, 0, NULL);
    NtGdiGetOutlineTextMetricsInternalW(s_hdc, 0, NULL, NULL);
    NtGdiGetTextMetricsW(s_hdc, (PTMW_INTERNAL)Buffer, sizeof(TEXTMETRICW));
    NtGdiExtTextOutW(s_hdc, 0, 0, 0, NULL, L"A", 1, NULL, 0);
    pdcattr->hlfntNew = hFontOld;
}

static void Test_InvalidFont_Face(void) { Test_InvalidFont(0); }
static void Test_InvalidFont_Realization(void) { Test_InvalidFont(1); }
static void Test_InvalidFont_Ranges(void) { Test_InvalidFont(2); }

START_TEST(NtGdiFontProbe)
{
    static void (* const s_Tests[])(void) =
    {
        Test_GetGlyphOutline, /* 1 */
        Test_GetFontData,
        Test_GetFontResourceInfo_Length,
        Test_GetFontResourceInfo_Buffer,
        Test_GetFontResourceInfo_HugeBuffer,
        Test_GetTextCharsetInfo, /* 6 */
        Test_CharWidth_Wrap,
        Test_GetTextFace_Race,
        Test_AddFontResource_Leak,
        Test_InvalidFont_Face,
        Test_InvalidFont_Realization, /* 11 */
        Test_InvalidFont_Ranges,
        Test_GetTextExtent_BadGlyph,
    };
    HFONT hFont;
    HGDIOBJ hFontOld;
    char **argv;
    UINT i, Only = 0;

    if (winetest_get_mainargs(&argv) >= 3)
        Only = atoi(argv[2]);

    s_pReserved = VirtualAlloc(NULL, 65536, MEM_RESERVE, PAGE_NOACCESS);
    s_pReadOnly = VirtualAlloc(NULL, 4096, MEM_COMMIT, PAGE_READONLY);
    s_pReadWrite = VirtualAlloc(NULL, 4096, MEM_COMMIT, PAGE_READWRITE);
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
    VirtualFree(s_pReadWrite, 0, MEM_RELEASE);
    VirtualFree(s_pReadOnly, 0, MEM_RELEASE);
    VirtualFree(s_pReserved, 0, MEM_RELEASE);
}
