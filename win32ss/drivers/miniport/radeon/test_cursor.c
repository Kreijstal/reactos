/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host test of the hardware pointer: framebuf's DrvSetPointerShape hands
 * the shape to radeonfb's cursor.h, and a model of the DCE6 cursor
 * composes it over the screen. Each shape must look as GDI draws it:
 * screen AND mask XOR mask for monochrome shapes. A shape the cursor
 * cannot show must be declined, so that GDI draws it.
 *
 * cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_cursor.c -o "$TMPDIR/cursor"
 */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UCHAR, BYTE;
typedef int16_t SHORT;
typedef int32_t LONG;
typedef uint32_t ULONG, FLONG, *PULONG;
typedef int BOOL;
typedef void VOID;
#define TRUE 1
#define FALSE 0
#define IN
#define APIENTRY
#define FIELD_OFFSET offsetof

#define VIDEO_MODE_MONO_POINTER 0x02
#define VIDEO_MODE_COLOR_POINTER 0x04
typedef struct
{
    ULONG Flags, Width, Height, WidthInBytes, Enable;
    SHORT Column, Row;
    UCHAR Pixels[1];
} VIDEO_POINTER_ATTRIBUTES, *PVIDEO_POINTER_ATTRIBUTES;
typedef struct { SHORT Column, Row; } VIDEO_POINTER_POSITION;

#define _FRAMEBUF_PCH_
#define FRAMEBUF_CURSOR_SIDE 64
#define FRAMEBUF_CURSOR_BYTES (FIELD_OFFSET(VIDEO_POINTER_ATTRIBUTES, Pixels) + \
                               FRAMEBUF_CURSOR_SIDE * FRAMEBUF_CURSOR_SIDE * sizeof(ULONG))
#define BMF_1BPP 1
#define BMF_32BPP 6
#define SPS_DECLINE 1
#define SPS_ACCEPT_NOEXCLUDE 2
#define SPS_ALPHA 0x10
enum { IOCTL_VIDEO_SET_POINTER_ATTR = 1, IOCTL_VIDEO_SET_POINTER_POSITION,
       IOCTL_VIDEO_DISABLE_POINTER };
typedef struct { LONG x, y; } POINTL;
typedef struct { LONG left, top, right, bottom; } RECTL;
typedef struct { int Unused; } XLATEOBJ;
typedef struct
{
    ULONG hDriver;
    BOOL SoftwarePointer, MonoCursor;
    POINTL CursorHotSpot;
    PVIDEO_POINTER_ATTRIBUTES CursorShape;
} PDEV, *PPDEV;
typedef struct
{
    void *dhpdev;
    ULONG iBitmapFormat;
    LONG lDelta;
    struct { LONG cx, cy; } sizlBitmap;
    void *pvScan0;
} SURFOBJ;

/* radeonfb: the shape check and image the cursor plane reads. */
#include "cursor.h"
static int CursorMode = -1, CursorOn, CursorX, CursorY;
static UCHAR CursorImage[CURSOR_BYTES];
static ULONG Rejected;

static ULONG
EngDeviceIoControl(ULONG Handle, ULONG Code, void *In, ULONG Size, void *Out,
                   ULONG Length, ULONG *Returned)
{
    PVIDEO_POINTER_ATTRIBUTES Shape = In;
    VIDEO_POINTER_POSITION *Position = In;
    int Mode;

    assert(Handle == 42 && !Out && !Length && Returned);
    if (Code == IOCTL_VIDEO_DISABLE_POINTER)
    {
        CursorOn = 0;
        return 0;
    }
    if (Code == IOCTL_VIDEO_SET_POINTER_POSITION)
    {
        assert(Size >= sizeof(*Position) && CursorMode >= 0);
        CursorOn = 1;
        CursorX = Position->Column;
        CursorY = Position->Row;
        return 0;
    }
    assert(Code == IOCTL_VIDEO_SET_POINTER_ATTR);
    Mode = RadeonCursorMode(Shape, Size);
    if (Mode < 0)
    {
        ++Rejected;
        return 87;
    }
    if (Mode == CURSOR_MODE_MONO)
        RadeonMonoCursor(CursorImage, Shape->Pixels);
    else
        memcpy(CursorImage, Shape->Pixels, CURSOR_BYTES);
    CursorMode = Mode;
    CursorOn = Shape->Enable != 0;
    CursorX = Shape->Column;
    CursorY = Shape->Row;
    return 0;
}

static ULONG SoftwareMoves;
static VOID EngMovePointer(SURFOBJ *Surface, LONG X, LONG Y, RECTL *Rect)
{
    (void)Surface; (void)X; (void)Y; (void)Rect;
    ++SoftwareMoves;
}

/* GDI passes the translation and exclusion arguments framebuf ignores. */
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "../../displays/framebuf/pointer.c"
#pragma GCC diagnostic warning "-Wunused-parameter"

