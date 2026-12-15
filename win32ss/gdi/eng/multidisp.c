/*
 * PROJECT:     ReactOS Win32k subsystem
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Multi-Display driver
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * The meta device of a desktop that spans several displays. GDI draws the
 * whole desktop into one surface, in the format of the primary display. The
 * surface is a bitmap, so GDI reads it directly; every drawing call reaches
 * this driver through its hooks, draws on the surface, and forwards the
 * drawn area to the displays under it, each translated to its own position
 * and pixel format. The displays keep their own surfaces and drivers: the
 * pointer is drawn by the display under it, a palette goes to every display,
 * and mode assertions go to every display.
 */

/* INCLUDES *******************************************************************/

#include <win32k.h>
#define NDEBUG
#include <debug.h>

#define TAG_MULTI 'tluM'

#define MULTI_HOOKS (HOOK_BITBLT | HOOK_COPYBITS | HOOK_STRETCHBLTROP | \
                     HOOK_LINETO | HOOK_ALPHABLEND | HOOK_GRADIENTFILL | \
                     HOOK_TRANSPARENTBLT)

typedef struct _MULTIDISPLAY
{
    PPDEVOBJ ppdev;      /* Display PDEV, referenced by the MDEV */
    RECTL rcl;           /* Its position on the desktop */
    BOOL bPointer;       /* The pointer is on this display */
    POINTL ptlPointer;   /* Pointer hot spot, in display coordinates */
} MULTIDISPLAY, *PMULTIDISPLAY;

typedef struct _MULTIPDEV
{
    HDEV hdev;
    SIZEL szlDesktop;
    ULONG iBitmapFormat;
    HSURF hsurf;          /* Desktop surface handed to GDI, hooked */
    HSURF hsurfShadow;    /* The same bits, not hooked: we draw on it */
    SURFOBJ *psoShadow;
    ULONG cDisplays;
    MULTIDISPLAY aDisplays[ANYSIZE_ARRAY];
} MULTIPDEV, *PMULTIPDEV;

/* HELPERS ********************************************************************/

/* The desktop that a surface is the surface of, or NULL for any other
 * surface. GDI calls a hook with our surface as the source too, and then
 * the target is a bitmap of another device or a bitmap that has the
 * desktop's hdev but no dhpdev (a compatible bitmap). */
static
PMULTIPDEV
MultiFromSurface(
    _In_opt_ SURFOBJ *pso)
{
    PPDEVOBJ ppdev;

    if (!pso || !pso->hdev)
        return NULL;

    ppdev = (PPDEVOBJ)pso->hdev;
    if (!(ppdev->flFlags & PDEV_META_DEVICE) || !ppdev->dhpdev ||
        pso->hsurf != ((PMULTIPDEV)ppdev->dhpdev)->hsurf)
    {
        return NULL;
    }

    ASSERT(pso->dhpdev == ppdev->dhpdev);
    return (PMULTIPDEV)ppdev->dhpdev;
}

/* Our surface is replaced by its unhooked twin: we are the hook */
static
SURFOBJ *
MultiShadow(
    _In_opt_ SURFOBJ *pso)
{
    PMULTIPDEV pmpdev = MultiFromSurface(pso);

    return pmpdev ? pmpdev->psoShadow : pso;
}

static
VOID
MultiUpdateDisplays(
    _In_ PMULTIPDEV pmpdev,
    _In_ const RECTL *prcl,
    _In_opt_ CLIPOBJ *pco);

/* Shows what was drawn on the desktop, if the target is the desktop */
static
VOID
MultiUpdateTarget(
    _In_ SURFOBJ *pso,
    _In_ PRECTL prcl,
    _In_opt_ CLIPOBJ *pco)
{
    PMULTIPDEV pmpdev = MultiFromSurface(pso);

    if (pmpdev)
        MultiUpdateDisplays(pmpdev, prcl, pco);
}

static
VOID
MultiMovePointerOn(
    _Inout_ PMULTIDISPLAY pdisp,
    _In_ LONG x,
    _In_ LONG y)
{
    PPDEVOBJ ppdev = pdisp->ppdev;
    SURFOBJ *pso = &ppdev->pSurface->SurfObj;

    if (ppdev->flFlags & PDEV_HARDWARE_POINTER)
        ppdev->pfnMovePointer(pso, x, y, &ppdev->Pointer.Exclude);
    else if (ppdev->flFlags & PDEV_SOFTWARE_POINTER)
        EngMovePointer(pso, x, y, &ppdev->Pointer.Exclude);
}

