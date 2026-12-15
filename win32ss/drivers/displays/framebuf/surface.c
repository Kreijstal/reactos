/*
 * ReactOS Generic Framebuffer display driver
 *
 * Copyright (C) 2004 Filip Navara
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include "framebuf.h"
#include "upload.h"

/*
 * DrvEnableSurface
 *
 * Create engine bitmap around frame buffer and set the video mode requested
 * when PDEV was initialized.
 *
 * Status
 *    @implemented
 */

HSURF APIENTRY
DrvEnableSurface(
   IN DHPDEV dhpdev)
{
   PPDEV ppdev = (PPDEV)dhpdev;
   HSURF hSurface;
   ULONG BitmapType;
   FLONG Hooks = 0;
   SIZEL ScreenSize;
   VIDEO_MEMORY VideoMemory;
   VIDEO_MEMORY_INFORMATION VideoMemoryInfo;
   VIDEO_POINTER_CAPABILITIES Caps;
   ULONG ulTemp;
   BOOL ShadowWanted;
#ifdef FRAMEBUF_MESA
   /* mesafb also supports miniports which predate the mode tags. */
   BOOL QueryUpload = TRUE;
#else
   BOOL QueryUpload = ppdev->HasUpload;
#endif

   /*
    * Set video mode of our adapter.
    */

   if (EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_SET_CURRENT_MODE,
                          &(ppdev->ModeIndex), sizeof(ULONG), NULL, 0,
                          &ulTemp))
   {
      return NULL;
   }

   /*
    * Map the framebuffer into our memory.
    */

   VideoMemory.RequestedVirtualAddress = NULL;
   if (EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_MAP_VIDEO_MEMORY,
                          &VideoMemory, sizeof(VIDEO_MEMORY),
                          &VideoMemoryInfo, sizeof(VIDEO_MEMORY_INFORMATION),
                          &ulTemp))
   {
      return NULL;
   }

   ppdev->ScreenPtr = VideoMemoryInfo.FrameBufferBase;

   switch (ppdev->BitsPerPixel)
   {
      case 8:
         IntSetPalette(dhpdev, ppdev->PaletteEntries, 0, 256);
         BitmapType = BMF_8BPP;
         break;

      case 16:
         BitmapType = BMF_16BPP;
         break;

      case 24:
         BitmapType = BMF_24BPP;
         break;

      case 32:
         BitmapType = BMF_32BPP;
         break;

      default:
         goto Unmap;
   }

   ppdev->iDitherFormat = BitmapType;

   ScreenSize.cx = ppdev->ScreenWidth;
   ScreenSize.cy = ppdev->ScreenHeight;

   hSurface = (HSURF)EngCreateBitmap(ScreenSize, ppdev->ScreenDelta, BitmapType,
                                     (ppdev->ScreenDelta > 0) ? BMF_TOPDOWN : 0,
                                     ppdev->ScreenPtr);
   if (hSurface == NULL)
   {
      goto Unmap;
   }

   /*
    * Associate the surface with our device.
    */

   if (QueryUpload && BitmapType == BMF_32BPP)
   {
      ULONG Limit = 0;
      if (!EngDeviceIoControl(ppdev->hDriver, IOCTL_FB_QUERY_UPLOAD,
                              NULL, 0, &Limit, sizeof(Limit), &ulTemp) &&
          ulTemp == sizeof(Limit) && Limit == FB_MAX_PIXELS)
          Hooks |= HOOK_BITBLT;
      Limit = 0;
      ppdev->BlitCaps = 0;
      if (!EngDeviceIoControl(ppdev->hDriver, IOCTL_FB_QUERY_BLIT,
                              NULL, 0, &Limit, sizeof(Limit), &ulTemp) &&
          ulTemp == sizeof(Limit) && Limit == (FB_BLIT_COPY | FB_BLIT_FILL))
          ppdev->BlitCaps = Limit;
   }
#ifdef FRAMEBUF_SHADOW
   ShadowWanted = BitmapType == BMF_32BPP;
#else
   ShadowWanted = ppdev->BlitCaps != 0;
