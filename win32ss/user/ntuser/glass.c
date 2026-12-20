/*
 * PROJECT:     ReactOS Win32k subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Software composition of client glass on 32-bit display DCs
 */

#include <win32k.h>
#include <ntglass.h>

/*
 * A direct display DC has no redirection surface. Keep the pixels underneath
 * the window for its lifetime on screen. Reusing the same background matters
 * for damage updates: blending over a previously drawn shadow darkens it on
 * each repaint. The USER lock protects this state and the allocation budget.
 */
typedef struct _GLASS
{
    BOOL Enabled;
    PREGION Region;
    RECTL Margins;
    RECTL Bounds;
    SURFOBJ *Background;
} GLASS;

#define GLASS_BUDGET (64 * 1024 * 1024)
static ULONG GlassBytes;

static VOID
FreeBitmap(SURFOBJ *Bitmap)
{
    HSURF Handle = Bitmap->hsurf;
    EngUnlockSurface(Bitmap);
    EngDeleteSurface(Handle);
}

static VOID
DiscardBackground(GLASS *Glass)
{
    if (Glass->Background)
    {
        GlassBytes -= Glass->Background->cjBits;
        FreeBitmap(Glass->Background);
        Glass->Background = NULL;
    }
}

VOID FASTCALL
UserDiscardGlass(PWND Window, BOOL Destroy)
{
    GLASS *Glass = UserGetProp(Window, AtomGlass, TRUE);
    if (!Glass)
        return;

    DiscardBackground(Glass);
    if (Destroy)
    {
        UserRemoveProp(Window, AtomGlass, TRUE);
        Window->ExStyle2 &= ~WS_EX2_LAYEREDFORDWM;
        if (Glass->Region)
            REGION_Delete(Glass->Region);
        ExFreePoolWithTag(Glass, USERTAG_REDIRECT);
    }
}

BOOL FASTCALL
UserSetGlass(HWND hwnd, PVOID Data)
{
    ROS_GLASS_INFO Info;
    GLASS *Glass;
    PWND Window;
    PREGION Copy = NULL, Source;
    BOOL Success = FALSE;

    _SEH2_TRY
    {
        ProbeForRead(Data, sizeof(Info), sizeof(ULONG));
        Info = *(ROS_GLASS_INFO *)Data;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        _SEH2_YIELD(return FALSE);
    }
    _SEH2_END;

    UserEnterExclusive();
    Window = UserGetWindowObject(hwnd);
    if (!Window)
        goto Exit;
    if (!Window->head.pti ||
        Window->head.pti->ppi != PsGetCurrentProcessWin32Process())
    {
        EngSetLastError(ERROR_ACCESS_DENIED);
        goto Exit;
    }
    if (!Window->spwndParent || !UserIsDesktopWindow(Window->spwndParent) ||
        (Window->style & WS_CHILD) ||
        (Info.Flags != ROS_GLASS_FRAME &&
         (Info.Flags & ~(ROS_GLASS_ENABLE | ROS_GLASS_REGION | ROS_GLASS_TRANSITION))))
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        goto Exit;
    }

    /* The caller can delete the region immediately after the call. */
    if ((Info.Flags & ROS_GLASS_REGION) && Info.Region)
    {
        Source = REGION_LockRgn(UlongToHandle(Info.Region));
        if (!Source)
        {
            EngSetLastError(ERROR_INVALID_HANDLE);
            goto Exit;
        }
        Copy = IntSysCreateRectpRgn(0, 0, 0, 0);
        Success = Copy && REGION_bCopy(Copy, Source);
        REGION_UnlockRgn(Source);
        if (!Success)
        {
            EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
            goto Exit;
        }
        Success = FALSE;
    }

    Glass = UserGetProp(Window, AtomGlass, TRUE);
    if (!Glass)
    {
        if (!Copy && !(Info.Flags & ROS_GLASS_ENABLE && Info.Enable) &&
            !(Info.Flags == ROS_GLASS_FRAME &&
              (Info.Left || Info.Top || Info.Right || Info.Bottom)))
        {
            Success = TRUE;
            goto Exit;
        }

        Glass = ExAllocatePoolWithTag(PagedPool, sizeof(*Glass), USERTAG_REDIRECT);
        if (!Glass || !UserSetProp(Window, AtomGlass, Glass, TRUE))
        {
            if (Glass)
                ExFreePoolWithTag(Glass, USERTAG_REDIRECT);
            EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
            goto Exit;
        }
        RtlZeroMemory(Glass, sizeof(*Glass));
    }

    if (Info.Flags & ROS_GLASS_ENABLE)
        Glass->Enabled = Info.Enable;
    if (Info.Flags & ROS_GLASS_REGION)
    {
        if (Glass->Region)
            REGION_Delete(Glass->Region);
        Glass->Region = Copy;
        Copy = NULL;
    }
    if (Info.Flags == ROS_GLASS_FRAME)
    {
        Glass->Margins.left = Info.Left;
        Glass->Margins.right = Info.Right;
        Glass->Margins.top = Info.Top;
        Glass->Margins.bottom = Info.Bottom;
    }

    /* Windows 8 and later retain alpha without the Aero blur/transition. */
    if (Glass->Enabled || Glass->Margins.left || Glass->Margins.right ||
        Glass->Margins.top || Glass->Margins.bottom)
        Window->ExStyle2 |= WS_EX2_LAYEREDFORDWM;
    else
    {
        Window->ExStyle2 &= ~WS_EX2_LAYEREDFORDWM;
        UserDiscardGlass(Window, !Glass->Region);
    }
    Success = TRUE;
