/*
 * PROJECT:     ReactOS Generic Framebuffer Boot Video Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 *              or MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Main file
 * COPYRIGHT:   Copyright 2023-2026 Hermès Bélusca-Maïto <hermes.belusca-maito@reactos.org>
 */

#include "precomp.h"

#define NDEBUG
#include <debug.h>

/* Include the Boot-time (POST) display discovery helper functions */
#include <drivers/bootvid/framebuf.c>

/* Scaling of the bootvid 640x480 default virtual screen to the larger video framebuffer */
#define SCALING_SUPPORT
#define SCALING_PROPORTIONAL

/* Keep borders black or controlled with palette */
// #define COLORED_BORDERS


/* GLOBALS ********************************************************************/

#define BB_PIXEL(x, y) \
    ((PUCHAR)BackBuffer + (y) * SCREEN_WIDTH + (x))

#define FB_PIXEL(x, y) \
    ((PUCHAR)FrameBufferStart + (PanV + VidpYScale * (y)) * BytesPerScanLine \
                              + (PanH + VidpXScale * (x)) * BytesPerPixel)

static ULONG_PTR FrameBufferStart = 0;
static ULONG FrameBufferSize;
static ULONG ScreenWidth, ScreenHeight, BytesPerScanLine;
static UCHAR BytesPerPixel;
/*
 * The backbuffer holds the 8-bit indexed color screen image (plus the
 * preserved row) in ordinary cached RAM. It is the only copy we ever read:
 * the framebuffer is mapped write-combined or uncached, and reading it back,
 * or an uncached backbuffer, costs a slow bus transaction per access.
 * The framebuffer is only ever written, from LineBuffer, which holds one
 * expanded and X-scaled scanline.
 */
static PUCHAR BackBuffer = NULL;
static SIZE_T BackBufferSize;
static PULONG LineBuffer = NULL;
/* Whether the visible framebuffer shows exactly the backbuffer contents.
 * It does not at first when the display is not reset, e.g. on UEFI where
 * the firmware logo is kept, until the whole screen gets redrawn. */
static BOOLEAN FrameBufferInSync = FALSE;
#define TAG_BOOTVID 'BtoB'

#ifdef SCALING_SUPPORT
static USHORT VidpXScale = 1;
static USHORT VidpYScale = 1;
#else
#define VidpXScale 1
#define VidpYScale 1
#endif
static ULONG PanH, PanV;

static RGBQUAD CachedPalette[BV_MAX_COLORS];


/* PRIVATE FUNCTIONS *********************************************************/

/*
 * Write Width backbuffer pixels of row Top, starting at Left, to the
 * framebuffer, applying the scaling. The framebuffer is never read.
 */
static VOID
FlushSpan(
    _In_ ULONG Left,
    _In_ ULONG Top,
    _In_ ULONG Width)
{
    PUCHAR Back = BB_PIXEL(Left, Top);
    PUCHAR Frame = FB_PIXEL(Left, Top);
    PULONG Pixel = LineBuffer;
    ULONG Size = VidpXScale * Width * sizeof(ULONG);
    ULONG x, i;

    for (x = Width; x > 0; --x)
    {
        ULONG Color = CachedPalette[*Back++];
        for (i = VidpXScale; i > 0; --i)
            *Pixel++ = Color;
    }

    for (i = VidpYScale; i > 0; --i)
    {
        RtlCopyMemory(Frame, LineBuffer, Size);
        Frame += BytesPerScanLine;
    }
}

/*
 * Replace Width backbuffer pixels of row Top, starting at Left, with
 * the ones at Source, and write only the span that changed to the
 * framebuffer. Rows of text mostly keep their black background, so
 * this saves most of the framebuffer traffic when scrolling.
 */