#endif
   if (ShadowWanted && ppdev->ScreenDelta > 0)
   {
      /* GPU moves and fills keep the framebuffer equal to a cached shadow;
       * the uncached framebuffer is no longer read by GDI. */
      HSURF Primary = FbShadowEnable(ppdev, ScreenSize);
      if (Primary)
      {
         EngDeleteSurface(hSurface);
         hSurface = Primary;
         Hooks = 0;
      }
      else
         ppdev->BlitCaps = 0;
   }
   if (!ppdev->psoShadow && !EngAssociateSurface(hSurface, ppdev->hDevEng, Hooks))
   {
      EngDeleteSurface(hSurface);
      goto Unmap;
   }

   ppdev->hSurfEng = hSurface;
   if (ppdev->HasArgbCursor &&
       !EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_QUERY_POINTER_CAPABILITIES,
                           NULL, 0, &Caps, sizeof(Caps), &ulTemp) &&
       ulTemp >= sizeof(Caps) && (Caps.Flags & VIDEO_MODE_COLOR_POINTER) &&
       Caps.MaxWidth == FRAMEBUF_CURSOR_SIDE && Caps.MaxHeight == FRAMEBUF_CURSOR_SIDE)
   {
      /* GreSetPointerShape holds the device lock. Keep one resident buffer
       * per surface so an input APC never has to fault in fresh pool pages. */
      ppdev->CursorShape = EngAllocMem(FL_NONPAGED_MEMORY, FRAMEBUF_CURSOR_BYTES, ALLOC_TAG);
   }

   return hSurface;

Unmap:
   VideoMemory.RequestedVirtualAddress = ppdev->ScreenPtr;
   EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_UNMAP_VIDEO_MEMORY,
                      &VideoMemory, sizeof(VideoMemory), NULL, 0, &ulTemp);
   ppdev->ScreenPtr = NULL;
   return NULL;
}

/*
 * DrvDisableSurface
 *
 * Used by GDI to notify a driver that the surface created by DrvEnableSurface
 * for the current device is no longer needed.
 *
 * Status
 *    @implemented
 */

VOID APIENTRY
DrvDisableSurface(
   IN DHPDEV dhpdev)
{
   DWORD ulTemp;
   VIDEO_MEMORY VideoMemory;
   PPDEV ppdev = (PPDEV)dhpdev;

   if (ppdev->CursorShape)
   {
      EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_DISABLE_POINTER,
                         NULL, 0, NULL, 0, &ulTemp);
      EngFreeMem(ppdev->CursorShape);
      ppdev->CursorShape = NULL;
   }
   EngDeleteSurface(ppdev->hSurfEng);
   ppdev->hSurfEng = NULL;
   FbShadowDisable(ppdev);

#ifdef EXPERIMENTAL_MOUSE_CURSOR_SUPPORT
   /* Clear all mouse pointer surfaces. */
   DrvSetPointerShape(NULL, NULL, NULL, NULL, 0, 0, 0, 0, NULL, 0);
#endif

   /*
    * Unmap the framebuffer.
    */

   VideoMemory.RequestedVirtualAddress = ((PPDEV)dhpdev)->ScreenPtr;
   EngDeviceIoControl(((PPDEV)dhpdev)->hDriver, IOCTL_VIDEO_UNMAP_VIDEO_MEMORY,
                      &VideoMemory, sizeof(VIDEO_MEMORY), NULL, 0, &ulTemp);
}

/*
 * DrvAssertMode
 *
 * Sets the mode of the specified physical device to either the mode specified
 * when the PDEV was initialized or to the default mode of the hardware.
 *
 * Status
 *    @implemented
 */

BOOL APIENTRY
DrvAssertMode(
   IN DHPDEV dhpdev,
   IN BOOL bEnable)
{
   PPDEV ppdev = (PPDEV)dhpdev;
   ULONG ulTemp;

   if (bEnable)
   {
      /*
       * Reinitialize the device to a clean state.
       */
      if (EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_SET_CURRENT_MODE,
                             &(ppdev->ModeIndex), sizeof(ULONG), NULL, 0,
                             &ulTemp))
      {
          /* We failed, bail out */
          return FALSE;
      }
      if (ppdev->BitsPerPixel == 8)
      {
	     IntSetPalette(dhpdev, ppdev->PaletteEntries, 0, 256);
      }

      FbShadowAssert(ppdev, TRUE);
      return TRUE;
   }
   else
   {
      FbShadowAssert(ppdev, FALSE);
      /*
       * Call the miniport driver to reset the device to a known state.
       */
      return !EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_RESET_DEVICE,
                                 NULL, 0, NULL, 0, &ulTemp);
   }
}
