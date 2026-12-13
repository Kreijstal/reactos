/*
 * PROJECT:     ReactOS Canonical Display Driver (cdd.dll)
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     DWM compositor private control channel (DrvEscape).
 * COPYRIGHT:   Copyright 2026 Ahmed Arif <arif193@gmail.com>
 *
 * A compositor and the display driver need a private channel that GDI knows
 * nothing about; the public mechanism is DrvEscape / ExtEscape with a private
 * escape code. cdd recognizes two compositor codes (see cdd.h):
 *
 *   CDD_ESCAPE_SUPPRESS_CURSOR  - LONG in: non-zero = the compositor draws the
 *       cursor, so cdd stops drawing its own cursor; zero = resume. Returns 1.
 *   CDD_ESCAPE_COMPOSITION_SYNC - LONG in: non-zero = begin a composed frame,
 *       zero = end it. Either way cdd presents the current frame and acks so
 *       the compositor can pace itself. Returns 1.
 *
 * The optional Mesa build also answers OpenGL driver queries. Other
 * escapes return zero.
 */

#include "cdd.h"
#ifdef CDD_MESA
#include "../rosmesa.h"
#endif

ULONG APIENTRY
RcddEscape(
   IN SURFOBJ *pso,
   IN ULONG iEsc,
   IN ULONG cjIn,
   IN PVOID pvIn,
   IN ULONG cjOut,
   OUT PVOID pvOut)
{
   PRCDD_PDEV ppdev;
   LONG value;

   if (pso == NULL || pso->dhpdev == NULL)
      return 0;

#ifdef CDD_MESA
   if (iEsc == OPENGL_GETINFO || iEsc == QUERYESCSUPPORT)
   {
      ULONG result = RosMesaEscape(pso, iEsc, cjIn, pvIn, cjOut, pvOut);
      if (result || iEsc == OPENGL_GETINFO)
         return result;
   }
#else
   UNREFERENCED_PARAMETER(cjOut);
   UNREFERENCED_PARAMETER(pvOut);
#endif

   ppdev = (PRCDD_PDEV)pso->dhpdev;

   /*
    * QUERYESCSUPPORT lets a caller probe which escapes we implement; the queried
    * escape code is passed in pvIn.
    */
   if (iEsc == QUERYESCSUPPORT)
   {
      ULONG RequestedEscape;

      if (pvIn == NULL || cjIn < sizeof(ULONG))
         return 0;

      RequestedEscape = *(PULONG)pvIn;
      if (RequestedEscape == CDD_ESCAPE_SUPPRESS_CURSOR ||
          RequestedEscape == CDD_ESCAPE_COMPOSITION_SYNC)
      {
         return 1;
      }
      return 0;
   }

   if (iEsc == CDD_ESCAPE_SUPPRESS_CURSOR)
   {
      /* Reject malformed calls so ExtEscape reports failure (<= 0). */
      if (pvIn == NULL || cjIn < sizeof(LONG))
         return 0;

      value = *(const LONG *)pvIn;
      ppdev->CursorSuppressed = (value != 0);

      /*
       * Suppression takes effect on the next RcddMovePointer/RcddSetPointerShape
       * (both honor CursorSuppressed). Resume restores the cursor on the next
       * pointer update issued by GDI.
       */
      return 1;
   }

   if (iEsc == CDD_ESCAPE_COMPOSITION_SYNC)
   {
      ULONG Ret;

      if (pvIn == NULL || cjIn < sizeof(LONG))
         return 0;

      value = *(const LONG *)pvIn;
      ppdev->CompositionActive = (value != 0);

      if (value != 0)
      {
         EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_DXGK_COMPOSITION_BEGIN,
                            NULL, 0, NULL, 0, &Ret);
      }
      else
      {
         /* END flushes the dirty rects accumulated during the composition. */
         EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_DXGK_COMPOSITION_END,
                            NULL, 0, NULL, 0, &Ret);
      }
      return 1;
   }

   /* Unknown escape - behave as a driver with no escape handler. */
   return 0;
}
