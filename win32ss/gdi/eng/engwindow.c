/*
 * COPYRIGHT:         See COPYING in the top level directory
 * PROJECT:           ReactOS kernel
 * PURPOSE:           GDI WNDOBJ Functions
 * FILE:              win32ss/gdi/eng/engwindow.c
 * PROGRAMER:         Gregor Anich
 */

#include <win32k.h>
#include <debug.h>
DBG_DEFAULT_CHANNEL(EngWnd);

INT gcountPWO = 0;

/*
 * Calls the WNDOBJCHANGEPROC of the given WNDOBJ
 */
VOID
FASTCALL
IntEngWndCallChangeProc(
    _In_ EWNDOBJ *Clip,
    _In_ FLONG   flChanged)
{
    if (Clip->ChangeProc == NULL)
    {
        return;
    }

    /* check flags of the WNDOBJ */
    flChanged &= Clip->Flags;
    if (flChanged == 0)
    {
        return;
    }

    TRACE("Calling WNDOBJCHANGEPROC (0x%p), Changed = 0x%x\n",
           Clip->ChangeProc, flChanged);

    /* Call the WNDOBJCHANGEPROC */
    if (flChanged == WOC_CHANGED)
        Clip->ChangeProc(NULL, flChanged);
    else
        Clip->ChangeProc((WNDOBJ *)Clip, flChanged);
}

/*
 * The PDEV whose surface a WNDOBJ is on, which keeps it in leWndObjs.
 */
static
PPDEVOBJ
IntEngWndPdev(
    _In_ EWNDOBJ *Clip)
{
    ASSERT(Clip->psoOwner && Clip->psoOwner->hdev);
    return (PPDEVOBJ)Clip->psoOwner->hdev;
}

/*
 * Does the sprite of GDI's software pointer cover a visible part of the
 * WNDOBJ? Both are in the coordinates of the PDEV's surface.
 */
static
BOOL
IntEngWndSpriteOverlaps(
    _In_ EWNDOBJ *Clip,
    _In_ PPDEVOBJ ppdev)
{
    const RECTL *prclSprite = &ppdev->Pointer.rclSprite;
    RECTL rcl;
    ULONG i;

    if (RECTL_bIsEmptyRect(prclSprite))
        return FALSE;
    if (Clip->iDComplexity == DC_TRIVIAL)
        return RECTL_bIntersectRect(&rcl, prclSprite, &Clip->rclClient);
    for (i = 0; i < Clip->RectCount; i++)
    {
        if (RECTL_bIntersectRect(&rcl, prclSprite, &Clip->Rects[i]))
            return TRUE;
    }
    return FALSE;
}

/*
 * The visible part of a WNDOBJ or the sprite moved: tell a driver that
 * asked for WO_SPRITE_NOTIFY when a sprite comes over the window
 * (WOC_SPRITE_OVERLAP) and when none is left (WOC_SPRITE_NO_OVERLAP), so
 * that it does not draw over GDI's software pointer behind GDI's back. The
 * PDEV's device lock is held, which the driver holds when it draws.
 */
static
VOID
IntEngWndUpdateSprite(
    _In_ EWNDOBJ *Clip,
    _In_ PPDEVOBJ ppdev)
{
    BOOL bOverlap;

    ASSERT(EngIsSemaphoreOwnedByCurrentThread(ppdev->hsemDevLock));
    bOverlap = IntEngWndSpriteOverlaps(Clip, ppdev);
    if (bOverlap == Clip->bSpriteOverlap)
        return;
    Clip->bSpriteOverlap = bOverlap;
    IntEngWndCallChangeProc(Clip, bOverlap ? WOC_SPRITE_OVERLAP : WOC_SPRITE_NO_OVERLAP);
}

/*
 * GDI's software pointer of the PDEV was shown, moved or hidden: update the
 * WNDOBJs on its surface. The device lock is held.
 */