/* Show what the desktop surface holds in prcl on the displays under it */
static
VOID
MultiUpdateDisplays(
    _In_ PMULTIPDEV pmpdev,
    _In_ const RECTL *prcl,
    _In_opt_ CLIPOBJ *pco)
{
    RECTL rclDesktop, rclDraw, rclDisplay;
    POINTL ptlSrc;
    PPDEVOBJ ppdev;
    PSURFACE psurfShadow, psurfDisplay;
    EXLATEOBJ exlo;
    BOOL bHide;
    ULONG i;

    /* Normalize the drawn rectangle and keep what is on the desktop */
    rclDraw.left = min(prcl->left, prcl->right);
    rclDraw.right = max(prcl->left, prcl->right);
    rclDraw.top = min(prcl->top, prcl->bottom);
    rclDraw.bottom = max(prcl->top, prcl->bottom);
    if (pco && pco->iDComplexity != DC_TRIVIAL &&
        !RECTL_bIntersectRect(&rclDraw, &rclDraw, &pco->rclBounds))
    {
        return;
    }
    rclDesktop.left = rclDesktop.top = 0;
    rclDesktop.right = pmpdev->szlDesktop.cx;
    rclDesktop.bottom = pmpdev->szlDesktop.cy;
    if (!RECTL_bIntersectRect(&rclDraw, &rclDraw, &rclDesktop))
        return;

    psurfShadow = CONTAINING_RECORD(pmpdev->psoShadow, SURFACE, SurfObj);

    for (i = 0; i < pmpdev->cDisplays; i++)
    {
        PMULTIDISPLAY pdisp = &pmpdev->aDisplays[i];

        if (!RECTL_bIntersectRect(&rclDisplay, &rclDraw, &pdisp->rcl))
            continue;

        ppdev = pdisp->ppdev;
        EngAcquireSemaphore(ppdev->hsemDevLock);

        if (!(ppdev->flFlags & PDEV_DISABLED) && ppdev->pSurface)
        {
            psurfDisplay = ppdev->pSurface;
            ptlSrc.x = rclDisplay.left;
            ptlSrc.y = rclDisplay.top;
            RECTL_vOffsetRect(&rclDisplay, -pdisp->rcl.left, -pdisp->rcl.top);

            /* A software pointer saved what is under it: lift it off first */
            bHide = pdisp->bPointer &&
                    (ppdev->flFlags & PDEV_SOFTWARE_POINTER) &&
                    ppdev->Pointer.Exclude.right != -1 &&
                    ppdev->Pointer.Exclude.left < rclDisplay.right &&
                    ppdev->Pointer.Exclude.right > rclDisplay.left &&
                    ppdev->Pointer.Exclude.top < rclDisplay.bottom &&
                    ppdev->Pointer.Exclude.bottom > rclDisplay.top;
            if (bHide)
                EngMovePointer(&psurfDisplay->SurfObj, -1, -1, NULL);

            EXLATEOBJ_vInitialize(&exlo, psurfShadow->ppal, psurfDisplay->ppal, 0, 0, 0);
            IntEngBitBlt(&psurfDisplay->SurfObj,
                         pmpdev->psoShadow,
                         NULL,
                         NULL,
                         &exlo.xlo,
                         &rclDisplay,
                         &ptlSrc,
                         NULL,
                         NULL,
                         NULL,
                         ROP4_SRCCOPY);
            EXLATEOBJ_vCleanup(&exlo);

            if (bHide)
            {
                EngMovePointer(&psurfDisplay->SurfObj,
                               pdisp->ptlPointer.x,
                               pdisp->ptlPointer.y,
                               &ppdev->Pointer.Exclude);
            }
        }

        EngReleaseSemaphore(ppdev->hsemDevLock);
    }
}

static
VOID
MultiUpdateAllDisplays(
    _In_ PMULTIPDEV pmpdev)
{
    RECTL rcl;

    rcl.left = rcl.top = 0;
    rcl.right = pmpdev->szlDesktop.cx;
    rcl.bottom = pmpdev->szlDesktop.cy;
    MultiUpdateDisplays(pmpdev, &rcl, NULL);
}

