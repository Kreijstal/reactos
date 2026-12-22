/*
 * PROJECT:         ReactOS win32 kernel mode subsystem
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            win32ss/gdi/ntgdi/wingl.c
 * PURPOSE:         WinGL API
 * PROGRAMMER:
 */

#include <win32k.h>

#define NDEBUG
#include <debug.h>

/*
 * Locks, as Windows takes them (win32kfull NtGdiSetPixelFormat,
 * NtGdiSwapBuffers, XDCOBJ::ipfdDevMaxGet, GreDescribePixelFormat): for
 * SetPixelFormat and SwapBuffers the user lock, then the device lock, held
 * across the driver call. DrvSetPixelFormat creates the window's WNDOBJ
 * with EngCreateWnd, which needs the user lock; everything that takes both
 * takes the user lock first. DescribePixelFormat only takes the device
 * lock. Windows locks the DC before the user lock; here no GDI object may
 * be locked when the user lock is taken, so the DC comes after it and is
 * unlocked before the driver call (EngCreateWnd takes the user lock again).
 * On a desktop of several displays the display's own device lock is taken
 * inside the desktop's.
 */

/* The PDEV whose driver answers the pixel format calls of a DC, under the
 * DC's device lock: on a desktop of several displays, the display its
 * window is on (Windows: hdevFindDeviceHdev), NULL if it is on several. */
static
PPDEVOBJ
IntGlGetDevice(
    _In_ PDC pdc,
    _In_opt_ PEWNDOBJ pwo)
{
    PPDEVOBJ ppdev = pdc->ppdev;
    RECTL rclWindow;

    if (!(ppdev->flFlags & PDEV_META_DEVICE))
        return ppdev;

    rclWindow = pdc->erclWindow;
    RECTL_vOffsetRect(&rclWindow, -ppdev->ptlOrigin.x, -ppdev->ptlOrigin.y);
    return MultiFindDisplay(ppdev, &rclWindow,
                            (pwo && pwo->psoOwner) ? (PPDEVOBJ)pwo->psoOwner->hdev : NULL);
}

/* The device lock of pdc. A display DC from before a mode change gets the
 * current surface first. */
static
VOID
IntGlLockDevice(
    _In_ PDC pdc)
{
    EngAcquireSemaphore(pdc->ppdev->hsemDevLock);
    if (pdc->dctype == DCTYPE_DIRECT && pdc->dclevel.pSurface != pdc->ppdev->pSurface)
        DC_vUpdateDC(pdc);
}

/* The surface the driver gets: the display's own for a DC on the desktop */
static
SURFOBJ *
IntGlSurface(
    _In_ PDC pdc,
    _In_ PPDEVOBJ ppdevDriver)
{
    if (ppdevDriver != pdc->ppdev && pdc->dclevel.pSurface == pdc->ppdev->pSurface)
        return ppdevDriver->pSurface ? &ppdevDriver->pSurface->SurfObj : NULL;
    return pdc->dclevel.pSurface ? &pdc->dclevel.pSurface->SurfObj : NULL;
}

/* The number of pixel formats of the driver, kept in the DC. Under the
 * DC's device lock. */
static
INT
IntGetipfdDevMax(
    _In_ PDC pdc,
    _In_opt_ PEWNDOBJ pwo)
{
    PPDEVOBJ ppdev;
    INT Ret = 0;

    if (pdc->ipfdDevMax)
        return pdc->ipfdDevMax;

    ppdev = IntGlGetDevice(pdc, pwo);
    if (!ppdev)
        return 0;

    if (ppdev != pdc->ppdev)
        EngAcquireSemaphore(ppdev->hsemDevLock);
    if (ppdev->DriverFunctions.DescribePixelFormat && !(ppdev->flFlags & PDEV_DISABLED))
        Ret = ppdev->DriverFunctions.DescribePixelFormat(ppdev->dhpdev, 1, 0, NULL);
    if (ppdev != pdc->ppdev)
        EngReleaseSemaphore(ppdev->hsemDevLock);

    if (Ret > 0)
        pdc->ipfdDevMax = Ret;
    return max(Ret, 0);
}

