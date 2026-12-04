/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS user32.dll
 * FILE:            win32ss/user/user32/misc/stubs.c
 * PURPOSE:         User32.dll stubs
 * PROGRAMMER:      Casper S. Hornstrup (chorns@users.sourceforge.net)
 * NOTES:           If you implement a function, remove it from this file
 * UPDATE HISTORY:
 *      08-F05-2001  CSH  Created
 */

#include <user32.h>

WINE_DEFAULT_DEBUG_CHANNEL(user32);

/*
 * @unimplemented
 */
DWORD
WINAPI
WaitForInputIdle(
  HANDLE hProcess,
  DWORD dwMilliseconds)
{
// Need to call NtQueryInformationProcess and send ProcessId not hProcess.
  return NtUserWaitForInputIdle(hProcess, dwMilliseconds, FALSE);
}

/******************************************************************************
 * SetDebugErrorLevel [USER32.@]
 * Sets the minimum error level for generating debugging events
 *
 * PARAMS
 *    dwLevel [I] Debugging error level
 *
 * @unimplemented
 */
VOID
WINAPI
SetDebugErrorLevel( DWORD dwLevel )
{
    FIXME("(%lu): stub\n", dwLevel);
}


/*
 * @implemented
 */
DWORD
WINAPI
GetAppCompatFlags(HTASK hTask)
{
    PCLIENTINFO pci = GetWin32ClientInfo();

    return pci->dwCompatFlags;
}

/*
 * @implemented
 */
DWORD
WINAPI
GetAppCompatFlags2(HTASK hTask)
{
    PCLIENTINFO pci = GetWin32ClientInfo();

    return pci->dwCompatFlags2;
}

/*
 * @unimplemented
 */
VOID
WINAPI
LoadLocalFonts ( VOID )
{
  UNIMPLEMENTED;
}

/*
 * @unimplemented
 */
VOID
WINAPI
LoadRemoteFonts ( VOID )
{
  UNIMPLEMENTED;
}

/*
 * @unimplemented
 */
VOID
WINAPI
RegisterSystemThread ( DWORD flags, DWORD reserved )
{
  UNIMPLEMENTED;
}


/*
 * @implemented
 */
UINT
WINAPI
UserRealizePalette ( HDC hDC )
{
  return NtUserxRealizePalette(hDC);
}


/*************************************************************************
 *		SetSysColorsTemp (USER32.@) (Wine 10/22/2008)
 *
 * UNDOCUMENTED !!
 *
 * Called by W98SE desk.cpl Control Panel Applet:
 * handle = SetSysColorsTemp(ptr, ptr, nCount);     ("set" call)
 * result = SetSysColorsTemp(NULL, NULL, handle);   ("restore" call)
 *
 * pPens is an array of COLORREF values, which seems to be used
 * to indicate the color values to create new pens with.
 *
 * pBrushes is an array of solid brush handles (returned by a previous
 * CreateSolidBrush), which seems to contain the brush handles to set
 * for the system colors.
 *
 * n seems to be used for
 *   a) indicating the number of entries to operate on (length of pPens,
 *      pBrushes)
 *   b) passing the handle that points to the previously used color settings.
 *      I couldn't figure out in hell what kind of handle this is on
 *      Windows. I just use a heap handle instead. Shouldn't matter anyway.
 *
 * RETURNS
 *     heap handle of our own copy of the current syscolors in case of
 *                 "set" call, i.e. pPens, pBrushes != NULL.
 *     TRUE (unconditionally !) in case of "restore" call,
 *          i.e. pPens, pBrushes == NULL.
 *     FALSE in case of either pPens != NULL and pBrushes == NULL
 *          or pPens == NULL and pBrushes != NULL.
 *
 * I'm not sure whether this implementation is 100% correct. [AM]
 */

static HPEN SysColorPens[COLOR_MENUBAR + 1];
static HBRUSH SysColorBrushes[COLOR_MENUBAR + 1];

