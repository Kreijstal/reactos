/* SPDX-License-Identifier: GPL-3.0-or-later
 * Explicit, time-limited desktop projection from the interactive desktop.
 */
#include "screen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile LONG canceled;

static BOOL WINAPI Stop(DWORD type)
{
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT)
        return FALSE;
    InterlockedExchange(&canceled, 1);
    return TRUE;
}

int CastCanceled(void)
{
    return InterlockedCompareExchange(&canceled, 0, 0) != 0;
}

static HDC offscreen;
static HBITMAP image;
static HGDIOBJ original;
static void *pixels;

int CastCapture(uint8_t *yuv, unsigned width, unsigned height)
{
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    int targetW = width, targetH = height;
    HDC screen;
    BOOL ok;
    if (w <= 0 || h <= 0)
        return 0;
    screen = GetDC(NULL);
    if (!screen)
        return 0;
    if (!offscreen)
    {
        BITMAPINFO info = {0};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -(int)height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        offscreen = CreateCompatibleDC(screen);
        image = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, NULL, 0);
        if (!offscreen || !image || !(original = SelectObject(offscreen, image)) || original == HGDI_ERROR)
        {
            ReleaseDC(NULL, screen);
            return 0;
        }
        SetStretchBltMode(offscreen, COLORONCOLOR);
    }
    if (w * targetH > h * targetW)
        targetH = MulDiv(h, width, w);
    else
        targetW = MulDiv(w, height, h);
    ok = PatBlt(offscreen, 0, 0, width, height, BLACKNESS) &&
         StretchBlt(offscreen, (width - targetW) / 2, (height - targetH) / 2, targetW, targetH,
                    screen, 0, 0, w, h, SRCCOPY);
    GdiFlush();
    ReleaseDC(NULL, screen);
    if (ok)
        CastConvert(yuv, pixels, width, height);
    return ok;
}

static int Usage(void)
{
    puts("Project the primary desktop. Press Ctrl+C to stop.\n"
#ifdef CAST_VDP
         "  roscast vdp <paired-video-sink-address> [seconds]\n"
#endif
#ifdef CAST_WFD
         "  roscast discover\n"
         "  roscast direct-start ar9485\n"
         "  roscast direct-stop ar9485\n"
         "  roscast direct-listen <interface> <source-mac>\n"
         "  roscast direct-find <interface>\n"
         "  roscast direct-connect <interface> <receiver-mac>\n"
         "  roscast direct-create <interface>\n"
         "  roscast direct-pair <interface>\n"
         "  roscast direct-sink <interface>\n"
         "  roscast direct-remove <interface> <group>\n"
         "  roscast miracast <receiver-name-or-ipv4> [seconds] [--audio] [--hdcp]\n"
         "  roscast wfd <connected-wi-fi-display-ipv4> [seconds] [--audio] [--hdcp]\n"
         "  roscast receive <infrastructure-source-ipv4> [seconds] [--audio] [--hdcp]\n"
         "  roscast receive-wfd <connected-source-ipv4> [seconds] [--audio] [--hdcp]\n"
#endif
         "Duration defaults to 60 seconds. Use 1 to 3600 seconds.");
    return 2;
}

int main(int argc, char **argv)
{
    int result = 0;
    unsigned seconds = 60;
#ifdef CAST_WFD
    unsigned flags = 0;
    char receiver[16];
    if ((argc == 3 || argc == 4) && !strncmp(argv[1], "direct-", 7))
    {
        SetConsoleCtrlHandler(Stop, TRUE);
        result = CastDirect(argv[1], argv[2], argc == 4 ? argv[3] : NULL);
        return result < 0 ? Usage() : !result;
    }
    if (argc == 2 && !_stricmp(argv[1], "discover"))
        return CastDiscover(NULL, NULL) ? 0 : 1;
    while (argc > 2 && !strncmp(argv[argc-1], "--", 2))
    {
        unsigned flag = !strcmp(argv[argc-1], "--audio") ? CAST_SOUND :
                        !strcmp(argv[argc-1], "--hdcp") ? CAST_HDCP : 0;
        if (!flag || (flags & flag) || !_stricmp(argv[1], "vdp"))
            return Usage();
        --argc;
        flags |= flag;
    }
#endif
    if (argc != 3 && argc != 4)
        return Usage();
    if (argc == 4)
    {
        char *end;
        unsigned long value = strtoul(argv[3], &end, 10);
        if (*end || value < 1 || value > 3600)
            return Usage();
        seconds = value;
    }
    SetConsoleCtrlHandler(Stop, TRUE);
#ifdef CAST_VDP
    if (!_stricmp(argv[1], "vdp"))
    {
        uint64_t address = 0;
        unsigned i;
        if (strlen(argv[2]) != 12 || strspn(argv[2], "0123456789abcdefABCDEF") != 12)
            return Usage();
        for (i = 0; i < 12; ++i)
        {
            unsigned c = argv[2][i];
            address = (address << 4) | (c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
        }
        if (!address)
            return Usage();
        result = CastBluetooth(address, seconds * 1000);
    }
    else
#endif
#ifdef CAST_WFD
    if (!_stricmp(argv[1], "miracast") || !_stricmp(argv[1], "wfd"))
    {
        if (!_stricmp(argv[1], "miracast") && strspn(argv[2], "0123456789.") != strlen(argv[2]))
        {
            if (!CastDiscover(argv[2], receiver))
                return 1;
            argv[2] = receiver;
        }
        result = CastDisplay(argv[2], seconds * 1000, !_stricmp(argv[1], "miracast"), flags);
    }
    else if (!_stricmp(argv[1], "receive") || !_stricmp(argv[1], "receive-wfd"))
        result = CastListen(argv[2], seconds * 1000, !_stricmp(argv[1], "receive"), flags);
    else
#endif
        return Usage();
    if (original && original != HGDI_ERROR)
        SelectObject(offscreen, original);
    if (offscreen)
        DeleteDC(offscreen);
    if (image)
        DeleteObject(image);
    return result || CastCanceled() ? 0 : 1;
}
