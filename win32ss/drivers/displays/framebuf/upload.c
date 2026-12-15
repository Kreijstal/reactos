/* SPDX-License-Identifier: GPL-2.0-or-later
 * Upload clipped, identity-translated 32-bit SRCCOPY spans to the miniport.
 * GDI retains responsibility for all other raster operations. A primary
 * drawn through a shadow (shadow.c) does not use this path.
 */
#include "framebuf.h"
#include "upload.h"
#if defined(RADEON_ARUBA_GFX_PROBE) && !defined(RADEON_HOST_TEST)
#include <intrin.h>
#endif

BOOL APIENTRY
DrvBitBlt(SURFOBJ *Dst, SURFOBJ *Src, SURFOBJ *Mask, CLIPOBJ *Clip,
          XLATEOBJ *Xlate, RECTL *Rect, POINTL *Origin, POINTL *MaskPoint,
          BRUSHOBJ *Brush, POINTL *BrushPoint, ROP4 Rop)
{
    PPDEV Dev;
    FB_UPLOAD *Job;
    ULONG X, Y, Width, Height, Stride, Returned;
    PUCHAR Row;

    Dev = FbShadowDevice(Dst, Src);
    if (Dev)
        return FbShadowBitBlt(Dev, Dst, Src, Mask, Clip, Xlate, Rect, Origin, MaskPoint,
                              Brush, BrushPoint, Rop);
    Dev = (PPDEV)Dst->dhpdev;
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
