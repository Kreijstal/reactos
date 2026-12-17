/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* DCE6 cursor plane, following Linux radeon_cursor.c and dce_ipp.c. The
 * 64x64 image lives outside the framebuffer visible to GDI.
 *
 * CUR_CONTROL CURSOR_MODE 2 reads premultiplied ARGB, 256 bytes a row.
 * Mode 0 (MONO) reads 2 bits a pixel, 16 bytes a row: pixel x sits in
 * bits 2 * (x % 4) of byte x / 4. The code (AND << 1) | XOR has GDI's
 * meaning: 0 CUR_COLOR1, 1 CUR_COLOR2, 2 the screen, 3 the screen
 * inverted. The layout was measured on the ARUBA: the DCP CRC of a mono
 * image matched the ARGB image of the same pixels, and each byte fill
 * gave the colour of its code (README.md, Hardware pointer). */
#define CURSOR_SIDE 64
#define CURSOR_BYTES (CURSOR_SIDE * CURSOR_SIDE * sizeof(ULONG))
#define CURSOR_MASK_ROW (CURSOR_SIDE / 8)
#define CURSOR_MONO_ROW (CURSOR_SIDE / 4)
#define CURSOR_MONO_BYTES (CURSOR_SIDE * CURSOR_MONO_ROW)
#define CURSOR_MODE_MONO 0
#define CURSOR_MODE_ARGB 2

/* The CURSOR_MODE that shows a VIDEO_POINTER_ATTRIBUTES shape of Length
 * bytes, or -1. Mono shapes are the AND mask followed by the XOR mask,
 * leftmost pixel in the most significant bit. */
static int
RadeonCursorMode(const VIDEO_POINTER_ATTRIBUTES *Shape, ULONG Length)
{
    ULONG Header = FIELD_OFFSET(VIDEO_POINTER_ATTRIBUTES, Pixels);

    if (Length < Header || Shape->Width != CURSOR_SIDE || Shape->Height != CURSOR_SIDE)
        return -1;
    if (Shape->Flags == VIDEO_MODE_COLOR_POINTER &&
        Shape->WidthInBytes == CURSOR_SIDE * sizeof(ULONG) &&
        Length - Header >= CURSOR_BYTES)
        return CURSOR_MODE_ARGB;
    if (Shape->Flags == VIDEO_MODE_MONO_POINTER &&
        Shape->WidthInBytes == CURSOR_MASK_ROW &&
        Length - Header >= 2 * CURSOR_SIDE * CURSOR_MASK_ROW)
        return CURSOR_MODE_MONO;
    return -1;
}

/* Pack a mono shape's two masks into the MONO image. */
static void
RadeonMonoCursor(UCHAR *Image, const UCHAR *Masks)
{
    ULONG Row, Column;

    for (Row = 0; Row < CURSOR_SIDE; ++Row)
    {
        const UCHAR *And = Masks + Row * CURSOR_MASK_ROW;
        const UCHAR *Xor = And + CURSOR_SIDE * CURSOR_MASK_ROW;
        UCHAR *Line = Image + Row * CURSOR_MONO_ROW;

        for (Column = 0; Column < CURSOR_MONO_ROW; ++Column)
            Line[Column] = 0;
        for (Column = 0; Column < CURSOR_SIDE; ++Column)
        {
            UCHAR Bit = (UCHAR)(0x80 >> (Column % 8));
            ULONG Code = (And[Column / 8] & Bit ? 2 : 0) | (Xor[Column / 8] & Bit ? 1 : 0);
            Line[Column / 4] |= (UCHAR)(Code << (Column % 4 * 2));
        }
    }
}