/* PDEV AND SURFACE ***********************************************************/

DHPDEV
APIENTRY
MultiEnablePDEV(
    _In_ PDEVMODEW pdm,
    _In_ LPWSTR pwszLogAddress,
    _In_ ULONG cPat,
    _In_reads_opt_(cPat) HSURF *phsurfPatterns,
    _In_ ULONG cjCaps,
    _Out_writes_bytes_(cjCaps) PULONG pdevcaps,
    _In_ ULONG cjDevInfo,
    _Out_writes_bytes_(cjDevInfo) PDEVINFO pdi,
    _In_ HDEV hdev,
    _In_ LPWSTR pwszDeviceName,
    _In_ HANDLE hDriver)
{
    /* The meta device is created with its MDEV in place of a devmode */
    PMDEVOBJ pmdev = (PMDEVOBJ)pdm;
    PPDEVOBJ ppdevPrimary;
    PMULTIPDEV pmpdev;
    ULONG i;

    ASSERT(pmdev->cDev > 1);
    ppdevPrimary = pmdev->dev[0].ppdev;

    pmpdev = EngAllocMem(FL_ZERO_MEMORY,
                         FIELD_OFFSET(MULTIPDEV, aDisplays[pmdev->cDev]),
                         TAG_MULTI);
    if (!pmpdev)
    {
        DPRINT1("Failed to allocate memory\n");
        return NULL;
    }

    pmpdev->cDisplays = pmdev->cDev;
    for (i = 0; i < pmdev->cDev; i++)
    {
        pmpdev->aDisplays[i].ppdev = pmdev->dev[i].ppdev;
        pmpdev->aDisplays[i].rcl = pmdev->dev[i].rcl;
    }
    MDEVOBJ_vGetDesktopSize(pmdev, &pmpdev->szlDesktop);

    /* The desktop has the capabilities and the pixel format of the primary
     * display. GDI reports the resolution of the primary display, like
     * Windows does; the surface covers the whole desktop. */
    RtlCopyMemory(pdevcaps, &ppdevPrimary->gdiinfo, min(cjCaps, sizeof(GDIINFO)));
    RtlCopyMemory(pdi, &ppdevPrimary->devinfo, min(cjDevInfo, sizeof(DEVINFO)));
    pdi->flGraphicsCaps &= ~GCAPS_PANNING;
    pdi->flGraphicsCaps2 &= ~(GCAPS2_SYNCFLUSH | GCAPS2_SYNCTIMER);
    pmpdev->iBitmapFormat = pdi->iDitherFormat;

    DPRINT("MultiEnablePDEV: %lu displays, desktop %ldx%ld\n",
           pmpdev->cDisplays, pmpdev->szlDesktop.cx, pmpdev->szlDesktop.cy);

    return (DHPDEV)pmpdev;
}

VOID
APIENTRY
MultiCompletePDEV(
    _In_ DHPDEV dhpdev,
    _In_ HDEV hdev)
{
    ((PMULTIPDEV)dhpdev)->hdev = hdev;
}

VOID
APIENTRY
MultiDisablePDEV(
    _In_ DHPDEV dhpdev)
{
    EngFreeMem(dhpdev);
}

VOID
APIENTRY
MultiDisableSurface(
    _In_ DHPDEV dhpdev)
{
    PMULTIPDEV pmpdev = (PMULTIPDEV)dhpdev;

    /* Also called by MultiEnableSurface on failure */
    if (pmpdev->hsurf)
    {
        EngDeleteSurface(pmpdev->hsurf);
        pmpdev->hsurf = NULL;
    }
    if (pmpdev->psoShadow)
    {
        EngUnlockSurface(pmpdev->psoShadow);
        pmpdev->psoShadow = NULL;
    }
    if (pmpdev->hsurfShadow)
    {
        EngDeleteSurface(pmpdev->hsurfShadow);
        pmpdev->hsurfShadow = NULL;
    }
}

