/* SPDX-License-Identifier: GPL-2.0-or-later
 * Draw the primary in cached system memory and keep the framebuffer equal
 * to it. Framebuffer reads are uncached, so blending, glyphs and moves
 * that read the screen run on the shadow instead. After each call the
 * changed rectangle reaches the framebuffer through a write-only CPU copy,
 * or, for moves and solid fills, through the same operation on the GPU.
 * The layout follows win32k's multidisp.c: an unhooked bitmap owns the
 * bits and the hooked primary that GDI sees shares them.
 *
 * The one exception is GPU presentation (present.c), which writes the
 * framebuffer alone. Its rectangles are listed as stale, and every call
 * copies the stale part of what it draws on or reads from back to the
 * shadow first. Outside the list, shadow and framebuffer are equal, so
 * the list may cover more than the GPU wrote.
 */
#include "framebuf.h"
#include "upload.h"

#define FB_SHADOW_HOOKS (HOOK_BITBLT | HOOK_COPYBITS | HOOK_STRETCHBLTROP | \
                         HOOK_LINETO | HOOK_ALPHABLEND | HOOK_GRADIENTFILL | \
                         HOOK_TRANSPARENTBLT)

/* GDI hands a hooked call any surface of the call. Only dereference a
 * dhpdev that this driver created. */
#define FB_MAX_SHADOWS 8
static PPDEV FbShadows[FB_MAX_SHADOWS];

static BOOL
FbIsShadowed(PVOID Dhpdev)
{
    ULONG I;
    for (I = 0; Dhpdev && I < FB_MAX_SHADOWS; ++I)
        if (FbShadows[I] == Dhpdev)
            return TRUE;
    return FALSE;
}

static BOOL
FbIsScreen(PPDEV Dev, SURFOBJ *Surface)
{
    return Surface && Surface->hsurf == Dev->hSurfEng;
}

PPDEV
FbShadowDevice(SURFOBJ *A, SURFOBJ *B)
{
    if (A && FbIsShadowed(A->dhpdev) && FbIsScreen((PPDEV)A->dhpdev, A))
        return (PPDEV)A->dhpdev;
    if (B && FbIsShadowed(B->dhpdev) && FbIsScreen((PPDEV)B->dhpdev, B))
        return (PPDEV)B->dhpdev;
    return NULL;
}

static SURFOBJ *
FbDraw(PPDEV Dev, SURFOBJ *Surface)
{
    return FbIsScreen(Dev, Surface) ? Dev->psoShadow : Surface;
}

/* Order Rect, cut it to the bounds of a non-trivial clip and the screen.
 * FALSE if nothing is left. */
static BOOL
FbBounds(PPDEV Dev, const RECTL *Rect, CLIPOBJ *Clip, RECTL *Out)
{
    Out->left = min(Rect->left, Rect->right);
    Out->right = max(Rect->left, Rect->right);
    Out->top = min(Rect->top, Rect->bottom);
    Out->bottom = max(Rect->top, Rect->bottom);
    if (Clip && Clip->iDComplexity != DC_TRIVIAL)
    {
        Out->left = max(Out->left, Clip->rclBounds.left);
        Out->top = max(Out->top, Clip->rclBounds.top);
        Out->right = min(Out->right, Clip->rclBounds.right);
        Out->bottom = min(Out->bottom, Clip->rclBounds.bottom);
    }
    Out->left = max(Out->left, 0);
    Out->top = max(Out->top, 0);
    Out->right = min(Out->right, (LONG)Dev->ScreenWidth);
    Out->bottom = min(Out->bottom, (LONG)Dev->ScreenHeight);
    return Out->left < Out->right && Out->top < Out->bottom;
}

static BOOL
FbIntersect(const RECTL *A, const RECTL *B, RECTL *Out)
{
    Out->left = max(A->left, B->left);
    Out->top = max(A->top, B->top);
    Out->right = min(A->right, B->right);
    Out->bottom = min(A->bottom, B->bottom);
    return Out->left < Out->right && Out->top < Out->bottom;
}

static BOOL
FbContains(const RECTL *Outer, const RECTL *Inner)
{
    return Outer->left <= Inner->left && Outer->top <= Inner->top &&
           Outer->right >= Inner->right && Outer->bottom >= Inner->bottom;
}

