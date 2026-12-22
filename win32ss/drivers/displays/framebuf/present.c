/* SPDX-License-Identifier: GPL-2.0-or-later
 * GPU presentation of OpenGL windows. The ICD renders into a linear buffer
 * of the radeon KMS subset and asks, with ExtEscape(RDRM_PRESENT_ESCAPE),
 * for it to be shown in its window. The miniport copies the window's
 * visible rectangles from that buffer to the framebuffer before the escape
 * returns. The rectangles come from a WNDOBJ that the ICD set up with
 * ExtEscape(WNDOBJ_SETUP), as XDDM OpenGL drivers track their windows.
 * win32k updates it and calls FbWindowChanged under the device lock, which
 * the escape also holds, so the clip matches what GDI has drawn.
 *
 * GDI draws a pointer the miniport cannot show (a colour one without
 * alpha, say) into the screen itself, as a sprite, and keeps it out of what
 * it draws. A GPU copy would overwrite it. WO_SPRITE_NOTIFY has GDI say,
 * under the device lock, when a sprite comes over a window and when none is
 * left, as on Windows; such a window is not presented and the ICD draws the
 * frame through GDI instead.
 *
 * The GPU writes the framebuffer, not the shadow. Those rectangles are
 * stale in the shadow until GDI next draws there or reads from there; see
 * FbStaleSync in shadow.c.
 */
#include "framebuf.h"
#include "upload.h"
#include "../../miniport/radeon/drm/rdrm_proto.h"

/* EBUSY from the miniport: the GPU is still rendering the buffer. It gives
 * up on its own after RDRM_HANG_US, so this only bounds a broken miniport. */
#define FB_PRESENT_RETRIES 4000

typedef struct
{
   RDRM_HEADER Header;
   RDRM_PRESENT Present;
   RDRM_RECT Rects[RDRM_MAX_PRESENT_RECTS];
   RDRM_STATS Room; /* the miniport wants room for its largest reply */
} FB_PRESENT_REQUEST;

/* WOC_DELETE: the window is destroyed, or the display mode changes and
 * this PDEV goes. GDI frees the WNDOBJ after this returns.
 * WOC_SPRITE_OVERLAP / WOC_SPRITE_NO_OVERLAP: a sprite came over the
 * window's visible part, or the last one left it. */
static VOID CALLBACK
FbWindowChanged(WNDOBJ *Window, FLONG Flags)
{
   PPDEV Dev;
   ULONG I;

   if (!Window || !(Flags & (WOC_DELETE | WOC_SPRITE_OVERLAP | WOC_SPRITE_NO_OVERLAP)))
      return;
   Dev = Window->pvConsumer;
   for (I = 0; Dev && I < FB_MAX_WINDOWS; ++I)
   {
      if (Dev->Windows[I] != Window)
         continue;
      if (Flags & WOC_DELETE)
         Dev->Windows[I] = NULL;
      Dev->WindowSprites[I] = (Flags & WOC_SPRITE_OVERLAP) != 0;
   }
}

/* ExtEscape(WNDOBJ_SETUP): In is the HWND as 64 bits. */
ULONG
FbWindowSetup(PPDEV Dev, SURFOBJ *Surface, ULONG InSize, PVOID In)
{
   ULONGLONG Handle;
   WNDOBJ *Window;
   ULONG I, Free = FB_MAX_WINDOWS;

   if (!(Dev->BlitCaps & FB_BLIT_COPY) || !In || InSize != sizeof(Handle))
      return 0;
   RtlCopyMemory(&Handle, In, sizeof(Handle));
   for (I = 0; I < FB_MAX_WINDOWS; ++I)
   {
      if (Dev->Windows[I] && Dev->WindowHandles[I] == Handle)
         return 1;
      if (!Dev->Windows[I] && Free == FB_MAX_WINDOWS)
         Free = I;
   }
   if (Free == FB_MAX_WINDOWS)
      return 0;
   Window = EngCreateWnd(Surface, (HWND)(ULONG_PTR)Handle, FbWindowChanged,
                         WO_RGN_CLIENT | WO_SPRITE_NOTIFY, 0);
   if (!Window || Window == (WNDOBJ *)-1)
      return 0;
   Dev->Windows[Free] = Window;
   Dev->WindowHandles[Free] = Handle;
   Dev->WindowSprites[Free] = FALSE;
   /* GDI sends the window's state, a sprite over it included, from here. */
   WNDOBJ_vSetConsumer(Window, Dev);
   return 1;
}

/* The PDEV goes away. GDI has deleted its WNDOBJs before a mode change;
 * any left stop pointing at it. */
VOID
FbWindowsDisable(PPDEV Dev)
{
   ULONG I;
   for (I = 0; I < FB_MAX_WINDOWS; ++I)
      if (Dev->Windows[I])
      {
         WNDOBJ_vSetConsumer(Dev->Windows[I], NULL);
         Dev->Windows[I] = NULL;
      }
}

/* Send the queued rectangles. They are on the screen, and stale in the
 * shadow, if this returns TRUE. */