Exit:
    if (Copy)
        REGION_Delete(Copy);
    UserLeave();
    return Success;
}

/* Bounds are already clipped to the display surface. */
static SURFOBJ *
ReadPixels(SURFOBJ *Display, const RECTL *Bounds)
{
    SIZEL Size = { Bounds->right - Bounds->left, Bounds->bottom - Bounds->top };
    RECTL Dst = { 0, 0, Size.cx, Size.cy };
    POINTL Src = { Bounds->left, Bounds->top };
    HBITMAP Bitmap;
    SURFOBJ *Pixels;

    if ((ULONGLONG)Size.cx * Size.cy * sizeof(ULONG) > GLASS_BUDGET)
        return NULL;
    Bitmap = EngCreateBitmap(Size, 0, BMF_32BPP, BMF_TOPDOWN, NULL);
    if (!Bitmap)
        return NULL;

    Pixels = EngLockSurface((HSURF)Bitmap);
    if (!Pixels || !EngCopyBits(Pixels, Display, NULL, NULL, &Dst, &Src))
    {
        if (Pixels)
            EngUnlockSurface(Pixels);
        EngDeleteSurface((HSURF)Bitmap);
        return NULL;
    }
    return Pixels;
}

BOOL FASTCALL
UserBeginGlass(PWND Window, HDC hdc)
{
    GLASS *Glass = UserGetProp(Window, AtomGlass, TRUE);
    PDC Dc;
    SURFOBJ *Display;
    RECTL Bounds;
    BOOL Active = FALSE;

    if (!Glass || !(Window->style & WS_VISIBLE) || (Window->ExStyle & WS_EX_LAYERED))
        return FALSE;
    Dc = DC_LockDc(hdc);
    if (!Dc)
        return FALSE;

    DC_vPrepareDCsForBlit(Dc, &Dc->erclWindow, NULL, NULL);
    if (!Dc->dclevel.pSurface)
        goto Exit;
    Display = &Dc->dclevel.pSurface->SurfObj;
    if (Display->iBitmapFormat != BMF_32BPP || RECTL_bIsEmptyRect(&Dc->erclClip) ||
        (Dc->fs & DC_ACCUM_WMGR))
        goto Exit;
    Bounds = Dc->erclWindow;
    Bounds.left = max(Bounds.left, 0);
    Bounds.top = max(Bounds.top, 0);
    Bounds.right = min(Bounds.right, Display->sizlBitmap.cx);
    Bounds.bottom = min(Bounds.bottom, Display->sizlBitmap.cy);
    if (RECTL_bIsEmptyRect(&Bounds))
        goto Exit;

    if (!RtlEqualMemory(&Glass->Bounds, &Bounds, sizeof(Bounds)))
        DiscardBackground(Glass);
    if (!Glass->Background)
    {
        if ((ULONGLONG)(Bounds.right - Bounds.left) * (Bounds.bottom - Bounds.top) *
            sizeof(ULONG) > GLASS_BUDGET - GlassBytes)
            goto Exit;
        Glass->Background = ReadPixels(Display, &Bounds);
        if (!Glass->Background)
            goto Exit;
        Glass->Bounds = Bounds;
        GlassBytes += Glass->Background->cjBits;
    }

    RECTL_vSetEmptyRect(&Dc->erclBounds);
    Dc->fs |= DC_ACCUM_WMGR;
    Active = TRUE;
Exit:
    DC_vFinishBlit(Dc, NULL);
    DC_UnlockDc(Dc);
    return Active;
}

/* Intersect the requested frame and blur union with the damaged client area.
 * Both the caller's region and the margins are in client coordinates. */
