/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the pointers and sizes passed to GDI system calls
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * None of these calls may stop the system or access memory that the caller
 * did not pass. A number can be given on the command line to run only one of
 * the subtests. NtGdiFontProbe does the same for the font functions.
 */

#include "precomp.h"
#include <prntfont.h>
#include <ndk/exfuncs.h>
#include <d3dkmthk.h>
#include <ntgdi.h>

/* The top page of the address space is never mapped, on 32 and 64 bit */
#define KERNEL_ADDRESS ((PVOID)(LONG_PTR)-0x1000)

static HDC s_hdc;
static HBITMAP s_hbm;
static PVOID s_pReserved;   /* no memory */
static PBYTE s_pPages;      /* two pages, there is no memory after them */
#define PAGES_SIZE (2 * 4096)

static DWORD GetHandleCount(void)
{
    return GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
}

static void InitBitmapInfo(PVOID pbmi, LONG Width, LONG Height, WORD BitCount)
{
    BITMAPINFOHEADER *pbmih = pbmi;

    ZeroMemory(pbmih, sizeof(*pbmih));
    pbmih->biSize = sizeof(*pbmih);
    pbmih->biWidth = Width;
    pbmih->biHeight = Height;
    pbmih->biPlanes = 1;
    pbmih->biBitCount = BitCount;
}

static void Test_CreateDIBitmap(void)
{
    BYTE Buffer[sizeof(BITMAPINFOHEADER) + 256 * sizeof(RGBQUAD)];
    PBYTE pShort = s_pPages + PAGES_SIZE - 8;
    HBITMAP hbm;

    InitBitmapInfo(Buffer, 10, 10, 24);
    hbm = NtGdiCreateDIBitmapInternal(s_hdc, 10, 10, CBM_CREATDIB, NULL, (PBITMAPINFO)Buffer,
                                      DIB_RGB_COLORS, sizeof(BITMAPINFOHEADER), 0, 0, NULL);
    ok(hbm != NULL, "No bitmap\n");
    DeleteObject(hbm);

    /* The size is too small for the header */
    hbm = NtGdiCreateDIBitmapInternal(s_hdc, 10, 10, CBM_CREATDIB, NULL, s_pReserved, DIB_RGB_COLORS, 0, 0, 0, NULL);
    ok(hbm == NULL, "hbm is %p\n", hbm);
    hbm = NtGdiCreateDIBitmapInternal(s_hdc, 10, 10, CBM_CREATDIB, NULL, KERNEL_ADDRESS, DIB_RGB_COLORS, 0, 0, 0, NULL);
    ok(hbm == NULL, "hbm is %p\n", hbm);
    CopyMemory(pShort, Buffer, 8);
    hbm = NtGdiCreateDIBitmapInternal(s_hdc, 10, 10, CBM_CREATDIB, NULL, (PBITMAPINFO)pShort, DIB_RGB_COLORS, 8, 0, 0, NULL);
    ok(hbm == NULL, "hbm is %p\n", hbm);

    hbm = NtGdiCreateDIBitmapInternal(s_hdc, 10, 10, CBM_CREATDIB, NULL, s_pReserved, DIB_RGB_COLORS,
                                      sizeof(BITMAPINFOHEADER), 0, 0, NULL);
    ok(hbm == NULL, "hbm is %p\n", hbm);
}

static void Test_CreateDIBSection(void)
{
    BYTE Buffer[sizeof(BITMAPINFOHEADER) + 256 * sizeof(RGBQUAD)];
    DWORD Before = GetHandleCount(), After;
    PVOID pvBits = NULL;
    HBITMAP hbm;

    InitBitmapInfo(Buffer, 10, 10, 24);
    hbm = NtGdiCreateDIBSection(s_hdc, NULL, 0, (PBITMAPINFO)Buffer, DIB_RGB_COLORS, sizeof(BITMAPINFOHEADER), 0, 0, &pvBits);
    ok(hbm != NULL && pvBits != NULL, "hbm is %p, pvBits is %p\n", hbm, pvBits);
    DeleteObject(hbm);

    hbm = NtGdiCreateDIBSection(s_hdc, NULL, 0, (PBITMAPINFO)Buffer, DIB_RGB_COLORS, sizeof(BITMAPINFOHEADER), 0, 0, s_pReserved);
    ok(hbm == NULL, "hbm is %p\n", hbm);
    hbm = NtGdiCreateDIBSection(s_hdc, NULL, 0, (PBITMAPINFO)Buffer, DIB_RGB_COLORS, sizeof(BITMAPINFOHEADER), 0, 0, KERNEL_ADDRESS);
    ok(hbm == NULL, "hbm is %p\n", hbm);
    hbm = NtGdiCreateDIBSection(s_hdc, NULL, 0, s_pReserved, DIB_RGB_COLORS, sizeof(BITMAPINFOHEADER), 0, 0, &pvBits);
    ok(hbm == NULL, "hbm is %p\n", hbm);

    After = GetHandleCount();
    ok(After == Before, "There were %lu objects, now %lu\n", Before, After);
}

static void Test_SetDIBitsToDevice(void)
{
    BYTE Buffer[sizeof(BITMAPINFOHEADER) + 256 * sizeof(RGBQUAD)];
    static DWORD Bits[100 * 100];

    InitBitmapInfo(Buffer, 100, 100, 32);
    FillMemory(Bits, sizeof(Bits), 0x55);
    ok_int(NtGdiSetDIBitsToDeviceInternal(s_hdc, 0, 0, 100, 100, 0, 0, 0, 100, (PBYTE)Bits, (PBITMAPINFO)Buffer,
                                          DIB_RGB_COLORS, sizeof(Bits), sizeof(BITMAPINFOHEADER), TRUE, NULL), 100);
    ok_long(GetPixel(s_hdc, 99, 99), 0x555555);

    /* The bits end long before the last line */
    ok_int(NtGdiSetDIBitsToDeviceInternal(s_hdc, 0, 0, 100, 100, 0, 0, 0, 100, s_pPages + PAGES_SIZE - 16, (PBITMAPINFO)Buffer,
                                          DIB_RGB_COLORS, 16, sizeof(BITMAPINFOHEADER), TRUE, NULL), 0);
    ok_int(NtGdiSetDIBitsToDeviceInternal(s_hdc, 0, 0, 100, 100, 0, 0, 0, 100, s_pReserved, (PBITMAPINFO)Buffer,
                                          DIB_RGB_COLORS, sizeof(Bits), sizeof(BITMAPINFOHEADER), TRUE, NULL), 0);
    ok_int(NtGdiSetDIBitsToDeviceInternal(s_hdc, 0, 0, 100, 100, 0, 0, 0, 100, s_pReserved, (PBITMAPINFO)Buffer,
                                          DIB_RGB_COLORS, 0, sizeof(BITMAPINFOHEADER), TRUE, NULL), 0);
    ok_int(NtGdiSetDIBitsToDeviceInternal(s_hdc, 0, 0, 100, 100, 0, 0, 0, 100, (PBYTE)Bits, (PBITMAPINFO)Buffer,
                                          DIB_RGB_COLORS, sizeof(Bits), 4, TRUE, NULL), 0);
}

static void Test_GetDIBits_Bits(void)
{
    BYTE Buffer[sizeof(BITMAPINFOHEADER) + 256 * sizeof(RGBQUAD)];
    static BYTE Bits[100 * 300];
    PBYTE pGuard = Bits + 16;

    InitBitmapInfo(Buffer, 100, 100, 24);
    ok_int(NtGdiGetDIBitsInternal(s_hdc, s_hbm, 0, 100, Bits, (PBITMAPINFO)Buffer, DIB_RGB_COLORS, sizeof(Bits), sizeof(Buffer)), 100);

    /* The buffer is too small, with and without memory after it */
    FillMemory(Bits, sizeof(Bits), 0xAB);
    ok_int(NtGdiGetDIBitsInternal(s_hdc, s_hbm, 0, 100, Bits, (PBITMAPINFO)Buffer, DIB_RGB_COLORS, 16, sizeof(Buffer)), 0);
    ok(pGuard[0] == 0xAB && pGuard[1000] == 0xAB, "The memory after the buffer was changed\n");
    ok_int(NtGdiGetDIBitsInternal(s_hdc, s_hbm, 0, 100, s_pPages + PAGES_SIZE - 16, (PBITMAPINFO)Buffer,
                                  DIB_RGB_COLORS, 16, sizeof(Buffer)), 0);
}

