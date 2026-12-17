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

#ifndef EXPERIMENTAL_MOUSE_CURSOR_SUPPORT

/* Copy a monochrome shape's AND and XOR masks into the 64x64 masks of a
 * VIDEO_MODE_MONO_POINTER shape. Padding is transparent. */
static BOOL
BuildMonoCursor(PVIDEO_POINTER_ATTRIBUTES Shape, SURFOBJ *Mask)
{
   const LONG Bytes = FRAMEBUF_CURSOR_SIDE / 8;
   BYTE *And = Shape->Pixels, *Xor = And + FRAMEBUF_CURSOR_SIDE * Bytes;
   LONG Width, Height, Row, Column;

   if (!Mask || Mask->iBitmapFormat != BMF_1BPP || !Mask->pvScan0 ||
       (Mask->sizlBitmap.cy & 1))
      return FALSE;
   Width = Mask->sizlBitmap.cx;
   Height = Mask->sizlBitmap.cy / 2;
   if (Width <= 0 || Height <= 0 ||
       Width > FRAMEBUF_CURSOR_SIDE || Height > FRAMEBUF_CURSOR_SIDE)
      return FALSE;

   memset(And, 0xff, FRAMEBUF_CURSOR_SIDE * Bytes);
   memset(Xor, 0, FRAMEBUF_CURSOR_SIDE * Bytes);
   for (Row = 0; Row < Height; ++Row)
   {
      BYTE *SrcAnd = (BYTE *)Mask->pvScan0 + Row * Mask->lDelta;
      BYTE *SrcXor = SrcAnd + Height * Mask->lDelta;
      for (Column = 0; Column < Width; ++Column)
      {
         BYTE Bit = 0x80 >> (Column % 8);
         if (!(SrcAnd[Column / 8] & Bit))
            And[Row * Bytes + Column / 8] &= ~Bit;
         if (SrcXor[Column / 8] & Bit)
            Xor[Row * Bytes + Column / 8] |= Bit;
      }
   }
   Shape->Flags = VIDEO_MODE_MONO_POINTER;
   Shape->WidthInBytes = Bytes;
   return TRUE;
}

/* Convert monochrome AND/XOR masks and 32-bit alpha cursors to a
 * padded premultiplied ARGB plane. ARGB cannot invert the screen, so
 * a monochrome shape that does needs the mono pointer or GDI. */
