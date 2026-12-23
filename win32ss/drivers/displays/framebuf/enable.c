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

#include "opengl.h"
#include "../../miniport/radeon/aruba_test.h"
#include "../../miniport/radeon/drm/rdrm_proto.h"
#include "../../miniport/intel/drm/idrm_proto.h"

/* The radeon KMS subset for Mesa (rosdrm in rosmesa.dll): one request per escape,
 * passed to the miniport unchanged; it runs in the caller's process, which
 * owns the buffers it maps. Returns the reply size, 0 if refused. */
static ULONG
FramebufDrm(SURFOBJ *Surface, ULONG InputSize, PVOID Input, ULONG OutputSize, PVOID Output)
{
   ULONG Returned = 0;
   RDRM_HEADER Header;

   /* PRESENT writes the screen outside the window's clip: present.c only. */
   if (!Input || InputSize < sizeof(Header))
      return 0;
   RtlCopyMemory(&Header, Input, sizeof(Header));
   if (Header.Protocol == IDRM_PROTOCOL ? Header.Command == IDRM_CMD_PRESENT :
                                          Header.Command == RDRM_CMD_PRESENT)
      return 0;
   if (!Surface || !Surface->dhpdev || !Output || !OutputSize ||
       EngDeviceIoControl(((PPDEV)Surface->dhpdev)->hDriver, IOCTL_RADEON_DRM, Input, InputSize,
                          Output, OutputSize, &Returned))
      return 0;
   return Returned;
}

C_ASSERT(sizeof(((PDEV *)0)->OpenGLDriver) == sizeof(FB_OPENGL_DRIVER));

/* Miniports without the request leave the name empty: no ICD. */
static VOID
FbQueryOpenGl(PPDEV Dev)
{
   FB_OPENGL_DRIVER Driver;
   ULONG Returned = 0;

   RtlZeroMemory(&Driver, sizeof(Driver));
   if (EngDeviceIoControl(Dev->hDriver, IOCTL_FB_QUERY_OPENGL, NULL, 0,
                          &Driver, sizeof(Driver), &Returned) ||
       Returned != sizeof(Driver))
      return;
   Driver.Name[FB_OPENGL_NAME_CHARS - 1] = 0;
   RtlCopyMemory(Dev->OpenGLDriver, Driver.Name, sizeof(Driver.Name));
}

static ULONG APIENTRY
FramebufEscape(SURFOBJ *Surface, ULONG Escape, ULONG InputSize, PVOID Input,
               ULONG OutputSize, PVOID Output)
{
   PPDEV Dev;
   ULONG Returned = 0;

   /* intelfb's subset of the i915 interface (idrm) has the same header and IOCTL */
   C_ASSERT(IOCTL_INTEL_DRM == IOCTL_RADEON_DRM && sizeof(IDRM_HEADER) == sizeof(RDRM_HEADER));
   if (Escape == RDRM_ESCAPE || Escape == IDRM_ESCAPE)
      return FramebufDrm(Surface, InputSize, Input, OutputSize, Output);
   /* The present as an ICD sends it through OPENGL_CMD: the RDRM_PRESENT_ESCAPE
    * code, then the RDRM_PRESENT_WINDOW. On a desktop of several displays
    * GDI gives OPENGL_CMD to the display the window is on, and every other
    * escape to all of them. */
   if (Escape == OPENGL_CMD && Input && InputSize == sizeof(ULONG) + sizeof(RDRM_PRESENT_WINDOW))
   {
      ULONG Command;
      RtlCopyMemory(&Command, Input, sizeof(Command));
      if (Command != RDRM_PRESENT_ESCAPE)
         return 0;
      Escape = RDRM_PRESENT_ESCAPE;
      Input = (PUCHAR)Input + sizeof(Command);
      InputSize -= sizeof(Command);
   }
   if (Escape == WNDOBJ_SETUP || Escape == RDRM_PRESENT_ESCAPE)
   {
      INT Presented;
      if (!Surface || !Surface->dhpdev || Surface->hsurf != ((PPDEV)Surface->dhpdev)->hSurfEng)
         return 0;
      Dev = (PPDEV)Surface->dhpdev;
      if (Escape == WNDOBJ_SETUP)
         return FbWindowSetup(Dev, Surface, InputSize, Input);
      if (!Output || OutputSize != sizeof(Presented))
         return 0;
      Presented = (INT)FbPresent(Dev, InputSize, Input);
      RtlCopyMemory(Output, &Presented, sizeof(Presented));
      return 1;
   }
   if (Escape != ARUBA_QUERY_TEST && Escape != ARUBA_QUERY_UPLOADS)
   {
      /* The ICD the miniport names. */
      if (Surface && Surface->dhpdev && ((PPDEV)Surface->dhpdev)->OpenGLDriver[0])
         return FbOpenGlEscape(((PPDEV)Surface->dhpdev)->OpenGLDriver, Escape,
                               InputSize, Input, OutputSize, Output);
      return 0;
   }

   if (!Surface || !Surface->dhpdev || InputSize || !Output)
      return 0;
   Dev = (PPDEV)Surface->dhpdev;
   if (Surface->hsurf != Dev->hSurfEng)
      return 0;
   if (Escape == ARUBA_QUERY_UPLOADS)
   {
      ULONG Count;
      if (OutputSize != sizeof(Count))
         return 0;
      Count = Dev->CompletedUploads;
      RtlCopyMemory(Output, &Count, sizeof(Count));
      return sizeof(Count);
   }
   if (OutputSize != sizeof(ARUBA_TEST_RESULT) ||
       EngDeviceIoControl(Dev->hDriver, IOCTL_ARUBA_QUERY_TEST, NULL, 0,
                          Output, OutputSize, &Returned) || Returned != OutputSize)
      return 0;
   return Returned;
}