static void Test_GetDIBits_Header(void)
{
    static BYTE Buffer[8192];
    PBITMAPINFO pbmi = (PBITMAPINFO)Buffer;
    HBITMAP hbm;
    UINT i;

    /* The color table follows a header of any size */
    hbm = CreateBitmap(10, 10, 1, 1, NULL);
    for (i = 0; i < 2000; ++i)
    {
        InitBitmapInfo(Buffer, 10, 10, 8);
        pbmi->bmiHeader.biSize = sizeof(BITMAPV5HEADER) + 256 * sizeof(RGBQUAD);
        NtGdiGetDIBitsInternal(s_hdc, hbm, 0, 10, NULL, pbmi, DIB_RGB_COLORS, 0, sizeof(Buffer));
    }
    DeleteObject(hbm);
    ok(TRUE, "\n");
}

static void Test_BitmapSize(void)
{
    HBITMAP hbm;

    /* The number of bytes does not fit into 32 bits */
    hbm = NtGdiCreateCompatibleBitmap(s_hdc, 65536, 65537);
    ok(hbm == NULL, "hbm is %p\n", hbm);
    DeleteObject(hbm);
    hbm = NtGdiCreateBitmap(1, 0x40000001, 1, 1, NULL);
    ok(hbm == NULL, "hbm is %p\n", hbm);
    DeleteObject(hbm);
}

static void Test_StretchDIBits(void)
{
    BYTE Buffer[sizeof(BITMAPINFOHEADER) + 256 * sizeof(RGBQUAD)];
    DWORD Bits[16] = { 0 };
    DWORD Before, After;
    UINT i;

    /* One line of this width would have 4 bytes in 32 bits */
    InitBitmapInfo(Buffer, 0x40000001, 1, 32);
    NtGdiStretchDIBitsInternal(s_hdc, 0, 0, 50, 50, 0x3F000000, 0, 10, 1, (PBYTE)Bits, (PBITMAPINFO)Buffer,
                               DIB_RGB_COLORS, SRCPAINT, sizeof(BITMAPINFOHEADER), sizeof(Bits), NULL);

    /* No bitmap of this size can be created */
    Before = GetHandleCount();
    for (i = 0; i < 20; ++i)
    {
        InitBitmapInfo(Buffer, 0x7FFFFFFF, 0x7FFFFFFF, 32);
        NtGdiStretchDIBitsInternal(s_hdc, 0, 0, 50, 50, 0, 0, 10, 1, (PBYTE)Bits, (PBITMAPINFO)Buffer,
                                   DIB_RGB_COLORS, SRCCOPY, sizeof(BITMAPINFOHEADER), sizeof(Bits), NULL);
    }
    After = GetHandleCount();
    ok(After == Before, "There were %lu objects, now %lu\n", Before, After);
}

static void Test_TransformPoints(void)
{
    POINT In[64], Out[64];
    POINT ptOld;

    ZeroMemory(In, sizeof(In));
    SetViewportOrgEx(s_hdc, 3, 4, &ptOld);
    ok_int(NtGdiTransformPoints(s_hdc, In, Out, 1, GdiLpToDp), TRUE);
    ok_long(Out[0].x, 3);
    ok_long(Out[0].y, 4);

    /* On 32 bits, the points would have 8 bytes */
    ok_int(NtGdiTransformPoints(s_hdc, In, Out, 0x20000001, GdiLpToDp), FALSE);
    ok_int(NtGdiTransformPoints(s_hdc, s_pReserved, Out, 1, GdiLpToDp), FALSE);
    ok_int(NtGdiTransformPoints(s_hdc, In, s_pReserved, 1, GdiLpToDp), FALSE);
    SetViewportOrgEx(s_hdc, ptOld.x, ptOld.y, NULL);
}

static void Test_PolyPolyDraw(void)
{
    const ULONG Count = 65537, Points = 65536;
    PPOINT ppt;
    PULONG pCounts;
    ULONG i;

    /* The sum of the counts has 33 bits, and the lower ones are enough for each of them */
    ppt = VirtualAlloc(NULL, Count * sizeof(POINT), MEM_COMMIT, PAGE_READWRITE);
    pCounts = VirtualAlloc(NULL, Count * sizeof(ULONG), MEM_COMMIT, PAGE_READWRITE);
    if (!ppt || !pCounts)
    {
        skip("No memory\n");
        return;
    }
    for (i = 0; i < Count; ++i)
        pCounts[i] = Points;
    ok_int(NtGdiPolyPolyDraw(s_hdc, ppt, pCounts, Count, GdiPolyPolygon), FALSE);
    VirtualFree(ppt, 0, MEM_RELEASE);
    VirtualFree(pCounts, 0, MEM_RELEASE);
}

static void Test_GradientFill(void)
{
    TRIVERTEX Vertex[4] = { { 0, 0 }, { 50, 50 } };
    GRADIENT_RECT Rect[4] = { { 0, 1 } };

    ok_int(NtGdiGradientFill(s_hdc, Vertex, 2, Rect, 1, GRADIENT_FILL_RECT_H), TRUE);

    /* On 32 bits, the vertices would have 16 bytes, and the rectangles 8 */
    ok_int(NtGdiGradientFill(s_hdc, Vertex, 0x10000001, Rect, 1, GRADIENT_FILL_RECT_H), FALSE);
    ok_int(NtGdiGradientFill(s_hdc, Vertex, 2, Rect, 0x20000001, GRADIENT_FILL_RECT_H), FALSE);
}

static void Test_CreateServerMetaFile(void)
{
    DWORD Data[4] = { 1, 2, 3, 4 }, Copy[4] = { 0 }, Type, mm, x, y;
    HANDLE hmf;

    hmf = NtGdiCreateServerMetaFile(GDITAG_TYPE_MFP, sizeof(Data), (PBYTE)Data, 5, 6, 7);
    ok(hmf != NULL, "No metafile\n");
    ok_long(NtGdiGetServerMetaFileBits(hmf, sizeof(Copy), (PBYTE)Copy, &Type, &mm, &x, &y), sizeof(Copy));
    ok(memcmp(Data, Copy, sizeof(Data)) == 0, "The data differs\n");
    ok_long(Type, GDITAG_TYPE_MFP);

    /* There is no room for the header in 32 bits */
    hmf = NtGdiCreateServerMetaFile(GDITAG_TYPE_MFP, 0xFFFFFFF0, s_pPages, 5, 6, 7);
    ok(hmf == NULL, "hmf is %p\n", hmf);
    hmf = NtGdiCreateServerMetaFile(GDITAG_TYPE_MFP, 100, s_pReserved, 5, 6, 7);
    ok(hmf == NULL, "hmf is %p\n", hmf);
}