_Success_(return != 0)
__kernel_entry
INT
APIENTRY
NtGdiDescribePixelFormat(
    _In_ HDC hdc,
    _In_ INT ipfd,
    _In_ UINT cjpfd,
    _Out_writes_bytes_(cjpfd) PPIXELFORMATDESCRIPTOR ppfd)
{
    PDC pdc;
    PPDEVOBJ ppdev;
    INT Ret = 0;
    PIXELFORMATDESCRIPTOR pfdSafe;

    if ((ppfd == NULL) && (cjpfd != 0)) return 0;

    pdc = DC_LockDc(hdc);
    if (!pdc)
    {
        EngSetLastError(ERROR_INVALID_HANDLE);
        return 0;
    }

    IntGlLockDevice(pdc);

    if (!IntGetipfdDevMax(pdc, NULL))
    {
        /* EngSetLastError ? */
        goto Exit;
    }

    if (!ppfd)
    {
        Ret = pdc->ipfdDevMax;
        goto Exit;
    }

    if ((ipfd < 1) || (ipfd > pdc->ipfdDevMax))
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        goto Exit;
    }

    ppdev = IntGlGetDevice(pdc, NULL);
    if (!ppdev)
        goto Exit;

    if (ppdev != pdc->ppdev)
        EngAcquireSemaphore(ppdev->hsemDevLock);
    if (ppdev->DriverFunctions.DescribePixelFormat && !(ppdev->flFlags & PDEV_DISABLED))
    {
        Ret = ppdev->DriverFunctions.DescribePixelFormat(
                                                    ppdev->dhpdev,
                                                    ipfd,
                                                    sizeof(pfdSafe),
                                                    &pfdSafe);
    }
    if (ppdev != pdc->ppdev)
        EngReleaseSemaphore(ppdev->hsemDevLock);

    if (Ret && cjpfd)
    {
        _SEH2_TRY
        {
            cjpfd = min(cjpfd, sizeof(PIXELFORMATDESCRIPTOR));
            ProbeForWrite(ppfd, cjpfd, 1);
            RtlCopyMemory(ppfd, &pfdSafe, cjpfd);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            SetLastNtError(_SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }

Exit:
    EngReleaseSemaphore(pdc->ppdev->hsemDevLock);
    DC_UnlockDc(pdc);
    return Ret;
}

/* The window of a display DC and the WNDOBJ that tracks it. Under the user
 * lock. FALSE if a display DC has no window. */
static
BOOL
IntGlGetWindow(
    _In_ PDC pdc,
    _Out_ HWND *phwnd,
    _Out_ PEWNDOBJ *ppwo)
{
    PWNDOBJ pwo = NULL;

    *phwnd = NULL;
    *ppwo = NULL;
    if (pdc->dctype != DCTYPE_DIRECT)
        return TRUE;

    *phwnd = UserGethWnd(pdc->BaseObject.hHmgr, &pwo);
    *ppwo = (PEWNDOBJ)pwo;
    return *phwnd != NULL;
}

BOOL
APIENTRY
NtGdiSetPixelFormat(
    _In_ HDC hdc,
    _In_ INT ipfd)
{
    PDC pdc;
    PPDEVOBJ ppdev, ppdevDriver = NULL;
    PSURFACE psurf = NULL;
    HWND hWnd;
    PEWNDOBJ pwo;
    BOOL Ret = FALSE;

    /* The driver creates the window's WNDOBJ (EngCreateWnd) */
    UserEnterExclusive();
    pdc = DC_LockDc(hdc);
    if (!pdc)
    {
        UserLeave();
        EngSetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    ppdev = pdc->ppdev;
    PDEVOBJ_vReference(ppdev);
    IntGlLockDevice(pdc);

    if (!pdc->dclevel.pSurface)
    {
        EngSetLastError(ERROR_INVALID_HANDLE);
        goto Unlock;
    }

    if (!IntGlGetWindow(pdc, &hWnd, &pwo))
    {
        EngSetLastError(ERROR_INVALID_WINDOW_STYLE);
        goto Unlock;
    }

    if (ipfd < 1 || ipfd > IntGetipfdDevMax(pdc, pwo))
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        goto Unlock;
    }

    /* A window has one pixel format, for good */
    if (pwo)
    {
        Ret = (pwo->PixelFormat == ipfd);
        if (!Ret)
            EngSetLastError(ERROR_INVALID_PIXEL_FORMAT);
        goto Unlock;
    }

    ppdevDriver = IntGlGetDevice(pdc, NULL);
    if (ppdevDriver)
    {
        SURFOBJ *pso = IntGlSurface(pdc, ppdevDriver);
        psurf = pso ? CONTAINING_RECORD(pso, SURFACE, SurfObj) : NULL;
        if (psurf)
            SURFACE_ShareLockByPointer(psurf);
    }

Unlock:
    DC_UnlockDc(pdc);

    if (psurf)
    {
        if (ppdevDriver != ppdev)
            EngAcquireSemaphore(ppdevDriver->hsemDevLock);
        if (ppdevDriver->DriverFunctions.SetPixelFormat &&
            ppdevDriver->DriverFunctions.SwapBuffers &&
            !(ppdevDriver->flFlags & PDEV_DISABLED))
        {
            Ret = ppdevDriver->DriverFunctions.SetPixelFormat(&psurf->SurfObj, ipfd, hWnd);
        }
        if (ppdevDriver != ppdev)
            EngReleaseSemaphore(ppdevDriver->hsemDevLock);
        SURFACE_ShareUnlockSurface(psurf);
    }

    EngReleaseSemaphore(ppdev->hsemDevLock);
    PDEVOBJ_vRelease(ppdev);
    UserLeave();
    return Ret;
}

BOOL
APIENTRY
NtGdiSwapBuffers(
    _In_ HDC hdc)
{
    PDC pdc;
    PPDEVOBJ ppdev, ppdevDriver = NULL;
    PSURFACE psurf = NULL;
    HWND hWnd;
    PEWNDOBJ pwo = NULL;
    BOOL Ret = FALSE;

    UserEnterExclusive();
    pdc = DC_LockDc(hdc);
    if (!pdc)
    {
        UserLeave();
        EngSetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    if (pdc->dctype == DCTYPE_MEMORY)
    {
        DC_UnlockDc(pdc);
        UserLeave();
        EngSetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    ppdev = pdc->ppdev;
    PDEVOBJ_vReference(ppdev);
    IntGlLockDevice(pdc);

    /* The driver tracks the window since SetPixelFormat */
    if (!pdc->dclevel.pSurface || !IntGlGetWindow(pdc, &hWnd, &pwo) || !pwo)
    {
        EngSetLastError(ERROR_INVALID_HANDLE);
        goto Unlock;
    }

    /* Nothing of the window is visible */
    if (RECTL_bIsEmptyRect(&pwo->rclClient))
    {
        Ret = TRUE;
        goto Unlock;
    }

    /* The driver draws on the surface on its own */
    pdc->dclevel.pSurface->SurfObj.iUniq++;

    ppdevDriver = IntGlGetDevice(pdc, pwo);
    if (ppdevDriver)
    {
        SURFOBJ *pso = IntGlSurface(pdc, ppdevDriver);
        psurf = pso ? CONTAINING_RECORD(pso, SURFACE, SurfObj) : NULL;
        if (psurf)
            SURFACE_ShareLockByPointer(psurf);
    }

Unlock:
    DC_UnlockDc(pdc);

    if (psurf)
    {
        if (ppdevDriver != ppdev)
            EngAcquireSemaphore(ppdevDriver->hsemDevLock);
        if (ppdevDriver->DriverFunctions.SwapBuffers && !(ppdevDriver->flFlags & PDEV_DISABLED))
            Ret = ppdevDriver->DriverFunctions.SwapBuffers(&psurf->SurfObj, (WNDOBJ *)pwo);
        if (ppdevDriver != ppdev)
            EngReleaseSemaphore(ppdevDriver->hsemDevLock);
        SURFACE_ShareUnlockSurface(psurf);
    }

    EngReleaseSemaphore(ppdev->hsemDevLock);
    PDEVOBJ_vRelease(ppdev);
    UserLeave();
    return Ret;
}

/* EOF */