static DRVFN DrvFunctionTable[] =
{
   {INDEX_DrvBitBlt, (PFN)DrvBitBlt},
   /* Called only for a primary drawn through the shadow. */
   {INDEX_DrvCopyBits, (PFN)DrvCopyBits},
   {INDEX_DrvStretchBltROP, (PFN)DrvStretchBltROP},
   {INDEX_DrvLineTo, (PFN)DrvLineTo},
   {INDEX_DrvAlphaBlend, (PFN)DrvAlphaBlend},
   {INDEX_DrvGradientFill, (PFN)DrvGradientFill},
   {INDEX_DrvTransparentBlt, (PFN)DrvTransparentBlt},
   /* Present, the Aruba queries and the ICD the miniport names. */
   {INDEX_DrvEscape, (PFN)FramebufEscape},
   {INDEX_DrvEnablePDEV, (PFN)DrvEnablePDEV},
   {INDEX_DrvCompletePDEV, (PFN)DrvCompletePDEV},
   {INDEX_DrvDisablePDEV, (PFN)DrvDisablePDEV},
   {INDEX_DrvEnableSurface, (PFN)DrvEnableSurface},
   {INDEX_DrvDisableSurface, (PFN)DrvDisableSurface},
   {INDEX_DrvAssertMode, (PFN)DrvAssertMode},
   {INDEX_DrvGetModes, (PFN)DrvGetModes},
   {INDEX_DrvSetPalette, (PFN)DrvSetPalette},
   {INDEX_DrvSetPointerShape, (PFN)DrvSetPointerShape},
   {INDEX_DrvMovePointer, (PFN)DrvMovePointer},
   {INDEX_DrvEnableDirectDraw, (PFN)DrvEnableDirectDraw},
   {INDEX_DrvDisableDirectDraw, (PFN)DrvDisableDirectDraw},

};

/*
 * DrvEnableDirectDraw
 */

BOOL APIENTRY
DrvEnableDirectDraw(
    DHPDEV dhpdev,
    DD_CALLBACKS *pCallbacks,
    DD_SURFACECALLBACKS *pSurfaceCallbacks,
    DD_PALETTECALLBACKS *pPaletteCallbacks)
{
    RtlZeroMemory(pCallbacks, sizeof(*pCallbacks));
    RtlZeroMemory(pSurfaceCallbacks, sizeof(*pSurfaceCallbacks));
    RtlZeroMemory(pPaletteCallbacks, sizeof(*pPaletteCallbacks));

    pCallbacks->dwSize = sizeof(*pCallbacks);
    pSurfaceCallbacks->dwSize = sizeof(*pSurfaceCallbacks);
    pPaletteCallbacks->dwSize = sizeof(*pPaletteCallbacks);

    /* We don't support any optional callback */

    return TRUE;
}