static void Test_ExtCreateRegion(void)
{
    struct { RGNDATAHEADER rdh; RECT rc[2]; } Data;
    XFORM xform = { 1, 0, 0, 1, 10, 20 };
    HRGN hrgn;
    RECT rc;

    ZeroMemory(&Data, sizeof(Data));
    Data.rdh.dwSize = sizeof(Data.rdh);
    Data.rdh.iType = RDH_RECTANGLES;
    Data.rdh.nCount = 1;
    SetRect(&Data.rc[0], 1, 2, 3, 4);
    hrgn = NtGdiExtCreateRegion(NULL, sizeof(Data), (LPRGNDATA)&Data);
    ok(hrgn != NULL, "No region\n");
    ok_int(GetRgnBox(hrgn, &rc), SIMPLEREGION);
    ok_int(rc.right, 3);
    DeleteObject(hrgn);
    hrgn = NtGdiExtCreateRegion(&xform, sizeof(Data), (LPRGNDATA)&Data);
    ok(hrgn != NULL, "No region\n");
    DeleteObject(hrgn);

    hrgn = NtGdiExtCreateRegion(s_pReserved, sizeof(Data), (LPRGNDATA)&Data);
    ok(hrgn == NULL, "hrgn is %p\n", hrgn);
    hrgn = NtGdiExtCreateRegion(KERNEL_ADDRESS, sizeof(Data), (LPRGNDATA)&Data);
    ok(hrgn == NULL, "hrgn is %p\n", hrgn);

    /* On 32 bits, the rectangles would have no bytes */
    Data.rdh.nCount = 0x10000000;
    hrgn = NtGdiExtCreateRegion(NULL, sizeof(Data), (LPRGNDATA)&Data);
    ok(hrgn == NULL, "hrgn is %p\n", hrgn);
}

static DWORD WINAPI SaveDCThread(PVOID pvParam)
{
    INT Level = SaveDC(pvParam);

    return Level && RestoreDC(pvParam, Level);
}

static void Test_SetColorSpace(void)
{
    LOGCOLORSPACEEXW lcs;
    HCOLORSPACE hcs;
    HANDLE hThread;
    DWORD Result = 0;
    UINT i;

    /* The DC must not stay locked by this thread */
    ok_int(NtGdiSetColorSpace(s_hdc, (HCOLORSPACE)s_hbm), FALSE);
    hThread = CreateThread(NULL, 0, SaveDCThread, s_hdc, 0, NULL);
    ok_long(WaitForSingleObject(hThread, 5000), WAIT_OBJECT_0);
    GetExitCodeThread(hThread, &Result);
    ok_long(Result, TRUE);
    CloseHandle(hThread);

    /* The DC keeps a deleted color space until it gets another one */
    ZeroMemory(&lcs, sizeof(lcs));
    lcs.lcsColorSpace.lcsSignature = LCS_SIGNATURE;
    lcs.lcsColorSpace.lcsVersion = 0x400;
    lcs.lcsColorSpace.lcsSize = sizeof(LOGCOLORSPACEW);
    lcs.lcsColorSpace.lcsCSType = LCS_CALIBRATED_RGB;
    for (i = 0; i < 20; ++i)
    {
        hcs = NtGdiCreateColorSpace(&lcs);
        ok(hcs != NULL, "No color space\n");
        ok_int(NtGdiSetColorSpace(s_hdc, hcs), TRUE);
        if (i & 1)
        {
            ok_int(SaveDC(s_hdc), 1);
            ok_int(RestoreDC(s_hdc, 1), TRUE);
        }
        NtGdiDeleteColorSpace(hcs);
    }
    ok_int(NtGdiSetColorSpace(s_hdc, GetStockObject(20)), TRUE);
}

static void Test_SetBitmapBits(void)
{
    HBITMAP hbm;
    PDWORD pdw;
    DWORD Copy[4] = { 0 }, OldProtect;

    pdw = VirtualAlloc(NULL, 4096, MEM_COMMIT, PAGE_READWRITE);
    pdw[0] = 0x112233;
    pdw[3] = 0x445566;
    VirtualProtect(pdw, 4096, PAGE_READONLY, &OldProtect);

    /* The bits are only read */
    hbm = CreateBitmap(2, 2, 1, 32, NULL);
    ok_long(NtGdiSetBitmapBits(hbm, 16, (PBYTE)pdw), 16);
    ok_long(NtGdiGetBitmapBits(hbm, 16, (PBYTE)Copy), 16);
    ok_long(Copy[0], 0x112233);
    ok_long(Copy[3], 0x445566);
    ok_long(NtGdiSetBitmapBits(hbm, 16, s_pReserved), 0);
    ok_long(NtGdiSetBitmapBits(hbm, 16, KERNEL_ADDRESS), 0);
    DeleteObject(hbm);
    VirtualFree(pdw, 0, MEM_RELEASE);
}

static void Test_FlushUserBatch(void)
{
    PTEB pTeb = NtCurrentTeb();
    PGDIBSPPATBLT pEntry = (PGDIBSPPATBLT)&pTeb->GdiTebBatch.Buffer[0];

    /* The rectangles go on far behind the entry, the buffer and the TEB */
    GdiFlush();
    ZeroMemory(pEntry, sizeof(*pEntry));
    pEntry->gbHdr.Cmd = GdiBCPolyPatBlt;
    pEntry->gbHdr.Size = sizeof(*pEntry);
    pEntry->rop4 = PATCOPY;
    pEntry->Count = 0x100000;
    pTeb->GdiTebBatch.HDC = s_hdc;
    pTeb->GdiTebBatch.Offset = sizeof(*pEntry);
    pTeb->GdiBatchCount = 1;
    NtGdiFlush();
    ok_long(pTeb->GdiBatchCount, 0);
    ok_long(pTeb->GdiTebBatch.Offset, 0);
    ok(pTeb->GdiTebBatch.HDC == NULL, "HDC is %p\n", pTeb->GdiTebBatch.HDC);
}

static void Test_OpenDC(void)
{
    UNICODE_STRING Device = RTL_CONSTANT_STRING(L"DISPLAY");
    static DEVMODEW dm;
    UINT i;
    HDC hdc;

    /* The size fields are written to the copy, also if it is smaller */
    for (i = 0; i < 5000; ++i)
    {
        hdc = NtGdiOpenDCW(&Device, &dm, NULL, 0, TRUE, NULL, NULL);
        if (hdc)
            DeleteDC(hdc);
    }
    ok(hdc != NULL, "NtGdiOpenDCW failed\n");
    Device.Buffer = s_pReserved;
    ok_ptr(NtGdiOpenDCW(&Device, NULL, NULL, 0, TRUE, NULL, NULL), NULL);
}

static void Test_ScaleViewportExt(void)
{
    SIZE size;

    SetMapMode(s_hdc, MM_ANISOTROPIC);
    ok_int(SetWindowExtEx(s_hdc, 100, 100, NULL), TRUE);
    ok_int(SetViewportExtEx(s_hdc, 100, 100, NULL), TRUE);
    ok_int(NtGdiScaleViewportExtEx(s_hdc, 3, 2, 1, 2, &size), TRUE);
    ok(size.cx == 150 && size.cy == 50, "The size is %ld, %ld\n", size.cx, size.cy);
    ok_int(NtGdiScaleViewportExtEx(s_hdc, 1, 0, 1, 1, NULL), FALSE);

    /* The result does not fit */
    ok_int(SetViewportExtEx(s_hdc, INT_MIN, 100, NULL), TRUE);
    ok_int(NtGdiScaleViewportExtEx(s_hdc, 1, -1, 1, 1, &size), FALSE);
    ok(size.cx == INT_MIN && size.cy == 100, "The size is %ld, %ld\n", size.cx, size.cy);
    ok_int(SetViewportExtEx(s_hdc, 100, INT_MIN, NULL), TRUE);
    ok_int(NtGdiScaleViewportExtEx(s_hdc, 1, 1, 1, -1, &size), FALSE);
    ok(size.cx == 100 && size.cy == INT_MIN, "The size is %ld, %ld\n", size.cx, size.cy);
    SetMapMode(s_hdc, MM_TEXT);
}