HSURF
APIENTRY
MultiEnableSurface(
    _In_ DHPDEV dhpdev)
{
    PMULTIPDEV pmpdev = (PMULTIPDEV)dhpdev;

    /* The bits of the desktop */
    pmpdev->hsurfShadow = (HSURF)EngCreateBitmap(pmpdev->szlDesktop,
                                                 0,
                                                 pmpdev->iBitmapFormat,
                                                 BMF_TOPDOWN,
                                                 NULL);
    if (!pmpdev->hsurfShadow)
    {
        DPRINT1("EngCreateBitmap() failed\n");
        goto failure;
    }

    /* Associated without hooks, so it has the palette of the desktop */
    if (!EngAssociateSurface(pmpdev->hsurfShadow, pmpdev->hdev, 0))
    {
        DPRINT1("EngAssociateSurface() failed\n");
        goto failure;
    }

    pmpdev->psoShadow = EngLockSurface(pmpdev->hsurfShadow);
    if (!pmpdev->psoShadow)
    {
        DPRINT1("EngLockSurface() failed\n");
        goto failure;
    }

    /* The desktop surface that GDI sees: the same bits, hooked */
    pmpdev->hsurf = (HSURF)EngCreateBitmap(pmpdev->szlDesktop,
                                           pmpdev->psoShadow->lDelta,
                                           pmpdev->iBitmapFormat,
                                           BMF_TOPDOWN,
                                           pmpdev->psoShadow->pvBits);
    if (!pmpdev->hsurf)
    {
        DPRINT1("EngCreateBitmap() failed\n");
        goto failure;
    }

    if (!EngAssociateSurface(pmpdev->hsurf, pmpdev->hdev, MULTI_HOOKS))
    {
        DPRINT1("EngAssociateSurface() failed\n");
        goto failure;
    }

    return pmpdev->hsurf;

failure:
    MultiDisableSurface(dhpdev);
    return NULL;
}

BOOL
APIENTRY
MultiAssertMode(
    _In_ DHPDEV dhpdev,
    _In_ BOOL bEnable)
{
    PMULTIPDEV pmpdev = (PMULTIPDEV)dhpdev;
    PPDEVOBJ ppdev;
    BOOL bResult = TRUE;
    ULONG i, j;

    for (i = 0; i < pmpdev->cDisplays; i++)
    {
        ppdev = pmpdev->aDisplays[i].ppdev;
        EngAcquireSemaphore(ppdev->hsemDevLock);

        if (bEnable && (ppdev->flFlags & PDEV_DISABLED))
        {
            if (ppdev->pfn.AssertMode(ppdev->dhpdev, TRUE))
                ppdev->flFlags &= ~PDEV_DISABLED;
            else
                bResult = FALSE;
        }
        else if (!bEnable && !(ppdev->flFlags & PDEV_DISABLED))
        {
            if (ppdev->pfn.AssertMode(ppdev->dhpdev, FALSE))
                ppdev->flFlags |= PDEV_DISABLED;
            else
                bResult = FALSE;
        }

        EngReleaseSemaphore(ppdev->hsemDevLock);

        if (!bResult && !bEnable)
        {
            /* Leave all displays as they were */
            for (j = 0; j < i; j++)
            {
                ppdev = pmpdev->aDisplays[j].ppdev;
                EngAcquireSemaphore(ppdev->hsemDevLock);
                if (ppdev->pfn.AssertMode(ppdev->dhpdev, TRUE))
                    ppdev->flFlags &= ~PDEV_DISABLED;
                EngReleaseSemaphore(ppdev->hsemDevLock);
            }
            MultiUpdateAllDisplays(pmpdev);
            return FALSE;
        }
    }

    /* A display that comes back shows the desktop again */
    if (bEnable && pmpdev->psoShadow)
        MultiUpdateAllDisplays(pmpdev);

    return bResult;
}

BOOL
APIENTRY
MultiSetPalette(
    _In_ DHPDEV dhpdev,
    _In_ PALOBJ *ppalo,
    _In_ FLONG fl,
    _In_ ULONG iStart,
    _In_ ULONG cColors)
{
    PMULTIPDEV pmpdev = (PMULTIPDEV)dhpdev;
    PPDEVOBJ ppdev;
    BOOL bResult = TRUE;
    ULONG i;

    for (i = 0; i < pmpdev->cDisplays; i++)
    {
        ppdev = pmpdev->aDisplays[i].ppdev;
        if (!ppdev->pfn.SetPalette)
            continue;

        EngAcquireSemaphore(ppdev->hsemDevLock);
        bResult &= ppdev->pfn.SetPalette(ppdev->dhpdev, ppalo, fl, iStart, cColors);
        EngReleaseSemaphore(ppdev->hsemDevLock);
    }

    return bResult;
}

