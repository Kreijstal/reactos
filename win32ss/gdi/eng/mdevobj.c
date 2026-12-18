/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * PURPOSE:          Support for meta devices
 * FILE:             win32ss/gdi/eng/mdevobj.c
 * PROGRAMER:        Hervé Poussineau
 */

#include <win32k.h>
#define NDEBUG
#include <debug.h>
DBG_DEFAULT_CHANNEL(EngMDev);

PMDEVOBJ gpmdev = NULL; /* FIXME: should be stored in gpDispInfo->pmdev */

VOID
MDEVOBJ_vEnable(
    _Inout_ PMDEVOBJ pmdev)
{
    ULONG i;

    for (i = 0; i < pmdev->cDev; i++)
    {
        PDEVOBJ_vEnableDisplay(pmdev->dev[i].ppdev);
    }
}

BOOL
MDEVOBJ_bDisable(
    _Inout_ PMDEVOBJ pmdev)
{
    BOOL bSuccess = TRUE;
    ULONG i, j;

    for (i = 0; i < pmdev->cDev; i++)
    {
        if (!PDEVOBJ_bDisableDisplay(pmdev->dev[i].ppdev))
        {
            bSuccess = FALSE;
            break;
        }
    }

    if (!bSuccess)
    {
        /* Failed to disable all PDEVs. Reenable those we have disabled */
        for (j = 0; j < i; j++)
        {
            PDEVOBJ_vEnableDisplay(pmdev->dev[j].ppdev);
        }
    }

    return bSuccess;
}

PMDEVOBJ
MDEVOBJ_Create(
    _In_opt_ PUNICODE_STRING pustrDeviceName,
    _In_opt_ PDEVMODEW pdm)
{
    PMDEVOBJ pmdev = NULL;
    PPDEVOBJ ppdev;
    PGRAPHICS_DEVICE pGraphicsDevice;
    DEVMODEW dmDefault;
    PDEVMODEW localPdm;
    ULONG iDevNum = 0;
    ULONG dwAccelerationLevel = 0;
    PGRAPHICS_DEVICE pPrimaryGraphicsDevice;
    BOOL bPrimaryDone, bProbed;

    TRACE("MDEVOBJ_Create('%wZ' '%dx%dx%d (%d Hz)')\n",
        pustrDeviceName,
        pdm ? pdm->dmPelsWidth : 0,
        pdm ? pdm->dmPelsHeight : 0,
        pdm ? pdm->dmBitsPerPel : 0,
        pdm ? pdm->dmDisplayFrequency : 0);

    pmdev = ExAllocatePoolZero(PagedPool, sizeof(MDEVOBJ) + sizeof(MDEVDISPLAY), GDITAG_MDEV);
    if (!pmdev)
    {
        ERR("Failed to allocate memory for MDEV\n");
        return NULL;
    }

    pmdev->cDev = 0;

    /* The whole desktop starts with the primary display, so that it is dev[0] */
    pPrimaryGraphicsDevice = pustrDeviceName ? NULL : EngpGetPrimaryGraphicsDevice();
    bPrimaryDone = (pPrimaryGraphicsDevice == NULL);

    while (TRUE)
    {
        /* Get the right graphics devices: either the specified one, or all of them (one after one) */
        if (pustrDeviceName)
        {
            pGraphicsDevice = (iDevNum == 0) ? EngpFindGraphicsDevice(pustrDeviceName, 0) : NULL;
            iDevNum++;
        }
        else if (!bPrimaryDone)
        {
            pGraphicsDevice = pPrimaryGraphicsDevice;
            bPrimaryDone = TRUE;
        }
        else
        {
            pGraphicsDevice = EngpFindGraphicsDevice(NULL, iDevNum);
            iDevNum++;
            if (pGraphicsDevice && pGraphicsDevice == pPrimaryGraphicsDevice)
                continue;
        }

        if (!pGraphicsDevice)
        {
            TRACE("Done enumeration of graphic devices (DeviceName '%wZ' iDevNum %d)\n", pustrDeviceName, iDevNum);
            break;
        }

        if (!pustrDeviceName && pGraphicsDevice != pPrimaryGraphicsDevice)
        {
            BOOL bAttach, bPosition;
            POINTL ptlPosition;

            /* Like Windows, a secondary display joins the desktop unless
             * its settings say it is detached */
            EngpGetDisplayAttachSettings(pGraphicsDevice, &bAttach, &ptlPosition, &bPosition);
            if (!bAttach)
            {
                TRACE("'%S' is not attached to the desktop\n", pGraphicsDevice->szWinDeviceName);
                continue;
            }
        }

        dwAccelerationLevel = EngpGetDisplayDriverAccelerationLevel(pGraphicsDevice);

        if (!pdm && pGraphicsDevice->pdmAttach)
        {
            /* The mode it joined the desktop in, not the registry's */
            bProbed = LDEVOBJ_bProbeAndCaptureDevmode(pGraphicsDevice, pGraphicsDevice->pdmAttach, &localPdm, FALSE);
        }
        else
        {
            if (!pdm)
            {
                /* No settings requested. Provide nothing and LDEVOBJ_bProbeAndCaptureDevmode
                 * will read default settings from registry */
                RtlZeroMemory(&dmDefault, sizeof(dmDefault));
                dmDefault.dmSize = sizeof(dmDefault);
            }
            bProbed = LDEVOBJ_bProbeAndCaptureDevmode(pGraphicsDevice, pdm ? pdm : &dmDefault, &localPdm, !pdm);
        }

        /* Get or create a PDEV for these settings */
        if (bProbed)
        {
            ppdev = PDEVOBJ_Create(pGraphicsDevice, localPdm, dwAccelerationLevel, LDEV_DEVICE_DISPLAY);
        }
        else
        {
            ppdev = NULL;
        }

        if (ppdev)
        {
            /* Great. We have a found a matching PDEV. Store it in MDEV */
            if (pmdev->cDev >= 1)
            {
                /* We have to reallocate MDEV to add space for the new display */
                PMDEVOBJ pmdevBigger = ExAllocatePoolZero(PagedPool, sizeof(MDEVOBJ) + (pmdev->cDev + 1) * sizeof(MDEVDISPLAY), GDITAG_MDEV);
                if (!pmdevBigger)
                {
                    WARN("Failed to allocate memory for MDEV. Skipping display '%S'\n", pGraphicsDevice->szWinDeviceName);
                    PDEVOBJ_vRelease(ppdev);
                    continue;
                }
                else
                {
                    /* Copy existing data */
                    RtlCopyMemory(pmdevBigger, pmdev, sizeof(MDEVOBJ) + pmdev->cDev * sizeof(MDEVDISPLAY));
                    ExFreePoolWithTag(pmdev, GDITAG_MDEV);
                    pmdev = pmdevBigger;
                }
            }

            /* The reference PDEVOBJ_Create returned is the one the MDEV keeps */
            TRACE("Adding '%S' to MDEV %p\n", pGraphicsDevice->szWinDeviceName, pmdev);
            pmdev->dev[pmdev->cDev].ppdev = ppdev;
            pmdev->cDev++;
        }
        else
        {
            WARN("Failed to add '%S' to MDEV %p\n", pGraphicsDevice->szWinDeviceName, pmdev);
        }
    }

    if (pmdev->cDev == 0)
    {
        TRACE("Failed to add any device to MDEV. Returning NULL\n");
        MDEVOBJ_vDestroy(pmdev);
        return NULL;
    }

    TRACE("Returning new MDEV %p with %d devices\n", pmdev, pmdev->cDev);
    return pmdev;
}

