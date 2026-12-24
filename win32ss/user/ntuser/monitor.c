/*
 *  COPYRIGHT:        See COPYING in the top level directory
 *  PROJECT:          ReactOS kernel
 *  PURPOSE:          pMonitor support
 *  FILE:             subsys/win32k/ntuser/monitor.c
 *  PROGRAMERS:       Anich Gregor (blight@blight.eu.org)
 *                    Rafal Harabien (rafalh@reactos.org)
 */

#include <win32k.h>
DBG_DEFAULT_CHANNEL(UserMonitor);

#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

/* List of monitors */
static PMONITOR gMonitorList = NULL;

/* PRIVATE FUNCTIONS **********************************************************/

/* IntCreateMonitorObject
 *
 * Creates a MONITOR
 *
 * Return value
 *   If the function succeeds a pointer to a MONITOR is returned. On failure
 *   NULL is returned.
 */
static
PMONITOR
IntCreateMonitorObject(VOID)
{
    return UserCreateObject(gHandleTable, NULL, NULL, NULL, TYPE_MONITOR, sizeof(MONITOR));
}

/* IntDestroyMonitorObject
 *
 * Destroys a MONITOR
 * You have to be the owner of the monitors lock to safely destroy it.
 *
 * Arguments
 *
 *   pMonitor
 *      Pointer to the MONITOR which shall be deleted
 */
static
void
IntDestroyMonitorObject(IN PMONITOR pMonitor)
{
    /* Remove monitor region */
    if (pMonitor->hrgnMonitor)
    {
        GreSetObjectOwner(pMonitor->hrgnMonitor, GDI_OBJ_HMGR_POWNED);
        GreDeleteObject(pMonitor->hrgnMonitor);
    }

    /* Destroy monitor object */
    UserDereferenceObject(pMonitor);
    UserDeleteObject(UserHMGetHandle(pMonitor), TYPE_MONITOR);
}

/* UserGetMonitorObject
 *
 * Returns monitor object from handle or sets last error if handle is invalid
 *
 * Arguments
 *
 *   hMonitor
 *      Handle of MONITOR object
 */
PMONITOR NTAPI
UserGetMonitorObject(IN HMONITOR hMonitor)
{
    PMONITOR pMonitor;

    if (!hMonitor)
    {
        EngSetLastError(ERROR_INVALID_MONITOR_HANDLE);
        return NULL;
    }

    pMonitor = (PMONITOR)UserGetObject(gHandleTable, hMonitor, TYPE_MONITOR);
    if (!pMonitor)
    {
        EngSetLastError(ERROR_INVALID_MONITOR_HANDLE);
        return NULL;
    }

    return pMonitor;
}

/* UserGetPrimaryMonitor
 *
 * Returns a PMONITOR for the primary monitor
 *
 * Return value
 *   PMONITOR
 */
PMONITOR NTAPI
UserGetPrimaryMonitor(VOID)
{
    PMONITOR pMonitor;

    /* Find primary monitor */
    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
    {
        if (pMonitor->IsPrimary)
            break;
    }

    return pMonitor;
}

/* UserAttachMonitor
 *
 * Creates a new MONITOR and appends it to the list of monitors.
 *
 * Arguments
 *
 *   pGdiDevice     Pointer to the PDEVOBJ onto which the monitor was attached
 *   DisplayNumber  Display Number (starting with 0)
 *
 * Return value
 *   Returns a NTSTATUS
 */
