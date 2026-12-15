/* SPDX-License-Identifier: GPL-2.0-or-later
 * Upload clipped, identity-translated 32-bit SRCCOPY spans to the miniport,
 * and let it copy within the primary or fill it with a solid color.
 * GDI retains responsibility for all other raster operations.
 */
#include "framebuf.h"
#include "upload.h"
#if defined(RADEON_ARUBA_GFX_PROBE) && !defined(RADEON_HOST_TEST)
#include <intrin.h>
#endif

/* Send the queued rectangles. Returns FALSE if the miniport refused them. */
static BOOL
FbSendBlit(PPDEV Dev, FB_BLIT *Blit)
{
    ULONG Returned;
    BOOL Ok = TRUE;
    if (Blit->Count)
        Ok = !EngDeviceIoControl(Dev->hDriver, IOCTL_FB_BLIT, Blit,
                                 FIELD_OFFSET(FB_BLIT, Rects) + Blit->Count * sizeof(FB_RECT),
                                 NULL, 0, &Returned);
    Blit->Count = 0;
    return Ok;
}

static BOOL
FbQueueRect(PPDEV Dev, FB_BLIT *Blit, const RECTL *Bounds, const RECTL *Part, ULONG *Batches)
{
    FB_RECT *Out = &Blit->Rects[Blit->Count];
    Out->left = max(Bounds->left, Part->left);
    Out->top = max(Bounds->top, Part->top);
    Out->right = min(Bounds->right, Part->right);
    Out->bottom = min(Bounds->bottom, Part->bottom);
    if (Out->left >= Out->right || Out->top >= Out->bottom)
        return TRUE;
    if (++Blit->Count < FB_MAX_RECTS)
        return TRUE;
    ++*Batches;
    return FbSendBlit(Dev, Blit);
}

/* Copy within the primary or fill it with a solid color on the GPU.
 * Returns 1 when drawn, 0 to fall back to GDI before anything was queued,
 * and -1 if the miniport failed a later batch of an overlapping copy. */
static int
FbGpuBlit(PPDEV Dev, SURFOBJ *Dst, SURFOBJ *Src, CLIPOBJ *Clip, XLATEOBJ *Xlate,
          RECTL *Rect, POINTL *Origin, BRUSHOBJ *Brush, ROP4 Rop)
{
    struct { ULONG c; RECTL arcl[16]; } Enum;
    FB_BLIT *Blit;
    RECTL Bounds;
    ULONG I, Batches = 0, Direction = CD_ANY;
    BOOL More, Ok = TRUE;

    if (!(Dev->BlitCaps & FB_BLIT_COPY) || Dst->hsurf != Dev->hSurfEng ||
        Dst->iBitmapFormat != BMF_32BPP || Rect->right <= Rect->left ||
        Rect->bottom <= Rect->top)
        return 0;
    Bounds.left = max(Rect->left, 0);
    Bounds.top = max(Rect->top, 0);
    Bounds.right = min(Rect->right, Dst->sizlBitmap.cx);
    Bounds.bottom = min(Rect->bottom, Dst->sizlBitmap.cy);
    if (Bounds.left >= Bounds.right || Bounds.top >= Bounds.bottom)
        return 0;

    Blit = EngAllocMem(0, sizeof(*Blit), ALLOC_TAG);
    if (!Blit)
        return 0;
    Blit->Count = 0;
    Blit->Dx = Blit->Dy = 0;
    Blit->Color = 0;
    if (Rop == 0xcccc)
    {
        /* A screen-to-screen move: scrolling and dragged windows. */
        if (!Src || !Origin || Src->hsurf != Dst->hsurf ||
            (Xlate && !(Xlate->flXlate & XO_TRIVIAL)))
            goto Decline;
        Blit->Op = FB_BLIT_COPY;
        Blit->Dx = Origin->x - Rect->left;
        Blit->Dy = Origin->y - Rect->top;
        /* Refuse here whatever the miniport would refuse, so that a batch
         * is never rejected after an earlier one already moved pixels. */
        if ((!Blit->Dx && !Blit->Dy) ||
            (!Blit->Dy && Blit->Dx > -(LONG)FB_MIN_SHIFT && Blit->Dx < (LONG)FB_MIN_SHIFT) ||
            Bounds.left + Blit->Dx < 0 || Bounds.top + Blit->Dy < 0 ||
            Bounds.right + Blit->Dx > Dst->sizlBitmap.cx ||
            Bounds.bottom + Blit->Dy > Dst->sizlBitmap.cy)
            goto Decline;
        Direction = (Blit->Dy < 0 ? CD_UPWARDS : 0) | (Blit->Dx < 0 ? CD_LEFTWARDS : 0);
    }
    else if (Rop == 0xf0f0 && Brush && Brush->iSolidColor != 0xffffffff)
    {
        Blit->Op = FB_BLIT_FILL;
        Blit->Color = Brush->iSolidColor;
    }
    else if (Rop == 0x0000)
        Blit->Op = FB_BLIT_FILL;
    else
        goto Decline;

    if (!Clip || Clip->iDComplexity == DC_TRIVIAL)
        Ok = FbQueueRect(Dev, Blit, &Bounds, &Bounds, &Batches);
    else if (Clip->iDComplexity == DC_RECT)
        Ok = FbQueueRect(Dev, Blit, &Bounds, &Clip->rclBounds, &Batches);
    else
    {
        CLIPOBJ_cEnumStart(Clip, FALSE, CT_RECTANGLES, Direction, 0);
        do
        {
            More = CLIPOBJ_bEnum(Clip, sizeof(Enum), (ULONG *)&Enum);
            for (I = 0; Ok && I < Enum.c; ++I)
                Ok = FbQueueRect(Dev, Blit, &Bounds, &Enum.arcl[I], &Batches);
        } while (Ok && More);
    }
    if (Ok)
    {
        if (Blit->Count)
            ++Batches;
        Ok = FbSendBlit(Dev, Blit);
    }
    I = Blit->Op;
    EngFreeMem(Blit);
    if (Ok)
        return 1;
    /* Repeating a fill is harmless. Repeating a copy is not once part of it
     * moved, because its source may already be overwritten. */
    return I == FB_BLIT_COPY && Batches > 1 ? -1 : 0;

Decline:
    EngFreeMem(Blit);
    return 0;
}