DWORD_PTR
WINAPI
SetSysColorsTemp(const COLORREF *pPens,
                 const HBRUSH *pBrushes,
				 DWORD_PTR n)
{
    DWORD i;

    if (pPens && pBrushes) /* "set" call */
    {
        /* allocate our structure to remember old colors */
        LPVOID pOldCol = HeapAlloc(GetProcessHeap(), 0, sizeof(DWORD)+n*sizeof(HPEN)+n*sizeof(HBRUSH));
        LPVOID p = pOldCol;
        *(DWORD_PTR *)p = n; p = (char*)p + sizeof(DWORD);
        memcpy(p, SysColorPens, n*sizeof(HPEN)); p = (char*)p + n*sizeof(HPEN);
        memcpy(p, SysColorBrushes, n*sizeof(HBRUSH)); p = (char*)p + n*sizeof(HBRUSH);

        for (i=0; i < n; i++)
        {
            SysColorPens[i] = CreatePen( PS_SOLID, 1, pPens[i] );
            SysColorBrushes[i] = pBrushes[i];
        }

        return (DWORD_PTR) pOldCol;
    }
    if (!pPens && !pBrushes) /* "restore" call */
    {
        LPVOID pOldCol = (LPVOID)n;
        LPVOID p = pOldCol;
        DWORD nCount = *(DWORD *)p;
        p = (char*)p + sizeof(DWORD);

        for (i=0; i < nCount; i++)
        {
            DeleteObject(SysColorPens[i]);
            SysColorPens[i] = *(HPEN *)p; p = (char*)p + sizeof(HPEN);
        }
        for (i=0; i < nCount; i++)
        {
            SysColorBrushes[i] = *(HBRUSH *)p; p = (char*)p + sizeof(HBRUSH);
        }
        /* get rid of storage structure */
        HeapFree(GetProcessHeap(), 0, pOldCol);

        return TRUE;
    }
    return FALSE;
}

/*
 * @unimplemented
 */
HDESK
WINAPI
GetInputDesktop ( VOID )
{
  UNIMPLEMENTED;
  return FALSE;
}

/*
 * @unimplemented
 */
BOOL
WINAPI
GetAccCursorInfo ( PCURSORINFO pci )
{
  UNIMPLEMENTED;
  return FALSE;
}

/*
 * @unimplemented
 */
LONG
WINAPI
CsrBroadcastSystemMessageExW(
    DWORD dwflags,
    LPDWORD lpdwRecipients,
    UINT uiMessage,
    WPARAM wParam,
    LPARAM lParam,
    PBSMINFO pBSMInfo)
{
  UNIMPLEMENTED;
  return FALSE;
}

/*
 * @implemented
 */
UINT
WINAPI
GetRawInputDeviceInfoA(
    _In_opt_ HANDLE hDevice,
    _In_ UINT uiCommand,
    _Inout_opt_ LPVOID pData,
    _Inout_ PUINT pcbSize)
{
    UINT Ret;
    LPVOID pDataW = pData;
    UINT cbSize = *pcbSize;

    if (uiCommand == RIDI_DEVICENAME && pData)
    {
        pDataW = HeapAlloc(GetProcessHeap(), 0, cbSize * sizeof(WCHAR));
        if (!pDataW)
        {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return (UINT)-1;
        }
    }

    Ret = NtUserGetRawInputDeviceInfo(hDevice, uiCommand, pDataW, &cbSize);
    if (Ret >= 0 && uiCommand == RIDI_DEVICENAME && pDataW)
    {
        if (WideCharToMultiByte(CP_THREAD_ACP, 0, pDataW, cbSize, pData, *pcbSize, NULL, NULL) == 0)
            Ret = (UINT)-1;
    }
    if (pData != pDataW)
        HeapFree(GetProcessHeap(), 0, pDataW);
    *pcbSize = cbSize;
    return Ret;
}

/*
 * @unimplemented
 */
BOOL
WINAPI
AlignRects(LPRECT rect, DWORD b, DWORD c, DWORD d)
{
  UNIMPLEMENTED;
  return FALSE;
}

/*
 * @implemented
 */
LRESULT
WINAPI
DefRawInputProc(
    PRAWINPUT* paRawInput,
    INT nInput,
    UINT cbSizeHeader)
{
  if (cbSizeHeader == sizeof(RAWINPUTHEADER))
     return S_OK;
  return 1;
}

/*
 * @implemented
 */
UINT
WINAPI
DECLSPEC_HOTPATCH
GetRawInputBuffer(
    _In_opt_ PRAWINPUT pData,
    _Inout_ PUINT pcbSize,
    _In_ UINT cbSizeHeader)
{
    PCLIENTTHREADINFO pcti = GetWin32ClientInfo()->pClientThreadInfo;

    if (!pcbSize || cbSizeHeader != sizeof(RAWINPUTHEADER))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return (UINT)-1;
    }

    if (!pcti || !(pcti->fsWakeBits & QS_RAWINPUT))
    {
        *pcbSize = 0;
        return 0;
    }

    return NtUserGetRawInputBuffer(pData, pcbSize, cbSizeHeader);
}