/* Too many pieces: one rectangle around them all is also correct. */
static VOID
FbStaleMerge(PPDEV Dev, const RECTL *Extra)
{
    RECTL All = *Extra;
    ULONG I;
    for (I = 0; I < Dev->StaleCount; ++I)
    {
        All.left = min(All.left, Dev->Stale[I].left);
        All.top = min(All.top, Dev->Stale[I].top);
        All.right = max(All.right, Dev->Stale[I].right);
        All.bottom = max(All.bottom, Dev->Stale[I].bottom);
    }
    Dev->Stale[0] = All;
    Dev->StaleCount = 1;
}

/* The GPU wrote Rect of the framebuffer. */
VOID
FbStaleAdd(PPDEV Dev, const RECTL *Rect)
{
    ULONG I, Kept = 0;
    for (I = 0; I < Dev->StaleCount; ++I)
        if (FbContains(&Dev->Stale[I], Rect))
            return;
    /* The same window every frame: drop what the new rectangle covers. */
    for (I = 0; I < Dev->StaleCount; ++I)
        if (!FbContains(Rect, &Dev->Stale[I]))
            Dev->Stale[Kept++] = Dev->Stale[I];
    Dev->StaleCount = Kept;
    if (Kept == FB_MAX_STALE)
        FbStaleMerge(Dev, Rect);
    else
        Dev->Stale[Dev->StaleCount++] = *Rect;
}

/* Bring the shadow level with the framebuffer inside Rect (and the clip
 * bounds) before GDI draws there or reads from there. */
VOID
FbStaleSync(PPDEV Dev, const RECTL *Rect, CLIPOBJ *Clip)
{
    RECTL Area, Part, Pieces[FB_MAX_STALE * 4];
    ULONG I, Count = 0;
    LONG Y;

    if (!Dev->StaleCount || !Dev->ShadowLive || !FbBounds(Dev, Rect, Clip, &Area))
        return;
    for (I = 0; I < Dev->StaleCount; ++I)
    {
        const RECTL *S = &Dev->Stale[I];
        if (!FbIntersect(S, &Area, &Part))
        {
            Pieces[Count++] = *S;
            continue;
        }
        for (Y = Part.top; Y < Part.bottom; ++Y)
            RtlCopyMemory((PUCHAR)Dev->psoShadow->pvScan0 + Y * Dev->psoShadow->lDelta + Part.left * 4,
                          (PUCHAR)Dev->ScreenPtr + Y * (LONG)Dev->ScreenDelta + Part.left * 4,
                          (Part.right - Part.left) * 4);
        ++Dev->StaleSyncs;
        /* What is left of S: the bands above and below, then beside. */
        if (S->top < Part.top)
            Pieces[Count++] = (RECTL){S->left, S->top, S->right, Part.top};
        if (Part.bottom < S->bottom)
            Pieces[Count++] = (RECTL){S->left, Part.bottom, S->right, S->bottom};
        if (S->left < Part.left)
            Pieces[Count++] = (RECTL){S->left, Part.top, Part.left, Part.bottom};
        if (Part.right < S->right)
            Pieces[Count++] = (RECTL){Part.right, Part.top, S->right, Part.bottom};
    }
    Dev->StaleCount = 0;
    if (!Count)
        return;
    if (Count <= FB_MAX_STALE)
    {
        RtlCopyMemory(Dev->Stale, Pieces, Count * sizeof(RECTL));
        Dev->StaleCount = Count;
    }
    else
    {
        RtlCopyMemory(Dev->Stale, Pieces, FB_MAX_STALE * sizeof(RECTL));
        Dev->StaleCount = FB_MAX_STALE;
        for (I = FB_MAX_STALE; I < Count; ++I)
            FbStaleMerge(Dev, &Pieces[I]);
    }
}

/* A source rectangle that starts at Origin and is as large as Rect. */
static VOID
FbStaleSyncSource(PPDEV Dev, SURFOBJ *Src, const POINTL *Origin, const RECTL *Rect)
{
    RECTL From;
    if (!Src || !Origin || !FbIsScreen(Dev, Src))
        return;
    From.left = Origin->x;
    From.top = Origin->y;
    From.right = Origin->x + (Rect->right - Rect->left);
    From.bottom = Origin->y + (Rect->bottom - Rect->top);
    FbStaleSync(Dev, &From, NULL);
}