NTSTATUS NTAPI
UserAttachMonitor(IN HDEV hDev)
{
    PMONITOR pMonitor;

    TRACE("Attaching monitor...\n");

    /* Create new monitor object */
    pMonitor = IntCreateMonitorObject();
    if (pMonitor == NULL)
    {
        TRACE("Couldnt create monitor object\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    pMonitor->hDev = hDev;
    pMonitor->cWndStack = 0;

    if (gMonitorList == NULL)
    {
        TRACE("Primary monitor is beeing attached\n");
        pMonitor->IsPrimary = TRUE;
        gMonitorList = pMonitor;
    }
    else
    {
        PMONITOR pmonLast = gMonitorList;
        TRACE("Additional monitor is beeing attached\n");
        while (pmonLast->pMonitorNext != NULL)
            pmonLast = pmonLast->pMonitorNext;

        pmonLast->pMonitorNext = pMonitor;
    }

    UserUpdateMonitorSize(hDev);

    return STATUS_SUCCESS;
}

/* UserDetachMonitor
 *
 * Deletes a MONITOR and removes it from the list of monitors.
 *
 * Arguments
 *
 *   pGdiDevice  Pointer to the PDEVOBJ from which the monitor was detached
 *
 * Return value
 *   Returns a NTSTATUS
 */
NTSTATUS NTAPI
UserDetachMonitor(IN HDEV hDev)
{
    PMONITOR pMonitor = gMonitorList, *pLink = &gMonitorList;

    /* Find monitor attached to given device */
    while (pMonitor != NULL)
    {
        if (pMonitor->hDev == hDev)
            break;

        pLink = &pMonitor->pMonitorNext;
        pMonitor = pMonitor->pMonitorNext;
    }

    if (pMonitor == NULL)
    {
        /* No monitor has been found */
        return STATUS_INVALID_PARAMETER;
    }

    /* We destroy primary monitor - set next as primary */
    if (pMonitor->IsPrimary && pMonitor->pMonitorNext != NULL)
        pMonitor->pMonitorNext->IsPrimary = TRUE;

    /* Update Next ptr in previous monitor */
    *pLink = pMonitor->pMonitorNext;

    /* Finally destroy monitor */
    IntDestroyMonitorObject(pMonitor);

    return STATUS_SUCCESS;
}

/* UserSwitchMonitorDevices
 *
 * Two PDEVs exchanged their driver instances (MDEVOBJ_vSwitch): a monitor
 * stays with the display, so it now belongs to the other PDEV.
 */
VOID
NTAPI
UserSwitchMonitorDevices(IN HDEV hDev1, IN HDEV hDev2)
{
    PMONITOR pMonitor;

    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
    {
        if (pMonitor->hDev == hDev1)
            pMonitor->hDev = hDev2;
        else if (pMonitor->hDev == hDev2)
            pMonitor->hDev = hDev1;
    }
}

/* UserUpdateMonitors
 *
 * Makes the monitors those of the displays of the desktop, while the PDEVs
 * the monitors name are still alive: a display that
 * left the desktop loses its monitor, a display that joined it gets one,
 * the first display of the desktop has the primary monitor, and every
 * monitor gets the place of its display.
 */
VOID
NTAPI
UserUpdateMonitors(VOID)
{
    PMONITOR pMonitor, pNext;
    ULONG i;

    /* A monitor shows a graphics device: it stays with the display of the
     * desktop that has the device, even when that display got a new PDEV
     * (a new mode), and goes away with a device that left the desktop */
    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pNext)
    {
        pNext = pMonitor->pMonitorNext;
        for (i = 0; i < gpmdev->cDev; i++)
        {
            if (((PPDEVOBJ)pMonitor->hDev)->pGraphicsDevice == gpmdev->dev[i].ppdev->pGraphicsDevice)
                break;
        }
        if (i == gpmdev->cDev)
            UserDetachMonitor(pMonitor->hDev);
        else
            pMonitor->hDev = (HDEV)gpmdev->dev[i].ppdev;
    }

    /* Displays that joined the desktop */
    for (i = 0; i < gpmdev->cDev; i++)
    {
        for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
        {
            if (pMonitor->hDev == (HDEV)gpmdev->dev[i].ppdev)
                break;
        }
        if (pMonitor == NULL)
            UserAttachMonitor((HDEV)gpmdev->dev[i].ppdev);
    }

    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
        pMonitor->IsPrimary = (pMonitor->hDev == (HDEV)gpmdev->dev[0].ppdev);

    for (i = 0; i < gpmdev->cDev; i++)
        UserUpdateMonitorSize((HDEV)gpmdev->dev[i].ppdev);
}

/* UserGetMonitorOrigin
 *
 * Returns the position on the desktop of the monitor attached to a device
 */
BOOL
NTAPI
UserGetMonitorOrigin(IN HDEV hDev, OUT PPOINTL pptlOrigin)
{
    PMONITOR pMonitor;

    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
    {
        if (pMonitor->hDev == hDev)
        {
            pptlOrigin->x = pMonitor->rcMonitor.left;
            pptlOrigin->y = pMonitor->rcMonitor.top;
            return TRUE;
        }
    }

    return FALSE;
}

/* UserUpdateMonitorSize
 *
 * Reset size of the monitor using atached device
 *
 * Arguments
 *
 *   PMONITOR
 *      pGdiDevice  Pointer to the PDEVOBJ, which size has changed
 *
 * Return value
 *   Returns a NTSTATUS
 */
NTSTATUS NTAPI
UserUpdateMonitorSize(IN HDEV hDev)
{
    PMONITOR pMonitor;
    SIZEL DeviceSize;
    RECTL rcDisplay;

    /* Find monitor attached to given device */
    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
    {
        if (pMonitor->hDev == hDev)
            break;
    }

    if (pMonitor == NULL)
    {
        /* No monitor has been found */
        return STATUS_INVALID_PARAMETER;
    }

    /* The monitor shows its display where the desktop has placed it */
    if (!gpmdev || !MDEVOBJ_bGetDisplayRect(gpmdev, (PPDEVOBJ)hDev, &rcDisplay))
    {
        /* Not part of the desktop yet: the display at the origin */
        PDEVOBJ_sizl((PPDEVOBJ)hDev, &DeviceSize);
        rcDisplay.left = rcDisplay.top = 0;
        rcDisplay.right = DeviceSize.cx;
        rcDisplay.bottom = DeviceSize.cy;
    }
    else
    {
        /* The desktop surface starts at ptlOrigin of the screen */
        RECTL_vOffsetRect(&rcDisplay, gpmdev->ptlOrigin.x, gpmdev->ptlOrigin.y);
    }

    /* Update monitor size */
    pMonitor->rcMonitor = rcDisplay;
    pMonitor->rcWork = pMonitor->rcMonitor;

    /* Destroy monitor region... */
    if (pMonitor->hrgnMonitor)
    {
        GreSetObjectOwner(pMonitor->hrgnMonitor, GDI_OBJ_HMGR_POWNED);
        GreDeleteObject(pMonitor->hrgnMonitor);
    }

    /* ...and create new one */
    pMonitor->hrgnMonitor = NtGdiCreateRectRgn(
        pMonitor->rcMonitor.left,
        pMonitor->rcMonitor.top,
        pMonitor->rcMonitor.right,
        pMonitor->rcMonitor.bottom);
    if (pMonitor->hrgnMonitor)
        IntGdiSetRegionOwner(pMonitor->hrgnMonitor, GDI_OBJ_HMGR_PUBLIC);

    /* The screen is all monitors */
    UserGetVirtualScreen((PRECTL)&gpsi->rcScreenReal, NULL);

    return STATUS_SUCCESS;
}

/* UserGetVirtualScreen
 *
 * Returns the number of monitors and the rectangle that bounds them all,
 * and whether they all have the same color format
 */
ULONG
NTAPI
UserGetVirtualScreen(OUT PRECTL prcl, OUT PBOOL pbSameFormat)
{
    PMONITOR pMonitor;
    ULONG cMonitors = 0, cBitsPixel = 0;
    BOOL bSameFormat = TRUE;

    RECTL_vSetEmptyRect(prcl);
    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
    {
        PPDEVOBJ ppdev = (PPDEVOBJ)pMonitor->hDev;

        if (cMonitors == 0)
        {
            *prcl = pMonitor->rcMonitor;
            cBitsPixel = ppdev->gdiinfo.cBitsPixel;
        }
        else
        {
            RECTL_bUnionRect(prcl, prcl, &pMonitor->rcMonitor);
            if (ppdev->gdiinfo.cBitsPixel != cBitsPixel)
                bSameFormat = FALSE;
        }
        cMonitors++;
    }

    if (pbSameFormat)
        *pbSameFormat = bSameFormat;
    return cMonitors;
}

/* UserClipPointToMonitors
 *
 * Moves a point that is in no monitor to the nearest point of the nearest
 * monitor. The union of monitors of different sizes is not a rectangle.
 */
VOID
NTAPI
UserClipPointToMonitors(IN OUT PLONG px, IN OUT PLONG py)
{
    PMONITOR pMonitor, pNearest = NULL;
    ULONGLONG ullDistance, ullNearest = MAXULONGLONG;
    LONG cx, cy;

    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
    {
        if (*px >= pMonitor->rcMonitor.left && *px < pMonitor->rcMonitor.right &&
            *py >= pMonitor->rcMonitor.top && *py < pMonitor->rcMonitor.bottom)
        {
            return;
        }

        cx = (*px < pMonitor->rcMonitor.left) ? pMonitor->rcMonitor.left - *px :
             (*px >= pMonitor->rcMonitor.right) ? *px - pMonitor->rcMonitor.right + 1 : 0;
        cy = (*py < pMonitor->rcMonitor.top) ? pMonitor->rcMonitor.top - *py :
             (*py >= pMonitor->rcMonitor.bottom) ? *py - pMonitor->rcMonitor.bottom + 1 : 0;
        ullDistance = (ULONGLONG)cx * cx + (ULONGLONG)cy * cy;
        if (ullDistance < ullNearest)
        {
            ullNearest = ullDistance;
            pNearest = pMonitor;
        }
    }

    if (pNearest)
    {
        *px = max(pNearest->rcMonitor.left, min(*px, pNearest->rcMonitor.right - 1));
        *py = max(pNearest->rcMonitor.top, min(*py, pNearest->rcMonitor.bottom - 1));
    }
}

/* UserSnapshotMonitorRects
 *
 * Remembers where the monitors are, before a display change moves or
 * removes them (Windows: SnapshotMonitorRects). Free the snapshot with
 * UserNormalizeWindowsToMonitors.
 */
PMONITORRECTS
NTAPI
UserSnapshotMonitorRects(VOID)
{
    PMONITOR pMonitor;
    PMONITORRECTS pmr;
    ULONG cMonitors = 0;

    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
        cMonitors++;

    pmr = ExAllocatePoolWithTag(PagedPool,
                                FIELD_OFFSET(MONITORRECTS, amr[cMonitors]),
                                USERTAG_MONITORRECTS);
    if (!pmr)
        return NULL;

    pmr->cMonitors = 0;
    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
    {
        pmr->amr[pmr->cMonitors].hMonitor = UserHMGetHandle(pMonitor);
        pmr->amr[pmr->cMonitors].rcMonitor = pMonitor->rcMonitor;
        pmr->cMonitors++;
    }

    return pmr;
}

static
PMONITOR
UserpFindMonitor(
    _In_ HMONITOR hMonitor)
{
    PMONITOR pMonitor;

    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
    {
        if (UserHMGetHandle(pMonitor) == hMonitor)
            break;
    }

    return pMonitor;
}

/* UserNormalizeWindowsToMonitors
 *
 * After a display change, moves the top-level windows whose monitor moved,
 * changed its size or went away, as Windows does (xxxDesktopRecalc,
 * NormalizeRect): a window keeps its place relative to its monitor, or goes
 * to the primary monitor when its monitor left the desktop, and is kept in
 * the work area of that monitor. Windows on monitors that did not change
 * stay where they are, even when they lie across several monitors.
 */
VOID
NTAPI
UserNormalizeWindowsToMonitors(
    _In_opt_ _Post_invalid_ PMONITORRECTS pmr)
{
    PWND pwndDesktop, pwnd;
    PMONITOR pMonitor;
    HWND *phwnd, *phwndList;
    RECT rcWnd, rcOld, rcWork, rcInter;
    LONGLONG llArea, llBest;
    ULONG i, iBest;
    LONG dx, dy;

    if (!pmr)
        return;

    pwndDesktop = UserGetDesktopWindow();
    phwndList = pwndDesktop ? IntWinListChildren(pwndDesktop) : NULL;
    if (!phwndList)
        goto Cleanup;

    for (phwnd = phwndList; *phwnd; phwnd++)
    {
        pwnd = UserGetWindowObject(*phwnd);
        if (!pwnd || !(pwnd->style & WS_VISIBLE) || (pwnd->style & WS_MINIMIZE))
            continue;

        /* The monitor the window was on: where most of it was */
        rcWnd = pwnd->rcWindow;
        iBest = MAXULONG;
        llBest = 0;
        for (i = 0; i < pmr->cMonitors; i++)
        {
            if (!RECTL_bIntersectRect(&rcInter, &rcWnd, &pmr->amr[i].rcMonitor))
                continue;
            llArea = (LONGLONG)(rcInter.right - rcInter.left) * (rcInter.bottom - rcInter.top);
            if (llArea > llBest)
            {
                llBest = llArea;
                iBest = i;
            }
        }
        if (iBest == MAXULONG)
            continue;

        rcOld = pmr->amr[iBest].rcMonitor;
        pMonitor = UserpFindMonitor(pmr->amr[iBest].hMonitor);
        if (pMonitor && RtlEqualMemory(&pMonitor->rcMonitor, &rcOld, sizeof(RECT)))
            continue;

        /* A monitor that left the desktop hands its windows to the primary one */
        if (!pMonitor)
            pMonitor = UserGetPrimaryMonitor();
        if (!pMonitor)
            break;

        /* Same place relative to the monitor, and inside its work area */
        RECTL_vOffsetRect(&rcWnd, pMonitor->rcMonitor.left - rcOld.left, pMonitor->rcMonitor.top - rcOld.top);
        rcWork = pMonitor->rcWork;
        dx = (rcWnd.right > rcWork.right) ? rcWork.right - rcWnd.right : 0;
        dy = (rcWnd.bottom > rcWork.bottom) ? rcWork.bottom - rcWnd.bottom : 0;
        RECTL_vOffsetRect(&rcWnd, dx, dy);
        dx = (rcWnd.left < rcWork.left) ? rcWork.left - rcWnd.left : 0;
        dy = (rcWnd.top < rcWork.top) ? rcWork.top - rcWnd.top : 0;
        RECTL_vOffsetRect(&rcWnd, dx, dy);

        if (rcWnd.left == pwnd->rcWindow.left && rcWnd.top == pwnd->rcWindow.top)
            continue;

        TRACE("Window %p moves from (%ld,%ld) to (%ld,%ld)\n", *phwnd,
              pwnd->rcWindow.left, pwnd->rcWindow.top, rcWnd.left, rcWnd.top);

        /* The thread of the window moves it, as Windows posts the recalc to it */
        if (pwnd->head.pti == PsGetCurrentThreadWin32Thread())
        {
            USER_REFERENCE_ENTRY Ref;

            UserRefObjectCo(pwnd, &Ref);
            co_WinPosSetWindowPos(pwnd, NULL, rcWnd.left, rcWnd.top, 0, 0,
                                  SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            UserDerefObjectCo(pwnd);
        }
        else
        {
            co_WinPosSetWindowPos(pwnd, NULL, rcWnd.left, rcWnd.top, 0, 0,
                                  SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
    }

    ExFreePoolWithTag(phwndList, USERTAG_WINDOWLIST);

Cleanup:
    ExFreePoolWithTag(pmr, USERTAG_MONITORRECTS);
}

/* IntGetMonitorsFromRect
 *
 * Returns a list of monitor handles/rectangles. The rectangles in the list are
 * the areas of intersection with the monitors.
 *
 * Arguments
 *
 *   pRect
 *      Rectangle in desktop coordinates. If this is NULL all monitors are
 *      returned and the rect list is filled with the sizes of the monitors.
 *
 *   phMonitorList
 *      Pointer to an array of HMONITOR which is filled with monitor handles.
 *      Can be NULL
 *
 *   prcMonitorList
 *      Pointer to an array of RECT which is filled with intersection rects in
 *      desktop coordinates.
 *      Can be NULL, will be ignored if no intersecting monitor is found and
 *      flags is MONITOR_DEFAULTTONEAREST
 *
 *   dwListSize
 *      Size of the phMonitorList and prcMonitorList arguments. If this is zero
 *      phMonitorList and prcMonitorList are ignored.
 *
 *   dwFlags
 *      Either 0 or MONITOR_DEFAULTTONEAREST (ignored if rect is NULL)
 *
 * Returns
 *   The number of monitors which intersect the specified region.
 */
static
UINT
IntGetMonitorsFromRect(OPTIONAL IN LPCRECTL pRect,
                       OPTIONAL OUT HMONITOR *phMonitorList,
                       OPTIONAL OUT PRECTL prcMonitorList,
                       OPTIONAL IN DWORD dwListSize,
                       OPTIONAL IN DWORD dwFlags)
{
    PMONITOR pMonitor, pNearestMonitor = NULL, pPrimaryMonitor = NULL;
    UINT cMonitors = 0;
    ULONG iNearestDistance = 0xffffffff;

    /* Find monitors which intersects the rectangle */
    for (pMonitor = gMonitorList; pMonitor != NULL; pMonitor = pMonitor->pMonitorNext)
    {
        RECTL MonitorRect, IntersectionRect;

        MonitorRect = pMonitor->rcMonitor;

        TRACE("MonitorRect: left = %d, top = %d, right = %d, bottom = %d\n",
               MonitorRect.left, MonitorRect.top, MonitorRect.right, MonitorRect.bottom);

        /* Save primary monitor for later usage */
        if (dwFlags == MONITOR_DEFAULTTOPRIMARY && pMonitor->IsPrimary)
            pPrimaryMonitor = pMonitor;

        /* Check if a rect is given */
        if (pRect == NULL)
        {
            /* No rect given, so use the full monitor rect */
            IntersectionRect = MonitorRect;
        }
        /* We have a rect, calculate intersection */
        else if (!RECTL_bIntersectRect(&IntersectionRect, &MonitorRect, pRect))
        {
            /* Rects did not intersect */
            if (dwFlags == MONITOR_DEFAULTTONEAREST)
            {
                ULONG cx, cy, iDistance;

                /* Get x and y distance */
                cx = min(abs(MonitorRect.left - pRect->right),
                         abs(pRect->left - MonitorRect.right));
                cy = min(abs(MonitorRect.top - pRect->bottom),
                         abs(pRect->top - MonitorRect.bottom));

                /* Calculate distance square */
                iDistance = cx * cx + cy * cy;

                /* Check if this is the new nearest monitor */
                if (iDistance < iNearestDistance)
                {
                    iNearestDistance = iDistance;
                    pNearestMonitor = pMonitor;
                }
            }

            continue;
        }

        /* Check if there's space in the buffer */
        if (cMonitors < dwListSize)
        {
            /* Save monitor data */
            if (phMonitorList != NULL)
                phMonitorList[cMonitors] = UserHMGetHandle(pMonitor);
            if (prcMonitorList != NULL)
                prcMonitorList[cMonitors] = IntersectionRect;
        }

        /* Increase count of found monitors */
        cMonitors++;
    }

    /* Nothing has been found? */
    if (cMonitors == 0)
    {
        /* Check if we shall default to the nearest monitor */
        if (dwFlags == MONITOR_DEFAULTTONEAREST && pNearestMonitor)
        {
            if (phMonitorList && dwListSize > 0)
                phMonitorList[cMonitors] = UserHMGetHandle(pNearestMonitor);
            cMonitors++;
        }
        /* Check if we shall default to the primary monitor */
        else if (dwFlags == MONITOR_DEFAULTTOPRIMARY && pPrimaryMonitor)
        {
            if (phMonitorList != NULL && dwListSize > 0)
                phMonitorList[cMonitors] = UserHMGetHandle(pPrimaryMonitor);
            cMonitors++;
        }
    }

    return cMonitors;
}

HMONITOR FASTCALL
IntGetMonitorFromRect(
    _In_ LPCRECTL pRect,
    _In_ DWORD dwFlags)
{
    ULONG cMonitors, LargestArea = 0, i;
    PRECTL prcMonitorList = NULL;
    HMONITOR *phMonitorList = NULL;
    HMONITOR hMonitor = NULL;

    /* Find intersecting monitors */
    cMonitors = IntGetMonitorsFromRect(pRect, &hMonitor, NULL, 1, dwFlags);
    if (cMonitors <= 1)
    {
        /* No or one monitor found. Just return handle. */
        goto cleanup;
    }

    /* There is more than one monitor. Find monitor with largest intersection.
       Temporary reset hMonitor */
    hMonitor = NULL;

    /* Allocate helper buffers */
    phMonitorList = ExAllocatePoolWithTag(PagedPool,
                                          sizeof(HMONITOR) * cMonitors,
                                          USERTAG_MONITORRECTS);
    if (phMonitorList == NULL)
    {
        EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
        goto cleanup;
    }

    prcMonitorList = ExAllocatePoolWithTag(PagedPool,
                                           sizeof(RECT) * cMonitors,
                                           USERTAG_MONITORRECTS);
    if (prcMonitorList == NULL)
    {
        EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
        goto cleanup;
    }

    /* Get intersecting monitors again but now with rectangle list */
    cMonitors = IntGetMonitorsFromRect(pRect, phMonitorList, prcMonitorList, cMonitors, 0);

    /* Find largest intersection */
    for (i = 0; i < cMonitors; i++)
    {
        ULONG Area = (prcMonitorList[i].right - prcMonitorList[i].left) *
                     (prcMonitorList[i].bottom - prcMonitorList[i].top);
        if (Area >= LargestArea)
        {
            hMonitor = phMonitorList[i];
            LargestArea = Area;
        }
    }

cleanup:
    if (phMonitorList)
        ExFreePoolWithTag(phMonitorList, USERTAG_MONITORRECTS);
    if (prcMonitorList)
        ExFreePoolWithTag(prcMonitorList, USERTAG_MONITORRECTS);
    return hMonitor;
}

PMONITOR NTAPI
UserMonitorFromRect(
    PRECTL pRect,
    DWORD dwFlags)
{
    HMONITOR hMonitor;

    /* Check if flags are valid */
    if (dwFlags != MONITOR_DEFAULTTONULL &&
        dwFlags != MONITOR_DEFAULTTOPRIMARY &&
        dwFlags != MONITOR_DEFAULTTONEAREST)
    {
        EngSetLastError(ERROR_INVALID_FLAGS);
        return NULL;
    }

    hMonitor = IntGetMonitorFromRect(pRect, dwFlags);
    return UserGetMonitorObject(hMonitor);
}

PMONITOR
FASTCALL
UserMonitorFromPoint(
    IN POINT pt,
    IN DWORD dwFlags)
{
    RECTL rc;
    HMONITOR hMonitor = NULL;

    /* Check if flags are valid */
    if (dwFlags != MONITOR_DEFAULTTONULL &&
        dwFlags != MONITOR_DEFAULTTOPRIMARY &&
        dwFlags != MONITOR_DEFAULTTONEAREST)
    {
        EngSetLastError(ERROR_INVALID_FLAGS);
        return NULL;
    }

    /* Fill rect (bottom-right exclusive) */
    rc.left = pt.x;
    rc.right = pt.x + 1;
    rc.top = pt.y;
    rc.bottom = pt.y + 1;

    /* Find intersecting monitor */
    IntGetMonitorsFromRect(&rc, &hMonitor, NULL, 1, dwFlags);

    return UserGetMonitorObject(hMonitor);
}

/* PUBLIC FUNCTIONS ***********************************************************/

/* NtUserEnumDisplayMonitors
 *
 * Enumerates display monitors which intersect the given HDC/cliprect
 *
 * Arguments
 *
 *   hdc
 *      Handle to a DC for which to enum intersecting monitors. If this is NULL
 *      it returns all monitors which are part of the current virtual screen.
 *
 *   pUnsafeRect
 *      Clipping rectangle with coordinate system origin at the DCs origin if the
 *      given HDC is not NULL or in virtual screen coordinated if it is NULL.
 *      Can be NULL
 *
 *   phUnsafeMonitorList
 *      Pointer to an array of HMONITOR which is filled with monitor handles.
 *      Can be NULL
 *
 *   prcUnsafeMonitorList
 *      Pointer to an array of RECT which is filled with intersection rectangles.
 *      Can be NULL
 *
 *   dwListSize
 *      Size of the hMonitorList and monitorRectList arguments. If this is zero
 *      hMonitorList and monitorRectList are ignored.
 *
 * Returns
 *   The number of monitors which intersect the specified region or -1 on failure.
 */
INT
APIENTRY
NtUserEnumDisplayMonitors(
    OPTIONAL IN HDC hdc,
    OPTIONAL IN LPCRECTL pUnsafeRect,
    OPTIONAL OUT HMONITOR *phUnsafeMonitorList,
    OPTIONAL OUT PRECTL prcUnsafeMonitorList,
    OPTIONAL IN DWORD dwListSize)
{
    UINT cMonitors, i;
    INT iRet = -1;
    HMONITOR *phMonitorList = NULL;
    PRECTL prcMonitorList = NULL;
    RECTL rc, *pRect;
    RECTL DcRect = {0};
    NTSTATUS Status;

    /* Get rectangle */
    if (pUnsafeRect != NULL)
    {
        Status = MmCopyFromCaller(&rc, pUnsafeRect, sizeof(RECT));
        if (!NT_SUCCESS(Status))
        {
            TRACE("MmCopyFromCaller() failed!\n");
            SetLastNtError(Status);
            return -1;
        }
    }

    if (hdc != NULL)
    {
        PDC pDc;
        INT iRgnType;

        /* Get visible region bounding rect */
        pDc = DC_LockDc(hdc);
        if (pDc == NULL)
        {
            TRACE("DC_LockDc() failed!\n");
            /* FIXME: setlasterror? */
            return -1;
        }
        iRgnType = REGION_GetRgnBox(pDc->prgnVis, &DcRect);
        DC_UnlockDc(pDc);

        if (iRgnType == 0)
        {
            TRACE("NtGdiGetRgnBox() failed!\n");
            return -1;
        }
        if (iRgnType == NULLREGION)
            return 0;
        if (iRgnType == COMPLEXREGION)
        {
            /* TODO: Warning */
        }

        /* If hdc and pRect are given the area of interest is pRect with
           coordinate origin at the DC position */
        if (pUnsafeRect != NULL)
        {
            rc.left += DcRect.left;
            rc.right += DcRect.left;
            rc.top += DcRect.top;
            rc.bottom += DcRect.top;
        }
        /* If hdc is given and pRect is not the area of interest is the
           bounding rect of hdc */
        else
        {
            rc = DcRect;
        }
    }

    if (hdc == NULL && pUnsafeRect == NULL)
        pRect = NULL;
    else
        pRect = &rc;

    UserEnterShared();

    /* Find intersecting monitors */
    cMonitors = IntGetMonitorsFromRect(pRect, NULL, NULL, 0, MONITOR_DEFAULTTONULL);
    if (cMonitors == 0 || dwListSize == 0 ||
        (phUnsafeMonitorList == NULL && prcUnsafeMonitorList == NULL))
    {
        /* Simple case - just return monitors count */
        TRACE("cMonitors = %u\n", cMonitors);
        iRet = cMonitors;
        goto cleanup;
    }

    /* Only the entries of monitors are written. This also limits the size of the buffers. */
    dwListSize = min(dwListSize, cMonitors);

    /* Allocate safe buffers */
    if (phUnsafeMonitorList != NULL)
    {
        phMonitorList = ExAllocatePoolWithTag(PagedPool, sizeof (HMONITOR) * dwListSize, USERTAG_MONITORRECTS);
        if (phMonitorList == NULL)
        {
            EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
            goto cleanup;
        }
    }
    if (prcUnsafeMonitorList != NULL)
    {
        prcMonitorList = ExAllocatePoolWithTag(PagedPool, sizeof(RECT) * dwListSize,USERTAG_MONITORRECTS);
        if (prcMonitorList == NULL)
        {
            EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
            goto cleanup;
        }
    }

    /* Get intersecting monitors */
    cMonitors = IntGetMonitorsFromRect(pRect, phMonitorList, prcMonitorList,
                                       dwListSize, MONITOR_DEFAULTTONULL);

    if (hdc != NULL && pRect != NULL && prcMonitorList != NULL)
    {
        for (i = 0; i < min(cMonitors, dwListSize); i++)
        {
            _Analysis_assume_(i < dwListSize);
            prcMonitorList[i].left -= DcRect.left;
            prcMonitorList[i].right -= DcRect.left;
            prcMonitorList[i].top -= DcRect.top;
            prcMonitorList[i].bottom -= DcRect.top;
        }
    }

    /* Output result */
    if (phUnsafeMonitorList != NULL)
    {
        Status = MmCopyToCaller(phUnsafeMonitorList, phMonitorList, sizeof(HMONITOR) * dwListSize);
        if (!NT_SUCCESS(Status))
        {
            SetLastNtError(Status);
            goto cleanup;
        }
    }
    if (prcUnsafeMonitorList != NULL)
    {
        Status = MmCopyToCaller(prcUnsafeMonitorList, prcMonitorList, sizeof(RECT) * dwListSize);
        if (!NT_SUCCESS(Status))
        {
            SetLastNtError(Status);
            goto cleanup;
        }
    }

    /* Return monitors count on success */
    iRet = cMonitors;

cleanup:
    if (phMonitorList)
        ExFreePoolWithTag(phMonitorList, USERTAG_MONITORRECTS);
    if (prcMonitorList)
        ExFreePoolWithTag(prcMonitorList, USERTAG_MONITORRECTS);

    UserLeave();
    return iRet;
}

/* NtUserGetMonitorInfo
 *
 * Retrieves information about a given monitor
 *
 * Arguments
 *
 *   hMonitor
 *      Handle to a monitor for which to get information
 *
 *   pMonitorInfoUnsafe
 *      Pointer to a MONITORINFO struct which is filled with the information.
 *      The cbSize member must be set to sizeof(MONITORINFO) or
 *      sizeof(MONITORINFOEX). Even if set to sizeof(MONITORINFOEX) only parts
 *      from MONITORINFO will be filled.
 *
 *   pDevice
 *      Pointer to a UNICODE_STRING which will receive the device's name. The
 *      length should be CCHDEVICENAME
 *      Can be NULL
 *
 * Return value
 *   TRUE on success; FALSE on failure (calls SetLastNtError())
 *
 */
BOOL
APIENTRY
NtUserGetMonitorInfo(
    IN HMONITOR hMonitor,
    OUT LPMONITORINFO pMonitorInfoUnsafe)
{
    PMONITOR pMonitor;
    MONITORINFOEXW MonitorInfo;
    NTSTATUS Status;
    BOOL bRet = FALSE;
    PWCHAR pwstrDeviceName;

    TRACE("Enter NtUserGetMonitorInfo\n");
    UserEnterShared();

    /* Get monitor object */
    pMonitor = UserGetMonitorObject(hMonitor);
    if (!pMonitor)
    {
        TRACE("Couldnt find monitor %p\n", hMonitor);
        goto cleanup;
    }

    /* Check if pMonitorInfoUnsafe is valid */
    if(pMonitorInfoUnsafe == NULL)
    {
        SetLastNtError(STATUS_INVALID_PARAMETER);
        goto cleanup;
    }

    pwstrDeviceName = ((PPDEVOBJ)(pMonitor->hDev))->pGraphicsDevice->szWinDeviceName;

    /* Get size of pMonitorInfoUnsafe */
    Status = MmCopyFromCaller(&MonitorInfo.cbSize, &pMonitorInfoUnsafe->cbSize, sizeof(MonitorInfo.cbSize));
    if (!NT_SUCCESS(Status))
    {
        SetLastNtError(Status);
        goto cleanup;
    }

    /* Check if size of struct is valid */
    if (MonitorInfo.cbSize != sizeof(MONITORINFO) &&
        MonitorInfo.cbSize != sizeof(MONITORINFOEXW))
    {
        SetLastNtError(STATUS_INVALID_PARAMETER);
        goto cleanup;
    }

    /* Fill monitor info */
    MonitorInfo.rcMonitor = pMonitor->rcMonitor;
    MonitorInfo.rcWork = pMonitor->rcWork;
    MonitorInfo.dwFlags = 0;
    if (pMonitor->IsPrimary)
        MonitorInfo.dwFlags |= MONITORINFOF_PRIMARY;

    /* Fill device name */
    if (MonitorInfo.cbSize == sizeof(MONITORINFOEXW))
    {
        RtlStringCbCopyNExW(MonitorInfo.szDevice,
                          sizeof(MonitorInfo.szDevice),
                          pwstrDeviceName,
                          (wcslen(pwstrDeviceName)+1) * sizeof(WCHAR),
                          NULL, NULL, STRSAFE_FILL_BEHIND_NULL);
    }

    /* Output data */
    Status = MmCopyToCaller(pMonitorInfoUnsafe, &MonitorInfo, MonitorInfo.cbSize);
    if (!NT_SUCCESS(Status))
    {
        TRACE("GetMonitorInfo: MmCopyToCaller failed\n");
        SetLastNtError(Status);
        goto cleanup;
    }

    TRACE("GetMonitorInfo: success\n");
    bRet = TRUE;

cleanup:
    TRACE("Leave NtUserGetMonitorInfo, ret=%i\n", bRet);
    UserLeave();
    return bRet;
}

/* NtUserMonitorFromPoint
 *
 * Returns a handle to the monitor containing the given point.
 *
 * Arguments
 *
 *   pt
 *     Point for which to find monitor
 *
 *   dwFlags
 *     Specifies the behaviour if the point isn't on any of the monitors.
 *
 * Return value
 *   If the point is found a handle to the monitor is returned; if not the
 *   return value depends on dwFlags
 */
HMONITOR
APIENTRY
NtUserMonitorFromPoint(
    _In_ POINT pt,
    _In_ DWORD dwFlags)
{
    RECTL rc;
    HMONITOR hMonitor = NULL;

    /* Check if flags are valid */
    if (dwFlags != MONITOR_DEFAULTTONULL &&
        dwFlags != MONITOR_DEFAULTTOPRIMARY &&
        dwFlags != MONITOR_DEFAULTTONEAREST)
    {
        EngSetLastError(ERROR_INVALID_FLAGS);
        return NULL;
    }

    /* Fill rect (bottom-right exclusive) */
    rc.left = pt.x;
    rc.right = pt.x + 1;
    rc.top = pt.y;
    rc.bottom = pt.y + 1;

    UserEnterShared();

    /* Find intersecting monitor */
    IntGetMonitorsFromRect(&rc, &hMonitor, NULL, 1, dwFlags);

    UserLeave();
    return hMonitor;
}

/* NtUserMonitorFromRect
 *
 * Returns a handle to the monitor having the largest intersection with a
 * given rectangle
 *
 * Arguments
 *
 *   pRectUnsafe
 *     Pointer to a RECT for which to find monitor
 *
 *   dwFlags
 *     Specifies the behaviour if no monitor intersects the given rect
 *
 * Return value
 *   If a monitor intersects the rect a handle to it is returned; if not the
 *   return value depends on dwFlags
 */
HMONITOR
APIENTRY
NtUserMonitorFromRect(
    _In_ LPCRECTL pRectUnsafe,
    _In_ DWORD dwFlags)
{
    RECTL Rect;
    NTSTATUS Status;
    HMONITOR hMonitor;

    /* Check if flags are valid */
    if (dwFlags != MONITOR_DEFAULTTONULL &&
        dwFlags != MONITOR_DEFAULTTOPRIMARY &&
        dwFlags != MONITOR_DEFAULTTONEAREST)
    {
        EngSetLastError(ERROR_INVALID_FLAGS);
        return NULL;
    }

    /* Copy rectangle to safe buffer */
    Status = MmCopyFromCaller(&Rect, pRectUnsafe, sizeof (RECT));
    if (!NT_SUCCESS(Status))
    {
        SetLastNtError(Status);
        return NULL;
    }

    if (RECTL_bIsEmptyRect(&Rect))
    {
        Rect.right = Rect.left + 1;
        Rect.bottom = Rect.top + 1;
    }

    UserEnterShared();
    hMonitor = IntGetMonitorFromRect(&Rect, dwFlags);
    UserLeave();

    return hMonitor;
}


HMONITOR
APIENTRY
NtUserMonitorFromWindow(
    _In_ HWND hWnd,
    _In_ DWORD dwFlags)
{
    PWND pWnd;
    HMONITOR hMonitor = NULL;
    RECTL Rect = {0, 0, 0, 0};

    TRACE("Enter NtUserMonitorFromWindow\n");

    /* Check if flags are valid */
    if (dwFlags != MONITOR_DEFAULTTONULL &&
        dwFlags != MONITOR_DEFAULTTOPRIMARY &&
        dwFlags != MONITOR_DEFAULTTONEAREST)
    {
        EngSetLastError(ERROR_INVALID_FLAGS);
        return NULL;
    }

    UserEnterShared();

    if (hWnd)
    {
        /* Get window object */
        pWnd = UserGetWindowObject(hWnd);
        if (pWnd)
        {
            Rect = ((pWnd->style & WS_MINIMIZE) ? pWnd->InternalPos.NormalRect : pWnd->rcWindow);
            if (RECTL_bIsEmptyRect(&Rect))
            {
                Rect.right = Rect.left + 1;
                Rect.bottom = Rect.top + 1;
            }
        }
    }

    hMonitor = IntGetMonitorFromRect(&Rect, dwFlags);

    UserLeave();

    TRACE("Leave NtUserMonitorFromWindow, ret=%p\n", hMonitor);
    return hMonitor;
}