/*
 * @unimplemented
 */
BOOL WINAPI DisplayExitWindowsWarnings(ULONG flags)
{
  UNIMPLEMENTED;
  return FALSE;
}

/*
 * @unimplemented
 */
BOOL WINAPI ReasonCodeNeedsBugID(ULONG reasoncode)
{
  UNIMPLEMENTED;
  return FALSE;
}

/*
 * @unimplemented
 */
BOOL WINAPI ReasonCodeNeedsComment(ULONG reasoncode)
{
  UNIMPLEMENTED;
  return FALSE;
}

/*
 * @unimplemented
 */
BOOL WINAPI CtxInitUser32(VOID)
{
  UNIMPLEMENTED;
  return FALSE;
}

/*
 * @unimplemented
 */
BOOL WINAPI EnterReaderModeHelper(HWND hwnd)
{
  UNIMPLEMENTED;
  return FALSE;
}

/*
 * @unimplemented
 */
VOID WINAPI InitializeLpkHooks(FARPROC *hookfuncs)
{
  UNIMPLEMENTED;
}

/*
 * @unimplemented
 */
WORD WINAPI InitializeWin32EntryTable(UCHAR* EntryTablePlus0x1000)
{
  UNIMPLEMENTED;
  return FALSE;
}

/*
 * @unimplemented
 */
VOID WINAPI AllowForegroundActivation(VOID)
{
  UNIMPLEMENTED;
}

/*
 * @unimplemented
 */
VOID WINAPI ShowStartGlass(DWORD unknown)
{
  UNIMPLEMENTED;
}

/*
 * @implemented
 */
DWORD WINAPI GetMenuIndex(HMENU hMenu, HMENU hSubMenu)
{
  return NtUserGetMenuIndex(hMenu, hSubMenu);
}

/*
 * @unimplemented
 */
DWORD WINAPI UserRegisterWowHandlers(PVOID Unknown1, PVOID Unknown2)
{
  UNIMPLEMENTED;
  return 0;
}

BOOL
WINAPI
BuildReasonArray(PVOID Pointer)
{
    UNIMPLEMENTED;
    return FALSE;
}

VOID
WINAPI
CreateSystemThreads(DWORD Unused)
{
    /* Thread call for remote processes (non-CSRSS) only */
    NtUserxCreateSystemThreads(TRUE);
    ExitThread(0);
}

BOOL
WINAPI
DestroyReasons(PVOID Pointer)
{
    UNIMPLEMENTED;
    return FALSE;
}

NTSTATUS
WINAPI
DeviceEventWorker(HWND hwnd, WPARAM wParam, LPARAM lParam, DWORD Data, ULONG_PTR *uResult)
{
    USER_API_MESSAGE ApiMessage;
    PUSER_DEVICE_EVENT_MSG pusem = &ApiMessage.Data.DeviceEventMsg;

    pusem->hwnd = TO_LPC_HANDLE(hwnd);
    pusem->wParam = wParam;
    pusem->lParam = lParam;
    pusem->Data = Data;
    pusem->Result = 0;

    TRACE("DeviceEventWorker : hwnd %p, wParam %d, lParam %d, Data %d, uResult %p\n", hwnd, wParam, lParam, Data, uResult);

    if ( lParam == 0 )
    {
        CsrClientCallServer( (PCSR_API_MESSAGE)&ApiMessage,
                              NULL,
                              CSR_CREATE_API_NUMBER( USERSRV_SERVERDLL_INDEX, UserpDeviceEvent ),
                              sizeof(*pusem) );
    }
    else
    {
        PCSR_CAPTURE_BUFFER pcsrcb = NULL;
        PDEV_BROADCAST_HDR pdev_br = (PDEV_BROADCAST_HDR)lParam;
        ULONG BufferSize = pdev_br->dbch_size;

        pcsrcb = CsrAllocateCaptureBuffer( 1, BufferSize );

        if ( !pcsrcb )
        {
            return STATUS_NO_MEMORY;
        }

        CsrCaptureMessageBuffer( pcsrcb, (PVOID)lParam, BufferSize, (PVOID*)&pusem->lParam );

        CsrClientCallServer( (PCSR_API_MESSAGE)&ApiMessage,
                              pcsrcb,
                              CSR_CREATE_API_NUMBER( USERSRV_SERVERDLL_INDEX, UserpDeviceEvent ),
                              sizeof(*pusem) );

        CsrFreeCaptureBuffer( pcsrcb );
    }

    if (NT_SUCCESS(ApiMessage.Status))
    {
        *uResult = pusem->Result;
    }

    return ApiMessage.Status;
}

