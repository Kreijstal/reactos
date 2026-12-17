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

#ifndef _FRAMEBUF_PCH_
#define _FRAMEBUF_PCH_

#include <stdarg.h>
#include <windef.h>
#include <wingdi.h>
#include <winddi.h>
#include <winioctl.h>
#include <ntddvdeo.h>

//#define EXPERIMENTAL_MOUSE_CURSOR_SUPPORT

#define FRAMEBUF_CURSOR_SIDE 64
#define FRAMEBUF_CURSOR_BYTES (FIELD_OFFSET(VIDEO_POINTER_ATTRIBUTES, Pixels) + \
                               FRAMEBUF_CURSOR_SIDE * FRAMEBUF_CURSOR_SIDE * sizeof(ULONG))

#define FB_MAX_WINDOWS 16
#define FB_MAX_STALE 16

typedef struct _PDEV
{
   HANDLE hDriver;
   HDEV hDevEng;
   HSURF hSurfEng;
   ULONG ModeIndex;
   ULONG ScreenWidth;
   ULONG ScreenHeight;
   ULONG ScreenDelta;
   BYTE BitsPerPixel;
   ULONG RedMask;
   ULONG GreenMask;
   ULONG BlueMask;
   BYTE PaletteShift;
   PVOID ScreenPtr;
   BOOL HasArgbCursor;
   BOOL HasUpload;
   ULONG BlitCaps; /* FB_BLIT_* the miniport runs on the primary. */
   HSURF hSurfShadow; /* Cached bits GDI draws into, see shadow.c */
   SURFOBJ *psoShadow;
   BOOL ShadowLive; /* The framebuffer is ours to update. */
   /* What brought the framebuffer level with the shadow, for the debugger:
    * rectangles the CPU copied, and IOCTL_FB_BLIT requests the miniport
    * completed or refused. */
   ULONG FlushedRects;
   ULONG GpuBatches;
   ULONG GpuFailures;
   volatile LONG CompletedUploads; /* ARUBA_QUERY_UPLOADS */
   /* OpenGL windows presented on the GPU, see present.c. Stale holds
    * framebuffer rectangles the GPU wrote and the shadow lacks. */
   WNDOBJ *Windows[FB_MAX_WINDOWS];
   ULONGLONG WindowHandles[FB_MAX_WINDOWS];
   RECTL Stale[FB_MAX_STALE];
   ULONG StaleCount;
   ULONG Presents;
   ULONG StaleSyncs;
   /* GDI draws the pointer (DrvSetPointerShape declined it), so the GPU
    * must not write the screen behind GDI's back. */
   BOOL SoftwarePointer;
   POINTL CursorHotSpot;
   PVIDEO_POINTER_ATTRIBUTES CursorShape;
   BOOL MonoCursor; /* The miniport takes VIDEO_MODE_MONO_POINTER too. */
   WCHAR OpenGLDriver[64]; /* FB_OPENGL_DRIVER from the miniport, see opengl.h */
   HPALETTE DefaultPalette;
   PALETTEENTRY *PaletteEntries;

#ifdef EXPERIMENTAL_MOUSE_CURSOR_SUPPORT
   VIDEO_POINTER_ATTRIBUTES PointerAttributes;
   XLATEOBJ *PointerXlateObject;
   HSURF PointerColorSurface;
   HSURF PointerMaskSurface;
   HSURF PointerSaveSurface;
   POINTL PointerHotSpot;
#endif

   /* DirectX Support */
   DWORD iDitherFormat;
   ULONG MemHeight;
   ULONG MemWidth;
   DWORD dwHeap;
   VIDEOMEMORY* pvmList;
   BOOL bDDInitialized;
   DDPIXELFORMAT ddpfDisplay;
} PDEV, *PPDEV;

#define DEVICE_NAME	L"framebuf"
#define ALLOC_TAG	'FUBF'


BOOL APIENTRY
DrvEnableDirectDraw(
    DHPDEV dhpdev,
    DD_CALLBACKS *pCallbacks,
    DD_SURFACECALLBACKS *pSurfaceCallbacks,
    DD_PALETTECALLBACKS *pPaletteCallbacks);

VOID APIENTRY
DrvDisableDirectDraw(
    DHPDEV dhpdev);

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
   IN HANDLE hDriver);

VOID APIENTRY
DrvCompletePDEV(
   IN DHPDEV dhpdev,
   IN HDEV hdev);

VOID APIENTRY
DrvDisablePDEV(
   IN DHPDEV dhpdev);