static PREGION
GlassDamage(GLASS *Glass, PDC Dc, RECTL Dirty)
{
    RECTL *Margins = &Glass->Margins;
    RECTL Inner;
    PREGION Damage;

    RECTL_vOffsetRect(&Dirty, -Dc->ptlDCOrig.x, -Dc->ptlDCOrig.y);
    Damage = IntSysCreateRectpRgnIndirect(&Dirty);
    if (!Damage)
        return NULL;

    if ((!Glass->Enabled || Glass->Region) && Margins->left >= 0 &&
        Margins->right >= 0 && Margins->top >= 0 && Margins->bottom >= 0)
    {
        Inner.left = Margins->left;
        Inner.top = Margins->top;
        Inner.right = Dc->erclWindow.right - Dc->erclWindow.left - Margins->right;
        Inner.bottom = Dc->erclWindow.bottom - Dc->erclWindow.top - Margins->bottom;
        if ((!RECTL_bIsEmptyRect(&Inner) &&
             REGION_SubtractRectFromRgn(Damage, Damage, &Inner) == ERROR) ||
            (Glass->Enabled &&
             IntGdiCombineRgn(Damage, Damage, Glass->Region, RGN_OR) == ERROR) ||
            REGION_CropRegion(Damage, Damage, &Dirty) == ERROR)
        {
            REGION_Delete(Damage);
            return NULL;
        }
    }
    if (!REGION_bOffsetRgn(Damage, Dc->ptlDCOrig.x, Dc->ptlDCOrig.y))
    {
        REGION_Delete(Damage);
        return NULL;
    }
    return Damage;
}

/* Consume premultiplied BGRA, marking presented pixels opaque so an
 * overlapping damage rectangle cannot apply a shadow twice. */
static VOID
BlendRect(SURFOBJ *Pixels, const RECTL *Dirty, GLASS *Glass, const RECTL *Rect)
{
    LONG x, y;
    SURFOBJ *Back = Glass->Background;
    for (y = Rect->top; y < Rect->bottom; ++y)
    {
        PBYTE Dst = (PBYTE)Pixels->pvScan0 + (y - Dirty->top) * Pixels->lDelta +
                    (Rect->left - Dirty->left) * 4;
        PBYTE Src = (PBYTE)Back->pvScan0 + (y - Glass->Bounds.top) * Back->lDelta +
                    (Rect->left - Glass->Bounds.left) * 4;
        for (x = Rect->left; x < Rect->right; ++x, Dst += 4, Src += 4)
        {
            UINT i, Alpha = Dst[3];
            if (Alpha == 255)
                continue;
            for (i = 0; i < 3; ++i)
                Dst[i] = min(255, Dst[i] + (Src[i] * (255 - Alpha) + 127) / 255);
            Dst[3] = 255;
        }
    }
}

VOID FASTCALL
UserEndGlass(PWND Window, HDC hdc)
{
    GLASS *Glass = Window ? UserGetProp(Window, AtomGlass, TRUE) : NULL;
    PDC Dc = DC_LockDc(hdc);
    SURFOBJ *Display, *Pixels;
    RECTL Dirty;
    PREGION Damage;
    POINTL Origin = {0, 0};
    ULONG i;

    if (!Dc)
        return;
    Dc->fs &= ~DC_ACCUM_WMGR;
    if (!Glass || !Glass->Background ||
        !RECTL_bIntersectRect(&Dirty, &Dc->erclBounds, &Glass->Bounds))
        goto Exit;

    DC_vPrepareDCsForBlit(Dc, &Dirty, NULL, NULL);
    if (!Dc->dclevel.pSurface)
        goto Finish;
    Display = &Dc->dclevel.pSurface->SurfObj;
    if (Display->iBitmapFormat != BMF_32BPP ||
        !RECTL_bIntersectRect(&Dirty, &Dirty, &Dc->erclClip) ||
        Dirty.right > Display->sizlBitmap.cx || Dirty.bottom > Display->sizlBitmap.cy)
        goto Finish;

    Damage = GlassDamage(Glass, Dc, Dirty);
    if (!Damage)
        goto Finish;
    if (Damage->rdh.nCount && (Pixels = ReadPixels(Display, &Dirty)))
    {
        for (i = 0; i < Damage->rdh.nCount; ++i)
        {
            RECTL Rect;
            if (RECTL_bIntersectRect(&Rect, &Damage->Buffer[i], &Dirty))
                BlendRect(Pixels, &Dirty, Glass, &Rect);
        }
        IntEngBitBlt(Display, Pixels, NULL, (CLIPOBJ *)&Dc->co, NULL,
                     &Dirty, &Origin, NULL, NULL, NULL, ROP4_FROM_INDEX(R3_OPINDEX_SRCCOPY));
        FreeBitmap(Pixels);
    }
    REGION_Delete(Damage);
Finish:
    DC_vFinishBlit(Dc, NULL);
Exit:
    DC_UnlockDc(Dc);
}