BOOL
WINAPI
GetReasonTitleFromReasonCode(DWORD dw1, DWORD dw2, DWORD dw3)
{
    UNIMPLEMENTED;
    return FALSE;
}

BOOL
WINAPI
IsSETEnabled(VOID)
{
    /*
     * Determines whether the Shutdown Event Tracker is enabled.
     *
     * See http://undoc.airesoft.co.uk/user32.dll/IsSETEnabled.php
     * for more information.
     */
    UNIMPLEMENTED;
    return FALSE;
}

BOOL
WINAPI
RecordShutdownReason(DWORD dw0)
{
    UNIMPLEMENTED;
    return FALSE;
}

BOOL
WINAPI
UserLpkTabbedTextOut(
    DWORD dw1,
    DWORD dw2,
    DWORD dw3,
    DWORD dw4,
    DWORD dw5,
    DWORD dw6,
    DWORD dw7,
    DWORD dw8,
    DWORD dw9,
    DWORD dw10,
    DWORD dw11,
    DWORD dw12)
{
    UNIMPLEMENTED;
    return FALSE;
}

BOOL
WINAPI
Win32PoolAllocationStats(DWORD dw1, DWORD dw2, DWORD dw3, DWORD dw4, DWORD dw5)
{
    UNIMPLEMENTED;
    return FALSE;
}


/* DPI-aware variants of pre-existing window APIs and the timer extension.
 * Real per-thread/window DPI is in win32k; these forward to the
 * non-DPI primitives so callers operate as if at the default 96-DPI. */

BOOL WINAPI SystemParametersInfoForDpi(UINT uiAction, UINT uiParam, PVOID pvParam, UINT fWinIni, UINT dpi);

/* The frame, caption and menu sizes are the non-client metrics at that DPI */
BOOL WINAPI AdjustWindowRectExForDpi(LPRECT lpRect, DWORD dwStyle, BOOL bMenu, DWORD dwExStyle, UINT dpi)
{
    NONCLIENTMETRICSW Ncm;
    int Adjust = 0;

    Ncm.cbSize = sizeof(Ncm);
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
        return FALSE;

    if ((dwExStyle & (WS_EX_STATICEDGE | WS_EX_DLGMODALFRAME)) == WS_EX_STATICEDGE)
        Adjust = 1; /* the outer frame is always there */
    else if ((dwExStyle & WS_EX_DLGMODALFRAME) || (dwStyle & (WS_THICKFRAME | WS_DLGFRAME)))
        Adjust = 2; /* outer frame */

    if (dwStyle & WS_THICKFRAME)
    {
        Adjust += Ncm.iBorderWidth; /* the resize border */
#if (WINVER >= 0x0600)
        Adjust += Ncm.iPaddedBorderWidth;
#endif
    }
    if ((dwStyle & (WS_BORDER | WS_DLGFRAME)) || (dwExStyle & WS_EX_DLGMODALFRAME))
        Adjust++; /* the other border */

    InflateRect(lpRect, Adjust, Adjust);

    if ((dwStyle & WS_CAPTION) == WS_CAPTION)
    {
        if (dwExStyle & WS_EX_TOOLWINDOW)
            lpRect->top -= Ncm.iSmCaptionHeight + 1;
        else
            lpRect->top -= Ncm.iCaptionHeight + 1;
    }
    if (bMenu)
        lpRect->top -= Ncm.iMenuHeight + 1;

    if (dwExStyle & WS_EX_CLIENTEDGE)
        InflateRect(lpRect, GetSystemMetrics(SM_CXEDGE), GetSystemMetrics(SM_CYEDGE));

    return TRUE;
}

/* DPI awareness contexts.
 *
 * A DPI_AWARENESS_CONTEXT is either one of the documented pseudo handles
 * (-1 .. -5) or the value Windows 10 hands out for them:
 *   bits 0-3   DPI_AWARENESS
 *   bits 4-7   version (1, or 2 for per-monitor v2)
 *   bits 8-16  DPI (96 for unaware, the system DPI for system aware,
 *              0 for per-monitor aware)
 *   bit 30     GDI scaled, bit 31 "process context" (returned by
 *              SetThreadDpiAwarenessContext when no thread context was set).
 * Everything else must be zero. */