static VOID
FbStaleSyncSurface(PPDEV Dev, SURFOBJ *Surface, const RECTL *Rect, CLIPOBJ *Clip)
{
    if (Surface && Rect && FbIsScreen(Dev, Surface))
        FbStaleSync(Dev, Rect, Clip);
}

/* Copy the shadow to the framebuffer inside Rect, and inside the bounds of
 * a non-trivial clip. Rect may be unordered. */
VOID
FbShadowFlush(PPDEV Dev, const RECTL *Rect, CLIPOBJ *Clip)
{
    LONG Left, Top, Right, Bottom, Y;
    PUCHAR Src, Dst;
    ULONG Bytes;

    Left = min(Rect->left, Rect->right);
    Right = max(Rect->left, Rect->right);
    Top = min(Rect->top, Rect->bottom);
    Bottom = max(Rect->top, Rect->bottom);
    if (Clip && Clip->iDComplexity != DC_TRIVIAL)
    {
        Left = max(Left, Clip->rclBounds.left);
        Top = max(Top, Clip->rclBounds.top);
        Right = min(Right, Clip->rclBounds.right);
        Bottom = min(Bottom, Clip->rclBounds.bottom);
    }
    Left = max(Left, 0);
    Top = max(Top, 0);
    Right = min(Right, (LONG)Dev->ScreenWidth);
    Bottom = min(Bottom, (LONG)Dev->ScreenHeight);
    if (!Dev->ShadowLive || Left >= Right || Top >= Bottom)
        return;
    Bytes = (ULONG)(Right - Left) * 4;
    Src = (PUCHAR)Dev->psoShadow->pvScan0 + Top * Dev->psoShadow->lDelta + Left * 4;
    Dst = (PUCHAR)Dev->ScreenPtr + Top * (LONG)Dev->ScreenDelta + Left * 4;
    for (Y = Top; Y < Bottom; ++Y)
    {
        RtlCopyMemory(Dst, Src, Bytes);
        Src += Dev->psoShadow->lDelta;
        Dst += Dev->ScreenDelta;
    }
    ++Dev->FlushedRects;
}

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
    if (Blit->Count)
    {
        if (Ok)
            ++Dev->GpuBatches;
        else
            ++Dev->GpuFailures;
    }
    Blit->Count = 0;
    return Ok;
}

static BOOL
FbQueueRect(PPDEV Dev, FB_BLIT *Blit, const RECTL *Bounds, const RECTL *Part)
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
    return FbSendBlit(Dev, Blit);
}

/* Repeat on the framebuffer a move within the primary or a solid fill that
 * GDI just drew on the shadow. FALSE leaves the caller to copy the shadow,
 * which also repairs a move the GPU only partly did. */