static BOOL
BuildArgbCursor(PVIDEO_POINTER_ATTRIBUTES Shape, SURFOBJ *Mask,
                SURFOBJ *Color, FLONG Flags)
{
   LONG Width, Height, Row, Column;

   if (Color)
   {
      if (!(Flags & SPS_ALPHA) || Color->iBitmapFormat != BMF_32BPP ||
          !Color->pvScan0)
         return FALSE;
      Width = Color->sizlBitmap.cx;
      Height = Color->sizlBitmap.cy;
   }
   else
   {
      if (!Mask || Mask->iBitmapFormat != BMF_1BPP || !Mask->pvScan0 ||
          (Mask->sizlBitmap.cy & 1))
         return FALSE;
      Width = Mask->sizlBitmap.cx;
      Height = Mask->sizlBitmap.cy / 2;
   }
   if (Width <= 0 || Height <= 0 ||
       Width > FRAMEBUF_CURSOR_SIDE || Height > FRAMEBUF_CURSOR_SIDE)
      return FALSE;

   for (Row = 0; Row < Height; ++Row)
   {
      PULONG Dest = (PULONG)Shape->Pixels + Row * FRAMEBUF_CURSOR_SIDE;
      if (Color)
      {
         memcpy(Dest, (BYTE *)Color->pvScan0 + Row * Color->lDelta,
                Width * sizeof(ULONG));
      }
      else
      {
         BYTE *And = (BYTE *)Mask->pvScan0 + Row * Mask->lDelta;
         BYTE *Xor = And + Height * Mask->lDelta;
         for (Column = 0; Column < Width; ++Column)
         {
            BYTE Bit = 0x80 >> (Column % 8);
            BOOL Transparent = And[Column / 8] & Bit;
            BOOL White = Xor[Column / 8] & Bit;
            if (Transparent && White)
               return FALSE;
            Dest[Column] = Transparent ? 0 : White ? 0xffffffff : 0xff000000;
         }
      }
   }
   Shape->Flags = VIDEO_MODE_COLOR_POINTER;
   Shape->WidthInBytes = FRAMEBUF_CURSOR_SIDE * sizeof(ULONG);
   return TRUE;
}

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
   IN FLONG fl)
{
   PPDEV Dev = (PPDEV)pso->dhpdev;
   PVIDEO_POINTER_ATTRIBUTES Shape;
   ULONG Returned;
   BOOL Built;

   /* IntEngSetPointerShape supplies the software cursor on decline. */
   if (!Dev)
      return SPS_DECLINE;
   Dev->SoftwarePointer = TRUE;
   if (!Dev->CursorShape)
      return SPS_DECLINE;

   if (!psoMask && !psoColor)
   {
      EngDeviceIoControl(Dev->hDriver, IOCTL_VIDEO_DISABLE_POINTER, NULL, 0,
                         NULL, 0, &Returned);
      Dev->SoftwarePointer = FALSE;
      return SPS_ACCEPT_NOEXCLUDE;
   }

   Shape = Dev->CursorShape;
   /* Clear padding left by a larger shape, including after a failed conversion. */
   memset(Shape, 0, FRAMEBUF_CURSOR_BYTES);
   if (!psoColor && Dev->MonoCursor)
      Built = BuildMonoCursor(Shape, psoMask);
   else
      Built = BuildArgbCursor(Shape, psoMask, psoColor, fl);
   if (!Built)
      return SPS_DECLINE;

   Shape->Width = Shape->Height = FRAMEBUF_CURSOR_SIDE;
   Shape->Enable = x != -1;
   Shape->Column = (SHORT)(x - xHot);
   Shape->Row = (SHORT)(y - yHot);
   if (EngDeviceIoControl(Dev->hDriver, IOCTL_VIDEO_SET_POINTER_ATTR,
                          Shape, FRAMEBUF_CURSOR_BYTES, NULL, 0, &Returned))
      return SPS_DECLINE;

   Dev->CursorHotSpot.x = xHot;
   Dev->CursorHotSpot.y = yHot;
   Dev->SoftwarePointer = FALSE;
   return SPS_ACCEPT_NOEXCLUDE;
}

VOID APIENTRY
DrvMovePointer(
   IN SURFOBJ *pso,
   IN LONG x,
   IN LONG y,
   IN RECTL *prcl)
{
   PPDEV Dev = (PPDEV)pso->dhpdev;
   VIDEO_POINTER_POSITION Position;
   ULONG Returned;

   if (!Dev || !Dev->CursorShape)
   {
      EngMovePointer(pso, x, y, prcl);
      return;
   }
   if (x == -1)
   {
      EngDeviceIoControl(Dev->hDriver, IOCTL_VIDEO_DISABLE_POINTER,
                         NULL, 0, NULL, 0, &Returned);
      return;
   }
   Position.Column = (SHORT)(x - Dev->CursorHotSpot.x);
   Position.Row = (SHORT)(y - Dev->CursorHotSpot.y);
   EngDeviceIoControl(Dev->hDriver, IOCTL_VIDEO_SET_POINTER_POSITION,
                      &Position, sizeof(Position), NULL, 0, &Returned);
}

#else

VOID FASTCALL
IntHideMousePointer(PPDEV ppdev, SURFOBJ *DestSurface)
{
   if (ppdev->PointerAttributes.Enable == FALSE)
   {
      return;
   }

   ppdev->PointerAttributes.Enable = FALSE;
   if (ppdev->PointerSaveSurface != NULL)
   {
      RECTL DestRect;
      POINTL SrcPoint;
      SURFOBJ *SaveSurface;
      SURFOBJ *MaskSurface;

      DestRect.left = max(ppdev->PointerAttributes.Column, 0);
      DestRect.top = max(ppdev->PointerAttributes.Row, 0);
      DestRect.right = min(
         ppdev->PointerAttributes.Column + ppdev->PointerAttributes.Width,
         ppdev->ScreenWidth - 1);
      DestRect.bottom = min(
         ppdev->PointerAttributes.Row + ppdev->PointerAttributes.Height,
         ppdev->ScreenHeight - 1);

      SrcPoint.x = max(-ppdev->PointerAttributes.Column, 0);
      SrcPoint.y = max(-ppdev->PointerAttributes.Row, 0);

      SaveSurface = EngLockSurface(ppdev->PointerSaveSurface);
      MaskSurface = EngLockSurface(ppdev->PointerMaskSurface);
      EngBitBlt(DestSurface, SaveSurface, MaskSurface, NULL, NULL,
                &DestRect, &SrcPoint, &SrcPoint, NULL, NULL, SRCCOPY);
      EngUnlockSurface(MaskSurface);
      EngUnlockSurface(SaveSurface);
   }
}

