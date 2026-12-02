/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     State shared between the WDDM test ICD and opengl32_apitest
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#pragma once

/* cAuxBuffers of the one pixel format the test ICD describes */
#define WDDMICD_PIXELFORMAT_MARKER  3

typedef struct _WDDMICD_STATE
{
    ULONG ValidateVersionCalls;
    ULONG ValidatedVersion;
    ULONG SetCallbackProcsCalls;
    INT CallbackCount;
    ULONG DescribePixelFormatCalls;
} WDDMICD_STATE;

typedef VOID (WINAPI *PFN_WDDMICD_GETSTATE)(WDDMICD_STATE *State);
typedef BOOL (WINAPI *PFN_WDDMICD_GETADAPTERLUID)(HDC hdc, LUID *Luid);