HSURF APIENTRY
DrvEnableSurface(
   IN DHPDEV dhpdev);

VOID APIENTRY
DrvDisableSurface(
   IN DHPDEV dhpdev);

BOOL APIENTRY
DrvAssertMode(
   IN DHPDEV dhpdev,
   IN BOOL bEnable);

ULONG APIENTRY
DrvGetModes(
   IN HANDLE hDriver,
   IN ULONG cjSize,
   OUT DEVMODEW *pdm);

BOOL APIENTRY
DrvSetPalette(
   IN DHPDEV dhpdev,
   IN PALOBJ *ppalo,
   IN FLONG fl,
   IN ULONG iStart,
   IN ULONG cColors);

ULONG APIENTRY
DrvSetPointerShape(
   IN SURFOBJ *pso,
   IN SURFOBJ *psoMask,
   IN SURFOBJ *psoColor,
   IN XLATEOBJ *pxlo,
   IN LONG xHot,
   IN LONG yHot,
   IN LONG x,
   IN LONG y,
   IN RECTL *prcl,
   IN FLONG fl);

VOID APIENTRY
DrvMovePointer(
   IN SURFOBJ *pso,
   IN LONG x,
   IN LONG y,
   IN RECTL *prcl);

BOOL
IntInitScreenInfo(
   PPDEV ppdev,
   LPDEVMODEW pDevMode,
   PGDIINFO pGdiInfo,
   PDEVINFO pDevInfo);

BOOL
IntInitDefaultPalette(
   PPDEV ppdev,
   PDEVINFO pDevInfo);

BOOL APIENTRY
IntSetPalette(
   IN DHPDEV dhpdev,
   IN PPALETTEENTRY ppalent,
   IN ULONG iStart,
   IN ULONG cColors);

/* shadow.c */
PPDEV FbShadowDevice(SURFOBJ *A, SURFOBJ *B);
BOOL FbShadowBitBlt(PPDEV Dev, SURFOBJ *Dst, SURFOBJ *Src, SURFOBJ *Mask, CLIPOBJ *Clip,
                    XLATEOBJ *Xlate, RECTL *Rect, POINTL *Origin, POINTL *MaskPoint,
                    BRUSHOBJ *Brush, POINTL *BrushPoint, ROP4 Rop);
VOID FbShadowFlush(PPDEV Dev, const RECTL *Rect, CLIPOBJ *Clip);
HSURF FbShadowEnable(PPDEV Dev, SIZEL Size);
VOID FbShadowDisable(PPDEV Dev);
VOID FbStaleAdd(PPDEV Dev, const RECTL *Rect);
VOID FbStaleSync(PPDEV Dev, const RECTL *Rect, CLIPOBJ *Clip);
ULONG FbWindowSetup(PPDEV Dev, SURFOBJ *Surface, ULONG InSize, PVOID In);
VOID FbWindowsDisable(PPDEV Dev);
ULONG FbPresent(PPDEV Dev, ULONG InSize, PVOID In);
VOID FbShadowAssert(PPDEV Dev, BOOL Enable);
BOOL APIENTRY DrvCopyBits(SURFOBJ *, SURFOBJ *, CLIPOBJ *, XLATEOBJ *, RECTL *, POINTL *);
BOOL APIENTRY DrvStretchBltROP(SURFOBJ *, SURFOBJ *, SURFOBJ *, CLIPOBJ *, XLATEOBJ *,
                               COLORADJUSTMENT *, POINTL *, RECTL *, RECTL *, POINTL *,
                               ULONG, BRUSHOBJ *, DWORD);
BOOL APIENTRY DrvLineTo(SURFOBJ *, CLIPOBJ *, BRUSHOBJ *, LONG, LONG, LONG, LONG, RECTL *, MIX);
BOOL APIENTRY DrvAlphaBlend(SURFOBJ *, SURFOBJ *, CLIPOBJ *, XLATEOBJ *, RECTL *, RECTL *,
                            BLENDOBJ *);
BOOL APIENTRY DrvGradientFill(SURFOBJ *, CLIPOBJ *, XLATEOBJ *, TRIVERTEX *, ULONG, PVOID,
                              ULONG, RECTL *, POINTL *, ULONG);
BOOL APIENTRY DrvTransparentBlt(SURFOBJ *, SURFOBJ *, CLIPOBJ *, XLATEOBJ *, RECTL *, RECTL *,
                                ULONG, ULONG);

#endif /* _FRAMEBUF_PCH_ */
