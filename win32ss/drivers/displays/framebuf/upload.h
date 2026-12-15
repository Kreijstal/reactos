/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* Private mode tags opt adapters into the generic framebuf upload path. */
#define FRAMEBUF_UPLOAD        0x444d4130UL
#define FRAMEBUF_UPLOAD_CURSOR 0x444d4131UL

/* Buffered videoport requests. Never accept addresses or methods from GDI. */
#define IOCTL_FB_QUERY_UPLOAD CTL_CODE(FILE_DEVICE_VIDEO, 0x982, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_FB_UPLOAD CTL_CODE(FILE_DEVICE_VIDEO, 0x983, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define FB_MAX_PIXELS  1000u
typedef struct
{
    ULONG X, Y, Count;
    ULONG Pixels[FB_MAX_PIXELS];
} FB_UPLOAD;

/* GPU 2D operations on the visible primary. The miniport validates every
 * rectangle before it queues the first packet, so a refused request leaves
 * the screen untouched and GDI can draw it in software instead. Rectangles
 * run in the order given; GDI enumerates them so that an overlapping copy
 * reads each source pixel before it is overwritten. */
#define IOCTL_FB_QUERY_BLIT CTL_CODE(FILE_DEVICE_VIDEO, 0x985, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_FB_BLIT CTL_CODE(FILE_DEVICE_VIDEO, 0x986, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define FB_BLIT_COPY   1u /* Source pixel of (x, y) is (x + Dx, y + Dy). */
#define FB_BLIT_FILL   2u /* Every pixel becomes Color. */
#define FB_MAX_RECTS   64u
#define FB_MIN_SHIFT   8u /* Narrower same-row moves stay in software. */
typedef struct { LONG left, top, right, bottom; } FB_RECT; /* RECTL layout */
typedef struct
{
    ULONG Op, Color;
    LONG Dx, Dy;
    ULONG Count;
    FB_RECT Rects[FB_MAX_RECTS];
} FB_BLIT;
