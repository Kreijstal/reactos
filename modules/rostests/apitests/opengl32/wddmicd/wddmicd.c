/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A minimal OpenGL ICD that records how opengl32 loads it
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <stdarg.h>
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include "wddmicd.h"

typedef ULONG_PTR DHGLRC;
typedef VOID (APIENTRY *PFN_GETADAPTERLUID)(HDC hdc, LUID *pLuid);

static WDDMICD_STATE g_State;
static PROC g_Callbacks[16];

BOOL WINAPI DrvValidateVersion(ULONG Version)
{
    g_State.ValidateVersionCalls++;
    g_State.ValidatedVersion = Version;
    return TRUE;
}

VOID WINAPI DrvSetCallbackProcs(INT nProcs, PROC *pProcs)
{
    INT i;

    g_State.SetCallbackProcsCalls++;
    g_State.CallbackCount = nProcs;
    for (i = 0; i < nProcs && i < (INT)ARRAYSIZE(g_Callbacks); i++)
        g_Callbacks[i] = pProcs[i];
}

LONG WINAPI DrvDescribePixelFormat(HDC hdc, INT iFormat, ULONG cjpfd, PIXELFORMATDESCRIPTOR *ppfd)
{
    g_State.DescribePixelFormatCalls++;
    if (ppfd && iFormat == 1 && cjpfd >= sizeof(*ppfd))
    {
        ZeroMemory(ppfd, sizeof(*ppfd));
        ppfd->nSize = sizeof(*ppfd);
        ppfd->nVersion = 1;
        ppfd->dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        ppfd->iPixelType = PFD_TYPE_RGBA;
        ppfd->cColorBits = 32;
        ppfd->cDepthBits = 24;
        ppfd->cAuxBuffers = WDDMICD_PIXELFORMAT_MARKER;
        ppfd->iLayerType = PFD_MAIN_PLANE;
    }
    return 1;
}

BOOL WINAPI DrvSetPixelFormat(HDC hdc, LONG iFormat) { return iFormat == 1; }
BOOL WINAPI DrvCopyContext(DHGLRC Src, DHGLRC Dst, UINT Mask) { return FALSE; }
DHGLRC WINAPI DrvCreateContext(HDC hdc) { return 0; }
DHGLRC WINAPI DrvCreateLayerContext(HDC hdc, INT Layer) { return 0; }
BOOL WINAPI DrvDeleteContext(DHGLRC hglrc) { return FALSE; }
BOOL WINAPI DrvDescribeLayerPlane(HDC hdc, INT a, INT b, UINT c, LPLAYERPLANEDESCRIPTOR d) { return FALSE; }
INT WINAPI DrvGetLayerPaletteEntries(HDC hdc, INT a, INT b, INT c, COLORREF *d) { return 0; }
PROC WINAPI DrvGetProcAddress(LPCSTR Name) { return NULL; }
BOOL WINAPI DrvRealizeLayerPalette(HDC hdc, INT a, BOOL b) { return FALSE; }
BOOL WINAPI DrvReleaseContext(DHGLRC hglrc) { return FALSE; }
PVOID WINAPI DrvSetContext(HDC hdc, DHGLRC hglrc, PVOID Callback) { return NULL; }
INT WINAPI DrvSetLayerPaletteEntries(HDC hdc, INT a, INT b, INT c, CONST COLORREF *d) { return 0; }
BOOL WINAPI DrvShareLists(DHGLRC a, DHGLRC b) { return FALSE; }
BOOL WINAPI DrvSwapBuffers(HDC hdc) { return FALSE; }
BOOL WINAPI DrvSwapLayerBuffers(HDC hdc, UINT Planes) { return FALSE; }

VOID WINAPI WddmIcdGetState(WDDMICD_STATE *State)
{
    *State = g_State;
}

/* Calls the GetAdapterLuid callback (the sixth one) that opengl32 passed */
BOOL WINAPI WddmIcdGetAdapterLuid(HDC hdc, LUID *Luid)
{
    if (g_State.CallbackCount < 6 || !g_Callbacks[5])
        return FALSE;
    ((PFN_GETADAPTERLUID)g_Callbacks[5])(hdc, Luid);
    return TRUE;
}
