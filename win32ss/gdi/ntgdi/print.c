/*
 * PROJECT:         ReactOS win32 kernel mode subsystem
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            win32ss/gdi/ntgdi/print.c
 * PURPOSE:         Print functions
 * PROGRAMMER:
 */

#include <win32k.h>

#define NDEBUG
#include <debug.h>

INT
APIENTRY
NtGdiAbortDoc(HDC  hDC)
{
  UNIMPLEMENTED;
  return 0;
}

INT
APIENTRY
NtGdiEndDoc(HDC  hDC)
{
  UNIMPLEMENTED;
  return 0;
}

INT
APIENTRY
NtGdiEndPage(HDC  hDC)
{
  UNIMPLEMENTED;
  return 0;
}

INT
FASTCALL
IntGdiEscape(PDC    dc,
             INT    Escape,
             INT    InSize,
             LPCSTR InData,
             LPVOID OutData)
{
  if (Escape == QUERYESCSUPPORT)
    return FALSE;

  UNIMPLEMENTED;
  return SP_ERROR;
}

INT
APIENTRY
NtGdiEscape(HDC  hDC,
            INT  Escape,
            INT  InSize,
            LPCSTR  InData,
            LPVOID  OutData)
{
  PDC dc;
  INT ret;

  dc = DC_LockDc(hDC);
  if (dc == NULL)
  {
    EngSetLastError(ERROR_INVALID_HANDLE);
    return SP_ERROR;
  }

  /* TODO: FIXME: Don't pass umode buffer to an Int function */
  ret = IntGdiEscape(dc, Escape, InSize, InData, OutData);

  DC_UnlockDc( dc );
  return ret;
}

/* What GDI needs of the window of a DC on a desktop of several displays to
 * send its escapes where Windows does (see MultiFindDisplay) */
typedef struct _ESCAPE_WINDOW
{
   PPDEVOBJ ppdevTracking; /* Referenced: the display whose WNDOBJ tracks it */
   RECTL rclClient;        /* Desktop surface coordinates */
   BOOL bWindow;
} ESCAPE_WINDOW, *PESCAPE_WINDOW;

static INT
IntGdiExtEscape(
   HDC    hDC,
   IN OPTIONAL PWCHAR pDriver,
   IN INT nDriver,
   INT    Escape,
   INT    InSize,
   OPTIONAL LPSTR UnsafeInData,
   INT    OutSize,
   OPTIONAL LPSTR  UnsafeOutData,
   _In_opt_ PESCAPE_WINDOW pWindow);

/* The window of a DC and the display that tracks it. Under the user lock. */
static VOID
IntGetEscapeWindow(
   _In_ HDC hDC,
   _Out_ PESCAPE_WINDOW pWindow)
{
   PWND Window;
   EWNDOBJ *Clip;
   HWND hWnd;

   RtlZeroMemory(pWindow, sizeof(*pWindow));
   if (!hDC || !gpmdev || !gpmdev->ppdevGlobal ||
       !(gpmdev->ppdevGlobal->flFlags & PDEV_META_DEVICE))
   {
      return;
   }

   hWnd = IntWindowFromDC(hDC);
   Window = hWnd ? UserGetWindowObject(hWnd) : NULL;
   if (!Window || Window == UserGetDesktopWindow())
      return;

   pWindow->bWindow = TRUE;
   pWindow->rclClient = Window->rcClient;
   RECTL_vOffsetRect(&pWindow->rclClient, -gpmdev->ptlOrigin.x, -gpmdev->ptlOrigin.y);
   Clip = UserGetProp(Window, AtomWndObj, TRUE);
   if (Clip && Clip->psoOwner && Clip->psoOwner->hdev)
   {
      pWindow->ppdevTracking = (PPDEVOBJ)Clip->psoOwner->hdev;
      PDEVOBJ_vReference(pWindow->ppdevTracking);
   }
}

INT
APIENTRY
NtGdiExtEscape(
   HDC    hDC,
   IN OPTIONAL PWCHAR pDriver,
   IN INT nDriver,
   INT    Escape,
   INT    InSize,
   OPTIONAL LPSTR UnsafeInData,
   INT    OutSize,
   OPTIONAL LPSTR  UnsafeOutData)
{
   ESCAPE_WINDOW Window;
   INT Result;

   /* The driver calls EngCreateWnd in WNDOBJ_SETUP, which needs the user
    * lock. Take it first, as everything that takes both does. Other
    * escapes need it only to find the window. */
   if (Escape != WNDOBJ_SETUP)
   {
      UserEnterShared();
      IntGetEscapeWindow(hDC, &Window);
      UserLeave();
      Result = IntGdiExtEscape(hDC, pDriver, nDriver, Escape, InSize, UnsafeInData,
                               OutSize, UnsafeOutData, &Window);
   }
   else
   {
      UserEnterExclusive();
      IntGetEscapeWindow(hDC, &Window);
      Result = IntGdiExtEscape(hDC, pDriver, nDriver, Escape, InSize, UnsafeInData,
                               OutSize, UnsafeOutData, &Window);
      UserLeave();
   }

   if (Window.ppdevTracking)
      PDEVOBJ_vRelease(Window.ppdevTracking);
   return Result;
}