VOID
FASTCALL
IntEngWndSpriteMoved(
    _In_ PPDEVOBJ ppdev)
{
    PLIST_ENTRY Entry, Next;

    ASSERT(EngIsSemaphoreOwnedByCurrentThread(ppdev->hsemDevLock));
    for (Entry = ppdev->leWndObjs.Flink; Entry != &ppdev->leWndObjs; Entry = Next)
    {
        Next = Entry->Flink;
        IntEngWndUpdateSprite(CONTAINING_RECORD(Entry, EWNDOBJ, leWndObjs), ppdev);
    }
}

/*
 * Where the surface of a WNDOBJ is on the screen. A WNDOBJ is in the
 * coordinates of its display, as on Windows without WO_RGN_DESKTOP_COORD,
 * or of the desktop surface, which starts at gpmdev->ptlOrigin of the screen.
 */
static
VOID
IntEngWndGetDisplayOrigin(
    _In_ EWNDOBJ *Clip,
    _Out_ PPOINTL pptlOrigin)
{
    RECTL rclDisplay;

    pptlOrigin->x = pptlOrigin->y = 0;
    if (gpmdev && gpmdev->cDev > 1)
    {
        *pptlOrigin = gpmdev->ptlOrigin;
        if (Clip->psoOwner &&
            MDEVOBJ_bGetDisplayRect(gpmdev, (PPDEVOBJ)Clip->psoOwner->hdev, &rclDisplay))
        {
            pptlOrigin->x += rclDisplay.left;
            pptlOrigin->y += rclDisplay.top;
        }
    }
}

/*
 * Fills the CLIPOBJ and client rect of the WNDOBJ with the data from the given WND
 */
BOOLEAN
FASTCALL
IntEngWndUpdateClipObj(
    EWNDOBJ* Clip,
    PWND Window)
{
    PREGION visRgn;
    POINTL ptlOrigin;
    RECTL rclClient;

    TRACE("IntEngWndUpdateClipObj\n");

    IntEngWndGetDisplayOrigin(Clip, &ptlOrigin);
    rclClient = Window->rcClient;
    RECTL_vOffsetRect(&rclClient, -ptlOrigin.x, -ptlOrigin.y);

    visRgn = VIS_ComputeVisibleRegion(Window, TRUE, TRUE, TRUE);
    if (visRgn != NULL && (ptlOrigin.x || ptlOrigin.y))
        REGION_bOffsetRgn(visRgn, -ptlOrigin.x, -ptlOrigin.y);
    if (visRgn != NULL)
    {
        if (visRgn->rdh.nCount > 0)
        {
            IntEngUpdateClipRegion((XCLIPOBJ*)Clip, visRgn->rdh.nCount, visRgn->Buffer, &visRgn->rdh.rcBound);
            TRACE("Created visible region with %lu rects\n", visRgn->rdh.nCount);
            TRACE("  BoundingRect: %d, %d  %d, %d\n",
                   visRgn->rdh.rcBound.left, visRgn->rdh.rcBound.top,
                   visRgn->rdh.rcBound.right, visRgn->rdh.rcBound.bottom);
            {
                ULONG i;
                for (i = 0; i < visRgn->rdh.nCount; i++)
                {
                    TRACE("  Rect #%lu: %ld,%ld  %ld,%ld\n", i+1,
                           visRgn->Buffer[i].left, visRgn->Buffer[i].top,
                           visRgn->Buffer[i].right, visRgn->Buffer[i].bottom);
                }
            }
        }
        else
        {
            /* Nothing of the client is visible: an empty clip, not the last
             * one. An empty rectangle alone would read as DC_TRIVIAL. */
            RECTL Empty = {rclClient.left, rclClient.top,
                           rclClient.left, rclClient.top};
            IntEngUpdateClipRegion((XCLIPOBJ*)Clip, 1, &Empty, &Empty);
            Clip->iDComplexity = DC_RECT;
        }
        REGION_Delete(visRgn);
    }
    else
    {
        /* Fall back to client rect */
        IntEngUpdateClipRegion((XCLIPOBJ*)Clip, 1, &rclClient, &rclClient);
    }

    /* Update the WNDOBJ */
    Clip->rclClient = rclClient;
    Clip->iUniq++;

    return TRUE;
}