/* POINTER ********************************************************************/

/* GDI sees a pointer that never needs excluding: each display moves its own
 * pointer, and its own software pointer is lifted off when the desktop is
 * copied over it. */
static
VOID
MultiNoExclude(
    _Out_opt_ PRECTL prcl)
{
    if (prcl)
        prcl->left = prcl->top = prcl->right = prcl->bottom = -1;
}

static
LONG
MultiDisplayFromPoint(
    _In_ PMULTIPDEV pmpdev,
    _In_ LONG x,
    _In_ LONG y)
{
    ULONG i;

    if (x == -1)
        return -1;

    for (i = 0; i < pmpdev->cDisplays; i++)
    {
        PRECTL prcl = &pmpdev->aDisplays[i].rcl;
        if (x >= prcl->left && x < prcl->right && y >= prcl->top && y < prcl->bottom)
            return (LONG)i;
    }

    return -1;
}

ULONG
APIENTRY
MultiSetPointerShape(
    _In_ SURFOBJ *pso,
    _In_opt_ SURFOBJ *psoMask,
    _In_opt_ SURFOBJ *psoColor,
    _In_ XLATEOBJ *pxlo,
    _In_ LONG xHot,
    _In_ LONG yHot,
    _In_ LONG x,
    _In_ LONG y,
    _In_ RECTL *prcl,
    _In_ FLONG fl)
{
    PMULTIPDEV pmpdev = (PMULTIPDEV)pso->dhpdev;
    PSURFACE psurfColor = psoColor ? CONTAINING_RECORD(psoColor, SURFACE, SurfObj) : NULL;
    LONG iDisplay = MultiDisplayFromPoint(pmpdev, x, y);
    PMULTIDISPLAY pdisp;
    PPDEVOBJ ppdev;
    EXLATEOBJ exlo;
    ULONG i;

    for (i = 0; i < pmpdev->cDisplays; i++)
    {
        pdisp = &pmpdev->aDisplays[i];
        ppdev = pdisp->ppdev;

        EngAcquireSemaphore(ppdev->hsemDevLock);
        if (ppdev->pSurface)
        {
            /* The colors of the pointer, in the format of this display */
            if (psurfColor)
                EXLATEOBJ_vInitialize(&exlo, psurfColor->ppal, ppdev->pSurface->ppal, 0, 0, 0);

            pdisp->bPointer = ((LONG)i == iDisplay);
            pdisp->ptlPointer.x = x - pdisp->rcl.left;
            pdisp->ptlPointer.y = y - pdisp->rcl.top;
            IntEngSetPointerShape(&ppdev->pSurface->SurfObj,
                                  psoMask,
                                  psoColor,
                                  psurfColor ? &exlo.xlo : NULL,
                                  xHot,
                                  yHot,
                                  pdisp->bPointer ? pdisp->ptlPointer.x : -1,
                                  pdisp->bPointer ? pdisp->ptlPointer.y : -1,
                                  &ppdev->Pointer.Exclude,
                                  fl);

            if (psurfColor)
                EXLATEOBJ_vCleanup(&exlo);
        }
        EngReleaseSemaphore(ppdev->hsemDevLock);
    }

    MultiNoExclude(prcl);
    return SPS_ACCEPT_NOEXCLUDE;
}

VOID
APIENTRY
MultiMovePointer(
    _Inout_ SURFOBJ *pso,
    _In_ LONG x,
    _In_ LONG y,
    _In_opt_ PRECTL prcl)
{
    PMULTIPDEV pmpdev = (PMULTIPDEV)pso->dhpdev;
    LONG iDisplay = MultiDisplayFromPoint(pmpdev, x, y);
    PMULTIDISPLAY pdisp;
    PPDEVOBJ ppdev;
    ULONG i;

    for (i = 0; i < pmpdev->cDisplays; i++)
    {
        pdisp = &pmpdev->aDisplays[i];
        ppdev = pdisp->ppdev;

        /* Only the display under the pointer shows it */
        if ((LONG)i != iDisplay && !pdisp->bPointer)
            continue;

        EngAcquireSemaphore(ppdev->hsemDevLock);
        if (ppdev->pSurface)
        {
            if ((LONG)i == iDisplay)
            {
                pdisp->ptlPointer.x = x - pdisp->rcl.left;
                pdisp->ptlPointer.y = y - pdisp->rcl.top;
                MultiMovePointerOn(pdisp, pdisp->ptlPointer.x, pdisp->ptlPointer.y);
                pdisp->bPointer = TRUE;
            }
            else
            {
                MultiMovePointerOn(pdisp, -1, -1);
                pdisp->bPointer = FALSE;
            }
        }
        EngReleaseSemaphore(ppdev->hsemDevLock);
    }

    MultiNoExclude(prcl);
}