VOID
MDEVOBJ_vGetDesktopSize(
    _In_ PMDEVOBJ pmdev,
    _Out_ PSIZEL psizl)
{
    ULONG i;

    psizl->cx = psizl->cy = 0;
    for (i = 0; i < pmdev->cDev; i++)
    {
        /* The layout keeps every display at non-negative coordinates */
        ASSERT(pmdev->dev[i].rcl.left >= 0 && pmdev->dev[i].rcl.top >= 0);
        psizl->cx = max(psizl->cx, pmdev->dev[i].rcl.right);
        psizl->cy = max(psizl->cy, pmdev->dev[i].rcl.bottom);
    }
}

BOOL
MDEVOBJ_bGetDisplayRect(
    _In_ PMDEVOBJ pmdev,
    _In_ PPDEVOBJ ppdev,
    _Out_ PRECTL prcl)
{
    ULONG i;

    for (i = 0; i < pmdev->cDev; i++)
    {
        if (pmdev->dev[i].ppdev == ppdev)
        {
            *prcl = pmdev->dev[i].rcl;
            return TRUE;
        }
    }

    return FALSE;
}

/* Whether a display at prcl overlaps one of the first cPlaced displays, or touches one */
static
BOOL
MDEVOBJ_bOverlaps(
    _In_ PMDEVOBJ pmdev,
    _In_ ULONG cPlaced,
    _In_ const RECTL *prcl,
    _Out_opt_ PBOOL pbTouches)
{
    ULONG j;
    RECTL rclOverlap;

    if (pbTouches)
        *pbTouches = FALSE;

    for (j = 0; j < cPlaced; j++)
    {
        const RECTL *prclPlaced = &pmdev->dev[j].rcl;

        if (RECTL_bIntersectRect(&rclOverlap, prcl, prclPlaced))
            return TRUE;

        /* Sharing a piece of an edge, or a corner */
        if (pbTouches &&
            (((prcl->right == prclPlaced->left || prcl->left == prclPlaced->right) &&
              prcl->top <= prclPlaced->bottom && prcl->bottom >= prclPlaced->top) ||
             ((prcl->bottom == prclPlaced->top || prcl->top == prclPlaced->bottom) &&
              prcl->left <= prclPlaced->right && prcl->right >= prclPlaced->left)))
        {
            *pbTouches = TRUE;
        }
    }

    return FALSE;
}