/*
 * Frees a WNDOBJ and detaches it from its window. The user lock is held.
 */
static
VOID
IntEngFreeWnd(
    _In_ EWNDOBJ *Clip)
{
    PWND Window;
    PPDEVOBJ ppdev = IntEngWndPdev(Clip);

    ASSERT(UserIsEnteredExclusive());
    Window = UserGetWindowObject(Clip->Hwnd);
    if (Window && UserGetProp(Window, AtomWndObj, TRUE) == Clip)
        UserRemoveProp(Window, AtomWndObj, TRUE);
    EngAcquireSemaphore(ppdev->hsemDevLock);
    RemoveEntryList(&Clip->leWndObjs);
    EngReleaseSemaphore(ppdev->hsemDevLock);
    --gcountPWO;
    IntEngFreeClipResources((XCLIPOBJ*)Clip);
    EngFreeMem(Clip);
}

/*
 * GDI deletes a WNDOBJ: the driver gets WOC_DELETE, then the WNDOBJ is
 * freed. EngDeleteWnd from the change proc does nothing. The user lock and
 * the device lock are held.
 */
static
VOID
IntEngDeleteWnd(
    _In_ EWNDOBJ *Clip)
{
    Clip->bDeleting = TRUE;
    IntEngWndCallChangeProc(Clip, WOC_DELETE);
    IntEngFreeWnd(Clip);
}

/*
 * The PDEV's driver instance goes away (a display mode change): its WNDOBJs
 * go with it, WOC_DELETE first. Windows still tracked are set up again
 * through the next driver instance's WNDOBJ_SETUP, which EngCreateWnd would
 * otherwise refuse for a window the driver tracks already. The user lock is
 * held and no GDI lock.
 */
VOID
FASTCALL
IntEngDeletePdevWndObjs(
    _In_ PPDEVOBJ ppdev)
{
    ASSERT(UserIsEnteredExclusive());
    EngAcquireSemaphore(ppdev->hsemDevLock);
    while (!IsListEmpty(&ppdev->leWndObjs))
        IntEngDeleteWnd(CONTAINING_RECORD(ppdev->leWndObjs.Flink, EWNDOBJ, leWndObjs));
    EngReleaseSemaphore(ppdev->hsemDevLock);
}

/*
 * Updates all WNDOBJs of the given WND and calls the change-procs.
 */
VOID
FASTCALL
IntEngWindowChanged(
    _In_    PWND  Window,
    _In_    FLONG flChanged)
{
    EWNDOBJ *Clip;
    PPDEVOBJ ppdev = NULL, ppdevDisplay = NULL;

    ASSERT_IRQL_LESS_OR_EQUAL(PASSIVE_LEVEL);

    Clip = UserGetProp(Window, AtomWndObj, TRUE);
    if (!Clip)
    {
        return;
    }

    /* The driver reads the WNDOBJ when it draws, under the device lock, as
     * GDI draws on the screen; update it and tell the driver under that
     * lock too. A mode change deletes the WNDOBJs of the PDEV it replaces
     * first, so psoOwner is the surface of a live PDEV. */
    if (gpmdev && gpmdev->ppdevGlobal)
    {
        ppdev = gpmdev->ppdevGlobal;
        EngAcquireSemaphore(ppdev->hsemDevLock);
    }

    /* On a desktop of several displays, the driver of the display that the
     * WNDOBJ belongs to draws under its own lock, after the desktop's */
    if (ppdev && (ppdev->flFlags & PDEV_META_DEVICE) && Clip->psoOwner &&
        Clip->psoOwner->hdev && (PPDEVOBJ)Clip->psoOwner->hdev != ppdev)
    {
        ppdevDisplay = (PPDEVOBJ)Clip->psoOwner->hdev;
        PDEVOBJ_vReference(ppdevDisplay);
        EngAcquireSemaphore(ppdevDisplay->hsemDevLock);
    }

    ASSERT(Clip->Hwnd == UserHMGetHandle(Window));
    // if (Clip->pvConsumer != NULL)
    {
        /* Update the WNDOBJ */
        switch (flChanged)
        {
        case WOC_RGN_CLIENT:
            /* Update the clipobj and client rect of the WNDOBJ */
            IntEngWndUpdateClipObj(Clip, Window);
            break;

        case WOC_DELETE:
            /* The window goes: GDI deletes the WNDOBJ after telling the
             * driver ("The WNDOBJ is being deleted as a result of the
             * deletion of the window"). */
            IntEngDeleteWnd(Clip);
            Clip = NULL;
            break;
        }

        /* Call the change proc */
        if (Clip)
            IntEngWndCallChangeProc(Clip, flChanged);

        /* HACK: Send WOC_CHANGED after WOC_RGN_CLIENT */
        if (flChanged == WOC_RGN_CLIENT)
        {
            IntEngWndCallChangeProc(Clip, WOC_CHANGED);

            /* The window may have moved under the pointer or away from it */
            IntEngWndUpdateSprite(Clip, IntEngWndPdev(Clip));
        }
    }

    if (ppdevDisplay)
    {
        EngReleaseSemaphore(ppdevDisplay->hsemDevLock);
        PDEVOBJ_vRelease(ppdevDisplay);
    }
    if (ppdev)
        EngReleaseSemaphore(ppdev->hsemDevLock);
}