static BOOL
FbGpuBlit(PPDEV Dev, SURFOBJ *Dst, SURFOBJ *Src, CLIPOBJ *Clip, XLATEOBJ *Xlate,
          RECTL *Rect, POINTL *Origin, BRUSHOBJ *Brush, ROP4 Rop)
{
    struct { ULONG c; RECTL arcl[16]; } Enum;
    FB_BLIT *Blit;
    RECTL Bounds;
    ULONG I, Direction = CD_ANY;
    BOOL More, Ok = TRUE;

    if (!(Dev->BlitCaps & FB_BLIT_COPY) || !Dev->ShadowLive ||
        Rect->right <= Rect->left || Rect->bottom <= Rect->top)
        return FALSE;
    Bounds.left = max(Rect->left, 0);
    Bounds.top = max(Rect->top, 0);
    Bounds.right = min(Rect->right, Dst->sizlBitmap.cx);
    Bounds.bottom = min(Rect->bottom, Dst->sizlBitmap.cy);
    if (Bounds.left >= Bounds.right || Bounds.top >= Bounds.bottom)
        return TRUE;

    Blit = EngAllocMem(0, sizeof(*Blit), ALLOC_TAG);
    if (!Blit)
        return FALSE;
    Blit->Count = 0;
    Blit->Dx = Blit->Dy = 0;
    Blit->Color = 0;
    if (Rop == 0xcccc)
    {
        /* A move within the primary: scrolling and dragged windows. */
        if (!Src || !Origin || !FbIsScreen(Dev, Src) ||
            (Xlate && !(Xlate->flXlate & XO_TRIVIAL)))
            goto Decline;
        Blit->Op = FB_BLIT_COPY;
        Blit->Dx = Origin->x - Rect->left;
        Blit->Dy = Origin->y - Rect->top;
        if ((!Blit->Dx && !Blit->Dy) ||
            (!Blit->Dy && Blit->Dx > -(LONG)FB_MIN_SHIFT && Blit->Dx < (LONG)FB_MIN_SHIFT) ||
            Bounds.left + Blit->Dx < 0 || Bounds.top + Blit->Dy < 0 ||
            Bounds.right + Blit->Dx > Dst->sizlBitmap.cx ||
            Bounds.bottom + Blit->Dy > Dst->sizlBitmap.cy)
            goto Decline;
        /* Rectangles run in order, so enumerate away from the overlap. */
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
        Ok = FbQueueRect(Dev, Blit, &Bounds, &Bounds);
    else if (Clip->iDComplexity == DC_RECT)
        Ok = FbQueueRect(Dev, Blit, &Bounds, &Clip->rclBounds);
    else
    {
        CLIPOBJ_cEnumStart(Clip, FALSE, CT_RECTANGLES, Direction, 0);
        do
        {
            More = CLIPOBJ_bEnum(Clip, sizeof(Enum), (ULONG *)&Enum);
            for (I = 0; Ok && I < Enum.c; ++I)
                Ok = FbQueueRect(Dev, Blit, &Bounds, &Enum.arcl[I]);
        } while (Ok && More);
    }
    if (Ok)
        Ok = FbSendBlit(Dev, Blit);
    EngFreeMem(Blit);
    return Ok;

Decline:
    EngFreeMem(Blit);
    return FALSE;
}

BOOL
FbShadowBitBlt(PPDEV Dev, SURFOBJ *Dst, SURFOBJ *Src, SURFOBJ *Mask, CLIPOBJ *Clip,
               XLATEOBJ *Xlate, RECTL *Rect, POINTL *Origin, POINTL *MaskPoint,
               BRUSHOBJ *Brush, POINTL *BrushPoint, ROP4 Rop)
{
    FbStaleSyncSurface(Dev, Dst, Rect, Clip);
    FbStaleSyncSource(Dev, Src, Origin, Rect);
    if (!EngBitBlt(FbDraw(Dev, Dst), FbDraw(Dev, Src), Mask, Clip, Xlate, Rect, Origin,
                   MaskPoint, Brush, BrushPoint, Rop))
        return FALSE;
    if (FbIsScreen(Dev, Dst) &&
        (Mask || !FbGpuBlit(Dev, Dst, Src, Clip, Xlate, Rect, Origin, Brush, Rop)))
        FbShadowFlush(Dev, Rect, Clip);
    return TRUE;
}

BOOL APIENTRY
DrvCopyBits(SURFOBJ *Dst, SURFOBJ *Src, CLIPOBJ *Clip, XLATEOBJ *Xlate,
            RECTL *Rect, POINTL *Origin)
{
    PPDEV Dev = FbShadowDevice(Dst, Src);
    if (!Dev)
        return EngCopyBits(Dst, Src, Clip, Xlate, Rect, Origin);
    FbStaleSyncSurface(Dev, Dst, Rect, Clip);
    FbStaleSyncSource(Dev, Src, Origin, Rect);
    if (!EngCopyBits(FbDraw(Dev, Dst), FbDraw(Dev, Src), Clip, Xlate, Rect, Origin))
        return FALSE;
    if (FbIsScreen(Dev, Dst) &&
        !FbGpuBlit(Dev, Dst, Src, Clip, Xlate, Rect, Origin, NULL, 0xcccc))
        FbShadowFlush(Dev, Rect, Clip);
    return TRUE;
}

BOOL APIENTRY
DrvStretchBltROP(SURFOBJ *Dst, SURFOBJ *Src, SURFOBJ *Mask, CLIPOBJ *Clip,
                 XLATEOBJ *Xlate, COLORADJUSTMENT *Adjust, POINTL *BrushOrigin,
                 RECTL *DstRect, RECTL *SrcRect, POINTL *MaskPoint, ULONG Mode,
                 BRUSHOBJ *Brush, DWORD Rop)
{
    PPDEV Dev = FbShadowDevice(Dst, Src);
    if (!Dev)
        return EngStretchBltROP(Dst, Src, Mask, Clip, Xlate, Adjust, BrushOrigin,
                                DstRect, SrcRect, MaskPoint, Mode, Brush, Rop);
    FbStaleSyncSurface(Dev, Dst, DstRect, Clip);
    FbStaleSyncSurface(Dev, Src, SrcRect, NULL);
    if (!EngStretchBltROP(FbDraw(Dev, Dst), FbDraw(Dev, Src), Mask, Clip, Xlate, Adjust,
                          BrushOrigin, DstRect, SrcRect, MaskPoint, Mode, Brush, Rop))
        return FALSE;
    if (FbIsScreen(Dev, Dst))
        FbShadowFlush(Dev, DstRect, Clip);
    return TRUE;
}

BOOL APIENTRY
DrvLineTo(SURFOBJ *Surface, CLIPOBJ *Clip, BRUSHOBJ *Brush, LONG X1, LONG Y1,
          LONG X2, LONG Y2, RECTL *Bounds, MIX Mix)
{
    PPDEV Dev = FbShadowDevice(Surface, NULL);
    RECTL Changed;
    if (!Dev)
        return EngLineTo(Surface, Clip, Brush, X1, Y1, X2, Y2, Bounds, Mix);
    /* Cover both end points whatever the bounds convention. */
    Changed.left = min(X1, X2);
    Changed.top = min(Y1, Y2);
    Changed.right = max(X1, X2) + 1;
    Changed.bottom = max(Y1, Y2) + 1;
    FbStaleSync(Dev, &Changed, Clip);
    if (!EngLineTo(Dev->psoShadow, Clip, Brush, X1, Y1, X2, Y2, Bounds, Mix))
        return FALSE;
    FbShadowFlush(Dev, &Changed, Clip);
    return TRUE;
}

BOOL APIENTRY
DrvAlphaBlend(SURFOBJ *Dst, SURFOBJ *Src, CLIPOBJ *Clip, XLATEOBJ *Xlate,
              RECTL *DstRect, RECTL *SrcRect, BLENDOBJ *Blend)
{
    PPDEV Dev = FbShadowDevice(Dst, Src);
    if (!Dev)
        return EngAlphaBlend(Dst, Src, Clip, Xlate, DstRect, SrcRect, Blend);
    FbStaleSyncSurface(Dev, Dst, DstRect, Clip);
    FbStaleSyncSurface(Dev, Src, SrcRect, NULL);
    if (!EngAlphaBlend(FbDraw(Dev, Dst), FbDraw(Dev, Src), Clip, Xlate, DstRect, SrcRect, Blend))
        return FALSE;
    if (FbIsScreen(Dev, Dst))
        FbShadowFlush(Dev, DstRect, Clip);
    return TRUE;
}

BOOL APIENTRY
DrvGradientFill(SURFOBJ *Surface, CLIPOBJ *Clip, XLATEOBJ *Xlate, TRIVERTEX *Vertex,
                ULONG Vertices, PVOID Mesh, ULONG Meshes, RECTL *Extents,
                POINTL *DitherOrigin, ULONG Mode)
{
    PPDEV Dev = FbShadowDevice(Surface, NULL);
    if (!Dev)
        return EngGradientFill(Surface, Clip, Xlate, Vertex, Vertices, Mesh, Meshes,
                               Extents, DitherOrigin, Mode);
    FbStaleSync(Dev, Extents, Clip);
    if (!EngGradientFill(Dev->psoShadow, Clip, Xlate, Vertex, Vertices, Mesh, Meshes,
                         Extents, DitherOrigin, Mode))
        return FALSE;
    FbShadowFlush(Dev, Extents, Clip);
    return TRUE;
}

BOOL APIENTRY
DrvTransparentBlt(SURFOBJ *Dst, SURFOBJ *Src, CLIPOBJ *Clip, XLATEOBJ *Xlate,
                  RECTL *DstRect, RECTL *SrcRect, ULONG Color, ULONG Reserved)
{
    PPDEV Dev = FbShadowDevice(Dst, Src);
    if (!Dev)
        return EngTransparentBlt(Dst, Src, Clip, Xlate, DstRect, SrcRect, Color, Reserved);
    FbStaleSyncSurface(Dev, Dst, DstRect, Clip);
    FbStaleSyncSurface(Dev, Src, SrcRect, NULL);
    if (!EngTransparentBlt(FbDraw(Dev, Dst), FbDraw(Dev, Src), Clip, Xlate, DstRect,
                           SrcRect, Color, Reserved))
        return FALSE;
    if (FbIsScreen(Dev, Dst))
        FbShadowFlush(Dev, DstRect, Clip);
    return TRUE;
}

#ifndef RADEON_HOST_TEST
/* Create the shadow and the hooked primary over its bits. The current
 * framebuffer contents seed the shadow, so both start out equal. */
HSURF
FbShadowEnable(PPDEV Dev, SIZEL Size)
{
    HSURF Primary;
    ULONG I, Slot = FB_MAX_SHADOWS;

    for (I = 0; I < FB_MAX_SHADOWS; ++I)
        if (!FbShadows[I])
        {
            Slot = I;
            break;
        }
    if (Slot == FB_MAX_SHADOWS || Dev->ScreenDelta < Size.cx * 4)
        return NULL;
    Dev->hSurfShadow = (HSURF)EngCreateBitmap(Size, 0, BMF_32BPP, BMF_TOPDOWN, NULL);
    if (!Dev->hSurfShadow)
        return NULL;
    /* Associated without hooks, so it shares the palette of the device. */
    if (!EngAssociateSurface(Dev->hSurfShadow, Dev->hDevEng, 0) ||
        !(Dev->psoShadow = EngLockSurface(Dev->hSurfShadow)))
        goto Failed;
    Primary = (HSURF)EngCreateBitmap(Size, Dev->psoShadow->lDelta, BMF_32BPP, BMF_TOPDOWN,
                                     Dev->psoShadow->pvBits);
    if (!Primary)
        goto Failed;
    if (!EngAssociateSurface(Primary, Dev->hDevEng, FB_SHADOW_HOOKS))
    {
        EngDeleteSurface(Primary);
        goto Failed;
    }
    for (I = 0; I < (ULONG)Size.cy; ++I)
        RtlCopyMemory((PUCHAR)Dev->psoShadow->pvScan0 + I * Dev->psoShadow->lDelta,
                      (PUCHAR)Dev->ScreenPtr + I * Dev->ScreenDelta, Size.cx * 4);
    Dev->ShadowLive = TRUE;
    FbShadows[Slot] = Dev;
    return Primary;

Failed:
    FbShadowDisable(Dev);
    return NULL;
}

VOID
FbShadowDisable(PPDEV Dev)
{
    ULONG I;
    for (I = 0; I < FB_MAX_SHADOWS; ++I)
        if (FbShadows[I] == Dev)
            FbShadows[I] = NULL;
    Dev->ShadowLive = FALSE;
    if (Dev->psoShadow)
        EngUnlockSurface(Dev->psoShadow);
    Dev->psoShadow = NULL;
    if (Dev->hSurfShadow)
        EngDeleteSurface(Dev->hSurfShadow);
    Dev->hSurfShadow = NULL;
}

/* The framebuffer belongs to someone else between AssertMode calls.
 * When it comes back, restart the GPU queue and repaint it all. */
VOID
FbShadowAssert(PPDEV Dev, BOOL Enable)
{
    RECTL All = {0, 0, (LONG)Dev->ScreenWidth, (LONG)Dev->ScreenHeight};
    ULONG Caps = 0, Returned;

    if (!Dev->psoShadow)
        return;
    /* Keep what the GPU presented while the framebuffer is still ours. */
    if (!Enable)
        FbStaleSync(Dev, &All, NULL);
    Dev->StaleCount = 0;
    Dev->ShadowLive = Enable;
    if (!Enable)
        return;
    if (Dev->HasUpload)
        Dev->BlitCaps = !EngDeviceIoControl(Dev->hDriver, IOCTL_FB_QUERY_BLIT, NULL, 0,
                                            &Caps, sizeof(Caps), &Returned) &&
                        Returned == sizeof(Caps) && Caps == (FB_BLIT_COPY | FB_BLIT_FILL) ?
                        Caps : 0;
    FbShadowFlush(Dev, &All, NULL);
}
#endif