static void Test_ScaleWindowExt(void)
{
    SIZE size;

    SetMapMode(s_hdc, MM_ANISOTROPIC);
    ok_int(SetViewportExtEx(s_hdc, 100, 100, NULL), TRUE);
    ok_int(SetWindowExtEx(s_hdc, 100, 100, NULL), TRUE);
    ok_int(NtGdiScaleWindowExtEx(s_hdc, 3, 2, 1, 2, NULL), TRUE);
    GetWindowExtEx(s_hdc, &size);
    ok(size.cx == 150 && size.cy == 50, "The size is %ld, %ld\n", size.cx, size.cy);
    ok_int(NtGdiScaleWindowExtEx(s_hdc, 1, 0, 1, 1, NULL), FALSE);

    /* The result does not fit */
    ok_int(SetWindowExtEx(s_hdc, INT_MIN, 100, NULL), TRUE);
    ok_int(NtGdiScaleWindowExtEx(s_hdc, 1, -1, 1, 1, NULL), FALSE);
    ok_int(SetWindowExtEx(s_hdc, 100, INT_MIN, NULL), TRUE);
    ok_int(NtGdiScaleWindowExtEx(s_hdc, 1, 1, 1, -1, NULL), FALSE);
    GetWindowExtEx(s_hdc, &size);
    ok(size.cx == 100 && size.cy == INT_MIN, "The size is %ld, %ld\n", size.cx, size.cy);
    SetMapMode(s_hdc, MM_TEXT);
}

static void Test_MirrorWindowOrg(void)
{
    HWND hwnd;
    HDC hdc;

    /* The width of the window minus 1 is odd */
    hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_VISIBLE, 100, 100, 100, 100, NULL, NULL, NULL, NULL);
    ok(hwnd != NULL, "No window\n");
    hdc = GetDC(hwnd);
    ok_int(SaveDC(hdc), 1);
    SetMapMode(hdc, MM_ANISOTROPIC);
    SetWindowExtEx(hdc, INT_MIN, 100, NULL);
    SetLayout(hdc, LAYOUT_RTL);
    SetViewportExtEx(hdc, -1, 100, NULL);
    ok_int(NtGdiMirrorWindowOrg(hdc), TRUE);
    SetLayout(hdc, 0);
    ok_int(RestoreDC(hdc, 1), TRUE);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
}

static HDC CreateSourceDC(HBITMAP *phbmOld, LONG Width, LONG Height)
{
    HDC hdc = CreateCompatibleDC(s_hdc);

    *phbmOld = SelectObject(hdc, CreateCompatibleBitmap(s_hdc, Width, Height));
    PatBlt(hdc, 0, 0, Width, Height, WHITENESS);
    return hdc;
}

static void DeleteSourceDC(HDC hdc, HBITMAP hbmOld)
{
    DeleteObject(SelectObject(hdc, hbmOld));
    DeleteDC(hdc);
}

/* Stretches one line of 2000 white pixels to 4000000 pixels. 100 pixels before the
 * middle are black, their end is in the middle of the destination bitmap. */
static void Test_Stretch_Large(UINT Function)
{
    static const BLENDFUNCTION s_Blend = { AC_SRC_OVER, 0, 255, 0 };
    const LONG Src = 2000, Dst = 4000000, Org = 50 - Dst / 2;
    HBITMAP hbmOld;
    BOOL Ret = FALSE;
    HDC hdcSrc;
    UINT i;

    IntersectClipRect(s_hdc, 0, 0, 90, 90);
    for (i = 0; i < 4; ++i)
    {
        BOOL Tall = i & 1;
        LONG x = Tall ? 0 : Org, y = Tall ? Org : 0;
        LONG cx = Tall ? 100 : Dst, cy = Tall ? Dst : 100;
        LONG cxSrc = Tall ? 1 : Src, cySrc = Tall ? Src : 1;

        /* The first time with one clip rectangle, then with more */
        if (i == 2)
            ExcludeClipRect(s_hdc, 40, 40, 60, 60);

        hdcSrc = CreateSourceDC(&hbmOld, cxSrc, cySrc);
        PatBlt(hdcSrc, Tall ? 0 : Src / 2 - 100, Tall ? Src / 2 - 100 : 0, Tall ? 1 : 100, Tall ? 100 : 1, BLACKNESS);
        PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
        PatBlt(s_hdc, 0, 0, Tall ? 100 : 50, Tall ? 50 : 100, WHITENESS);
        switch (Function)
        {
            case 0:
                Ret = NtGdiStretchBlt(s_hdc, x, y, cx, cy, hdcSrc, 0, 0, cxSrc, cySrc, SRCCOPY, 0);
                break;
            case 1:
                Ret = NtGdiTransparentBlt(s_hdc, x, y, cx, cy, hdcSrc, 0, 0, cxSrc, cySrc, RGB(255, 0, 0));
                break;
            case 2:
                Ret = NtGdiAlphaBlend(s_hdc, x, y, cx, cy, hdcSrc, 0, 0, cxSrc, cySrc, s_Blend, NULL);
                break;
        }
        ok(Ret == TRUE, "%u: failed\n", i);
        ok(GetPixel(s_hdc, 20, 20) == 0, "%u: 0x%lx\n", i, GetPixel(s_hdc, 20, 20));
        ok(GetPixel(s_hdc, 80, 80) == 0xFFFFFF, "%u: 0x%lx\n", i, GetPixel(s_hdc, 80, 80));
        DeleteSourceDC(hdcSrc, hbmOld);
    }
    SelectClipRgn(s_hdc, NULL);
}

static void Test_StretchBlt_Large(void)
{
    Test_Stretch_Large(0);
}

static void Test_TransparentBlt_Large(void)
{
    Test_Stretch_Large(1);
}

static void Test_AlphaBlend_Large(void)
{
    Test_Stretch_Large(2);
}

static void Test_Chord_Overflow(void)
{
    static const LONG s_Radius[] = { 16, 256, 0x10000 };
    HGDIOBJ hbrOld = SelectObject(s_hdc, GetStockObject(GRAY_BRUSH));
    LONG Center = 0x40000000, r, d;
    UINT i;

    for (i = 0; i < _countof(s_Radius); ++i)
    {
        r = s_Radius[i];
        for (d = 1; d < 8; ++d)
        {
            Chord(s_hdc, Center - r, -r, Center + r, r, Center + 8 * r, d, Center + 8 * r, -d);
            Chord(s_hdc, Center - r, -r, Center + r, r, Center + 8 * r, -d, Center + 8 * r, d);
            Chord(s_hdc, Center - r, -r, Center + r, r, Center + r, d * r / 16, Center + r, -d * r / 16);
            Chord(s_hdc, -r, Center - r, r, Center + r, d, Center + 8 * r, -d, Center + 8 * r);
            Chord(s_hdc, -r, Center - r, r, Center + r, -d, Center + 8 * r, d, Center + 8 * r);
        }
    }
    SelectObject(s_hdc, hbrOld);
    ok(TRUE, "\n");
}

