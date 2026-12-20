/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Bitmap clipboard formats used by Print Screen and image paste
 */

#include "precomp.h"

static void TestBitmap(HWND hwnd)
{
    HDC dc = GetDC(NULL);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, 13, 7);
    HANDLE dib, dib5;
    BITMAPINFOHEADER *info;
    BITMAPV5HEADER *v5;
    DWORD seq;

    ReleaseDC(NULL, dc);
    if (!bitmap || !OpenClipboard(hwnd))
    {
        skip("Cannot prepare the clipboard bitmap\n");
        DeleteObject(bitmap);
        return;
    }

    ok(EmptyClipboard(), "EmptyClipboard failed\n");
    ok(SetClipboardData(CF_BITMAP, bitmap) == bitmap, "SetClipboardData failed\n");
    ok(CloseClipboard(), "CloseClipboard failed\n");
    ok(IsClipboardFormatAvailable(CF_DIB), "Missing CF_DIB\n");
    ok(IsClipboardFormatAvailable(CF_DIBV5), "Missing CF_DIBV5\n");

    if (!OpenClipboard(hwnd))
    {
        skip("Cannot reopen clipboard\n");
        return;
    }
    seq = GetClipboardSequenceNumber();
    dib5 = GetClipboardData(CF_DIBV5);
    dib = GetClipboardData(CF_DIB);
    ok(dib && dib5, "Expected both DIBs, got %p and %p\n", dib, dib5);
    ok(GetClipboardSequenceNumber() == seq, "Rendering modified the clipboard sequence\n");
    if (dib && dib5 && GlobalSize(dib) >= sizeof(*info) && GlobalSize(dib5) >= sizeof(*v5))
    {
        info = GlobalLock(dib);
        v5 = GlobalLock(dib5);
        ok(info && v5, "Cannot lock clipboard data\n");
        if (info && v5)
        {
            ok(info->biSize == sizeof(*info), "DIB header size %lu\n", info->biSize);
            ok(v5->bV5Size == sizeof(*v5), "V5 header size %lu\n", v5->bV5Size);
            ok(v5->bV5Width == 13 && abs(v5->bV5Height) == 7, "V5 size %ld x %ld\n",
               v5->bV5Width, v5->bV5Height);
        }
        if (info) GlobalUnlock(dib);
        if (v5) GlobalUnlock(dib5);
    }
    EmptyClipboard();
    CloseClipboard();
}

static void TestPackedDib(HWND hwnd, UINT format)
{
    static const DWORD pixels[] = { 0x112233, 0x445566, 0x778899, 0xaabbcc };
    UINT target = format == CF_DIB ? CF_DIBV5 : CF_DIB;
    DWORD size = format == CF_DIB ? sizeof(BITMAPINFOHEADER) : sizeof(BITMAPV5HEADER);
    DWORD offset = max(size, sizeof(BITMAPINFOHEADER) + 3 * sizeof(DWORD));
    HANDLE data;
    BITMAPV5HEADER *hdr;
    BITMAP bm;
    HBITMAP bitmap;

    if (!OpenClipboard(hwnd))
    {
        skip("Cannot open clipboard\n");
        return;
    }
    EmptyClipboard();
    data = GlobalAlloc(GHND, offset + sizeof(pixels));
    hdr = GlobalLock(data);
    if (!hdr)
    {
        GlobalFree(data);
        CloseClipboard();
        skip("Cannot allocate DIB\n");
        return;
    }
    hdr->bV5Size = size;
    hdr->bV5Width = 2;
    hdr->bV5Height = -2;
    hdr->bV5Planes = 1;
    hdr->bV5BitCount = 32;
    hdr->bV5Compression = BI_BITFIELDS;
    hdr->bV5RedMask = 0xff0000;
    hdr->bV5GreenMask = 0xff00;
    hdr->bV5BlueMask = 0xff;
    memcpy((BYTE *)hdr + offset, pixels, sizeof(pixels));
    GlobalUnlock(data);
    ok(SetClipboardData(format, data) != NULL, "Cannot publish format %u\n", format);
    CloseClipboard();

    if (!OpenClipboard(hwnd))
    {
        skip("Cannot reopen clipboard\n");
        return;
    }
    ok(IsClipboardFormatAvailable(CF_BITMAP), "Missing bitmap for format %u\n", format);
    bitmap = GetClipboardData(CF_BITMAP);
    ok(GetObjectW(bitmap, sizeof(bm), &bm) == sizeof(bm) &&
       bm.bmWidth == 2 && bm.bmHeight == 2, "Wrong bitmap for format %u\n", format);
    data = GetClipboardData(target);
    ok(data != NULL, "Missing format %u\n", target);
    if (data)
    {
        hdr = GlobalLock(data);
        size = target == CF_DIB ? sizeof(BITMAPINFOHEADER) : sizeof(BITMAPV5HEADER);
        offset = max(size, sizeof(BITMAPINFOHEADER) + 3 * sizeof(DWORD));
        ok(hdr && GlobalSize(data) >= offset + sizeof(pixels), "Truncated DIB\n");
        if (hdr && GlobalSize(data) >= offset + sizeof(pixels))
        {
            ok(hdr->bV5Size == size && hdr->bV5Height == -2, "Wrong DIB layout\n");
            ok(hdr->bV5RedMask == 0xff0000 && hdr->bV5GreenMask == 0xff00 &&
               hdr->bV5BlueMask == 0xff, "Wrong RGB masks\n");
            ok(!memcmp((BYTE *)hdr + offset, pixels, sizeof(pixels)), "Wrong DIB pixels\n");
        }
        if (hdr) GlobalUnlock(data);
    }
    EmptyClipboard();
    CloseClipboard();
}

START_TEST(ClipboardBitmap)
{
    HWND hwnd = CreateWindowW(L"static", NULL, WS_POPUP, 0, 0, 0, 0,
                              NULL, NULL, NULL, NULL);
    ok(hwnd != NULL, "Cannot create clipboard owner\n");
    if (hwnd)
    {
        TestBitmap(hwnd);
        TestPackedDib(hwnd, CF_DIB);
        TestPackedDib(hwnd, CF_DIBV5);
        DestroyWindow(hwnd);
    }
}