/* The screen as the panel shows it, cursor composed by the DCE6 model:
 * MONO codes as measured (CUR_COLOR1 black, CUR_COLOR2 white), ARGB
 * premultiplied. */
#define SCREEN 96
static ULONG Screen[SCREEN][SCREEN];

static ULONG
Shown(LONG X, LONG Y)
{
    LONG Cx = X - CursorX, Cy = Y - CursorY;
    ULONG Under = Screen[Y][X];

    if (!CursorOn || Cx < 0 || Cy < 0 || Cx >= CURSOR_SIDE || Cy >= CURSOR_SIDE)
        return Under;
    if (CursorMode == CURSOR_MODE_MONO)
    {
        ULONG Code = CursorImage[Cy * CURSOR_MONO_ROW + Cx / 4] >> (Cx % 4 * 2) & 3;
        return Code == 0 ? 0 : Code == 1 ? 0xffffff : Code == 2 ? Under : ~Under & 0xffffff;
    }
    else
    {
        ULONG Argb = ((ULONG *)CursorImage)[Cy * CURSOR_SIDE + Cx], Alpha = Argb >> 24, Out = 0, C;
        for (C = 0; C < 24; C += 8)
            Out |= (((Argb >> C) & 255) + ((Under >> C) & 255) * (255 - Alpha) / 255) << C;
        return Out;
    }
}

/* A 1 bpp GDI pointer: AND rows then XOR rows. */
typedef struct
{
    SURFOBJ Surface;
    UCHAR Bits[2 * 32 * 4];
    LONG Width, Height;
} MASK;

static void
MakeMask(MASK *M, LONG Width, LONG Height, const char *const *Rows)
{
    LONG X, Y;
    memset(M, 0, sizeof(*M));
    M->Width = Width;
    M->Height = Height;
    M->Surface.iBitmapFormat = BMF_1BPP;
    M->Surface.lDelta = 4;
    M->Surface.sizlBitmap.cx = Width;
    M->Surface.sizlBitmap.cy = 2 * Height;
    M->Surface.pvScan0 = M->Bits;
    /* '.' black, '#' white, ' ' transparent, 'x' inverted. Bits beyond
     * the width are set to catch a converter that reads them. */
    memset(M->Bits, 0xff, sizeof(M->Bits));
    for (Y = 0; Y < Height; ++Y)
        for (X = 0; X < Width; ++X)
        {
            UCHAR Bit = (UCHAR)(0x80 >> (X % 8));
            char C = Rows[Y][X];
            UCHAR *And = &M->Bits[Y * 4 + X / 8], *Xor = &M->Bits[(Height + Y) * 4 + X / 8];
            *And = (UCHAR)(C == ' ' || C == 'x' ? *And | Bit : *And & ~Bit);
            *Xor = (UCHAR)(C == '#' || C == 'x' ? *Xor | Bit : *Xor & ~Bit);
        }
}

/* What GDI draws for a monochrome pointer: screen AND mask XOR mask. */
static ULONG
GdiShown(const MASK *M, LONG Left, LONG Top, LONG X, LONG Y)
{
    LONG Cx = X - Left, Cy = Y - Top;
    ULONG And, Xor;
    if (Cx < 0 || Cy < 0 || Cx >= M->Width || Cy >= M->Height)
        return Screen[Y][X];
    And = M->Bits[Cy * 4 + Cx / 8] & (0x80 >> (Cx % 8)) ? 0xffffff : 0;
    Xor = M->Bits[(M->Height + Cy) * 4 + Cx / 8] & (0x80 >> (Cx % 8)) ? 0xffffff : 0;
    return (Screen[Y][X] & And) ^ Xor;
}

static ULONG
CompareMono(const MASK *M, LONG Left, LONG Top)
{
    LONG X, Y;
    ULONG Bad = 0;
    for (Y = 0; Y < SCREEN; ++Y)
        for (X = 0; X < SCREEN; ++X)
            Bad += Shown(X, Y) != GdiShown(M, Left, Top, X, Y);
    return Bad;
}

static const char *const IBeam[] = {
    "xxx xxx  ",
    "   x     ",
    "   x     ",
    "   x  .# ",
    "   x  #. ",
    "   x     ",
    "xxx xxx  ",
};
static const char *const Arrow[] = {
    ".          ",
    "..         ",
    ".#.        ",
    ".##.       ",
    ".###.      ",
    ".####.     ",
    ".#####.    ",
    ".##....    ",
    "..         ",
};