static void Test_Ellipse_Size(void)
{
    /* The radius and the distance of the point at 45 degrees */
    static const LONG s_Size[][2] = { { 1000, 707 }, { 3000, 2121 }, { 100000, 70711 }, { 0x4000000, 47453133 } };
    HGDIOBJ hbrOld, hpenOld;
    DWORD Time = GetTickCount();
    LONG c, r;
    UINT i, k, n;

    /* A shape that is much taller than wide */
    hbrOld = SelectObject(s_hdc, GetStockObject(WHITE_BRUSH));
    hpenOld = SelectObject(s_hdc, GetStockObject(NULL_PEN));
    PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
    ok_int(Ellipse(s_hdc, 0, 50 - 32768, 100, 50 + 32768), TRUE);
    ok_long(GetPixel(s_hdc, 3, 50), 0xFFFFFF);
    ok_long(GetPixel(s_hdc, 96, 50), 0xFFFFFF);

    /* The curve crosses the bitmap at (50, 50) */
    for (i = 0; i < _countof(s_Size); ++i)
    {
        r = s_Size[i][0];
        c = 50 + s_Size[i][1];

        SelectObject(s_hdc, GetStockObject(WHITE_BRUSH));
        SelectObject(s_hdc, GetStockObject(NULL_PEN));
        for (k = 0; k < 2; ++k)
        {
            PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
            if (k == 0)
                ok_int(Ellipse(s_hdc, c - r, c - r, c + r, c + r), TRUE);
            else
                ok_int(Pie(s_hdc, c - r, c - r, c + r, c + r, c, c - r, c - r, c), TRUE);
            ok(GetPixel(s_hdc, 45, 45) == 0, "%u, %u: outside is filled\n", i, k);
            ok(GetPixel(s_hdc, 55, 55) == 0xFFFFFF, "%u, %u: inside is not filled\n", i, k);
            ok(GetPixel(s_hdc, 95, 95) == 0xFFFFFF, "%u, %u: inside is not filled\n", i, k);
        }

        SelectObject(s_hdc, GetStockObject(WHITE_PEN));
        for (k = 0; k < 2; ++k)
        {
            SelectObject(s_hdc, GetStockObject(WHITE_BRUSH));
            PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
            SelectObject(s_hdc, GetStockObject(NULL_BRUSH));
            if (k == 0)
                ok_int(Ellipse(s_hdc, c - r, c - r, c + r, c + r), TRUE);
            else
                ok_int(Arc(s_hdc, c - r, c - r, c + r, c + r, c, c - r, c - r, c), TRUE);
            for (n = 0; n < 11; ++n)
            {
                if (GetPixel(s_hdc, 45 + n, 50) != 0)
                    break;
            }
            ok(n < 11, "%u, %u: no line\n", i, k);
            ok(GetPixel(s_hdc, 40, 40) == 0, "%u, %u: outside is filled\n", i, k);
            ok(GetPixel(s_hdc, 60, 60) == 0, "%u, %u: inside is filled\n", i, k);
        }
    }
    Time = GetTickCount() - Time;
    ok(Time < 5000, "It took %lu ms\n", Time);
    SelectObject(s_hdc, hpenOld);
    SelectObject(s_hdc, hbrOld);
}

static void Test_Pie_Side(void)
{
    HGDIOBJ hbrOld, hpenOld;
    LONG c = 50 + 70000, r = 100000;

    /* One side is a diagonal through (50, 50), the other goes to the left */
    hbrOld = SelectObject(s_hdc, GetStockObject(WHITE_BRUSH));
    hpenOld = SelectObject(s_hdc, GetStockObject(NULL_PEN));
    PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
    ok_int(Pie(s_hdc, c - r, c - r, c + r, c + r, c - r, c - r, c - r, c), TRUE);
    ok_long(GetPixel(s_hdc, 20, 80), 0xFFFFFF);
    ok_long(GetPixel(s_hdc, 80, 20), 0);
    PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
    ok_int(Pie(s_hdc, c - r, c - r, c + r, c + r, c, c - r, c - r, c - r), TRUE);
    ok_long(GetPixel(s_hdc, 20, 80), 0);
    ok_long(GetPixel(s_hdc, 80, 20), 0xFFFFFF);
    SelectObject(s_hdc, hpenOld);
    SelectObject(s_hdc, hbrOld);
}

static void Test_PenStyle_Sum(void)
{
    static const DWORD s_Zero[] = { 0x40000000, 0x40000000, 0x40000000, 0x40000000 };
    LOGBRUSH lb = { BS_SOLID, RGB(255, 0, 0), 0 };
    HGDIOBJ hpenOld;
    HPEN hpen;

    /* The sum of the lengths does not fit in 32 bits, it would be 0 */
    hpen = ExtCreatePen(PS_COSMETIC | PS_USERSTYLE, 1, &lb, _countof(s_Zero), s_Zero);
    ok(hpen != NULL, "No pen\n");
    hpenOld = SelectObject(s_hdc, hpen);
    PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
    MoveToEx(s_hdc, 0, 5, NULL);
    ok_int(LineTo(s_hdc, 50, 5), TRUE);
    ok_long(GetPixel(s_hdc, 10, 5), RGB(255, 0, 0));
    MoveToEx(s_hdc, 50, 6, NULL);
    ok_int(LineTo(s_hdc, 0, 7), TRUE);
    DeleteObject(SelectObject(s_hdc, hpenOld));
}

static void Test_Polygon_Edge(void)
{
    POINT pt[3] = { { 0, -0x40000000 }, { 10, 0x40000000 }, { 20, 0 } };
    POINT ptWide[3] = { { -0x40000000, 0 }, { 0x40000000, 10 }, { 0, 20 } };
    HGDIOBJ hbrOld = SelectObject(s_hdc, GetStockObject(WHITE_BRUSH));
    HGDIOBJ hpenOld = SelectObject(s_hdc, GetStockObject(NULL_PEN));
    DWORD Time = GetTickCount();

    PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
    ok_int(Polygon(s_hdc, pt, 3), TRUE);
    ok_long(GetPixel(s_hdc, 12, 0), 0xFFFFFF);
    ok_long(GetPixel(s_hdc, 2, 0), 0);
    ok_long(GetPixel(s_hdc, 25, 0), 0);
    PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
    ok_int(Polygon(s_hdc, ptWide, 3), TRUE);
    ok_long(GetPixel(s_hdc, 0, 12), 0xFFFFFF);
    ok_long(GetPixel(s_hdc, 0, 2), 0);
    ok_long(GetPixel(s_hdc, 0, 25), 0);
    Time = GetTickCount() - Time;
    ok(Time < 5000, "It took %lu ms\n", Time);
    SelectObject(s_hdc, hpenOld);
    SelectObject(s_hdc, hbrOld);
}

static void Test_Polygon_Tall(void)
{
    POINT pt[3] = { { 0, -0x3FFFFFFF }, { 10, 0x3FFFFFFF }, { 20, 0 } };
    HGDIOBJ hbrOld = SelectObject(s_hdc, GetStockObject(WHITE_BRUSH));
    HGDIOBJ hpenOld = SelectObject(s_hdc, GetStockObject(NULL_PEN));
    DWORD Time = GetTickCount();

    PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
    ok_int(Polygon(s_hdc, pt, 3), TRUE);
    ok_long(GetPixel(s_hdc, 12, 0), 0xFFFFFF);
    ok_long(GetPixel(s_hdc, 2, 0), 0);
    ok_long(GetPixel(s_hdc, 25, 0), 0);
    Time = GetTickCount() - Time;
    ok(Time < 5000, "It took %lu ms\n", Time);
    SelectObject(s_hdc, hpenOld);
    SelectObject(s_hdc, hbrOld);
}

static void Test_PolyBezier_Many(void)
{
    static POINT pt[3 * 300 + 1];
    HGDIOBJ hpenOld = SelectObject(s_hdc, GetStockObject(WHITE_PEN));
    UINT i;

    /* Waves on lines 10 to 20, each with several points */
    for (i = 0; i < _countof(pt); ++i)
    {
        pt[i].x = i * 99 / (_countof(pt) - 1);
        pt[i].y = 10 + 10 * (i % 3 == 1);
    }
    PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
    ok_int(PolyBezier(s_hdc, pt, _countof(pt)), TRUE);
    ok_long(GetPixel(s_hdc, 1, 12), 0xFFFFFF);
    ok_long(GetPixel(s_hdc, 50, 12), 0xFFFFFF);
    ok_long(GetPixel(s_hdc, 97, 12), 0xFFFFFF);
    ok_long(GetPixel(s_hdc, 50, 5), 0);
    SelectObject(s_hdc, hpenOld);
}