/* The escapes that go to the display a window is on (iOpenGLExtEscape and
 * iWndObjSetupExtEscape of Windows), and QUERYESCSUPPORT of the OpenGL ones */
static BOOL
IntIsWindowEscape(
   _In_ INT Escape,
   _In_ INT InSize,
   _In_opt_ PVOID SafeInData)
{
   ULONG Query;

   if (Escape == OPENGL_CMD || Escape == OPENGL_GETINFO || Escape == WNDOBJ_SETUP)
      return TRUE;
   if (Escape != QUERYESCSUPPORT || InSize < (INT)sizeof(Query) || !SafeInData)
      return FALSE;
   RtlCopyMemory(&Query, SafeInData, sizeof(Query));
   return Query == OPENGL_CMD || Query == OPENGL_GETINFO;
}

/* Escapes that only ask the driver something: it draws nothing for them */
static BOOL
IntIsQueryEscape(
   _In_ INT Escape)
{
   return Escape == QUERYESCSUPPORT || Escape == OPENGL_GETINFO || Escape == WNDOBJ_SETUP;
}

static INT
IntGdiExtEscape(
   HDC    hDC,
   IN OPTIONAL PWCHAR pDriver,
   IN INT nDriver,
   INT    Escape,
   INT    InSize,
   OPTIONAL LPSTR UnsafeInData,
   INT    OutSize,
   OPTIONAL LPSTR  UnsafeOutData,
   _In_opt_ PESCAPE_WINDOW pWindow)
{
   LPVOID   SafeInData = NULL;
   LPVOID   SafeOutData = NULL;
   NTSTATUS Status = STATUS_SUCCESS;
   INT      Result = 0;
   PPDEVOBJ ppdev, ppdevDisplay = NULL;
   PSURFACE psurf;
   RECTL    rclWindow;
   BOOL     bDirect = FALSE;

   /* Validate input parameters */
   if ((InSize < 0) || (OutSize < 0) || (UnsafeInData == NULL && InSize != 0))
   {
      EngSetLastError(ERROR_INVALID_PARAMETER);
      return -1;
   }

   if (hDC == NULL)
   {
      if (pDriver)
      {
         /* FIXME : Get the pdev from its name */
         UNIMPLEMENTED;
         return -1;
      }

      ppdev = EngpGetPDEV(NULL);
      if (!ppdev)
      {
         EngSetLastError(ERROR_BAD_DEVICE);
         return -1;
      }

      /* We're using the primary surface of the pdev. Lock it */
      EngAcquireSemaphore(ppdev->hsemDevLock);

      psurf = ppdev->pSurface;
      if (!psurf)
      {
         EngReleaseSemaphore(ppdev->hsemDevLock);
         PDEVOBJ_vRelease(ppdev);
         return 0;
      }
      SURFACE_ShareLockByPointer(psurf);
   }
   else
   {
      PDC pDC = DC_LockDc(hDC);
      if (pDC == NULL)
      {
         EngSetLastError(ERROR_INVALID_HANDLE);
         return -1;
      }

      /* Get the PDEV from the DC */
      ppdev = pDC->ppdev;
      PDEVOBJ_vReference(ppdev);

      EngAcquireSemaphore(ppdev->hsemDevLock);

      /* A display DC from before a mode change still holds the old
       * surface, whose driver instance is gone: give the driver the
       * current one, as drawing does (DC_vPrepareDCsForBlit) */
      if (pDC->dctype == DCTYPE_DIRECT && pDC->dclevel.pSurface != ppdev->pSurface)
         DC_vUpdateDC(pDC);

      /* Check if we have a surface */
      psurf = pDC->dclevel.pSurface;
      if (!psurf)
      {
         EngReleaseSemaphore(ppdev->hsemDevLock);
         PDEVOBJ_vRelease(ppdev);
         DC_UnlockDc(pDC);
         return 0;
      }
      SURFACE_ShareLockByPointer(psurf);

      /* A DC on the desktop: where its window is on the desktop */
      bDirect = (pDC->dctype == DCTYPE_DIRECT && psurf == ppdev->pSurface);
      rclWindow = pDC->erclWindow;
      RECTL_vOffsetRect(&rclWindow, -ppdev->ptlOrigin.x, -ppdev->ptlOrigin.y);

      /* We're done with the DC */
      DC_UnlockDc(pDC);
   }

   if (InSize)
   {
      SafeInData = ExAllocatePoolWithTag(PagedPool, InSize, GDITAG_TEMP);
      if (SafeInData == NULL)
      {
         EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
         goto Exit;
      }
      _SEH2_TRY
      {
         ProbeForRead(UnsafeInData, InSize, 1);
         RtlCopyMemory(SafeInData, UnsafeInData, InSize);
      }
      _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
      {
         Status = _SEH2_GetExceptionCode();
         SetLastNtError(Status);
         _SEH2_YIELD(goto Exit);
      }
      _SEH2_END;
   }

   if (OutSize)
   {
      if (UnsafeOutData != NULL)
      {
         _SEH2_TRY
         {
            ProbeForWrite(UnsafeOutData, OutSize, 1);
         }
         _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
         {
            Status = _SEH2_GetExceptionCode();
            SetLastNtError(Status);
            _SEH2_YIELD(goto Exit);
         }
         _SEH2_END;
      }

      SafeOutData = ExAllocatePoolZero(PagedPool, OutSize, GDITAG_TEMP);
      if (SafeOutData == NULL)
      {
         EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
         goto Exit;
      }
   }

   /* On a desktop of several displays, the OpenGL escapes and WNDOBJ_SETUP
    * of a window go to the display it is on, with that display's surface,
    * as Windows does. Those of a window on several displays, of the whole
    * screen or of a bitmap go to the desktop, which answers none of them;
    * all other escapes go to the desktop, which gives them to every display. */
   if ((ppdev->flFlags & PDEV_META_DEVICE) && bDirect &&
       IntIsWindowEscape(Escape, InSize, SafeInData))
   {
      if (!pWindow || !pWindow->bWindow)
         RECTL_vSetRect(&rclWindow, 0, 0, ppdev->szlMetaRes.cx, ppdev->szlMetaRes.cy);
      ppdevDisplay = MultiFindDisplay(ppdev, &rclWindow, pWindow ? pWindow->ppdevTracking : NULL);
   }

   if (ppdevDisplay)
   {
      /* The meta PDEV holds its displays; we hold the meta PDEV */
      EngAcquireSemaphore(ppdevDisplay->hsemDevLock);
      if (ppdevDisplay->pfn.Escape && ppdevDisplay->pSurface &&
          !(ppdevDisplay->flFlags & PDEV_DISABLED))
      {
         Result = ppdevDisplay->pfn.Escape(&ppdevDisplay->pSurface->SurfObj,
                                           Escape,
                                           InSize,
                                           SafeInData,
                                           OutSize,
                                           SafeOutData);
      }
      EngReleaseSemaphore(ppdevDisplay->hsemDevLock);
   }
   else if (ppdev->DriverFunctions.Escape)
   {
      /* Finally call the driver */
      Result = ppdev->DriverFunctions.Escape(
            &psurf->SurfObj,
            Escape,
            InSize,
            SafeInData,
            OutSize,
            SafeOutData);
   }

   /* The display that tracks the window may have drawn in it on its own.
    * The desktop surface reads that back before GDI uses it. */
   if ((ppdev->flFlags & PDEV_META_DEVICE) && bDirect && pWindow &&
       pWindow->ppdevTracking && !IntIsQueryEscape(Escape) &&
       (!ppdevDisplay || ppdevDisplay == pWindow->ppdevTracking))
   {
      MultiStaleAdd(ppdev, pWindow->ppdevTracking, &pWindow->rclClient);
   }

   if (OutSize != 0 && UnsafeOutData != NULL && SafeOutData != NULL)
   {
      _SEH2_TRY
      {
         RtlCopyMemory(UnsafeOutData, SafeOutData, OutSize);
      }
      _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
      {
         Status = _SEH2_GetExceptionCode();
         SetLastNtError(Status);
         Result = -1;
      }
      _SEH2_END;
   }

Exit:
   SURFACE_ShareUnlockSurface(psurf);
   EngReleaseSemaphore(ppdev->hsemDevLock);
   PDEVOBJ_vRelease(ppdev);

   if (SafeInData != NULL)
   {
      ExFreePoolWithTag(SafeInData, GDITAG_TEMP);
   }

   if (SafeOutData != NULL)
   {
      ExFreePoolWithTag(SafeOutData, GDITAG_TEMP);
   }

   return Result;
}

INT
APIENTRY
NtGdiStartDoc(
    IN HDC hdc,
    IN DOCINFOW *pdi,
    OUT BOOL *pbBanding,
    IN INT iJob)
{
  UNIMPLEMENTED;
  return 0;
}

INT
APIENTRY
NtGdiStartPage(HDC  hDC)
{
  UNIMPLEMENTED;
  return 0;
}
/* EOF */