static VOID
UpdateRow(
    _In_ ULONG Left,
    _In_ ULONG Top,
    _In_ ULONG Width,
    _In_reads_(Width) const UCHAR* Source)
{
    PUCHAR Back = BB_PIXEL(Left, Top);
    ULONG First, Last;

    /* Rewrite the whole row if the framebuffer may show something else */
    if (!FrameBufferInSync)
    {
        RtlMoveMemory(Back, Source, Width);
        FlushSpan(Left, Top, Width);
        return;
    }

    for (First = 0; First < Width; ++First)
    {
        if (Back[First] != Source[First])
            break;
    }
    if (First == Width)
        return;

    for (Last = Width - 1; Last > First; --Last)
    {
        if (Back[Last] != Source[Last])
            break;
    }

    RtlMoveMemory(Back + First, Source + First, Last - First + 1);
    FlushSpan(Left + First, Top, Last - First + 1);
}

static VOID
ApplyPalette(VOID)
{
    ULONG y;
#ifdef COLORED_BORDERS
    PULONG Frame = (PULONG)FrameBufferStart;
    ULONG x;

    /* Top border */
    for (x = 0; x < PanV * ScreenWidth; ++x)
    {
        *Frame++ = CachedPalette[BV_COLOR_BLACK];
    }

    /* Left border */
    for (y = 0; y < VidpYScale * SCREEN_HEIGHT; ++y)
    {
        // Frame = (PULONG)(FrameBufferStart + FB_OFFSET(-(LONG)PanH, y));
        Frame = (PULONG)(FrameBufferStart + (PanV + y) * BytesPerScanLine);
        for (x = 0; x < PanH; ++x)
        {
            *Frame++ = CachedPalette[BV_COLOR_BLACK];
        }
    }
#endif // COLORED_BORDERS

    /* Screen redraw */
    for (y = 0; y < SCREEN_HEIGHT; ++y)
    {
        FlushSpan(0, y, SCREEN_WIDTH);
    }
    FrameBufferInSync = TRUE;

#ifdef COLORED_BORDERS
    /* Right border */
    for (y = 0; y < VidpYScale * SCREEN_HEIGHT; ++y)
    {
        // Frame = (PULONG)(FrameBufferStart + FB_OFFSET(SCREEN_WIDTH, y));
        Frame = (PULONG)(FrameBufferStart + (PanV + y) * BytesPerScanLine + (PanH + VidpXScale * SCREEN_WIDTH) * BytesPerPixel);
        for (x = 0; x < PanH; ++x)
        {
            *Frame++ = CachedPalette[BV_COLOR_BLACK];
        }
    }

    /* Bottom border */
    // Frame = (PULONG)(FrameBufferStart + FB_OFFSET(-(LONG)PanH, SCREEN_HEIGHT));
    Frame = (PULONG)(FrameBufferStart + (PanV + VidpYScale * SCREEN_HEIGHT) * BytesPerScanLine);
    for (x = 0; x < PanV * ScreenWidth; ++x)
    {
        *Frame++ = CachedPalette[BV_COLOR_BLACK];
    }
#endif // COLORED_BORDERS
}

/* PUBLIC FUNCTIONS **********************************************************/