VOID FASTCALL
IntShowMousePointer(PPDEV ppdev, SURFOBJ *DestSurface)
{
   if (ppdev->PointerAttributes.Enable)
   {
      return;
   }

   ppdev->PointerAttributes.Enable = TRUE;

   /*
    * Copy the pixels under the cursor to temporary surface.
    */

   if (ppdev->PointerSaveSurface != NULL)
   {
      RECTL DestRect;
      POINTL SrcPoint;
      SURFOBJ *SaveSurface;

      SrcPoint.x = max(ppdev->PointerAttributes.Column, 0);
      SrcPoint.y = max(ppdev->PointerAttributes.Row, 0);

      DestRect.left = SrcPoint.x - ppdev->PointerAttributes.Column;
      DestRect.top = SrcPoint.y - ppdev->PointerAttributes.Row;
      DestRect.right = min(
         ppdev->PointerAttributes.Width,
         ppdev->ScreenWidth - ppdev->PointerAttributes.Column - 1);
      DestRect.bottom = min(
         ppdev->PointerAttributes.Height,
         ppdev->ScreenHeight - ppdev->PointerAttributes.Row - 1);

      SaveSurface = EngLockSurface(ppdev->PointerSaveSurface);
      EngBitBlt(SaveSurface, DestSurface, NULL, NULL, NULL,
                &DestRect, &SrcPoint, NULL, NULL, NULL, SRCCOPY);
      EngUnlockSurface(SaveSurface);
   }

   /*
    * Blit the cursor on the screen.
    */

   {
      RECTL DestRect;
      POINTL SrcPoint;
      SURFOBJ *ColorSurf;
      SURFOBJ *MaskSurf;

      DestRect.left = max(ppdev->PointerAttributes.Column, 0);
      DestRect.top = max(ppdev->PointerAttributes.Row, 0);
      DestRect.right = min(
         ppdev->PointerAttributes.Column + ppdev->PointerAttributes.Width,
         ppdev->ScreenWidth - 1);
      DestRect.bottom = min(
         ppdev->PointerAttributes.Row + ppdev->PointerAttributes.Height,
         ppdev->ScreenHeight - 1);

      SrcPoint.x = max(-ppdev->PointerAttributes.Column, 0);
      SrcPoint.y = max(-ppdev->PointerAttributes.Row, 0);

      MaskSurf = EngLockSurface(ppdev->PointerMaskSurface);
      if (ppdev->PointerColorSurface != NULL)
      {
         ColorSurf = EngLockSurface(ppdev->PointerColorSurface);
         EngBitBlt(DestSurface, ColorSurf, MaskSurf, NULL, ppdev->PointerXlateObject,
                   &DestRect, &SrcPoint, &SrcPoint, NULL, NULL, 0xAACC);
         EngUnlockSurface(ColorSurf);
      }
      else
      {
         /* FIXME */
         EngBitBlt(DestSurface, MaskSurf, NULL, NULL, ppdev->PointerXlateObject,
                   &DestRect, &SrcPoint, NULL, NULL, NULL, SRCAND);
         SrcPoint.y += ppdev->PointerAttributes.Height;
         EngBitBlt(DestSurface, MaskSurf, NULL, NULL, ppdev->PointerXlateObject,
                   &DestRect, &SrcPoint, NULL, NULL, NULL, SRCINVERT);
      }
      EngUnlockSurface(MaskSurf);
   }
}

