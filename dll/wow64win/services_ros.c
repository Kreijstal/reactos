/*
 * PROJECT:     ReactOS WoW64
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Win32k system calls of 32-bit programs that Wine does not have
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#define LANGPACK /* for NtGdiGetRealizationInfo in ntgdi.h */
#include "wow64win_private.h"

typedef struct _PROPLISTITEM32
{
    ATOM Atom;
    ULONG Data;
} PROPLISTITEM32, *PPROPLISTITEM32;

typedef struct _POLYPATBLT32
{
    INT nXLeft;
    INT nYLeft;
    INT nWidth;
    INT nHeight;
    ULONG hBrush;
} POLYPATBLT32, *PPOLYPATBLT32;

typedef struct _LOGBRUSH32_WOW
{
    UINT lbStyle;
    COLORREF lbColor;
    ULONG lbHatch;
} LOGBRUSH32_WOW, *PLOGBRUSH32_WOW;

/* An IMEINFOEX is a handle, followed by members that have no pointers */
#define IMEINFOEX_REST_SIZE \
    (ALIGN_UP_BY(RTL_SIZEOF_THROUGH_FIELD(IMEINFOEX, wszImeFile), sizeof(ULONG)) + \
     sizeof(ULONG) - FIELD_OFFSET(IMEINFOEX, ImeInfo))

/* USER **********************************************************************/

NTSTATUS WINAPI wow64_NtUserBlockInput(UINT *args)
{
    BOOL BlockIt = get_ulong(&args);

    return NtUserBlockInput(BlockIt);
}

NTSTATUS WINAPI wow64_NtUserBuildNameList(UINT *args)
{
    HWINSTA hWinSta = get_handle(&args);
    ULONG dwSize = get_ulong(&args);
    PVOID lpBuffer = get_ptr(&args);
    PULONG pRequiredSize = get_ptr(&args);

    return NtUserBuildNameList(hWinSta, dwSize, lpBuffer, pRequiredSize);
}

NTSTATUS WINAPI wow64_NtUserBuildPropList(UINT *args)
{
    HWND hWnd = get_handle(&args);
    PPROPLISTITEM32 Buffer32 = get_ptr(&args);
    DWORD BufferSize = get_ulong(&args);
    DWORD *Count32 = get_ptr(&args);
    PPROPLISTITEM Buffer = NULL;
    DWORD Count = 0, i;
    NTSTATUS Status;

    if (Buffer32)
    {
        if (!BufferSize || (BufferSize % sizeof(*Buffer32)) != 0)
            return STATUS_INVALID_PARAMETER;

        BufferSize = BufferSize / sizeof(*Buffer32) * sizeof(*Buffer);
        Buffer = Wow64AllocateTemp(BufferSize);
    }

    Status = NtUserBuildPropList(hWnd, Buffer, BufferSize, &Count);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Buffer)
    {
        for (i = 0; i < Count; i++)
        {
            Buffer32[i].Atom = Buffer[i].Atom;
            Buffer32[i].Data = HandleToUlong(Buffer[i].Data);
        }
    }
    else
    {
        /* Without a buffer this is the number of bytes */
        Count = Count / sizeof(*Buffer) * sizeof(*Buffer32);
    }

    if (Count32)
        *Count32 = Count;
    return Status;
}

NTSTATUS WINAPI wow64_NtUserCalcMenuBar(UINT *args)
{
    HWND hwnd = get_handle(&args);
    DWORD x = get_ulong(&args);
    DWORD width = get_ulong(&args);
    DWORD y = get_ulong(&args);
    LPRECT prc = get_ptr(&args);

    return NtUserCalcMenuBar(hwnd, x, width, y, prc);
}

NTSTATUS WINAPI wow64_NtUserCallHwndParamLock(UINT *args)
{
    HWND hWnd = get_handle(&args);
    DWORD_PTR Param = get_ulong(&args);
    DWORD Routine = get_ulong(&args);

    return NtUserCallHwndParamLock(hWnd, Param, Routine);
}