BOOL APIENTRY
DrvBitBlt(SURFOBJ *Dst, SURFOBJ *Src, SURFOBJ *Mask, CLIPOBJ *Clip,
          XLATEOBJ *Xlate, RECTL *Rect, POINTL *Origin, POINTL *MaskPoint,
          BRUSHOBJ *Brush, POINTL *BrushPoint, ROP4 Rop)
{
    PPDEV Dev = (PPDEV)Dst->dhpdev;
    FB_UPLOAD *Job;
    ULONG X, Y, Width, Height, Stride, Returned;
    PUCHAR Row;

    if (Dev && !Mask)
    {
        int Drawn = FbGpuBlit(Dev, Dst, Src, Clip, Xlate, Rect, Origin, Brush, Rop);
        if (Drawn)
            return Drawn > 0;
    }

    if (!Dev || !Src || !Origin || Mask ||
        Rop != 0xcccc || (Clip && Clip->iDComplexity != DC_TRIVIAL) ||
        (Xlate && !(Xlate->flXlate & XO_TRIVIAL)) ||
        Src->iType != STYPE_BITMAP || Src->iBitmapFormat != BMF_32BPP ||
        (Src->hdev && Src->hdev != Dst->hdev) || Src->dhpdev || Src->hsurf == Dst->hsurf ||
        Dst->hsurf != Dev->hSurfEng || !Src->pvBits || !Src->pvScan0 || !Src->lDelta ||
        (Src->fjBitmap & (BMF_USERMEM | BMF_UMPDMEM | BMF_NOTSYSMEM)) ||
        Rect->left < 0 || Rect->top < 0 || Rect->right <= Rect->left ||
        Rect->bottom <= Rect->top || Rect->right > Dst->sizlBitmap.cx ||
        Rect->bottom > Dst->sizlBitmap.cy || Origin->x < 0 || Origin->y < 0 ||
        Origin->x >= Src->sizlBitmap.cx || Origin->y >= Src->sizlBitmap.cy)
        goto Software;

    Width = Rect->right - Rect->left;
    Height = Rect->bottom - Rect->top;
    /* A compatible bitmap can carry the display's hdev. Require a separate
     * system bitmap and validate the first and last row in either direction. */
    Stride = Src->lDelta < 0 ? 0u - (ULONG)Src->lDelta : (ULONG)Src->lDelta;
    if (Width > (ULONG)(Src->sizlBitmap.cx - Origin->x) ||
        Height > (ULONG)(Src->sizlBitmap.cy - Origin->y) ||
        Stride / 4 < (ULONG)Src->sizlBitmap.cx ||
        (ULONGLONG)Stride * Src->sizlBitmap.cy > Src->cjBits ||
        (PUCHAR)Src->pvScan0 != (PUCHAR)Src->pvBits +
            (Src->lDelta < 0 ? Src->cjBits - Stride : 0))
        goto Software;

    Job = EngAllocMem(0, sizeof(*Job), ALLOC_TAG);
    if (!Job)
        goto Software;
    for (Y = 0; Y < Height; Y++)
    {
        ULONG Offset = (Origin->y + Y) * Stride;
        if (Src->lDelta < 0)
            Offset = Src->cjBits - Stride - Offset;
        Row = (PUCHAR)Src->pvBits + Offset + (ULONG)Origin->x * 4;
        for (X = 0; X < Width; X += Job->Count)
        {
            Job->Count = min(Width - X, FB_MAX_PIXELS);
            Job->X = Rect->left + X;
            Job->Y = Rect->top + Y;
            RtlCopyMemory(Job->Pixels, Row + X * 4, Job->Count * 4);
            if (EngDeviceIoControl(Dev->hDriver, IOCTL_FB_UPLOAD, Job,
                                   FIELD_OFFSET(FB_UPLOAD, Pixels) + Job->Count * 4,
                                   NULL, 0, &Returned))
            {
                ULONG Limit = FB_MAX_PIXELS;
                EngFreeMem(Job);
                /* Repeating SRCCOPY is safe only when the miniport confirms
                 * that it retired the queue and no DMA is in flight. */
                if (Dev->HasUpload &&
                    !EngDeviceIoControl(Dev->hDriver, IOCTL_FB_QUERY_UPLOAD,
                                        NULL, 0, &Limit, sizeof(Limit), &Returned) &&
                    Returned == sizeof(Limit) && Limit == 0)
                    goto Software;
                return FALSE;
            }
#ifdef RADEON_ARUBA_GFX_PROBE
            _InterlockedIncrement(&Dev->CompletedUploads);
#endif
        }
    }
    EngFreeMem(Job);
    return TRUE;

Software:
    return EngBitBlt(Dst, Src, Mask, Clip, Xlate, Rect, Origin, MaskPoint,
                     Brush, BrushPoint, Rop);
}
