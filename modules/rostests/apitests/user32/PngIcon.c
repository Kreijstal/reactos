/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for icons that are stored as PNG images, also damaged ones
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

/* 33 pixels: a row of 24 bits per pixel needs one byte of padding in a DIB */
#define WIDTH   33
#define HEIGHT  32

static BYTE g_Png[0x4000];
static DWORD g_cbPng;

static DWORD Crc32(const BYTE *pb, DWORD cb)
{
    DWORD crc = 0xFFFFFFFF;
    int i;

    while (cb--)
    {
        crc ^= *pb++;
        for (i = 0; i < 8; i++)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320 : 0);
    }
    return ~crc;
}

static void PutBE32(BYTE *pb, DWORD dw)
{
    pb[0] = (BYTE)(dw >> 24);
    pb[1] = (BYTE)(dw >> 16);
    pb[2] = (BYTE)(dw >> 8);
    pb[3] = (BYTE)dw;
}

static void AddChunk(const char *type, const BYTE *data, DWORD cb)
{
    BYTE *pb = &g_Png[g_cbPng];

    PutBE32(pb, cb);
    CopyMemory(pb + 4, type, 4);
    if (cb)
        CopyMemory(pb + 8, data, cb);
    PutBE32(pb + 8 + cb, Crc32(pb + 4, cb + 4));
    g_cbPng += cb + 12;
}

static COLORREF PixelColor(int x, int y)
{
    return RGB(x * 7, y * 5, 128 + x);
}

/* Build a PNG with uncompressed data */
static void BuildPng(BOOL alpha)
{
    static const BYTE sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    static BYTE zlib[0x3000];
    BYTE ihdr[13], *raw = &zlib[7], *pb = raw;
    DWORD cbRaw, a = 1, b = 0, i;
    int x, y;

    CopyMemory(g_Png, sig, sizeof(sig));
    g_cbPng = sizeof(sig);

    PutBE32(&ihdr[0], WIDTH);
    PutBE32(&ihdr[4], HEIGHT);
    ihdr[8] = 8;
    ihdr[9] = alpha ? 6 : 2;
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    AddChunk("IHDR", ihdr, sizeof(ihdr));

    for (y = 0; y < HEIGHT; y++)
    {
        *pb++ = 0; /* No filter */
        for (x = 0; x < WIDTH; x++)
        {
            COLORREF color = PixelColor(x, y);
            *pb++ = GetRValue(color);
            *pb++ = GetGValue(color);
            *pb++ = GetBValue(color);
            if (alpha)
                *pb++ = 255;
        }
    }
    cbRaw = (DWORD)(pb - raw);

    zlib[0] = 0x78;
    zlib[1] = 0x01;
    zlib[2] = 1; /* The last block, stored */
    zlib[3] = LOBYTE(cbRaw);
    zlib[4] = HIBYTE(cbRaw);
    zlib[5] = LOBYTE(~cbRaw);
    zlib[6] = HIBYTE(~cbRaw);
    for (i = 0; i < cbRaw; i++)
    {
        a = (a + raw[i]) % 65521;
        b = (b + a) % 65521;
    }
    PutBE32(pb, (b << 16) | a);
    AddChunk("IDAT", zlib, 7 + cbRaw + 4);
    AddChunk("IEND", NULL, 0);
}

static HICON CreateIt(DWORD cb)
{
    return CreateIconFromResourceEx(g_Png, cb, TRUE, 0x00030000, WIDTH, HEIGHT, 0);
}

static void Test_Valid(BOOL alpha)
{
    HICON hIcon;
    ICONINFO info;
    BITMAP bm;
    HDC hdc;
    HGDIOBJ hOld;
    int x, y, bad = 0;

    BuildPng(alpha);
    hIcon = CreateIt(g_cbPng);
    ok(hIcon != NULL, "alpha %d: no icon\n", alpha);
    if (!hIcon)
        return;

    ok(GetIconInfo(hIcon, &info), "alpha %d: GetIconInfo failed\n", alpha);
    ok(GetObjectW(info.hbmColor, sizeof(bm), &bm) == sizeof(bm), "GetObjectW failed\n");
    ok_int(bm.bmWidth, WIDTH);
    ok_int(bm.bmHeight, HEIGHT);

    hdc = CreateCompatibleDC(NULL);
    hOld = SelectObject(hdc, info.hbmColor);
    for (y = 0; y < HEIGHT; y++)
    {
        for (x = 0; x < WIDTH; x++)
        {
            COLORREF color = GetPixel(hdc, x, y), expected = PixelColor(x, y);

            /* The screen can have 16 bits per pixel */
            if (abs(GetRValue(color) - GetRValue(expected)) > 8 ||
                abs(GetGValue(color) - GetGValue(expected)) > 8 ||
                abs(GetBValue(color) - GetBValue(expected)) > 8)
            {
                if (bad++ == 0)
                    trace("alpha %d: (%d, %d) is 0x%06lx, not 0x%06lx\n", alpha, x, y, color, expected);
            }
        }
    }
    ok(bad == 0, "alpha %d: %d pixels are wrong\n", alpha, bad);
    SelectObject(hdc, hOld);
    DeleteDC(hdc);
    DeleteObject(info.hbmColor);
    DeleteObject(info.hbmMask);
    DestroyIcon(hIcon);
}

static void Test_Damaged(void)
{
    HICON hIcon;

    /* The file ends within the header */
    BuildPng(TRUE);
    hIcon = CreateIt(20);
    ok(hIcon == NULL, "Got an icon from 20 bytes\n");

    /* The checksum of the header is wrong */
    BuildPng(TRUE);
    g_Png[8 + 8 + 13] ^= 0xFF;
    hIcon = CreateIt(g_cbPng);
    ok(hIcon == NULL, "Got an icon with a wrong header checksum\n");

    /* The width is 0 */
    BuildPng(TRUE);
    PutBE32(&g_Png[8 + 8], 0);
    PutBE32(&g_Png[8 + 8 + 13], Crc32(&g_Png[8 + 4], 4 + 13));
    hIcon = CreateIt(g_cbPng);
    ok(hIcon == NULL, "Got an icon with a width of 0\n");
}

START_TEST(PngIcon)
{
    Test_Valid(TRUE);
    Test_Valid(FALSE);
    Test_Damaged();
}