NTSTATUS WINAPI wow64_NtUserCreateDesktop(UINT *args)
{
    OBJECT_ATTRIBUTES32 *attr32 = get_ptr(&args);
    UNICODE_STRING32 *device32 = get_ptr(&args);
    LPDEVMODEW devmode = get_ptr(&args);
    DWORD flags = get_ulong(&args);
    ACCESS_MASK access = get_ulong(&args);
    struct object_attr64 attr;
    UNICODE_STRING device;

    return HandleToUlong(NtUserCreateDesktop(objattr_32to64(&attr, attr32),
                                             unicode_str_32to64(&device, device32),
                                             devmode, flags, access));
}

NTSTATUS WINAPI wow64_NtUserDdeGetQualityOfService(UINT *args)
{
    HWND hwndClient = get_handle(&args);
    HWND hwndServer = get_handle(&args);
    PSECURITY_QUALITY_OF_SERVICE pqosPrev = get_ptr(&args);

    return NtUserDdeGetQualityOfService(hwndClient, hwndServer, pqosPrev);
}

NTSTATUS WINAPI wow64_NtUserDdeSetQualityOfService(UINT *args)
{
    HWND hwndClient = get_handle(&args);
    PSECURITY_QUALITY_OF_SERVICE pqosNew = get_ptr(&args);
    PSECURITY_QUALITY_OF_SERVICE pqosPrev = get_ptr(&args);

    return NtUserDdeSetQualityOfService(hwndClient, pqosNew, pqosPrev);
}

NTSTATUS WINAPI wow64_NtUserDrawAnimatedRects(UINT *args)
{
    HWND hwnd = get_handle(&args);
    INT idAni = get_ulong(&args);
    RECT *lprcFrom = get_ptr(&args);
    RECT *lprcTo = get_ptr(&args);

    return NtUserDrawAnimatedRects(hwnd, idAni, lprcFrom, lprcTo);
}

NTSTATUS WINAPI wow64_NtUserDrawCaption(UINT *args)
{
    HWND hwnd = get_handle(&args);
    HDC hdc = get_handle(&args);
    const RECT *rect = get_ptr(&args);
    UINT flags = get_ulong(&args);

    return NtUserDrawCaption(hwnd, hdc, rect, flags);
}

NTSTATUS WINAPI wow64_NtUserGetAltTabInfo(UINT *args)
{
    HWND hwnd = get_handle(&args);
    INT iItem = get_ulong(&args);
    PALTTABINFO pati = get_ptr(&args);
    LPWSTR pszItemText = get_ptr(&args);
    UINT cchItemText = get_ulong(&args);
    BOOL Ansi = get_ulong(&args);

    return NtUserGetAltTabInfo(hwnd, iItem, pati, pszItemText, cchItemText, Ansi);
}

NTSTATUS WINAPI wow64_NtUserGetAppImeLevel(UINT *args)
{
    HWND hwnd = get_handle(&args);

    return NtUserGetAppImeLevel(hwnd);
}

NTSTATUS WINAPI wow64_NtUserGetClipCursor(UINT *args)
{
    RECT *rect = get_ptr(&args);

    return NtUserGetClipCursor(rect);
}

NTSTATUS WINAPI wow64_NtUserGetCPD(UINT *args)
{
    HWND hwnd = get_handle(&args);
    GETCPD flags = get_ulong(&args);
    ULONG proc = get_ulong(&args);

    return (NTSTATUS)NtUserGetCPD(hwnd, flags, (ULONG_PTR)WndProc32To64(proc));
}

NTSTATUS WINAPI wow64_NtUserGetImeHotKey(UINT *args)
{
    DWORD id = get_ulong(&args);
    PUINT modifiers = get_ptr(&args);
    PUINT vkey = get_ptr(&args);
    ULONG *layout32 = get_ptr(&args);
    HKL layout = NULL;
    BOOL ret;

    ret = NtUserGetImeHotKey(id, modifiers, vkey, layout32 ? &layout : NULL);
    if (ret && layout32)
        *layout32 = HandleToUlong(layout);
    return ret;
}