BOOLEAN
NTAPI
VidInitializeEx(
    _In_ INT Phase,
    _In_ BOOLEAN SetMode,
    _In_opt_ PVOID LoaderBlock)
{
    PHYSICAL_ADDRESS FrameBuffer;
    PHYSICAL_ADDRESS VramAddress;
    ULONG VramSize;
    CM_FRAMEBUF_DEVICE_DATA VideoConfigData; /* Configuration data from hardware tree */
    INTERFACE_TYPE Interface;
    ULONG BusNumber;
    NTSTATUS Status;

    // FIXME: Support Phase <= 0 and LoaderBlock parameter.
    if (Phase <= 0)
    {
        UNIMPLEMENTED;
        return FALSE;
    }
    DBG_UNREFERENCED_PARAMETER(LoaderBlock);

    /* Find boot-time framebuffer display information from the LoaderBlock */
    Status = FindBootDisplay(&VramAddress,
                             &VramSize,
                             &VideoConfigData,
                             NULL, // MonitorConfigData
                             &Interface,
                             &BusNumber);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Boot framebuffer does not exist!\n");
        return FALSE;
    }

    /* The VRAM address must be page-aligned */
    if (VramAddress.QuadPart % PAGE_SIZE != 0) // DPRINTed for diagnostics on some systems
        DPRINT1("** VramAddress 0x%I64X isn't PAGE_SIZE aligned\n", VramAddress.QuadPart);
    ASSERT(VramAddress.QuadPart % PAGE_SIZE == 0);
    if (VramSize % PAGE_SIZE != 0)
        DPRINT1("** VramSize %lu (0x%lx) isn't multiple of PAGE_SIZE\n", VramSize, VramSize);
    // ASSERT(VramSize % PAGE_SIZE == 0); // This assert may fail, e.g. 800x600@32bpp UEFI GOP display

    /* Retrieve the framebuffer address, its visible screen dimensions, and its attributes */
    FrameBuffer.QuadPart = VramAddress.QuadPart + VideoConfigData.FrameBufferOffset;
    ScreenWidth  = VideoConfigData.ScreenWidth;
    ScreenHeight = VideoConfigData.ScreenHeight;
    if (ScreenWidth < SCREEN_WIDTH || ScreenHeight < SCREEN_HEIGHT)
    {
        DPRINT1("Unsupported screen resolution!\n");
        return FALSE;
    }

    BytesPerPixel = (VideoConfigData.BitsPerPixel + 7) / 8; // Round up to nearest byte.
    ASSERT(BytesPerPixel >= 1 && BytesPerPixel <= 4);
    if (BytesPerPixel != 4)
    {
        UNIMPLEMENTED;
        DPRINT1("Unsupported BytesPerPixel = %u\n", BytesPerPixel);
        return FALSE;
    }

    ASSERT(ScreenWidth <= VideoConfigData.PixelsPerScanLine);
    BytesPerScanLine = VideoConfigData.PixelsPerScanLine * BytesPerPixel;
    if (BytesPerScanLine < 1)
    {
        DPRINT1("Invalid BytesPerScanLine = %lu\n", BytesPerScanLine);
        return FALSE;
    }

    /* Compute the visible framebuffer size */
    FrameBufferSize = ScreenHeight * BytesPerScanLine;

    /* Verify that the framebuffer actually fits inside the video RAM */
    if (FrameBuffer.QuadPart + FrameBufferSize > VramAddress.QuadPart + VramSize)
    {
        DPRINT1("The framebuffer exceeds video memory bounds!\n");
        return FALSE;
    }

    /* Translate the framebuffer from bus-relative to physical address */
    PHYSICAL_ADDRESS TranslatedAddress;
    ULONG AddressSpace = 0; /* MMIO space */
    if (!BootTranslateBusAddress(Interface,
                                 BusNumber,
                                 FrameBuffer,
                                 &AddressSpace,
                                 &TranslatedAddress))
    {
        DPRINT1("Could not translate framebuffer bus address 0x%I64X\n", FrameBuffer.QuadPart);
        return FALSE;
    }

    /* Map it into system space if necessary */
    ULONG MappedSize = 0;
    PVOID FrameBufferBase = NULL;
    if (AddressSpace == 0)
    {
        /* Calculate page-aligned address and size for MmMapIoSpace() */
        FrameBuffer.HighPart = TranslatedAddress.HighPart;
        FrameBuffer.LowPart  = ALIGN_DOWN_BY(TranslatedAddress.LowPart, PAGE_SIZE);
        MappedSize = FrameBufferSize;
        MappedSize += (ULONG)(TranslatedAddress.QuadPart - FrameBuffer.QuadPart); // BYTE_OFFSET()
        MappedSize = ROUND_TO_PAGES(MappedSize);
        /* Essentially MmMapVideoDisplay() */
        FrameBufferBase = MmMapIoSpace(FrameBuffer, MappedSize, MmFrameBufferCached);
        if (!FrameBufferBase)
            FrameBufferBase = MmMapIoSpace(FrameBuffer, MappedSize, MmNonCached);
        if (!FrameBufferBase)
        {
            DPRINT1("Could not map framebuffer 0x%I64X (%lu bytes)\n",
                    FrameBuffer.QuadPart, MappedSize);
            goto Failure;
        }
        FrameBufferStart = (ULONG_PTR)FrameBufferBase;
        FrameBufferStart += (TranslatedAddress.QuadPart - FrameBuffer.QuadPart); // BYTE_OFFSET()
    }
    else
    {
        /* The base is the translated address, no need to map */
        FrameBufferStart = (ULONG_PTR)TranslatedAddress.QuadPart;
    }


    /*
     * Allocate the backbuffer that contains the 8-bit indexed color
     * screen image, plus preserved row data, followed by the scanline
     * buffer, in cached RAM. Do not place it in the hidden part of the
     * video memory, nor map it uncached: it is read on every scroll.
     */
    if (!BackBuffer)
    {
        SIZE_T AllocSize;

        BackBufferSize = SCREEN_WIDTH * (SCREEN_HEIGHT + (BOOTCHAR_HEIGHT + 1));
        BackBufferSize = ALIGN_UP_BY(BackBufferSize, sizeof(ULONG));
        AllocSize = BackBufferSize + ScreenWidth * sizeof(ULONG);
        BackBuffer = ExAllocatePoolWithTag(NonPagedPool, AllocSize, TAG_BOOTVID);
        if (!BackBuffer)
        {
            DPRINT1("Could not allocate backbuffer (size: %lu)\n", (ULONG)AllocSize);
            goto Failure;
        }
        RtlZeroMemory(BackBuffer, AllocSize);
        LineBuffer = (PULONG)(BackBuffer + BackBufferSize);
    }

