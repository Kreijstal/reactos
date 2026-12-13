/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* Buffered videoport requests. Never accept addresses or methods from GDI. */
#define IOCTL_FB_QUERY_UPLOAD CTL_CODE(FILE_DEVICE_VIDEO, 0x982, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_FB_UPLOAD CTL_CODE(FILE_DEVICE_VIDEO, 0x983, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define FB_MAX_PIXELS  1000u
typedef struct
{
    ULONG X, Y, Count;
    ULONG Pixels[FB_MAX_PIXELS];
} FB_UPLOAD;