#define DPI_CONTEXT_AWARENESS(ctx)   ((ctx) & 0x0f)
#define DPI_CONTEXT_VERSION(ctx)     (((ctx) & 0xf0) >> 4)
#define DPI_CONTEXT_DPI(ctx)         (((ctx) & 0x1ff00) >> 8)
#define DPI_CONTEXT_FLAGS(ctx)       ((ctx) & 0xfffe0000)
#define DPI_CONTEXT_FLAG_GDISCALED   0x40000000
#define DPI_CONTEXT_FLAG_PROCESS     0x80000000
#define DPI_CONTEXT_FLAG_VALID_MASK  (DPI_CONTEXT_FLAG_PROCESS | DPI_CONTEXT_FLAG_GDISCALED)
#define MAKE_DPI_CONTEXT(awareness, version, dpi, flags) \
    ((awareness) | ((version) << 4) | ((dpi) << 8) | (flags))

#if (_WIN32_WINNT < 0x0605)
UINT WINAPI GetDpiForSystem(VOID); /* user32_vista/dpi.c */
#endif

static ULONG
DpipContextValue(DPI_AWARENESS_CONTEXT Context)
{
    switch ((LONG_PTR)Context)
    {
        case (LONG_PTR)DPI_AWARENESS_CONTEXT_UNAWARE:
            return MAKE_DPI_CONTEXT(DPI_AWARENESS_UNAWARE, 1, USER_DEFAULT_SCREEN_DPI, 0);
        case (LONG_PTR)DPI_AWARENESS_CONTEXT_SYSTEM_AWARE:
            return MAKE_DPI_CONTEXT(DPI_AWARENESS_SYSTEM_AWARE, 1, GetDpiForSystem(), 0);
        case (LONG_PTR)DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE:
            return MAKE_DPI_CONTEXT(DPI_AWARENESS_PER_MONITOR_AWARE, 1, 0, 0);
        case (LONG_PTR)DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2:
            return MAKE_DPI_CONTEXT(DPI_AWARENESS_PER_MONITOR_AWARE, 2, 0, 0);
        case (LONG_PTR)DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED:
            return MAKE_DPI_CONTEXT(DPI_AWARENESS_UNAWARE, 1, USER_DEFAULT_SCREEN_DPI, DPI_CONTEXT_FLAG_GDISCALED);
    }
    return (ULONG)(ULONG_PTR)Context;
}

/* Dpi != 0: a system-aware context must carry exactly that DPI. */
static BOOL
DpipIsValidContext(ULONG Context, UINT Dpi)
{
    if (DPI_CONTEXT_FLAGS(Context) & ~DPI_CONTEXT_FLAG_VALID_MASK)
        return FALSE;

    switch (DPI_CONTEXT_AWARENESS(Context))
    {
        case DPI_AWARENESS_UNAWARE:
            return DPI_CONTEXT_VERSION(Context) == 1 &&
                   DPI_CONTEXT_DPI(Context) == USER_DEFAULT_SCREEN_DPI;

        case DPI_AWARENESS_SYSTEM_AWARE:
            if (DPI_CONTEXT_FLAGS(Context) & DPI_CONTEXT_FLAG_GDISCALED)
                return FALSE;
            if (DPI_CONTEXT_VERSION(Context) != 1)
                return FALSE;
            return !Dpi || DPI_CONTEXT_DPI(Context) == Dpi;

        case DPI_AWARENESS_PER_MONITOR_AWARE:
            if (DPI_CONTEXT_FLAGS(Context) & DPI_CONTEXT_FLAG_GDISCALED)
                return FALSE;
            if (DPI_CONTEXT_VERSION(Context) != 1 && DPI_CONTEXT_VERSION(Context) != 2)
                return FALSE;
            return DPI_CONTEXT_DPI(Context) == 0;
    }
    return FALSE;
}

BOOL WINAPI IsValidDpiAwarenessContext(DPI_AWARENESS_CONTEXT dpiContext)
{
    return DpipIsValidContext(DpipContextValue(dpiContext), 0);
}

BOOL WINAPI AreDpiAwarenessContextsEqual(DPI_AWARENESS_CONTEXT dpiContextA, DPI_AWARENESS_CONTEXT dpiContextB)
{
    ULONG A = DpipContextValue(dpiContextA), B = DpipContextValue(dpiContextB);

    if (!A || !B)
        return FALSE;
    return (A & ~DPI_CONTEXT_FLAG_PROCESS) == (B & ~DPI_CONTEXT_FLAG_PROCESS);
}