int
main(void)
{
    PDEV Dev = { 42, FALSE, FALSE, { 0, 0 }, NULL };
    SURFOBJ Primary = { &Dev, BMF_32BPP, 0, { SCREEN, SCREEN }, NULL };
    MASK Beam, Pointer;
    ULONG Argb[16 * 16], X, Y, Result;
    SURFOBJ Color = { NULL, BMF_32BPP, 16 * 4, { 16, 16 }, Argb };

    srand(7);
    for (Y = 0; Y < SCREEN; ++Y)
        for (X = 0; X < SCREEN; ++X)
            Screen[Y][X] = ((ULONG)rand() << 8 ^ (ULONG)rand()) & 0xffffff;
    Dev.CursorShape = malloc(FRAMEBUF_CURSOR_BYTES);
    assert(Dev.CursorShape);
    MakeMask(&Beam, 9, 7, IBeam);
    MakeMask(&Pointer, 11, 9, Arrow);

    /* Without the mono pointer, the inverting I-beam stays with GDI and
     * the arrow goes out as ARGB. */
    Result = DrvSetPointerShape(&Primary, &Beam.Surface, NULL, NULL, 4, 3, 30, 40, NULL, 0);
    assert(Result == SPS_DECLINE && Dev.SoftwarePointer);
    Result = DrvSetPointerShape(&Primary, &Pointer.Surface, NULL, NULL, 0, 0, 20, 25, NULL, 0);
    assert(Result == SPS_ACCEPT_NOEXCLUDE && !Dev.SoftwarePointer);
    assert(CursorMode == CURSOR_MODE_ARGB && CursorOn && CompareMono(&Pointer, 20, 25) == 0);

    /* With it, both go to the cursor plane and look as GDI draws them,
     * inverted pixels and padding included, at any position. */
    Dev.MonoCursor = TRUE;
    Result = DrvSetPointerShape(&Primary, &Beam.Surface, NULL, NULL, 4, 3, 30, 40, NULL, 0);
    assert(Result == SPS_ACCEPT_NOEXCLUDE && !Dev.SoftwarePointer);
    assert(CursorMode == CURSOR_MODE_MONO && CursorOn);
    assert(CompareMono(&Beam, 26, 37) == 0);
    DrvMovePointer(&Primary, 2, 1, NULL);
    assert(CompareMono(&Beam, -2, -2) == 0);
    DrvMovePointer(&Primary, 93, 94, NULL);
    assert(CompareMono(&Beam, 89, 91) == 0 && SoftwareMoves == 0);
    Result = DrvSetPointerShape(&Primary, &Pointer.Surface, NULL, NULL, 0, 0, 20, 25, NULL, 0);
    assert(Result == SPS_ACCEPT_NOEXCLUDE && CursorMode == CURSOR_MODE_MONO);
    assert(CompareMono(&Pointer, 20, 25) == 0);
    DrvMovePointer(&Primary, -1, -1, NULL);
    assert(!CursorOn);

    /* Alpha colour shapes stay ARGB; without SPS_ALPHA GDI draws them. */
    for (X = 0; X < 16 * 16; ++X)
        Argb[X] = X % 3 ? 0xff102030 : 0;
    Result = DrvSetPointerShape(&Primary, &Beam.Surface, &Color, NULL, 0, 0, 10, 10, NULL, SPS_ALPHA);
    assert(Result == SPS_ACCEPT_NOEXCLUDE && CursorMode == CURSOR_MODE_ARGB);
    assert(Shown(10, 10) == Screen[10][10] && Shown(11, 10) == 0x102030);
    Result = DrvSetPointerShape(&Primary, &Beam.Surface, &Color, NULL, 0, 0, 10, 10, NULL, 0);
    assert(Result == SPS_DECLINE && Dev.SoftwarePointer);

    /* The miniport refuses shapes it would misread. */
    Rejected = 0;
    {
        PVIDEO_POINTER_ATTRIBUTES S = Dev.CursorShape;
        ULONG Header = FIELD_OFFSET(VIDEO_POINTER_ATTRIBUTES, Pixels);
        memset(S, 0, FRAMEBUF_CURSOR_BYTES);
        S->Width = S->Height = 64;
        S->Flags = VIDEO_MODE_MONO_POINTER;
        S->WidthInBytes = 8;
        assert(RadeonCursorMode(S, Header + 2 * 64 * 8) == CURSOR_MODE_MONO);
        assert(RadeonCursorMode(S, Header + 2 * 64 * 8 - 1) < 0);
        S->WidthInBytes = 256;
        assert(RadeonCursorMode(S, FRAMEBUF_CURSOR_BYTES) < 0);
        S->Flags = VIDEO_MODE_COLOR_POINTER;
        assert(RadeonCursorMode(S, FRAMEBUF_CURSOR_BYTES) == CURSOR_MODE_ARGB);
        assert(RadeonCursorMode(S, FRAMEBUF_CURSOR_BYTES - 1) < 0);
        S->Height = 32;
        assert(RadeonCursorMode(S, FRAMEBUF_CURSOR_BYTES) < 0);
        S->Flags = VIDEO_MODE_MONO_POINTER | VIDEO_MODE_COLOR_POINTER;
        S->Height = 64;
        assert(RadeonCursorMode(S, FRAMEBUF_CURSOR_BYTES) < 0);
        assert(RadeonCursorMode(S, 4) < 0);
    }
    free(Dev.CursorShape);
    printf("cursor: PASS\n");
    return 0;
}