/* Moves display i, wanted at prcl, the least to touch the displays placed
 * before it without overlapping them */
static
VOID
MDEVOBJ_vPlaceNextTo(
    _In_ PMDEVOBJ pmdev,
    _In_ ULONG i,
    _Inout_ RECTL *prcl)
{
    LONG cx = prcl->right - prcl->left, cy = prcl->bottom - prcl->top;
    LONGLONG llBest = MAXLONGLONG, llDistance;
    RECTL rclBest = *prcl, rcl;
    BOOL bTouches;
    ULONG j, iSide;

    if (!MDEVOBJ_bOverlaps(pmdev, i, prcl, &bTouches) && bTouches)
        return;

    /* Next to each side of each display placed, as close as it gets to where it was wanted */
    for (j = 0; j < i; j++)
    {
        const RECTL *prclPlaced = &pmdev->dev[j].rcl;

        for (iSide = 0; iSide < 4; iSide++)
        {
            switch (iSide)
            {
                case 0: /* Left */
                case 1: /* Right */
                    rcl.left = (iSide == 0) ? prclPlaced->left - cx : prclPlaced->right;
                    rcl.top = min(max(prcl->top, prclPlaced->top - cy), prclPlaced->bottom);
                    break;
                case 2: /* Above */
                default: /* Below */
                    rcl.top = (iSide == 2) ? prclPlaced->top - cy : prclPlaced->bottom;
                    rcl.left = min(max(prcl->left, prclPlaced->left - cx), prclPlaced->right);
                    break;
            }
            rcl.right = rcl.left + cx;
            rcl.bottom = rcl.top + cy;

            if (MDEVOBJ_bOverlaps(pmdev, i, &rcl, NULL))
                continue;

            llDistance = (LONGLONG)(rcl.left - prcl->left) * (rcl.left - prcl->left) +
                         (LONGLONG)(rcl.top - prcl->top) * (rcl.top - prcl->top);
            if (llDistance < llBest)
            {
                llBest = llDistance;
                rclBest = rcl;
            }
        }
    }

    /* There is always room right of everything placed */
    ASSERT(llBest != MAXLONGLONG);
    *prcl = rclBest;
}

VOID
MDEVOBJ_vLayout(
    _Inout_ PMDEVOBJ pmdev)
{
    ULONG i;
    LONG xNext = 0;
    SIZEL sizl;
    POINTL ptl;
    BOOL bAttach, bPosition;
    RECTL rcl;

    /* Place the displays in screen coordinates: the primary display at (0,0),
     * the others anywhere around it, as on Windows */
    for (i = 0; i < pmdev->cDev; i++)
    {
        PDEVOBJ_sizl(pmdev->dev[i].ppdev, &sizl);

        ptl.x = ptl.y = 0;
        if (i != 0)
        {
            /* The place given to it, or right of the others */
            EngpGetDisplayAttachSettings(pmdev->dev[i].ppdev->pGraphicsDevice,
                                         &bAttach, &ptl, &bPosition);
            if (!bPosition)
            {
                ptl.x = xNext;
                ptl.y = 0;
            }
        }

        rcl.left = ptl.x;
        rcl.top = ptl.y;
        rcl.right = ptl.x + sizl.cx;
        rcl.bottom = ptl.y + sizl.cy;

        /* As on Windows, a display touches the ones placed before it, and
         * does not overlap them: it moves the least it can to get there */
        if (i != 0)
            MDEVOBJ_vPlaceNextTo(pmdev, i, &rcl);

        pmdev->dev[i].rcl = rcl;
        xNext = max(xNext, rcl.right);
    }

    /* The desktop surface starts at the top left of the displays: that is
     * where (0,0) of the surface is on the screen, left of or above the
     * primary display when a display is there */
    pmdev->ptlOrigin.x = pmdev->ptlOrigin.y = 0;
    for (i = 0; i < pmdev->cDev; i++)
    {
        pmdev->ptlOrigin.x = min(pmdev->ptlOrigin.x, pmdev->dev[i].rcl.left);
        pmdev->ptlOrigin.y = min(pmdev->ptlOrigin.y, pmdev->dev[i].rcl.top);
    }

    for (i = 0; i < pmdev->cDev; i++)
    {
        RECTL_vOffsetRect(&pmdev->dev[i].rcl, -pmdev->ptlOrigin.x, -pmdev->ptlOrigin.y);

        TRACE("Display '%S' at (%ld,%ld)-(%ld,%ld) of the desktop surface\n",
              pmdev->dev[i].ppdev->pGraphicsDevice->szWinDeviceName,
              pmdev->dev[i].rcl.left, pmdev->dev[i].rcl.top,
              pmdev->dev[i].rcl.right, pmdev->dev[i].rcl.bottom);
    }

    TRACE("The desktop surface starts at (%ld,%ld) of the screen\n",
          pmdev->ptlOrigin.x, pmdev->ptlOrigin.y);
}