/*
 * @implemented
 */
WNDOBJ*
APIENTRY
EngCreateWnd(
    SURFOBJ          *pso,
    HWND              hWnd,
    WNDOBJCHANGEPROC  pfn,
    FLONG             fl,
    int               iPixelFormat)
{
    EWNDOBJ *Clip = NULL;
    WNDOBJ *WndObjUser = NULL;
    PWND Window;
    PPDEVOBJ ppdev;

    TRACE("EngCreateWnd: pso = 0x%p, hwnd = 0x%p, pfn = 0x%p, fl = 0x%lx, pixfmt = %d\n",
            pso, hWnd, pfn, fl, iPixelFormat);

    ASSERT(pso && pso->hdev);
    ppdev = (PPDEVOBJ)pso->hdev;
    UserEnterExclusive();

    if (fl & (WO_RGN_WINDOW | WO_RGN_DESKTOP_COORD | WO_RGN_UPDATE_ALL))
    {
        FIXME("Unsupported flags: 0x%lx\n", fl & ~(WO_RGN_CLIENT_DELTA | WO_RGN_CLIENT | WO_RGN_SURFACE_DELTA | WO_RGN_SURFACE));
    }

    /* Get window object */
    Window = UserGetWindowObject(hWnd);
    if (Window == NULL)
    {
        goto Exit;
    }

    /* -1 if the driver tracks the window already. One WNDOBJ per window:
     * FIXME: tracking by several drivers (one per WNDOBJCHANGEPROC). */
    Clip = UserGetProp(Window, AtomWndObj, TRUE);
    if (Clip)
    {
        if (Clip->ChangeProc == pfn)
            WndObjUser = (WNDOBJ *)-1;
        else
            FIXME("Window %p is tracked by another driver\n", hWnd);
        Clip = NULL;
        goto Exit;
    }

    /* Create WNDOBJ */
    Clip = EngAllocMem(FL_ZERO_MEMORY, sizeof(EWNDOBJ), GDITAG_WNDOBJ);
    if (Clip == NULL)
    {
        ERR("Failed to allocate memory for a WND structure!\n");
        goto Exit;
    }
    IntEngInitClipObj((XCLIPOBJ*)Clip);

    /* Fill the clipobj, in the coordinates of the display of pso */
    Clip->psoOwner = pso;
    if (!IntEngWndUpdateClipObj(Clip, Window))
    {
        EngFreeMem(Clip);
        goto Exit;
    }

    /* Fill user object */
    WndObjUser = (WNDOBJ *)Clip;
    WndObjUser->psoOwner = pso;
    WndObjUser->pvConsumer = NULL;

    /* Fill internal object */
    Clip->Hwnd = hWnd;
    Clip->ChangeProc = pfn;
    /* Keep track of relevant flags */
    Clip->Flags = fl & (WO_RGN_CLIENT_DELTA | WO_RGN_CLIENT | WO_RGN_SURFACE_DELTA | WO_RGN_SURFACE | WO_DRAW_NOTIFY);
    if (fl & WO_SPRITE_NOTIFY)
        Clip->Flags |= WOC_SPRITE_OVERLAP | WOC_SPRITE_NO_OVERLAP;
    /* Those should always be sent */
    Clip->Flags |= WOC_CHANGED | WOC_DELETE;
    Clip->PixelFormat = iPixelFormat;

    /* associate object with window */
    UserSetProp(Window, AtomWndObj, Clip, TRUE);
    EngAcquireSemaphore(ppdev->hsemDevLock);
    InsertTailList(&ppdev->leWndObjs, &Clip->leWndObjs);
    /* A sprite over the window already: the driver hears of it with the
     * rest of the window's state (WNDOBJ_vSetConsumer) */
    Clip->bSpriteOverlap = IntEngWndSpriteOverlaps(Clip, ppdev);
    EngReleaseSemaphore(ppdev->hsemDevLock);
    ++gcountPWO;

    TRACE("EngCreateWnd: SUCCESS: %p!\n", WndObjUser);

Exit:
    UserLeave();
    return WndObjUser;
}