/*
 * DrvDisableDirectDraw
 */

VOID APIENTRY
DrvDisableDirectDraw(
    DHPDEV dhpdev)
{
}

/*
 * DrvEnableDriver
 *
 * Initial driver entry point exported by the driver DLL. It fills in a
 * DRVENABLEDATA structure with the driver's DDI version number and the
 * calling addresses of all DDI functions supported by the driver.
 *
 * Status
 *    @implemented
 */

BOOL APIENTRY
DrvEnableDriver(
   ULONG iEngineVersion,
   ULONG cj,
   PDRVENABLEDATA pded)
{
   if (cj >= sizeof(DRVENABLEDATA))
   {
      pded->c = sizeof(DrvFunctionTable) / sizeof(DRVFN);
      pded->pdrvfn = DrvFunctionTable;
      pded->iDriverVersion = DDI_DRIVER_VERSION_NT5;
      return TRUE;
   }
   else
   {
      return FALSE;
   }
}

/*
 * DrvEnablePDEV
 *
 * Returns a description of the physical device's characteristics to GDI.
 *
 * Status
 *    @implemented
 */

DHPDEV APIENTRY
DrvEnablePDEV(
   IN DEVMODEW *pdm,
   IN LPWSTR pwszLogAddress,
   IN ULONG cPat,
   OUT HSURF *phsurfPatterns,
   IN ULONG cjCaps,
   OUT ULONG *pdevcaps,
   IN ULONG cjDevInfo,
   OUT DEVINFO *pdi,
   IN HDEV hdev,
   IN LPWSTR pwszDeviceName,
   IN HANDLE hDriver)
{
   PPDEV ppdev;
   GDIINFO GdiInfo;
   DEVINFO DevInfo;

   ppdev = EngAllocMem(FL_ZERO_MEMORY, sizeof(PDEV), ALLOC_TAG);
   if (ppdev == NULL)
   {
      return NULL;
   }

   ppdev->hDriver = hDriver;
   FbQueryOpenGl(ppdev);

   if (!IntInitScreenInfo(ppdev, pdm, &GdiInfo, &DevInfo))
   {
      EngFreeMem(ppdev);
      return NULL;
   }

   if (!IntInitDefaultPalette(ppdev, &DevInfo))
   {
      EngFreeMem(ppdev);
      return NULL;
   }

   memcpy(pdi, &DevInfo, min(sizeof(DEVINFO), cjDevInfo));
   memcpy(pdevcaps, &GdiInfo, min(sizeof(GDIINFO), cjCaps));

   return (DHPDEV)ppdev;
}

/*
 * DrvCompletePDEV
 *
 * Stores the GDI handle (hdev) of the physical device in dhpdev. The driver
 * should retain this handle for use when calling GDI services.
 *
 * Status
 *    @implemented
 */

VOID APIENTRY
DrvCompletePDEV(
   IN DHPDEV dhpdev,
   IN HDEV hdev)
{
   ((PPDEV)dhpdev)->hDevEng = hdev;
}

/*
 * DrvDisablePDEV
 *
 * Release the resources allocated in DrvEnablePDEV.  If a surface has been
 * enabled DrvDisableSurface will have already been called.
 *
 * Status
 *    @implemented
 */

VOID APIENTRY
DrvDisablePDEV(
   IN DHPDEV dhpdev)
{
   FbWindowsDisable((PPDEV)dhpdev);

   if (((PPDEV)dhpdev)->DefaultPalette)
   {
      EngDeletePalette(((PPDEV)dhpdev)->DefaultPalette);
   }

   if (((PPDEV)dhpdev)->PaletteEntries != NULL)
   {
      EngFreeMem(((PPDEV)dhpdev)->PaletteEntries);
   }

   EngFreeMem(dhpdev);
}