DPI_AWARENESS WINAPI GetAwarenessFromDpiAwarenessContext(DPI_AWARENESS_CONTEXT dpiContext)
{
    ULONG Context = DpipContextValue(dpiContext);

    if (!DpipIsValidContext(Context, 0))
        return DPI_AWARENESS_INVALID;
    return DPI_CONTEXT_AWARENESS(Context);
}

UINT WINAPI GetDpiFromDpiAwarenessContext(DPI_AWARENESS_CONTEXT dpiContext)
{
    return DPI_CONTEXT_DPI(DpipContextValue(dpiContext));
}

BOOL WINAPI EnableNonClientDpiScaling(HWND hwnd)
{
    UNREFERENCED_PARAMETER(hwnd);
    return TRUE;
}

/* The SPI values win32k keeps are in pixels at the system DPI. */
static void
DpipScaleFont(LOGFONTW *Font, UINT Dpi, UINT SystemDpi)
{
    Font->lfHeight = MulDiv(Font->lfHeight, Dpi, SystemDpi);
    Font->lfWidth = MulDiv(Font->lfWidth, Dpi, SystemDpi);
}

BOOL WINAPI SystemParametersInfoForDpi(UINT uiAction, UINT uiParam, PVOID pvParam, UINT fWinIni, UINT dpi)
{
    UINT SystemDpi = GetDpiForSystem();

    switch (uiAction)
    {
        case SPI_GETICONTITLELOGFONT:
        {
            LOGFONTW *Font = pvParam;

            if (!SystemParametersInfoW(uiAction, uiParam, pvParam, fWinIni))
                return FALSE;
            DpipScaleFont(Font, dpi, SystemDpi);
            return TRUE;
        }

        case SPI_GETNONCLIENTMETRICS:
        {
            NONCLIENTMETRICSW *Ncm = pvParam;

            if (!SystemParametersInfoW(uiAction, uiParam, pvParam, fWinIni))
                return FALSE;
            Ncm->iBorderWidth = MulDiv(Ncm->iBorderWidth, dpi, SystemDpi);
            Ncm->iScrollWidth = MulDiv(Ncm->iScrollWidth, dpi, SystemDpi);
            Ncm->iScrollHeight = MulDiv(Ncm->iScrollHeight, dpi, SystemDpi);
            Ncm->iCaptionWidth = MulDiv(Ncm->iCaptionWidth, dpi, SystemDpi);
            Ncm->iCaptionHeight = MulDiv(Ncm->iCaptionHeight, dpi, SystemDpi);
            Ncm->iSmCaptionWidth = MulDiv(Ncm->iSmCaptionWidth, dpi, SystemDpi);
            Ncm->iSmCaptionHeight = MulDiv(Ncm->iSmCaptionHeight, dpi, SystemDpi);
            Ncm->iMenuWidth = MulDiv(Ncm->iMenuWidth, dpi, SystemDpi);
            Ncm->iMenuHeight = MulDiv(Ncm->iMenuHeight, dpi, SystemDpi);
            DpipScaleFont(&Ncm->lfCaptionFont, dpi, SystemDpi);
            DpipScaleFont(&Ncm->lfSmCaptionFont, dpi, SystemDpi);
            DpipScaleFont(&Ncm->lfMenuFont, dpi, SystemDpi);
            DpipScaleFont(&Ncm->lfStatusFont, dpi, SystemDpi);
            DpipScaleFont(&Ncm->lfMessageFont, dpi, SystemDpi);
#if (WINVER >= 0x0600)
            if (Ncm->cbSize >= sizeof(*Ncm))
                Ncm->iPaddedBorderWidth = MulDiv(Ncm->iPaddedBorderWidth, dpi, SystemDpi);
#endif
            return TRUE;
        }

        case SPI_GETICONMETRICS:
        {
            ICONMETRICSW *Im = pvParam;

            if (!SystemParametersInfoW(uiAction, uiParam, pvParam, fWinIni))
                return FALSE;
            Im->iHorzSpacing = MulDiv(Im->iHorzSpacing, dpi, SystemDpi);
            Im->iVertSpacing = MulDiv(Im->iVertSpacing, dpi, SystemDpi);
            DpipScaleFont(&Im->lfFont, dpi, SystemDpi);
            return TRUE;
        }
    }

    /* Only the DPI-dependent metrics can be asked for a given DPI */
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* Same formulas as win32k's InitMetrics, evaluated with the metrics scaled
 * to the requested DPI. */
int WINAPI GetSystemMetricsForDpi(int nIndex, UINT dpi)
{
    NONCLIENTMETRICSW Ncm;
    ICONMETRICSW Im;
    int Value;

    Ncm.cbSize = sizeof(Ncm);
    Im.cbSize = sizeof(Im);

    switch (nIndex)
    {
        case SM_CXVSCROLL:
        case SM_CYHSCROLL:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return Ncm.iScrollWidth;

        case SM_CYVTHUMB:
        case SM_CXHTHUMB:
        case SM_CYVSCROLL:
        case SM_CXHSCROLL:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return Ncm.iScrollHeight;

        case SM_CYCAPTION:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return Ncm.iCaptionHeight + 1;

        case SM_CYSMCAPTION:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return Ncm.iSmCaptionHeight + 1;

        case SM_CXSIZE:
        case SM_CYSIZE:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return Ncm.iCaptionHeight;

        case SM_CXSMSIZE:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return Ncm.iSmCaptionWidth;

        case SM_CYSMSIZE:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return Ncm.iSmCaptionHeight;

        case SM_CXFRAME:
        case SM_CYFRAME:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return GetSystemMetrics(SM_CXDLGFRAME) + Ncm.iBorderWidth;

#if (WINVER >= 0x0600)
        case SM_CXPADDEDBORDER:
            return MulDiv(GetSystemMetrics(nIndex), dpi, GetDpiForSystem());
#endif

        case SM_CYMENU:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return Ncm.iMenuHeight + 1;

        case SM_CXMENUSIZE:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return Ncm.iMenuWidth;

        case SM_CYMENUSIZE:
            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            return Ncm.iMenuHeight;

        case SM_CXMENUCHECK:
        case SM_CYMENUCHECK:
        {
            HDC hdc;
            HFONT Font, OldFont;
            TEXTMETRICW tm;

            if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(Ncm), &Ncm, 0, dpi))
                return 0;
            Font = CreateFontIndirectW(&Ncm.lfMenuFont);
            if (!Font)
                return 0;
            hdc = GetDC(NULL);
            OldFont = SelectObject(hdc, Font);
            Value = GetTextMetricsW(hdc, &tm) ? ((1 + tm.tmHeight + tm.tmExternalLeading) & ~1) - 1 : 0;
            SelectObject(hdc, OldFont);
            ReleaseDC(NULL, hdc);
            DeleteObject(Font);
            return Value;
        }

        case SM_CXICONSPACING:
        case SM_CYICONSPACING:
            if (!SystemParametersInfoForDpi(SPI_GETICONMETRICS, sizeof(Im), &Im, 0, dpi))
                return 0;
            return (nIndex == SM_CXICONSPACING) ? Im.iHorzSpacing : Im.iVertSpacing;

        case SM_CXICON:
        case SM_CYICON:
            return MulDiv(32, dpi, USER_DEFAULT_SCREEN_DPI);

        case SM_CXSMICON:
        case SM_CYSMICON:
            return MulDiv(16, dpi, USER_DEFAULT_SCREEN_DPI) & ~1;

        case SM_CXCURSOR:
        case SM_CYCURSOR:
            Value = MulDiv(32, dpi, USER_DEFAULT_SCREEN_DPI);
            if (Value >= 64)
                return 64;
            if (Value >= 48)
                return 48;
            return 32;
    }

    return GetSystemMetrics(nIndex);
}