/*
 * @implemented
 */
VOID
APIENTRY
EngDeleteWnd(
    IN WNDOBJ *pwo)
{
    EWNDOBJ* Clip = (EWNDOBJ *)pwo;//CONTAINING_RECORD(pwo, XCLIPOBJ, WndObj);

    TRACE("EngDeleteWnd: pwo = 0x%p\n", pwo);

    UserEnterExclusive();

    /* Called from the change proc while GDI deletes it: GDI frees it. */
    if (!Clip->bDeleting)
        IntEngFreeWnd(Clip);

    UserLeave();
}


/*
 * @implemented
 */
BOOL
APIENTRY
WNDOBJ_bEnum(
    IN WNDOBJ  *pwo,
    IN ULONG  cj,
    OUT ULONG  *pul)
{
    /* Relay */
    return CLIPOBJ_bEnum(&pwo->coClient, cj, pul);
}


/*
 * @implemented
 */
ULONG
APIENTRY
WNDOBJ_cEnumStart(
    IN WNDOBJ  *pwo,
    IN ULONG  iType,
    IN ULONG  iDirection,
    IN ULONG  cLimit)
{
    /* Relay */
    // FIXME: Should we enumerate all rectangles or not?
    return CLIPOBJ_cEnumStart(&pwo->coClient, FALSE, iType, iDirection, cLimit);
}


/*
 * @implemented
 */
VOID
APIENTRY
WNDOBJ_vSetConsumer(
    IN WNDOBJ  *pwo,
    IN PVOID  pvConsumer)
{
    EWNDOBJ* Clip = (EWNDOBJ *)pwo;//CONTAINING_RECORD(pwo, XCLIPOBJ, WndObj);
    BOOL Hack;

    TRACE("WNDOBJ_vSetConsumer: pwo = 0x%p, pvConsumer = 0x%p\n", pwo, pvConsumer);

    Hack = (pwo->pvConsumer == NULL);
    pwo->pvConsumer = pvConsumer;

    /* HACKHACKHACK
     *
     * MSDN says that the WNDOBJCHANGEPROC will be called with the most recent state
     * when a WNDOBJ is created - we do it here because most drivers will need pvConsumer
     * in the callback to identify the WNDOBJ I think.
     *
     *  - blight
     */
    if (Hack)
    {
        FIXME("Is this hack really needed?\n");
        IntEngWndCallChangeProc(Clip, WOC_RGN_CLIENT);
        IntEngWndCallChangeProc(Clip, WOC_CHANGED);
        IntEngWndCallChangeProc(Clip, WOC_DRAWN);
        if (Clip->bSpriteOverlap)
            IntEngWndCallChangeProc(Clip, WOC_SPRITE_OVERLAP);
    }
}

/* EOF */

