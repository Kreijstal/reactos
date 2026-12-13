/* SPDX-License-Identifier: GPL-2.0-or-later
 * Upload clipped, identity-translated 32-bit SRCCOPY spans to mesafb.
 * GDI retains responsibility for all other raster operations.
 */
#include "framebuf.h"
#include "upload.h"

BOOL APIENTRY
DrvBitBlt(SURFOBJ *Dst, SURFOBJ *Src, SURFOBJ *Mask, CLIPOBJ *Clip,
          XLATEOBJ *Xlate, RECTL *Rect, POINTL *Origin, POINTL *MaskPoint,
          BRUSHOBJ *Brush, POINTL *BrushPoint, ROP4 Rop)
{
    PPDEV Dev = (PPDEV)Dst->dhpdev;
    FB_UPLOAD *Job;
    ULONG X, Y, Width, Height, Returned;
    PUCHAR Row;

    if (!Dev || !Src || !Origin || Mask ||
        Rop != 0xcccc || (Clip && Clip->iDComplexity != DC_TRIVIAL) ||
        (Xlate && !(Xlate->flXlate & XO_TRIVIAL)) ||
        Src->iType != STYPE_BITMAP || Src->iBitmapFormat != BMF_32BPP ||
        Src->hdev || Dst->hsurf != Dev->hSurfEng || !Src->pvScan0 || Src->lDelta <= 0 ||
        (Src->fjBitmap & (BMF_USERMEM | BMF_UMPDMEM | BMF_NOTSYSMEM)) ||
        Rect->left < 0 || Rect->top < 0 || Rect->right <= Rect->left ||
        Rect->bottom <= Rect->top || Rect->right > Dst->sizlBitmap.cx ||
        Rect->bottom > Dst->sizlBitmap.cy || Origin->x < 0 || Origin->y < 0 ||
        Origin->x >= Src->sizlBitmap.cx || Origin->y >= Src->sizlBitmap.cy)
        goto Software;

    Width = Rect->right - Rect->left;
    Height = Rect->bottom - Rect->top;
    if (Width > (ULONG)(Src->sizlBitmap.cx - Origin->x) ||
        Height > (ULONG)(Src->sizlBitmap.cy - Origin->y) ||
        (ULONG)Src->lDelta / 4 < (ULONG)Src->sizlBitmap.cx ||
        (ULONGLONG)Src->lDelta * Src->sizlBitmap.cy > Src->cjBits)
        goto Software;

    Job = EngAllocMem(0, sizeof(*Job), ALLOC_TAG);
    if (!Job)
        goto Software;
    for (Y = 0; Y < Height; Y++)
    {
        Row = (PUCHAR)Src->pvScan0 + (Origin->y + Y) * Src->lDelta + (ULONG)Origin->x * 4;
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
                EngFreeMem(Job);
                /* A timed-out DMA may still be in flight. */
                return FALSE;
            }
        }
    }
    EngFreeMem(Job);
    return TRUE;

Software:
    return EngBitBlt(Dst, Src, Mask, Clip, Xlate, Rect, Origin, MaskPoint,
                     Brush, BrushPoint, Rop);
}