static void Test_StretchBlt_Time(void)
{
    static const INT s_Modes[] = { BLACKONWHITE, WHITEONBLACK };
    DWORD Time = GetTickCount();
    HDC hdcSrc = CreateCompatibleDC(s_hdc);
    HGDIOBJ hbmOld;
    BITMAPINFO bmi;
    PVOID pvBits;
    UINT i;

    /* The source is much larger than the bitmap, which starts with the last line */
    InitBitmapInfo(&bmi, 10, 1000, 32);
    hbmOld = SelectObject(hdcSrc, CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, &pvBits, NULL, 0));
    ok(hbmOld != NULL, "No bitmap\n");
    for (i = 0; i < _countof(s_Modes); ++i)
    {
        SetStretchBltMode(s_hdc, s_Modes[i]);
        NtGdiStretchBlt(s_hdc, 0, 0, 1, 1, hdcSrc, 0, 0, 0x4000000, 0x4000000, SRCCOPY, 0);
    }
    Time = GetTickCount() - Time;
    ok(Time < 5000, "It took %lu ms\n", Time);
    DeleteObject(SelectObject(hdcSrc, hbmOld));
    DeleteDC(hdcSrc);
}

static void InitMemoryDesc(D3DKMT_CREATEDCFROMMEMORY *pDesc, PVOID pMemory)
{
    ZeroMemory(pDesc, sizeof(*pDesc));
    pDesc->pMemory = pMemory;
    pDesc->Format = D3DDDIFMT_X8R8G8B8;
    pDesc->Width = 16;
    pDesc->Height = 16;
    pDesc->Pitch = 16 * 4;
    pDesc->hDeviceDc = s_hdc;
}

static void Test_CreateDCFromMemory(void)
{
    D3DKMT_CREATEDCFROMMEMORY Desc;
    D3DKMT_DESTROYDCFROMMEMORY Destroy;
    DWORD Before = GetHandleCount(), After;
    PDWORD pdw = (PDWORD)s_pPages;

    InitMemoryDesc(&Desc, s_pPages);
    ok_ntstatus(NtGdiDdDDICreateDCFromMemory(&Desc), STATUS_SUCCESS);
    ok_long(SetPixel(Desc.hDc, 1, 1, RGB(1, 2, 3)), RGB(1, 2, 3));
    GdiFlush();
    ok_long(pdw[17], 0x010203);
    Destroy.hDc = Desc.hDc;
    Destroy.hBitmap = Desc.hBitmap;
    ok_ntstatus(NtGdiDdDDIDestroyDCFromMemory(&Destroy), STATUS_SUCCESS);

    ok_ntstatus(NtGdiDdDDICreateDCFromMemory(NULL), STATUS_INVALID_PARAMETER);
    ok_ntstatus(NtGdiDdDDICreateDCFromMemory(s_pReserved), STATUS_INVALID_PARAMETER);
    ok_ntstatus(NtGdiDdDDICreateDCFromMemory(KERNEL_ADDRESS), STATUS_INVALID_PARAMETER);

    After = GetHandleCount();
    ok(After == Before, "There were %lu objects, now %lu\n", Before, After);
}

static void Test_DestroyDCFromMemory(void)
{
    ok_ntstatus(NtGdiDdDDIDestroyDCFromMemory(NULL), STATUS_INVALID_PARAMETER);
    ok_ntstatus(NtGdiDdDDIDestroyDCFromMemory(s_pReserved), STATUS_INVALID_PARAMETER);
    ok_ntstatus(NtGdiDdDDIDestroyDCFromMemory(KERNEL_ADDRESS), STATUS_INVALID_PARAMETER);
}

static void Test_CreateDCFromMemory_Bits(void)
{
    D3DKMT_CREATEDCFROMMEMORY Desc;
    DWORD Before = GetHandleCount(), After;

    /* The bits must be memory of the program, all of them */
    InitMemoryDesc(&Desc, KERNEL_ADDRESS);
    ok(!NT_SUCCESS(NtGdiDdDDICreateDCFromMemory(&Desc)), "It worked with an address of the kernel\n");
    if (Desc.hDc)
        PatBlt(Desc.hDc, 0, 0, 16, 16, BLACKNESS);
    InitMemoryDesc(&Desc, s_pReserved);
    ok(!NT_SUCCESS(NtGdiDdDDICreateDCFromMemory(&Desc)), "It worked without memory\n");
    InitMemoryDesc(&Desc, s_pPages);
    Desc.Height = 1000;
    ok(!NT_SUCCESS(NtGdiDdDDICreateDCFromMemory(&Desc)), "It worked with too little memory\n");

    After = GetHandleCount();
    ok(After == Before, "There were %lu objects, now %lu\n", Before, After);
}

static void Test_CreateDCFromMemory_Size(void)
{
    D3DKMT_CREATEDCFROMMEMORY Desc;
    DWORD Before = GetHandleCount(), After;

    /* No bitmap can be this wide */
    InitMemoryDesc(&Desc, s_pPages);
    Desc.Format = D3DDDIFMT_P8;
    Desc.Width = 0x80000000;
    Desc.Pitch = 0x80000000;
    Desc.Height = 1;
    ok(!NT_SUCCESS(NtGdiDdDDICreateDCFromMemory(&Desc)), "It worked with a negative width\n");

    After = GetHandleCount();
    ok(After == Before, "There were %lu objects, now %lu\n", Before, After);
}

static void Test_EngBitBlt(void)
{
    static BYTE Object[1024];
    RECTL rcl = { 0, 0, 10, 10 };
    POINTL ptl = { 0, 0 };

    /* These are for user mode printer drivers, they do not work in a program */
    ok_int(NtGdiEngBitBlt((SURFOBJ *)Object, (SURFOBJ *)Object, NULL, NULL, NULL, &rcl, &ptl, &ptl, NULL, &ptl, 0xCCCC), FALSE);
    ok_int(NtGdiEngBitBlt(KERNEL_ADDRESS, NULL, NULL, NULL, NULL, &rcl, &ptl, &ptl, NULL, &ptl, 0), FALSE);
}

static void Test_EngAlphaBlend(void)
{
    static BYTE Object[1024];
    BLENDOBJ bo = { { AC_SRC_OVER, 0, 128, 0 } };
    RECTL rcl = { 0, 0, 10, 10 };

    ok_int(NtGdiEngAlphaBlend((SURFOBJ *)Object, (SURFOBJ *)Object, NULL, NULL, &rcl, &rcl, &bo), FALSE);
    ok_int(NtGdiEngAlphaBlend(KERNEL_ADDRESS, KERNEL_ADDRESS, NULL, NULL, &rcl, &rcl, &bo), FALSE);
}

static void Test_EngStretchBlt(void)
{
    static BYTE Object[1024];
    RECTL rcl = { 0, 0, 10, 10 };
    POINTL ptl = { 0, 0 };

    ok_int(NtGdiEngStretchBlt((SURFOBJ *)Object, (SURFOBJ *)Object, NULL, NULL, NULL, NULL, &ptl, &rcl, &rcl, &ptl, COLORONCOLOR), FALSE);
    ok_int(NtGdiEngStretchBlt(KERNEL_ADDRESS, KERNEL_ADDRESS, NULL, NULL, NULL, NULL, &ptl, &rcl, &rcl, &ptl, COLORONCOLOR), FALSE);
}

static void Test_EngLockSurface(void)
{
    ok_ptr(NtGdiEngLockSurface((HSURF)s_hbm), NULL);
    ok_ptr(NtGdiEngLockSurface(NULL), NULL);
    NtGdiEngUnlockSurface(NULL);
    NtGdiEngUnlockSurface(KERNEL_ADDRESS);
}

static HANDLE CreateDirectDraw(void)
{
    HDC hdc = CreateDCW(L"DISPLAY", NULL, NULL, NULL);
    HANDLE hdd = NtGdiDdCreateDirectDrawObject(hdc);

    if (!hdd)
        skip("No DirectDraw object\n");
    DeleteDC(hdc);
    return hdd;
}

static void Test_DdLock(void)
{
    DD_LOCKDATA Lock;

    ZeroMemory(&Lock, sizeof(Lock));
    ok_long(NtGdiDdLock(NULL, &Lock, NULL), DDHAL_DRIVER_NOTHANDLED);
    ok_long(NtGdiDdLock((HANDLE)(ULONG_PTR)0x12345678, &Lock, NULL), DDHAL_DRIVER_NOTHANDLED);
    ok_long(NtGdiDdLock(NULL, s_pReserved, NULL), DDHAL_DRIVER_NOTHANDLED);
}