#ifdef SCALING_SUPPORT
    /* Compute autoscaling; only integer (not fractional) scaling is supported */
    VidpXScale = ScreenWidth / SCREEN_WIDTH;
    VidpYScale = ScreenHeight / SCREEN_HEIGHT;
    ASSERT(VidpXScale >= 1);
    ASSERT(VidpYScale >= 1);
#ifdef SCALING_PROPORTIONAL
    VidpXScale = min(VidpXScale, VidpYScale);
    VidpYScale = VidpXScale;
#endif
    DPRINT1("Scaling X = %hu, Y = %hu\n", VidpXScale, VidpYScale);
#endif // SCALING_SUPPORT

    /* Calculate left/right and top/bottom border values
     * to keep the displayed area centered on the screen */
    PanH = (ScreenWidth - VidpXScale * SCREEN_WIDTH) / 2;
    PanV = (ScreenHeight - VidpYScale * SCREEN_HEIGHT) / 2;
    DPRINT1("Borders X = %lu, Y = %lu\n", PanH, PanV);

    /* Reset the video mode if requested */
    if (SetMode)
        VidResetDisplay(TRUE);

    return TRUE;

Failure:
    /* We failed somewhere; unmap the framebuffer if we mapped it */
    if (FrameBufferBase && (AddressSpace == 0))
        MmUnmapIoSpace(FrameBufferBase, MappedSize);

    return FALSE;
}

VOID
NTAPI
VidCleanUp(VOID)
{
    /* Just fill the screen black */
    VidSolidColorFill(0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1, BV_COLOR_BLACK);
}

VOID
ResetDisplay(
    _In_ BOOLEAN SetMode)
{
    RtlZeroMemory(BackBuffer, BackBufferSize);
    RtlZeroMemory((PVOID)FrameBufferStart, FrameBufferSize);

    /* Re-initialize the palette and fill the screen black */
    InitializePalette();
    VidSolidColorFill(0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1, BV_COLOR_BLACK);
    FrameBufferInSync = TRUE;
}

VOID
InitPaletteWithTable(
    _In_reads_(Count) const ULONG* Table,
    _In_ ULONG Count)
{
    const ULONG* Entry = Table;
    ULONG i;
    BOOLEAN HasChanged = FALSE;

    for (i = 0; i < Count; i++, Entry++)
    {
        HasChanged |= !!((CachedPalette[i] ^ *Entry) & 0x00FFFFFF);
        CachedPalette[i] = *Entry | 0xFF000000;
    }

    /* Re-apply the palette if it has changed */
    if (HasChanged)
        ApplyPalette();
}

VOID
SetPixel(
    _In_ ULONG Left,
    _In_ ULONG Top,
    _In_ UCHAR Color)
{
    PUCHAR Back = BB_PIXEL(Left, Top);
    PULONG Frame = (PULONG)FB_PIXEL(Left, Top);

    *Back = Color;
    for (ULONG i = VidpYScale; i > 0; --i)
    {
        PULONG Pixel = Frame;
        for (ULONG j = VidpXScale; j > 0; --j)
            *Pixel++ = CachedPalette[Color];
        Frame = (PULONG)((ULONG_PTR)Frame + BytesPerScanLine);
    }
}