/*
 * DrvSetPointerShape
 *
 * Sets the new pointer shape.
 *
 * Status
 *    @implemented
 */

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
   IN FLONG fl)
{
   PPDEV ppdev = (PPDEV)pso->dhpdev;
   SURFOBJ *TempSurfObj;

   IntHideMousePointer(ppdev, pso);

   if (ppdev->PointerColorSurface != NULL)
   {
      /* FIXME: Is this really needed? */
      TempSurfObj = EngLockSurface(ppdev->PointerColorSurface);
      EngFreeMem(TempSurfObj->pvBits);
      TempSurfObj->pvBits = NULL;
      EngUnlockSurface(TempSurfObj);

      EngDeleteSurface(ppdev->PointerColorSurface);
      ppdev->PointerColorSurface = NULL;
   }

   if (ppdev->PointerMaskSurface != NULL)
   {
      /* FIXME: Is this really needed? */
      TempSurfObj = EngLockSurface(ppdev->PointerMaskSurface);
      EngFreeMem(TempSurfObj->pvBits);
      TempSurfObj->pvBits = NULL;
      EngUnlockSurface(TempSurfObj);

      EngDeleteSurface(ppdev->PointerMaskSurface);
      ppdev->PointerMaskSurface = NULL;
   }

   if (ppdev->PointerSaveSurface != NULL)
   {
      EngDeleteSurface(ppdev->PointerSaveSurface);
      ppdev->PointerSaveSurface = NULL;
   }

   /*
    * See if we are being asked to hide the pointer.
    */

   if (psoMask == NULL)
   {
      return SPS_ACCEPT_EXCLUDE;
   }

   ppdev->PointerHotSpot.x = xHot;
   ppdev->PointerHotSpot.y = yHot;

   ppdev->PointerXlateObject = pxlo;
   ppdev->PointerAttributes.Column = x - xHot;
   ppdev->PointerAttributes.Row = y - yHot;
   ppdev->PointerAttributes.Width = psoMask->lDelta << 3;
   ppdev->PointerAttributes.Height = (psoMask->cjBits / psoMask->lDelta) >> 1;

   if (psoColor != NULL)
   {
      SIZEL Size;
      PBYTE Bits;

      Size.cx = ppdev->PointerAttributes.Width;
      Size.cy = ppdev->PointerAttributes.Height;
      Bits = EngAllocMem(0, psoColor->cjBits, ALLOC_TAG);
      memcpy(Bits, psoColor->pvBits, psoColor->cjBits);

      ppdev->PointerColorSurface = (HSURF)EngCreateBitmap(Size,
         psoColor->lDelta, psoColor->iBitmapFormat, 0, Bits);
   }

   {
      SIZEL Size;
      PBYTE Bits;

      Size.cx = ppdev->PointerAttributes.Width;
      Size.cy = ppdev->PointerAttributes.Height << 1;
      Bits = EngAllocMem(0, psoMask->cjBits, ALLOC_TAG);
      memcpy(Bits, psoMask->pvBits, psoMask->cjBits);

      ppdev->PointerMaskSurface = (HSURF)EngCreateBitmap(Size,
         psoMask->lDelta, psoMask->iBitmapFormat, 0, Bits);
   }

   /*
    * Create surface for saving the pixels under the cursor.
    */

   {
      SIZEL Size;
      LONG lDelta;

      Size.cx = ppdev->PointerAttributes.Width;
      Size.cy = ppdev->PointerAttributes.Height;

      switch (pso->iBitmapFormat)
      {
         case BMF_8BPP: lDelta = Size.cx; break;
         case BMF_16BPP: lDelta = Size.cx << 1; break;
         case BMF_24BPP: lDelta = Size.cx * 3; break;
         case BMF_32BPP: lDelta = Size.cx << 2; break;
      }

      ppdev->PointerSaveSurface = (HSURF)EngCreateBitmap(
         Size, lDelta, pso->iBitmapFormat, BMF_NOZEROINIT, NULL);
   }

   IntShowMousePointer(ppdev, pso);

   return SPS_ACCEPT_EXCLUDE;
}

/*
 * DrvMovePointer
 *
 * Moves the pointer to a new position and ensures that GDI does not interfere
 * with the display of the pointer.
 *
 * Status
 *    @implemented
 */

VOID APIENTRY
DrvMovePointer(
   IN SURFOBJ *pso,
   IN LONG x,
   IN LONG y,
   IN RECTL *prcl)
{
   PPDEV ppdev = (PPDEV)pso->dhpdev;
   BOOL WasVisible;

   WasVisible = ppdev->PointerAttributes.Enable;
   if (WasVisible)
   {
      IntHideMousePointer(ppdev, pso);
   }

   if (x == -1)
   {
      return;
   }

   ppdev->PointerAttributes.Column = x - ppdev->PointerHotSpot.x;
   ppdev->PointerAttributes.Row = y - ppdev->PointerHotSpot.y;

   if (WasVisible)
   {
      IntShowMousePointer(ppdev, pso);
   }
}

#endif