/* DRAWING ********************************************************************/

BOOL
APIENTRY
MultiBitBlt(
    _Inout_ SURFOBJ *psoTrg,
    _In_opt_ SURFOBJ *psoSrc,
    _In_opt_ SURFOBJ *psoMask,
    _In_ CLIPOBJ *pco,
    _In_opt_ XLATEOBJ *pxlo,
    _In_ PRECTL prclTrg,
    _In_opt_ PPOINTL pptlSrc,
    _In_opt_ PPOINTL pptlMask,
    _In_opt_ BRUSHOBJ *pbo,
    _In_opt_ PPOINTL pptlBrush,
    _In_ ROP4 rop4)
{
    BOOL bResult;

    bResult = EngBitBlt(MultiShadow(psoTrg), MultiShadow(psoSrc), psoMask, pco, pxlo,
                        prclTrg, pptlSrc, pptlMask, pbo, pptlBrush, rop4);
    if (bResult)
        MultiUpdateTarget(psoTrg, prclTrg, pco);

    return bResult;
}

BOOL
APIENTRY
MultiCopyBits(
    _Inout_ SURFOBJ *psoDest,
    _In_opt_ SURFOBJ *psoSrc,
    _In_ CLIPOBJ *pco,
    _In_opt_ XLATEOBJ *pxlo,
    _In_ PRECTL prclDest,
    _In_opt_ PPOINTL pptlSrc)
{
    BOOL bResult;

    /* Called with our surface as the source too, when GDI copies from the
     * desktop to a bitmap of another device */
    bResult = EngCopyBits(MultiShadow(psoDest), MultiShadow(psoSrc), pco, pxlo, prclDest, pptlSrc);
    if (bResult)
        MultiUpdateTarget(psoDest, prclDest, pco);

    return bResult;
}

BOOL
APIENTRY
MultiStretchBltROP(
    _Inout_ SURFOBJ *psoTrg,
    _Inout_opt_ SURFOBJ *psoSrc,
    _In_opt_ SURFOBJ *psoMask,
    _In_opt_ CLIPOBJ *pco,
    _In_opt_ XLATEOBJ *pxlo,
    _In_opt_ COLORADJUSTMENT *pca,
    _In_ POINTL *pptlHTOrg,
    _In_ RECTL *prclDest,
    _In_ RECTL *prclSrc,
    _In_opt_ POINTL *pptlMask,
    _In_ ULONG iMode,
    _In_opt_ BRUSHOBJ *pbo,
    _In_ ROP4 rop4)
{
    BOOL bResult;

    bResult = EngStretchBltROP(MultiShadow(psoTrg), MultiShadow(psoSrc), psoMask, pco, pxlo,
                               pca, pptlHTOrg, prclDest, prclSrc, pptlMask, iMode, pbo, rop4);
    if (bResult)
        MultiUpdateTarget(psoTrg, prclDest, pco);

    return bResult;
}

BOOL
APIENTRY
MultiLineTo(
    _Inout_ SURFOBJ *pso,
    _In_ CLIPOBJ *pco,
    _In_ BRUSHOBJ *pbo,
    _In_ LONG x1,
    _In_ LONG y1,
    _In_ LONG x2,
    _In_ LONG y2,
    _In_opt_ RECTL *prclBounds,
    _In_ MIX mix)
{
    RECTL rcl;
    BOOL bResult;

    bResult = EngLineTo(MultiShadow(pso), pco, pbo, x1, y1, x2, y2, prclBounds, mix);
    if (bResult)
    {
        /* The line covers both of its ends */
        rcl.left = min(x1, x2);
        rcl.top = min(y1, y2);
        rcl.right = max(x1, x2) + 1;
        rcl.bottom = max(y1, y2) + 1;
        MultiUpdateTarget(pso, &rcl, pco);
    }

    return bResult;
}