static void Test_DdUnlock(void)
{
    ok_long(NtGdiDdUnlock(NULL, s_pReserved), DDHAL_DRIVER_NOTHANDLED);
    ok_long(NtGdiDdUnlock(NULL, KERNEL_ADDRESS), DDHAL_DRIVER_NOTHANDLED);
}

static void Test_DdQueryDirectDrawObject(void)
{
    static BYTE Texture[256 * sizeof(DDSURFACEDESC2)];
    static DWORD FourCC[1024];
    static DD_HALINFO Info;
    DWORD Flags[3], NumHeaps = 0, NumFourCC = 0;
    HANDLE hdd = CreateDirectDraw();

    if (!hdd)
        return;

    ok_int(NtGdiDdQueryDirectDrawObject(hdd, &Info, Flags, NULL, NULL, NULL, (LPDDSURFACEDESC)Texture,
                                        &NumHeaps, NULL, &NumFourCC, FourCC), TRUE);
    ok_int(NtGdiDdQueryDirectDrawObject(hdd, s_pReserved, Flags, NULL, NULL, NULL, NULL, &NumHeaps, NULL, &NumFourCC, NULL), FALSE);
    ok_int(NtGdiDdQueryDirectDrawObject(hdd, KERNEL_ADDRESS, Flags, NULL, NULL, NULL, NULL, &NumHeaps, NULL, &NumFourCC, NULL), FALSE);
    ok_int(NtGdiDdQueryDirectDrawObject(hdd, &Info, KERNEL_ADDRESS, NULL, NULL, NULL, NULL, &NumHeaps, NULL, &NumFourCC, NULL), FALSE);
    ok_int(NtGdiDdQueryDirectDrawObject(hdd, &Info, Flags, KERNEL_ADDRESS, NULL, NULL, NULL, &NumHeaps, NULL, &NumFourCC, NULL), FALSE);
    ok_int(NtGdiDdQueryDirectDrawObject(hdd, &Info, Flags, NULL, NULL, NULL, NULL, &NumHeaps, NULL, KERNEL_ADDRESS, NULL), FALSE);
    /* The object still works, it is not locked */
    ok_int(NtGdiDdQueryDirectDrawObject(hdd, &Info, Flags, NULL, NULL, NULL, NULL, &NumHeaps, NULL, &NumFourCC, NULL), TRUE);
}

static void Test_DdGetDriverInfo(void)
{
    /* GUID_KernelCaps */
    static const GUID s_KernelCaps = { 0xFFAA7540, 0x7AA8, 0x11D0, { 0x9B, 0x06, 0x00, 0xA0, 0xC9, 0x03, 0xA3, 0xB8 } };
    HANDLE hdd = CreateDirectDraw();
    DD_GETDRIVERINFODATA Data;
    static BYTE Buffer[1024];

    if (!hdd)
        return;

    ZeroMemory(&Data, sizeof(Data));
    Data.dwSize = sizeof(Data);
    Data.guidInfo = s_KernelCaps;
    Data.dwExpectedSize = sizeof(Buffer);
    Data.lpvData = Buffer;
    NtGdiDdGetDriverInfo(hdd, &Data);
    Data.lpvData = s_pReserved;
    NtGdiDdGetDriverInfo(hdd, &Data);
    Data.lpvData = KERNEL_ADDRESS;
    NtGdiDdGetDriverInfo(hdd, &Data);
    NtGdiDdGetDriverInfo(hdd, s_pReserved);
    NtGdiDdGetDriverInfo(hdd, KERNEL_ADDRESS);
    ok(TRUE, "\n");
}

static void Test_DdCanCreateSurface(void)
{
    HANDLE hdd = CreateDirectDraw();
    DD_CANCREATESURFACEDATA Data;
    DDSURFACEDESC2 Desc;

    if (!hdd)
        return;

    ok_long(NtGdiDdCanCreateSurface(hdd, s_pReserved), DDHAL_DRIVER_NOTHANDLED);
    ok_long(NtGdiDdCanCreateSurface(hdd, KERNEL_ADDRESS), DDHAL_DRIVER_NOTHANDLED);

    /* The program must not get an address of the kernel */
    ZeroMemory(&Desc, sizeof(Desc));
    Desc.dwSize = sizeof(Desc);
    ZeroMemory(&Data, sizeof(Data));
    Data.lpDDSurfaceDesc = (DDSURFACEDESC *)&Desc;
    NtGdiDdCanCreateSurface(hdd, &Data);
    ok_ptr(Data.lpDD, NULL);
}

static void Test_DdCanCreateD3DBuffer(void)
{
    HANDLE hdd = CreateDirectDraw();
    DD_CANCREATESURFACEDATA Data;

    if (!hdd)
        return;

    ok_long(NtGdiDdCanCreateD3DBuffer(hdd, s_pReserved), DDHAL_DRIVER_NOTHANDLED);
    ok_long(NtGdiDdCanCreateD3DBuffer(hdd, KERNEL_ADDRESS), DDHAL_DRIVER_NOTHANDLED);
    ZeroMemory(&Data, sizeof(Data));
    NtGdiDdCanCreateD3DBuffer(hdd, &Data);
    ok_ptr(Data.lpDD, NULL);
}

static void Test_DdCreateSurface(void)
{
    HANDLE hdd = CreateDirectDraw(), hSurface = NULL, hNew = NULL;
    DD_CREATESURFACEDATA Data;
    DD_SURFACE_GLOBAL Global;
    DD_SURFACE_LOCAL Local;
    DD_SURFACE_MORE More;
    DDSURFACEDESC2 Desc;

    if (!hdd)
        return;

    ZeroMemory(&Desc, sizeof(Desc));
    ZeroMemory(&Global, sizeof(Global));
    ZeroMemory(&Local, sizeof(Local));
    ZeroMemory(&More, sizeof(More));
    NtGdiDdCreateSurface(hdd, &hSurface, (DDSURFACEDESC *)&Desc, &Global, &Local, &More, s_pReserved, &hNew);
    NtGdiDdCreateSurface(hdd, &hSurface, (DDSURFACEDESC *)&Desc, &Global, &Local, &More, KERNEL_ADDRESS, &hNew);
    ZeroMemory(&Data, sizeof(Data));
    Data.dwSCnt = 1;
    NtGdiDdCreateSurface(hdd, &hSurface, (DDSURFACEDESC *)&Desc, &Global, s_pReserved, &More, &Data, &hNew);
    NtGdiDdCreateSurface(hdd, &hSurface, (DDSURFACEDESC *)&Desc, &Global, KERNEL_ADDRESS, &More, &Data, &hNew);
    /* The size of the arrays does not fit in 32 bits */
    Data.dwSCnt = 0x80000000;
    Local.ddsCaps.dwCaps = DDSCAPS_VISIBLE;
    NtGdiDdCreateSurface(hdd, &hSurface, (DDSURFACEDESC *)&Desc, &Global, &Local, &More, &Data, &hNew);
    ok(TRUE, "\n");
}

static void Test_DdCreateSurfaceObject(void)
{
    HANDLE hdd = CreateDirectDraw(), hSurface;
    DD_SURFACE_GLOBAL Global;
    DD_SURFACE_LOCAL Local;
    DD_SURFACE_MORE More;

    if (!hdd)
        return;

    ZeroMemory(&Global, sizeof(Global));
    ZeroMemory(&Local, sizeof(Local));
    ZeroMemory(&More, sizeof(More));
    ok_ptr(NtGdiDdCreateSurfaceObject(hdd, NULL, s_pReserved, &More, &Global, TRUE), NULL);
    ok_ptr(NtGdiDdCreateSurfaceObject(hdd, NULL, &Local, KERNEL_ADDRESS, &Global, TRUE), NULL);
    ok_ptr(NtGdiDdCreateSurfaceObject(hdd, NULL, &Local, &More, KERNEL_ADDRESS, TRUE), NULL);
    hSurface = NtGdiDdCreateSurfaceObject(hdd, NULL, &Local, &More, &Global, TRUE);
    ok(hSurface != NULL, "No surface\n");
}