/* The DPI awareness context of the process. ReactOS does not scale for DPI,
 * so it is only recorded; like on Windows it can be set once. 0: not set. */
static LONG DpipProcessContext = 0;

static ULONG
DpipGetProcessContext(VOID)
{
    ULONG Context = (ULONG)DpipProcessContext;

    if (!Context)
        Context = MAKE_DPI_CONTEXT(DPI_AWARENESS_UNAWARE, 1, USER_DEFAULT_SCREEN_DPI, 0);
    return Context;
}

static BOOL
DpipSetProcessContext(ULONG Context)
{
    if (InterlockedCompareExchange(&DpipProcessContext, (LONG)Context, 0) != 0)
    {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return TRUE;
}

BOOL WINAPI SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT context)
{
    ULONG Context = DpipContextValue(context);

    if (!DpipIsValidContext(Context, GetDpiForSystem()))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return DpipSetProcessContext(Context);
}

BOOL WINAPI IsProcessDPIAware(VOID)
{
    return DPI_CONTEXT_AWARENESS(DpipGetProcessContext()) != DPI_AWARENESS_UNAWARE;
}

BOOL WINAPI SetProcessDPIAware(VOID)
{
    /* Succeeds even when the awareness was already set */
    DpipSetProcessContext(DpipContextValue(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE));
    return TRUE;
}