BOOL
APIENTRY
MultiAlphaBlend(
    _Inout_ SURFOBJ *psoDest,
    _In_ SURFOBJ *psoSrc,
    _In_ CLIPOBJ *pco,
    _In_opt_ XLATEOBJ *pxlo,
    _In_ PRECTL prclDest,
    _In_ PRECTL prclSrc,
    _In_ BLENDOBJ *pBlendObj)
{
    BOOL bResult;

    bResult = EngAlphaBlend(MultiShadow(psoDest), MultiShadow(psoSrc), pco, pxlo,
                            prclDest, prclSrc, pBlendObj);
    if (bResult)
        MultiUpdateTarget(psoDest, prclDest, pco);

    return bResult;
}

BOOL
APIENTRY
MultiGradientFill(
    _Inout_ SURFOBJ *pso,
    _In_ CLIPOBJ *pco,
    _In_opt_ XLATEOBJ *pxlo,
    _In_ PTRIVERTEX pVertex,
    _In_ ULONG nVertex,
    _In_ PVOID pMesh,
    _In_ ULONG nMesh,
    _In_ PRECTL prclExtents,
    _In_ PPOINTL pptlDitherOrg,
    _In_ ULONG ulMode)
{
    BOOL bResult;

    bResult = EngGradientFill(MultiShadow(pso), pco, pxlo, pVertex, nVertex, pMesh, nMesh,
                              prclExtents, pptlDitherOrg, ulMode);
    if (bResult)
        MultiUpdateTarget(pso, prclExtents, pco);

    return bResult;
}

BOOL
APIENTRY
MultiTransparentBlt(
    _Inout_ SURFOBJ *psoDst,
    _In_ SURFOBJ *psoSrc,
    _In_ CLIPOBJ *pco,
    _In_opt_ XLATEOBJ *pxlo,
    _In_ PRECTL prclDst,
    _In_ PRECTL prclSrc,
    _In_ ULONG iTransColor,
    _In_ ULONG ulReserved)
{
    BOOL bResult;

    bResult = EngTransparentBlt(MultiShadow(psoDst), MultiShadow(psoSrc), pco, pxlo,
                                prclDst, prclSrc, iTransColor, ulReserved);
    if (bResult)
        MultiUpdateTarget(psoDst, prclDst, pco);

    return bResult;
}

static DRVFN gMultiDrvFn[] =
{
    { INDEX_DrvEnablePDEV,      (PFN)MultiEnablePDEV      },
    { INDEX_DrvCompletePDEV,    (PFN)MultiCompletePDEV    },
    { INDEX_DrvDisablePDEV,     (PFN)MultiDisablePDEV     },
    { INDEX_DrvEnableSurface,   (PFN)MultiEnableSurface   },
    { INDEX_DrvDisableSurface,  (PFN)MultiDisableSurface  },
    { INDEX_DrvAssertMode,      (PFN)MultiAssertMode      },
    { INDEX_DrvSetPalette,      (PFN)MultiSetPalette      },
    { INDEX_DrvSetPointerShape, (PFN)MultiSetPointerShape },
    { INDEX_DrvMovePointer,     (PFN)MultiMovePointer     },
    { INDEX_DrvBitBlt,          (PFN)MultiBitBlt          },
    { INDEX_DrvCopyBits,        (PFN)MultiCopyBits        },
    { INDEX_DrvStretchBltROP,   (PFN)MultiStretchBltROP   },
    { INDEX_DrvLineTo,          (PFN)MultiLineTo          },
    { INDEX_DrvAlphaBlend,      (PFN)MultiAlphaBlend      },
    { INDEX_DrvGradientFill,    (PFN)MultiGradientFill    },
    { INDEX_DrvTransparentBlt,  (PFN)MultiTransparentBlt  },
};

BOOL
APIENTRY
MultiEnableDriver(
    _In_ ULONG iEngineVersion,
    _In_ ULONG cj,
    _Inout_bytecount_(cj) PDRVENABLEDATA pded)
{
    if (cj < sizeof(DRVENABLEDATA))
        return FALSE;

    pded->iDriverVersion = DDI_DRIVER_VERSION_NT5_01;
    pded->c = RTL_NUMBER_OF(gMultiDrvFn);
    pded->pdrvfn = gMultiDrvFn;

    return TRUE;
}