VOID
MDEVOBJ_vDestroy(
    _Inout_ PMDEVOBJ pmdev)
{
    ULONG i;

    for (i = 0; i < pmdev->cDev; i++)
    {
        PDEVOBJ_vRelease(pmdev->dev[i].ppdev);
    }

    if ((pmdev->cDev > 1) && (pmdev->ppdevGlobal != NULL))
        PDEVOBJ_vRelease(pmdev->ppdevGlobal);

    ExFreePoolWithTag(pmdev, GDITAG_MDEV);
}

/** @brief How many references an MDEV holds on a PDEV, one per display and one for its meta device. */
static
LONG
MDEVOBJ_lHolds(
    _In_ PMDEVOBJ pmdev,
    _In_ PPDEVOBJ ppdev)
{
    LONG lHolds = 0;
    ULONG i;

    for (i = 0; i < pmdev->cDev; i++)
    {
        if (pmdev->dev[i].ppdev == ppdev)
            lHolds++;
    }

    if ((pmdev->cDev > 1) && (pmdev->ppdevGlobal == ppdev))
        lHolds++;

    return lHolds;
}

static
VOID
MDEVOBJ_vExchangePdevs(
    _Inout_ PMDEVOBJ pmdev,
    _In_ PPDEVOBJ ppdev1,
    _In_ PPDEVOBJ ppdev2)
{
    ULONG i;

    for (i = 0; i < pmdev->cDev; i++)
    {
        if (pmdev->dev[i].ppdev == ppdev1)
            pmdev->dev[i].ppdev = ppdev2;
        else if (pmdev->dev[i].ppdev == ppdev2)
            pmdev->dev[i].ppdev = ppdev1;
    }

    if (pmdev->ppdevGlobal == ppdev1)
        pmdev->ppdevGlobal = ppdev2;
    else if (pmdev->ppdevGlobal == ppdev2)
        pmdev->ppdevGlobal = ppdev1;
}

/**
 * @brief
 * Moves the desktop from one MDEV to another, whether either spans one display or several. The
 * PDEV every DC holds stays the desktop's and takes over the driver instance of the new global
 * PDEV; that PDEV gets the old instance. Both MDEVs then name each driver instance by the PDEV
 * that now holds it, so the old MDEV can be destroyed with what the desktop left behind.
 */
VOID
MDEVOBJ_vSwitch(
    _Inout_ PMDEVOBJ pmdevOld,
    _Inout_ PMDEVOBJ pmdevNew)
{
    PPDEVOBJ ppdevLive = pmdevOld->ppdevGlobal;
    PPDEVOBJ ppdevNext = pmdevNew->ppdevGlobal;
    LONG lMove, i;

    ASSERT(ppdevLive != ppdevNext);

    /* What the MDEVs hold on one PDEV they hold on the other afterwards */
    lMove = MDEVOBJ_lHolds(pmdevOld, ppdevNext) + MDEVOBJ_lHolds(pmdevNew, ppdevNext) -
            MDEVOBJ_lHolds(pmdevOld, ppdevLive) - MDEVOBJ_lHolds(pmdevNew, ppdevLive);

    PDEVOBJ_vSwitchGraphicsDevice(ppdevLive, ppdevNext);

    MDEVOBJ_vExchangePdevs(pmdevOld, ppdevLive, ppdevNext);
    MDEVOBJ_vExchangePdevs(pmdevNew, ppdevLive, ppdevNext);

    /* Take the new references before dropping the old ones, so neither PDEV goes away here */
    for (i = 0; i < lMove; i++)
        PDEVOBJ_vReference(ppdevLive);
    for (i = 0; i < -lMove; i++)
        PDEVOBJ_vReference(ppdevNext);
    for (i = 0; i < lMove; i++)
        PDEVOBJ_vRelease(ppdevNext);
    for (i = 0; i < -lMove; i++)
        PDEVOBJ_vRelease(ppdevLive);
}