NTSTATUS WINAPI wow64_NtUserGetImeInfoEx(UINT *args)
{
    PULONG Info32 = get_ptr(&args);
    IMEINFOEXCLASS SearchType = get_ulong(&args);
    IMEINFOEX Info;
    BOOL ret;

    RtlZeroMemory(&Info, sizeof(Info));
    Info.hkl = LongToHandle(Info32[0]);
    RtlCopyMemory(&Info.ImeInfo, &Info32[1], IMEINFOEX_REST_SIZE);

    ret = NtUserGetImeInfoEx(&Info, SearchType);
    if (ret)
    {
        Info32[0] = HandleToUlong(Info.hkl);
        RtlCopyMemory(&Info32[1], &Info.ImeInfo, IMEINFOEX_REST_SIZE);
    }
    return ret;
}

NTSTATUS WINAPI wow64_NtUserGetListBoxInfo(UINT *args)
{
    HWND hwnd = get_handle(&args);

    return NtUserGetListBoxInfo(hwnd);
}

NTSTATUS WINAPI wow64_NtUserImpersonateDdeClientWindow(UINT *args)
{
    HWND hwndClient = get_handle(&args);
    HWND hwndServer = get_handle(&args);

    return NtUserImpersonateDdeClientWindow(hwndClient, hwndServer);
}

NTSTATUS WINAPI wow64_NtUserLockWindowStation(UINT *args)
{
    HWINSTA hWindowStation = get_handle(&args);

    return NtUserLockWindowStation(hWindowStation);
}

NTSTATUS WINAPI wow64_NtUserLockWorkStation(UINT *args)
{
    return NtUserLockWorkStation();
}

NTSTATUS WINAPI wow64_NtUserMonitorFromPoint(UINT *args)
{
    POINT point;
    DWORD flags;

    point.x = get_ulong(&args);
    point.y = get_ulong(&args);
    flags = get_ulong(&args);

    return HandleToUlong(NtUserMonitorFromPoint(point, flags));
}

NTSTATUS WINAPI wow64_NtUserPaintDesktop(UINT *args)
{
    HDC hdc = get_handle(&args);

    return NtUserPaintDesktop(hdc);
}

NTSTATUS WINAPI wow64_NtUserPaintMenuBar(UINT *args)
{
    HWND hwnd = get_handle(&args);
    HDC hdc = get_handle(&args);
    ULONG left = get_ulong(&args);
    ULONG right = get_ulong(&args);
    ULONG top = get_ulong(&args);
    BOOL active = get_ulong(&args);

    return NtUserPaintMenuBar(hwnd, hdc, left, right, top, active);
}

NTSTATUS WINAPI wow64_NtUserRealWaitMessageEx(UINT *args)
{
    DWORD mask = get_ulong(&args);
    UINT timeout = get_ulong(&args);

    return NtUserRealWaitMessageEx(mask, timeout);
}

NTSTATUS WINAPI wow64_NtUserSetAppImeLevel(UINT *args)
{
    HWND hwnd = get_handle(&args);
    DWORD level = get_ulong(&args);

    return NtUserSetAppImeLevel(hwnd, level);
}

NTSTATUS WINAPI wow64_NtUserSetCursorContents(UINT *args)
{
    HANDLE handle = get_handle(&args);
    struct
    {
        BOOL fIcon;
        DWORD xHotspot;
        DWORD yHotspot;
        ULONG hbmMask;
        ULONG hbmColor;
    } *info32 = get_ptr(&args);
    ICONINFO info;

    info.fIcon = info32->fIcon;
    info.xHotspot = info32->xHotspot;
    info.yHotspot = info32->yHotspot;
    info.hbmMask = LongToHandle(info32->hbmMask);
    info.hbmColor = LongToHandle(info32->hbmColor);
    return NtUserSetCursorContents(handle, &info);
}

NTSTATUS WINAPI wow64_NtUserSetImeInfoEx(UINT *args)
{
    const ULONG *Info32 = get_ptr(&args);
    IMEINFOEX Info;

    RtlZeroMemory(&Info, sizeof(Info));
    Info.hkl = LongToHandle(Info32[0]);
    RtlCopyMemory(&Info.ImeInfo, &Info32[1], IMEINFOEX_REST_SIZE);
    return NtUserSetImeInfoEx(&Info);
}

NTSTATUS WINAPI wow64_NtUserSetSystemCursor(UINT *args)
{
    HCURSOR cursor = get_handle(&args);
    DWORD id = get_ulong(&args);

    return NtUserSetSystemCursor(cursor, id);
}