BOOL WINAPI GetProcessDpiAwarenessInternal(HANDLE process, DPI_AWARENESS *awareness)
{
    if (process && process != GetCurrentProcess())
    {
        FIXME("Awareness of process %p is not known\n", process);
        *awareness = DPI_AWARENESS_UNAWARE;
        return TRUE;
    }

    *awareness = DPI_CONTEXT_AWARENESS(DpipGetProcessContext());
    return TRUE;
}

BOOL WINAPI SetProcessDpiAwarenessInternal(DPI_AWARENESS awareness)
{
    static const DPI_AWARENESS_CONTEXT Contexts[] =
    {
        DPI_AWARENESS_CONTEXT_UNAWARE,
        DPI_AWARENESS_CONTEXT_SYSTEM_AWARE,
        DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE
    };

    if (awareness < DPI_AWARENESS_UNAWARE || awareness > DPI_AWARENESS_PER_MONITOR_AWARE)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return SetProcessDpiAwarenessContext(Contexts[awareness]);
}

HANDLE WINAPI GetThreadDpiAwarenessContext(VOID)
{
    /* No thread context can be set, so this is the process context */
    return ULongToHandle(DpipGetProcessContext());
}

HANDLE WINAPI GetWindowDpiAwarenessContext(HWND hwnd)
{
    DWORD Pid;

    if (!GetWindowThreadProcessId(hwnd, &Pid))
        return NULL;

    /* FIXME: the context of a window of another process is not known */
    if (Pid != GetCurrentProcessId())
        return ULongToHandle(MAKE_DPI_CONTEXT(DPI_AWARENESS_UNAWARE, 1, USER_DEFAULT_SCREEN_DPI, 0));

    return ULongToHandle(DpipGetProcessContext() & ~DPI_CONTEXT_FLAG_PROCESS);
}

UINT_PTR WINAPI SetCoalescableTimer(HWND hwnd, UINT_PTR id, UINT msec, TIMERPROC proc, ULONG tolerance)
{
    UNREFERENCED_PARAMETER(tolerance);
    return SetTimer(hwnd, id, msec, proc);
}

/* Win8/10 pointer-input API stubs. The installer probes for these to
 * detect touch/pen capability; reporting failure makes it fall back to
 * mouse-only input. */

static LONG mouse_in_pointer = -1;

BOOL WINAPI EnableMouseInPointer(BOOL enable)
{
    LONG value = !!enable;
    LONG previous = InterlockedCompareExchange(&mouse_in_pointer, value, -1);

    if (previous == -1 || previous == value)
        return TRUE;

    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
}

BOOL WINAPI IsMouseInPointerEnabled(VOID)
{
    return InterlockedCompareExchange(&mouse_in_pointer, -1, -1) == TRUE;
}

BOOL WINAPI GetPointerDeviceRects(HANDLE device, RECT *pointerDeviceRect, RECT *displayRect)
{
    UNREFERENCED_PARAMETER(device);
    if (pointerDeviceRect) SetRectEmpty(pointerDeviceRect);
    if (displayRect) SetRectEmpty(displayRect);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

BOOL WINAPI GetPointerFrameTouchInfo(UINT32 pointerId, UINT32 *pointerCount, PVOID touchInfo)
{
    UNREFERENCED_PARAMETER(pointerId);
    UNREFERENCED_PARAMETER(touchInfo);
    if (pointerCount) *pointerCount = 0;
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

BOOL WINAPI GetPointerFrameTouchInfoHistory(UINT32 pointerId, UINT32 *entriesCount, UINT32 *pointerCount, PVOID touchInfo)
{
    UNREFERENCED_PARAMETER(pointerId);
    UNREFERENCED_PARAMETER(touchInfo);
    if (entriesCount) *entriesCount = 0;
    if (pointerCount) *pointerCount = 0;
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

BOOL WINAPI GetPointerPenInfo(UINT32 pointerId, PVOID penInfo)
{
    UNREFERENCED_PARAMETER(pointerId);
    UNREFERENCED_PARAMETER(penInfo);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

BOOL WINAPI GetPointerPenInfoHistory(UINT32 pointerId, UINT32 *entriesCount, PVOID penInfo)
{
    UNREFERENCED_PARAMETER(pointerId);
    UNREFERENCED_PARAMETER(penInfo);
    if (entriesCount) *entriesCount = 0;
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

BOOL WINAPI SkipPointerFrameMessages(UINT32 pointerId)
{
    UNREFERENCED_PARAMETER(pointerId);
    return TRUE;
}