static void Test_DdManyObjects(void)
{
    DWORD Flags[3], NumHeaps = 0, NumFourCC = 0;
    HANDLE hdd = CreateDirectDraw(), hddNew = NULL;
    static DD_HALINFO Info;
    HDC hdc;
    UINT i;

    if (!hdd)
        return;

    /* There is space for 1024 objects at first */
    hdc = CreateDCW(L"DISPLAY", NULL, NULL, NULL);
    for (i = 0; i < 1100; ++i)
    {
        hddNew = NtGdiDdCreateDirectDrawObject(hdc);
        if (!hddNew)
            break;
    }
    ok_long(i, 1100);
    ok_int(NtGdiDdQueryDirectDrawObject(hdd, &Info, Flags, NULL, NULL, NULL, NULL, &NumHeaps, NULL, &NumFourCC, NULL), TRUE);
    ok_int(NtGdiDdQueryDirectDrawObject(hddNew, &Info, Flags, NULL, NULL, NULL, NULL, &NumHeaps, NULL, &NumFourCC, NULL), TRUE);
    DeleteDC(hdc);
}

static LONG CountPixels(void)
{
    LONG x, y, Count = 0;

    for (y = 0; y < 100; ++y)
    {
        for (x = 0; x < 100; ++x)
            Count += (GetPixel(s_hdc, x, y) != 0);
    }
    return Count;
}

static void Test_LineTo_Dashes(void)
{
    static const DWORD s_Two[] = { 10, 10 }, s_Three[] = { 5, 10, 15 };
    LOGBRUSH lb = { BS_SOLID, RGB(255, 255, 255), 0 };
    HGDIOBJ hpenOld;

    /* A diagonal line that does not start on the diagonal of the bitmap */
    hpenOld = SelectObject(s_hdc, ExtCreatePen(PS_COSMETIC | PS_USERSTYLE, 1, &lb, _countof(s_Two), s_Two));
    PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
    MoveToEx(s_hdc, 0, 50, NULL);
    ok_int(LineTo(s_hdc, 40, 90), TRUE);
    ok_long(CountPixels(), 20);

    /* A line that goes up */
    DeleteObject(SelectObject(s_hdc, ExtCreatePen(PS_COSMETIC | PS_USERSTYLE, 1, &lb, _countof(s_Three), s_Three)));
    PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
    MoveToEx(s_hdc, 5, 90, NULL);
    ok_int(LineTo(s_hdc, 6, 30), TRUE);
    ok(CountPixels() < 60, "There are no gaps\n");
    DeleteObject(SelectObject(s_hdc, hpenOld));
}

static void Test_LineTo_Long(void)
{
    static const DWORD s_Dash[] = { 3, 5, 7, 9 };
    static POINT pt[100];
    LOGBRUSH lb = { BS_SOLID, RGB(255, 255, 255), 0 };
    HGDIOBJ hpenOld;
    DWORD Time;
    UINT i, k;

    /* All lines go through (50, 50), and end far away from the bitmap */
    for (i = 0; i < _countof(pt); ++i)
    {
        LONG d = (i & 1) ? -0x3FFFFFF : 0x3FFFFFF;
        LONG e = d / 100 * (LONG)((i / 2) % 100);

        pt[i].x = 50 + ((i & 2) ? d : e);
        pt[i].y = 50 + ((i & 2) ? e : d);
    }

    for (k = 0; k < 2; ++k)
    {
        hpenOld = SelectObject(s_hdc, k ? ExtCreatePen(PS_COSMETIC | PS_USERSTYLE, 1, &lb, _countof(s_Dash), s_Dash)
                                        : CreatePen(PS_SOLID, 1, RGB(255, 255, 255)));
        PatBlt(s_hdc, 0, 0, 100, 100, BLACKNESS);
        Time = GetTickCount();
        ok_int(Polyline(s_hdc, pt, _countof(pt)), TRUE);
        GdiFlush();
        Time = GetTickCount() - Time;
        ok(Time < 5000, "It took %lu ms\n", Time);
        ok(CountPixels() > 100, "There are no lines\n");
        DeleteObject(SelectObject(s_hdc, hpenOld));
    }
}

START_TEST(NtGdiProbe)
{
    static void (* const s_Tests[])(void) =
    {
        Test_CreateDIBitmap, /* 1 */
        Test_CreateDIBSection,
        Test_SetDIBitsToDevice,
        Test_GetDIBits_Bits,
        Test_GetDIBits_Header,
        Test_BitmapSize, /* 6 */
        Test_StretchDIBits,
        Test_TransformPoints,
        Test_PolyPolyDraw,
        Test_GradientFill,
        Test_CreateServerMetaFile, /* 11 */
        Test_ExtCreateRegion,
        Test_SetColorSpace,
        Test_SetBitmapBits,
        Test_FlushUserBatch,
        Test_OpenDC, /* 16 */
        Test_ScaleViewportExt,
        Test_ScaleWindowExt,
        Test_MirrorWindowOrg,
        Test_StretchBlt_Large,
        Test_TransparentBlt_Large, /* 21 */
        Test_AlphaBlend_Large,
        Test_Ellipse_Size,
        Test_Chord_Overflow,
        Test_Pie_Side,
        Test_PenStyle_Sum, /* 26 */
        Test_Polygon_Edge,
        Test_Polygon_Tall,
        Test_PolyBezier_Many,
        Test_StretchBlt_Time,
        Test_CreateDCFromMemory, /* 31 */
        Test_DestroyDCFromMemory,
        Test_CreateDCFromMemory_Bits,
        Test_CreateDCFromMemory_Size,
        Test_EngBitBlt,
        Test_EngAlphaBlend, /* 36 */
        Test_EngStretchBlt,
        Test_EngLockSurface,
        Test_DdLock,
        Test_DdUnlock,
        Test_DdQueryDirectDrawObject, /* 41 */
        Test_DdGetDriverInfo,
        Test_DdCanCreateSurface,
        Test_DdCanCreateD3DBuffer,
        Test_DdCreateSurface,
        Test_DdCreateSurfaceObject, /* 46 */
        Test_DdManyObjects,
        Test_LineTo_Dashes,
        Test_LineTo_Long,
    };
    HGDIOBJ hbmOld;
    HDC hdcScreen;
    char **argv;
    UINT i, Only = 0;

    if (winetest_get_mainargs(&argv) >= 3)
        Only = atoi(argv[2]);

    s_pReserved = VirtualAlloc(NULL, 65536, MEM_RESERVE, PAGE_NOACCESS);
    s_pPages = VirtualAlloc(NULL, 65536, MEM_RESERVE, PAGE_NOACCESS);
    VirtualAlloc(s_pPages, PAGES_SIZE, MEM_COMMIT, PAGE_READWRITE);
    hdcScreen = GetDC(NULL);
    s_hdc = CreateCompatibleDC(hdcScreen);
    s_hbm = CreateCompatibleBitmap(hdcScreen, 100, 100);
    ReleaseDC(NULL, hdcScreen);
    hbmOld = SelectObject(s_hdc, s_hbm);

    for (i = 0; i < _countof(s_Tests); ++i)
    {
        if (Only == 0 || Only == i + 1)
            s_Tests[i]();
    }

    SelectObject(s_hdc, hbmOld);
    DeleteObject(s_hbm);
    DeleteDC(s_hdc);
    VirtualFree(s_pPages, 0, MEM_RELEASE);
    VirtualFree(s_pReserved, 0, MEM_RELEASE);
}