NTSTATUS WINAPI wow64_NtUserSetThreadLayoutHandles(UINT *args)
{
    HKL new_layout = get_handle(&args);
    HKL old_layout = get_handle(&args);

    NtUserSetThreadLayoutHandles(new_layout, old_layout);
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI wow64_NtUserSetWindowsHookAW(UINT *args)
{
    INT id = get_ulong(&args);
    HOOKPROC proc = get_ptr(&args);
    BOOL ansi = get_ulong(&args);

    return HandleToUlong(NtUserSetWindowsHookAW(id, proc, ansi));
}

NTSTATUS WINAPI wow64_NtUserUnloadKeyboardLayout(UINT *args)
{
    HKL layout = get_handle(&args);

    return NtUserUnloadKeyboardLayout(layout);
}

NTSTATUS WINAPI wow64_NtUserUnlockWindowStation(UINT *args)
{
    HWINSTA hWindowStation = get_handle(&args);

    return NtUserUnlockWindowStation(hWindowStation);
}

NTSTATUS WINAPI wow64_NtUserUserHandleGrantAccess(UINT *args)
{
    HANDLE handle = get_handle(&args);
    HANDLE job = get_handle(&args);
    BOOL grant = get_ulong(&args);

    return NtUserUserHandleGrantAccess(handle, job, grant);
}

NTSTATUS WINAPI wow64_NtUserValidateTimerCallback(UINT *args)
{
    LPARAM lparam = get_ulong(&args);

    return NtUserValidateTimerCallback(lparam);
}

/* GDI ***********************************************************************/

NTSTATUS WINAPI wow64_NtGdiCancelDC(UINT *args)
{
    HDC hdc = get_handle(&args);

    return NtGdiCancelDC(hdc);
}

NTSTATUS WINAPI wow64_NtGdiCreateColorSpace(UINT *args)
{
    PLOGCOLORSPACEEXW space = get_ptr(&args);

    return HandleToUlong(NtGdiCreateColorSpace(space));
}

NTSTATUS WINAPI wow64_NtGdiCreateServerMetaFile(UINT *args)
{
    DWORD type = get_ulong(&args);
    ULONG size = get_ulong(&args);
    LPBYTE data = get_ptr(&args);
    DWORD mm = get_ulong(&args);
    DWORD x = get_ulong(&args);
    DWORD y = get_ulong(&args);

    return HandleToUlong(NtGdiCreateServerMetaFile(type, size, data, mm, x, y));
}

NTSTATUS WINAPI wow64_NtGdiDeleteColorSpace(UINT *args)
{
    HANDLE space = get_handle(&args);

    return NtGdiDeleteColorSpace(space);
}

NTSTATUS WINAPI wow64_NtGdiDrawEscape(UINT *args)
{
    HDC hdc = get_handle(&args);
    INT escape = get_ulong(&args);
    INT size = get_ulong(&args);
    LPSTR data = get_ptr(&args);

    return NtGdiDrawEscape(hdc, escape, size, data);
}

NTSTATUS WINAPI wow64_NtGdiEnumObjects(UINT *args)
{
    HDC hdc = get_handle(&args);
    INT type = get_ulong(&args);
    ULONG size = get_ulong(&args);
    PVOID buffer = get_ptr(&args);
    PLOGBRUSH32_WOW brushes32 = buffer;
    PLOGBRUSH brushes;
    ULONG count, i;

    if (type != OBJ_BRUSH || !buffer)
        return NtGdiEnumObjects(hdc, type, size, buffer);

    size = size / sizeof(*brushes32) * sizeof(*brushes);
    brushes = Wow64AllocateTemp(size);
    count = NtGdiEnumObjects(hdc, type, size, brushes);
    for (i = 0; i < count && i < size / sizeof(*brushes); i++)
    {
        brushes32[i].lbStyle = brushes[i].lbStyle;
        brushes32[i].lbColor = brushes[i].lbColor;
        brushes32[i].lbHatch = (ULONG)brushes[i].lbHatch;
    }
    return count;
}

NTSTATUS WINAPI wow64_NtGdiGetDeviceWidth(UINT *args)
{
    HDC hdc = get_handle(&args);

    return NtGdiGetDeviceWidth(hdc);
}

NTSTATUS WINAPI wow64_NtGdiGetFontFileData(UINT *args)
{
    UINT collection = get_ulong(&args);
    UINT index = get_ulong(&args);
    PULONGLONG offset = get_ptr(&args);
    PVOID buffer = get_ptr(&args);
    SIZE_T size = get_ulong(&args);

    return NtGdiGetFontFileData(collection, index, offset, buffer, size);
}

NTSTATUS WINAPI wow64_NtGdiGetFontFileInfo(UINT *args)
{
    UINT collection = get_ulong(&args);
    UINT index = get_ulong(&args);
    PFONT_FILE_INFO info = get_ptr(&args);
    SIZE_T size = get_ulong(&args);
    ULONG *needed32 = get_ptr(&args);
    SIZE_T needed = 0;
    BOOL ret;

    ret = NtGdiGetFontFileInfo(collection, index, info, size, &needed);
    if (needed32)
        *needed32 = (ULONG)needed;
    return ret;
}

NTSTATUS WINAPI wow64_NtGdiGetFontRealizationInfo(UINT *args)
{
    HDC hdc = get_handle(&args);
    PFONT_REALIZATION_INFO info = get_ptr(&args);

    return NtGdiGetFontRealizationInfo(hdc, info);
}

NTSTATUS WINAPI wow64_NtGdiGetFontResourceInfoInternalW(UINT *args)
{
    PCWCH files = get_ptr(&args);
    ULONG length = get_ulong(&args);
    ULONG count = get_ulong(&args);
    UINT size = get_ulong(&args);
    LPDWORD needed = get_ptr(&args);
    PVOID buffer = get_ptr(&args);
    DWORD type = get_ulong(&args);

    return NtGdiGetFontResourceInfoInternalW(files, length, count, size,
                                             needed, buffer, type);
}

NTSTATUS WINAPI wow64_NtGdiGetRealizationInfo(UINT *args)
{
    HDC hdc = get_handle(&args);
    PREALIZATION_INFO info = get_ptr(&args);
    HFONT font = get_handle(&args);

    return NtGdiGetRealizationInfo(hdc, info, font);
}

NTSTATUS WINAPI wow64_NtGdiGetServerMetaFileBits(UINT *args)
{
    HANDLE handle = get_handle(&args);
    ULONG size = get_ulong(&args);
    LPBYTE data = get_ptr(&args);
    PDWORD type = get_ptr(&args);
    PDWORD mm = get_ptr(&args);
    PDWORD x = get_ptr(&args);
    PDWORD y = get_ptr(&args);

    return NtGdiGetServerMetaFileBits(handle, size, data, type, mm, x, y);
}

NTSTATUS WINAPI wow64_NtGdiMirrorWindowOrg(UINT *args)
{
    HDC hdc = get_handle(&args);

    return NtGdiMirrorWindowOrg(hdc);
}

NTSTATUS WINAPI wow64_NtGdiPolyPatBlt(UINT *args)
{
    HDC hdc = get_handle(&args);
    DWORD rop = get_ulong(&args);
    PPOLYPATBLT32 rects32 = get_ptr(&args);
    DWORD count = get_ulong(&args);
    DWORD mode = get_ulong(&args);
    PPOLYPATBLT rects = NULL;
    DWORD i;

    if (rects32 && count)
    {
        if (count > MAXLONG / sizeof(*rects))
            return FALSE;

        rects = Wow64AllocateTemp(count * sizeof(*rects));
        for (i = 0; i < count; i++)
        {
            rects[i].nXLeft = rects32[i].nXLeft;
            rects[i].nYLeft = rects32[i].nYLeft;
            rects[i].nWidth = rects32[i].nWidth;
            rects[i].nHeight = rects32[i].nHeight;
            rects[i].hBrush = LongToHandle(rects32[i].hBrush);
        }
    }
    return NtGdiPolyPatBlt(hdc, rop, rects, count, mode);
}

NTSTATUS WINAPI wow64_NtGdiSetColorSpace(UINT *args)
{
    HDC hdc = get_handle(&args);
    HCOLORSPACE space = get_handle(&args);

    return NtGdiSetColorSpace(hdc, space);
}