VOID
PreserveRow(
    _In_ ULONG CurrentTop,
    _In_ ULONG Height,
    _In_ BOOLEAN Restore)
{
    if (Restore)
    {
        /* Restore the row from the contents saved off-screen,
         * and mirror the pixels that changed to the framebuffer */
        PUCHAR Saved = BB_PIXEL(0, SCREEN_HEIGHT);
        for (ULONG y = 0; y < Height; ++y, Saved += SCREEN_WIDTH)
        {
            UpdateRow(0, CurrentTop + y, SCREEN_WIDTH, Saved);
        }
    }
    else
    {
        /* Preserve the row by saving its contents off-screen */
        RtlCopyMemory(BB_PIXEL(0, SCREEN_HEIGHT), BB_PIXEL(0, CurrentTop),
                      Height * SCREEN_WIDTH);
    }
}

VOID
DoScroll(
    _In_ ULONG Scroll)
{
    ULONG RowSize = VidpScrollRegion.Right - VidpScrollRegion.Left + 1;

    /*
     * Scroll the backbuffer, top to bottom, so each source row is read
     * before it gets overwritten, and write only what changed to the
     * framebuffer. The framebuffer is never read back.
     */
    for (ULONG Top = VidpScrollRegion.Top; Top <= VidpScrollRegion.Bottom; ++Top)
    {
        UpdateRow(VidpScrollRegion.Left, Top, RowSize,
                  BB_PIXEL(VidpScrollRegion.Left, Top + Scroll));
    }
}

VOID
DisplayCharacter(
    _In_ CHAR Character,
    _In_ ULONG Left,
    _In_ ULONG Top,
    _In_ ULONG TextColor,
    _In_ ULONG BackColor)
{
    /* Get the font line for this character */
    const UCHAR* FontChar = GetFontPtr(Character);

    /* Loop each pixel height */
    for (ULONG y = Top; y < Top + BOOTCHAR_HEIGHT; ++y, FontChar += FONT_PTR_DELTA)
    {
        /* Loop each pixel width */
        ULONG x = Left;
        for (UCHAR bit = 1 << (BOOTCHAR_WIDTH - 1); bit > 0; bit >>= 1, ++x)
        {
            /* If we should draw this pixel, use the text color. Otherwise
             * this is a background pixel, draw it unless it's transparent. */
            if (*FontChar & bit)
                SetPixel(x, y, (UCHAR)TextColor);
            else if (BackColor < BV_COLOR_NONE)
                SetPixel(x, y, (UCHAR)BackColor);
        }
    }
}

VOID
NTAPI
VidSolidColorFill(
    _In_ ULONG Left,
    _In_ ULONG Top,
    _In_ ULONG Right,
    _In_ ULONG Bottom,
    _In_ UCHAR Color)
{
    for (; Top <= Bottom; ++Top)
    {
        RtlFillMemory(BB_PIXEL(Left, Top), Right - Left + 1, Color);
        FlushSpan(Left, Top, Right - Left + 1);
    }
}

VOID
NTAPI
VidScreenToBufferBlt(
    _Out_writes_bytes_all_(Height * Stride) PUCHAR Buffer,
    _In_ ULONG Left,
    _In_ ULONG Top,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ ULONG Stride)
{
    ULONG x, y;

    /* Clear the destination buffer */
    RtlZeroMemory(Buffer, Height * Stride);

    /* Start the outer Y height loop */
    for (y = 0; y < Height; ++y)
    {
        /* Set current scanline */
        PUCHAR Back = BB_PIXEL(Left, Top + y);
        PUCHAR Buf = Buffer + y * Stride;

        /* Start the X inner loop */
        for (x = 0; x < Width; x += sizeof(USHORT))
        {
            /* Read the current value */
            *Buf = (*Back++ & 0xF) << 4;
            *Buf |= *Back++ & 0xF;
            Buf++;
        }
    }
}

/* EOF */