static BOOL
FbSendPresent(PPDEV Dev, FB_PRESENT_REQUEST *R)
{
   ULONG Size = sizeof(R->Header) + sizeof(R->Present) + R->Present.Count * sizeof(RDRM_RECT);
   ULONG Returned, I, Try;

   if (!R->Present.Count)
      return TRUE;
   for (Try = 0; Try < FB_PRESENT_RETRIES; ++Try)
   {
      R->Header.Protocol = RDRM_PROTOCOL;
      R->Header.Command = RDRM_CMD_PRESENT;
      R->Header.Size = Size - sizeof(R->Header);
      R->Header.Result = 0;
      Returned = 0;
      if (EngDeviceIoControl(Dev->hDriver, IOCTL_RADEON_DRM, R, Size, R, sizeof(*R), &Returned) ||
          Returned < sizeof(R->Header))
         return FALSE;
      if (R->Header.Result != -RDRM_EBUSY)
         break;
   }
   if (R->Header.Result)
      return FALSE;
   for (I = 0; I < R->Present.Count; ++I)
   {
      RECTL Rect = {R->Rects[I].Left, R->Rects[I].Top, R->Rects[I].Right, R->Rects[I].Bottom};
      FbStaleAdd(Dev, &Rect);
   }
   ++Dev->Presents;
   R->Present.Count = 0;
   return TRUE;
}

static BOOL
FbQueuePresent(PPDEV Dev, FB_PRESENT_REQUEST *R, const RECTL *Bounds, const RECTL *Part)
{
   RDRM_RECT *Out = &R->Rects[R->Present.Count];
   Out->Left = max(Bounds->left, Part->left);
   Out->Top = max(Bounds->top, Part->top);
   Out->Right = min(Bounds->right, Part->right);
   Out->Bottom = min(Bounds->bottom, Part->bottom);
   if (Out->Left >= Out->Right || Out->Top >= Out->Bottom)
      return TRUE;
   if (++R->Present.Count < RDRM_MAX_PRESENT_RECTS)
      return TRUE;
   return FbSendPresent(Dev, R);
}

/* ExtEscape(RDRM_PRESENT_ESCAPE). Returns 1 if the window shows the buffer,
 * RDRM_PRESENT_SETUP if this PDEV does not track the window. */
ULONG
FbPresent(PPDEV Dev, ULONG InSize, PVOID In)
{
   struct { ULONG c; RECTL arcl[16]; } Enum;
   RDRM_PRESENT_WINDOW Request;
   FB_PRESENT_REQUEST *R;
   WNDOBJ *Window;
   CLIPOBJ *Clip;
   RECTL Bounds;
   ULONG I;
   BOOL More, Ok = TRUE;

   if (!In || InSize != sizeof(Request) || !Dev->ShadowLive)
      return 0;
   RtlCopyMemory(&Request, In, sizeof(Request));
   for (I = 0; I < FB_MAX_WINDOWS; ++I)
      if (Dev->Windows[I] && Dev->WindowHandles[I] == Request.Window)
         break;
   if (I == FB_MAX_WINDOWS)
      return RDRM_PRESENT_SETUP;
   /* A sprite is over the window: the caller draws through GDI, which
    * keeps it. */
   if (Dev->WindowSprites[I])
      return 0;
   Window = Dev->Windows[I];
   if (!Request.Width || !Request.Height)
      return 0;
   /* The buffer covers the client area from its top left corner. */
   Bounds.left = max(Window->rclClient.left, 0);
   Bounds.top = max(Window->rclClient.top, 0);
   Bounds.right = (LONG)min((LONGLONG)min(Window->rclClient.right, (LONG)Dev->ScreenWidth),
                            (LONGLONG)Window->rclClient.left + Request.Width);
   Bounds.bottom = (LONG)min((LONGLONG)min(Window->rclClient.bottom, (LONG)Dev->ScreenHeight),
                             (LONGLONG)Window->rclClient.top + Request.Height);
   if (Bounds.left >= Bounds.right || Bounds.top >= Bounds.bottom)
      return 1;

   R = EngAllocMem(0, sizeof(*R), ALLOC_TAG);
   if (!R)
      return 0;
   R->Present.Handle = Request.Handle;
   R->Present.Pitch = Request.Pitch;
   R->Present.Width = Request.Width;
   R->Present.Height = Request.Height;
   R->Present.X = Window->rclClient.left;
   R->Present.Y = Window->rclClient.top;
   R->Present.Count = 0;
   R->Present.Reserved = 0;
   Clip = &Window->coClient;
   if (Clip->iDComplexity == DC_TRIVIAL)
      Ok = FbQueuePresent(Dev, R, &Bounds, &Bounds);
   else if (Clip->iDComplexity == DC_RECT)
      Ok = FbQueuePresent(Dev, R, &Bounds, &Clip->rclBounds);
   else
   {
      WNDOBJ_cEnumStart(Window, CT_RECTANGLES, CD_ANY, 0);
      do
      {
         More = WNDOBJ_bEnum(Window, sizeof(Enum), (ULONG *)&Enum);
         for (I = 0; Ok && I < Enum.c; ++I)
            Ok = FbQueuePresent(Dev, R, &Bounds, &Enum.arcl[I]);
      } while (Ok && More);
   }
   if (Ok)
      Ok = FbSendPresent(Dev, R);
   EngFreeMem(R);
   return Ok ? 1 : 0;
}
