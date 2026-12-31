/*
 * WoW64 syscall wrapping
 *
 * Copyright 2021 Alexandre Julliard
 * Copyright 2025 Marcin Jabłoński
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#ifndef __REACTOS__
#include <stdarg.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winnt.h"
#include "winternl.h"
#endif
#include "wow64win_private.h"

#ifdef __REACTOS__
#define SVC_(name,numArgs) extern NTSTATUS WINAPI wow64_Nt ## name( UINT *args );
#include "../../../win32ss/w32ksvc32.h"
#undef SVC_

#define SVC_(name,numArgs) static int Num ## name = __COUNTER__;
#include "../../../win32ss/w32ksvc32.h"
#undef SVC_

static NTSTATUS wow64win_Unimplemented(UINT* pArgs)
{
    DPRINT1("UNIMPLEMENTED SYSCALL\n");
    return STATUS_NOT_IMPLEMENTED;
}
#endif

#ifndef __REACTOS__
static void * const win32_syscalls[] =
#else
static void* win32_syscalls[] =
#endif
{
#ifdef __REACTOS__
#define SVC_(name, argc) NULL,
#include "../../../win32ss/w32ksvc32.h"
#undef SVC_
#else
#define SYSCALL_ENTRY(id,name,args) wow64_ ## name,
    ALL_SYSCALLS32
#undef SYSCALL_ENTRY
#endif
};

#ifdef __REACTOS__
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*x))
#endif

static BYTE arguments[ARRAY_SIZE(win32_syscalls)] =
{
#ifdef __REACTOS__
#define SVC_(name, argc) argc,
#include "../../../win32ss/w32ksvc32.h"
#undef SVC_
#else
#define SYSCALL_ENTRY(id,name,args) args,
    ALL_SYSCALLS32
#undef SYSCALL_ENTRY
#endif
};

#ifdef __REACTOS__
__declspec(dllexport)
#endif
const SYSTEM_SERVICE_TABLE sdwhwin32 =
{
    (ULONG_PTR *)win32_syscalls,
    NULL,
    ARRAY_SIZE(win32_syscalls),
    arguments
}; 

#ifdef __REACTOS__

/* Raw machine-code thunk invoked as a function: must sit in an executable
 * section.  Under GCC/Clang __declspec(allocate(".text")) is a no-op (it maps
 * to an unknown __attribute__((allocate(...)))), leaving the blob in .data and
 * faulting on instruction fetch, so use the real section attribute there. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((section(".text")))
#else
#pragma section(".text")
__declspec(allocate(".text"))
#endif
static unsigned char ReadFsDwordImpl[] =
{
    0x64, 0x8B, 0x01, /* mov eax, fs:[rcx] */
    0xC3              /* ret */
};

#ifndef __clang__
ULONG __readfsdword(ULONG x)
{
    typedef ULONG(*__readfsdwordImplType)(ULONG);
    return ((__readfsdwordImplType)ReadFsDwordImpl)(x);
}
#endif

PSERVERINFO g_ServerInfo = NULL;

NTSTATUS WINAPI wow64_NtGdiInit(UINT* pArgs)
{
    /*
     * NtGdiInit returns a BOOLEAN (TRUE on success), and the 32-bit gdi32
     * caller in GdiDllInitialize tests it as a BOOLEAN ("if (!NtGdiInit())").
     * Pass the value straight through to EAX rather than remapping it to an
     * NTSTATUS, which would turn success (STATUS_SUCCESS == 0) into FALSE and
     * fail gdi32 init -> user32 DllMain -> every WoW64 GUI process.
     */
    return (NTSTATUS)NtGdiInit();
}

static VOID InitServiceTable(VOID)
{
#define IMPLEMENT_SERVICE(name) do { win32_syscalls[Num ## name] = (PVOID*)wow64_Nt ## name; } while(0)

    IMPLEMENT_SERVICE(UserProcessConnect);
    IMPLEMENT_SERVICE(UserInitializeClientPfnArrays);

    /* services_ros.c */
    IMPLEMENT_SERVICE(UserBlockInput);
    IMPLEMENT_SERVICE(UserBuildNameList);
    IMPLEMENT_SERVICE(UserBuildPropList);
    IMPLEMENT_SERVICE(UserCalcMenuBar);
    IMPLEMENT_SERVICE(UserCallHwndParamLock);
    IMPLEMENT_SERVICE(UserCreateDesktop);
    IMPLEMENT_SERVICE(UserDdeGetQualityOfService);
    IMPLEMENT_SERVICE(UserDdeSetQualityOfService);
    IMPLEMENT_SERVICE(UserDrawAnimatedRects);
    IMPLEMENT_SERVICE(UserDrawCaption);
    IMPLEMENT_SERVICE(UserGetAltTabInfo);
    IMPLEMENT_SERVICE(UserGetAppImeLevel);
    IMPLEMENT_SERVICE(UserGetClipCursor);
    IMPLEMENT_SERVICE(UserGetCPD);
    IMPLEMENT_SERVICE(UserGetImeHotKey);
    IMPLEMENT_SERVICE(UserGetImeInfoEx);
    IMPLEMENT_SERVICE(UserGetListBoxInfo);
    IMPLEMENT_SERVICE(UserImpersonateDdeClientWindow);
    IMPLEMENT_SERVICE(UserLockWindowStation);
    IMPLEMENT_SERVICE(UserLockWorkStation);
    IMPLEMENT_SERVICE(UserMonitorFromPoint);
    IMPLEMENT_SERVICE(UserPaintDesktop);
    IMPLEMENT_SERVICE(UserPaintMenuBar);
    IMPLEMENT_SERVICE(UserRealWaitMessageEx);
    IMPLEMENT_SERVICE(UserSetAppImeLevel);
    IMPLEMENT_SERVICE(UserSetCursorContents);
    IMPLEMENT_SERVICE(UserSetImeInfoEx);
    IMPLEMENT_SERVICE(UserSetSystemCursor);
    IMPLEMENT_SERVICE(UserSetThreadLayoutHandles);
    IMPLEMENT_SERVICE(UserSetWindowsHookAW);
    IMPLEMENT_SERVICE(UserUnloadKeyboardLayout);
    IMPLEMENT_SERVICE(UserUnlockWindowStation);
    IMPLEMENT_SERVICE(UserUserHandleGrantAccess);
    IMPLEMENT_SERVICE(UserValidateTimerCallback);
    IMPLEMENT_SERVICE(GdiCancelDC);
    IMPLEMENT_SERVICE(GdiCreateColorSpace);
    IMPLEMENT_SERVICE(GdiCreateServerMetaFile);
    IMPLEMENT_SERVICE(GdiDeleteColorSpace);
    IMPLEMENT_SERVICE(GdiDrawEscape);
    IMPLEMENT_SERVICE(GdiEnumObjects);
    IMPLEMENT_SERVICE(GdiGetDeviceWidth);
    IMPLEMENT_SERVICE(GdiGetFontFileData);
    IMPLEMENT_SERVICE(GdiGetFontFileInfo);
    IMPLEMENT_SERVICE(GdiGetFontRealizationInfo);
    IMPLEMENT_SERVICE(GdiGetFontResourceInfoInternalW);
    IMPLEMENT_SERVICE(GdiGetRealizationInfo);
    IMPLEMENT_SERVICE(GdiGetServerMetaFileBits);
    IMPLEMENT_SERVICE(GdiMirrorWindowOrg);
    IMPLEMENT_SERVICE(GdiPolyPatBlt);
    IMPLEMENT_SERVICE(GdiSetColorSpace);

    IMPLEMENT_SERVICE(GdiInit);
    IMPLEMENT_SERVICE(GdiCreateBitmap);
    IMPLEMENT_SERVICE(GdiCreateCompatibleDC);
    IMPLEMENT_SERVICE(GdiDeleteObjectApp);
    IMPLEMENT_SERVICE(UserCallNoParam);
    IMPLEMENT_SERVICE(UserCallOneParam);
    IMPLEMENT_SERVICE(UserCallHwndLock);
    IMPLEMENT_SERVICE(UserGetThreadState);
    IMPLEMENT_SERVICE(UserGetMessage);
    IMPLEMENT_SERVICE(UserMessageCall);
    IMPLEMENT_SERVICE(UserRegisterClassExWOW);
    IMPLEMENT_SERVICE(UserGetClassInfo);
    IMPLEMENT_SERVICE(UserCreateWindowEx);
    IMPLEMENT_SERVICE(UserShowWindow);
    IMPLEMENT_SERVICE(UserGetMessage);
    IMPLEMENT_SERVICE(UserDispatchMessage);
    IMPLEMENT_SERVICE(UserFindExistingCursorIcon);
    IMPLEMENT_SERVICE(UserBeginPaint);
    IMPLEMENT_SERVICE(UserEndPaint);
    IMPLEMENT_SERVICE(GdiPatBlt);
    IMPLEMENT_SERVICE(UserSetFocus);
    IMPLEMENT_SERVICE(GdiSelectBitmap);
    IMPLEMENT_SERVICE(GdiStretchDIBitsInternal);
    IMPLEMENT_SERVICE(GdiSetDIBitsToDeviceInternal);
    IMPLEMENT_SERVICE(GdiGetDeviceCaps);
    IMPLEMENT_SERVICE(GdiCreateCompatibleBitmap);
    IMPLEMENT_SERVICE(GdiGetAppClipBox);
    IMPLEMENT_SERVICE(GdiFlush);
    IMPLEMENT_SERVICE(UserDestroyWindow);
    IMPLEMENT_SERVICE(UserThunkedMenuItemInfo);
    IMPLEMENT_SERVICE(GdiCreateSolidBrush);
    IMPLEMENT_SERVICE(UserGetAtomName);
    IMPLEMENT_SERVICE(GdiGetTextMetricsW);
    IMPLEMENT_SERVICE(GdiHfontCreate);
    IMPLEMENT_SERVICE(UserGetDC);
    IMPLEMENT_SERVICE(GdiSelectFont);
    IMPLEMENT_SERVICE(UserCallHwndParam);
    IMPLEMENT_SERVICE(UserCallHwnd);
    IMPLEMENT_SERVICE(UserSetWindowLong);
    IMPLEMENT_SERVICE(UserSetWindowLongPtr);
    IMPLEMENT_SERVICE(UserBuildHwndList);
    IMPLEMENT_SERVICE(UserCallTwoParam);
    IMPLEMENT_SERVICE(UserSetWindowFNID);
    IMPLEMENT_SERVICE(UserDefSetText);
    IMPLEMENT_SERVICE(UserGetClassName);
    IMPLEMENT_SERVICE(GdiTransformPoints);
    IMPLEMENT_SERVICE(GdiGetOutlineTextMetricsInternalW);
    IMPLEMENT_SERVICE(GdiCreatePatternBrushInternal);
    IMPLEMENT_SERVICE(UserGetDoubleClickTime);
    IMPLEMENT_SERVICE(GdiEllipse);
    IMPLEMENT_SERVICE(GdiMaskBlt);
    IMPLEMENT_SERVICE(GdiExtGetObjectW);
    IMPLEMENT_SERVICE(GdiGetTextExtent);
    IMPLEMENT_SERVICE(UserInternalGetWindowText);
    IMPLEMENT_SERVICE(GdiSetPixel);
    IMPLEMENT_SERVICE(GdiGetPixel);
    IMPLEMENT_SERVICE(GdiExtEscape);
    IMPLEMENT_SERVICE(GdiDescribePixelFormat);
    IMPLEMENT_SERVICE(GdiSetPixelFormat);
    IMPLEMENT_SERVICE(GdiSwapBuffers);
    IMPLEMENT_SERVICE(GdiExtFloodFill);
    IMPLEMENT_SERVICE(GdiTransparentBlt);
    IMPLEMENT_SERVICE(UserDrawIconEx);
    IMPLEMENT_SERVICE(GdiPolyPolyDraw);
    IMPLEMENT_SERVICE(GdiGetStockObject);
    IMPLEMENT_SERVICE(GdiGetFontData);
    IMPLEMENT_SERVICE(GdiOpenDCW);
    IMPLEMENT_SERVICE(GdiGetDCObject);
    IMPLEMENT_SERVICE(GdiGetDCDword);
    IMPLEMENT_SERVICE(GdiGetDCforBitmap);
    IMPLEMENT_SERVICE(GdiGetCharABCWidthsW);
    IMPLEMENT_SERVICE(GdiGetGlyphIndicesW);
    IMPLEMENT_SERVICE(GdiGetTransform);
    IMPLEMENT_SERVICE(GdiGetRandomRgn);
    IMPLEMENT_SERVICE(GdiIntersectClipRect);
    IMPLEMENT_SERVICE(GdiCreateRectRgn);
    IMPLEMENT_SERVICE(GdiExtTextOutW);
    IMPLEMENT_SERVICE(GdiExtSelectClipRgn);
    IMPLEMENT_SERVICE(GdiCreateDIBitmapInternal);
    IMPLEMENT_SERVICE(UserSetClassWord);
    IMPLEMENT_SERVICE(UserSetClassLong);
    IMPLEMENT_SERVICE(UserSetCapture);
    IMPLEMENT_SERVICE(UserSetActiveWindow);
    IMPLEMENT_SERVICE(UserGetControlBrush);
    IMPLEMENT_SERVICE(GdiGetTextExtentExW);
    IMPLEMENT_SERVICE(UserSystemParametersInfo);
    IMPLEMENT_SERVICE(UserTrackMouseEvent);
    IMPLEMENT_SERVICE(GdiRectangle);
    IMPLEMENT_SERVICE(UserShowScrollBar);
    IMPLEMENT_SERVICE(UserSetScrollInfo);
    IMPLEMENT_SERVICE(GdiBitBlt);
    IMPLEMENT_SERVICE(UserGetDCEx);
    IMPLEMENT_SERVICE(UserSetParent);
    IMPLEMENT_SERVICE(UserSetWindowPos);
    IMPLEMENT_SERVICE(UserDestroyMenu);
    IMPLEMENT_SERVICE(GdiSetLayout);
    IMPLEMENT_SERVICE(GdiGetCharWidthW);
    IMPLEMENT_SERVICE(UserAlterWindowStyle);
    IMPLEMENT_SERVICE(UserSetWindowRgn);
    IMPLEMENT_SERVICE(UserHideCaret);
    IMPLEMENT_SERVICE(UserScrollWindowEx);
    IMPLEMENT_SERVICE(UserGetScrollBarInfo);
    IMPLEMENT_SERVICE(UserHiliteMenuItem);
    IMPLEMENT_SERVICE(UserGetScrollBarInfo);
    IMPLEMENT_SERVICE(UserSBGetParms);
    IMPLEMENT_SERVICE(UserPeekMessage);
    IMPLEMENT_SERVICE(GdiCreatePen);
    IMPLEMENT_SERVICE(UserGetIconSize);
    IMPLEMENT_SERVICE(GdiLineTo);
    IMPLEMENT_SERVICE(UserSetScrollBarInfo);
    IMPLEMENT_SERVICE(UserSetCursorIconData);
    IMPLEMENT_SERVICE(UserMapVirtualKeyEx);
    IMPLEMENT_SERVICE(UserToUnicodeEx);
    IMPLEMENT_SERVICE(UserGetKeyboardState);
    IMPLEMENT_SERVICE(UserPostMessage);
    IMPLEMENT_SERVICE(UserTranslateMessage);
    IMPLEMENT_SERVICE(UserGetAsyncKeyState);
    IMPLEMENT_SERVICE(UserGetAncestor);
    IMPLEMENT_SERVICE(UserTranslateAccelerator);
    IMPLEMENT_SERVICE(UserPrintWindow);
    IMPLEMENT_SERVICE(UserPostThreadMessage);
    IMPLEMENT_SERVICE(UserIsClipboardFormatAvailable);
    IMPLEMENT_SERVICE(UserOpenClipboard);
    IMPLEMENT_SERVICE(UserMonitorFromRect);
    IMPLEMENT_SERVICE(UserGetMonitorInfo);
    IMPLEMENT_SERVICE(UserSetMenu);
    IMPLEMENT_SERVICE(UserDestroyCursor);
    IMPLEMENT_SERVICE(UserCreateCaret);
    IMPLEMENT_SERVICE(UserMoveWindow);
    IMPLEMENT_SERVICE(UserRedrawWindow);
    IMPLEMENT_SERVICE(UserEnableMenuItem);
    IMPLEMENT_SERVICE(UserShowCaret);
    IMPLEMENT_SERVICE(UserInvalidateRect);
    IMPLEMENT_SERVICE(UserInvalidateRgn);
    IMPLEMENT_SERVICE(UserSetProp);
    IMPLEMENT_SERVICE(UserGetIconInfo);
    IMPLEMENT_SERVICE(UserSetCursor);
    IMPLEMENT_SERVICE(UserSetWindowPlacement);
    IMPLEMENT_SERVICE(UserGetWindowPlacement);
    IMPLEMENT_SERVICE(UserGetKeyState);
    IMPLEMENT_SERVICE(GdiRectVisible);
    IMPLEMENT_SERVICE(UserKillTimer);
    IMPLEMENT_SERVICE(UserSetTimer);
    IMPLEMENT_SERVICE(UserDeferWindowPos);
    IMPLEMENT_SERVICE(GdiGetDIBitsInternal);
    IMPLEMENT_SERVICE(GdiCreateDIBSection);
    IMPLEMENT_SERVICE(UserMonitorFromWindow);
    IMPLEMENT_SERVICE(GdiAlphaBlend);
    IMPLEMENT_SERVICE(UserCreateAcceleratorTable);
    IMPLEMENT_SERVICE(UserGetControlColor);
    IMPLEMENT_SERVICE(UserDragDetect);
    IMPLEMENT_SERVICE(UserDragObject);
    IMPLEMENT_SERVICE(UserDrawCaptionTemp);
    IMPLEMENT_SERVICE(UserDrawMenuBarTemp);
    IMPLEMENT_SERVICE(UserEmptyClipboard);
    IMPLEMENT_SERVICE(UserEnableMenuItem);
    IMPLEMENT_SERVICE(UserEnableScrollBar);
    IMPLEMENT_SERVICE(UserEndDeferWindowPosEx);
    IMPLEMENT_SERVICE(UserEndMenu);
    IMPLEMENT_SERVICE(GdiStretchBlt);
    IMPLEMENT_SERVICE(UserFindWindowEx);
    IMPLEMENT_SERVICE(UserDeleteMenu);
    IMPLEMENT_SERVICE(UserRemoveMenu);
    IMPLEMENT_SERVICE(GdiSaveDC);
    IMPLEMENT_SERVICE(GdiRestoreDC);
    IMPLEMENT_SERVICE(UserRemoveProp);
    IMPLEMENT_SERVICE(UserEnumDisplaySettings);
    IMPLEMENT_SERVICE(GdiExcludeClipRect);
    IMPLEMENT_SERVICE(UserRegisterWindowMessage);
    IMPLEMENT_SERVICE(UserQueryWindow);
    IMPLEMENT_SERVICE(UserGetGuiResources);
    IMPLEMENT_SERVICE(UserCheckMenuItem);
    IMPLEMENT_SERVICE(UserShowWindowAsync);
    IMPLEMENT_SERVICE(GdiExtCreatePen);
    IMPLEMENT_SERVICE(UserWindowFromPoint);
    IMPLEMENT_SERVICE(UserSetClipboardData);
    IMPLEMENT_SERVICE(UserGetClipboardData);
    IMPLEMENT_SERVICE(UserCreateLocalMemHandle);
    IMPLEMENT_SERVICE(UserCloseClipboard);
    IMPLEMENT_SERVICE(UserConvertMemHandle);
    IMPLEMENT_SERVICE(UserClipCursor);
    IMPLEMENT_SERVICE(UserCloseClipboard);
    IMPLEMENT_SERVICE(UserCloseDesktop);
    IMPLEMENT_SERVICE(UserCloseWindowStation);
    IMPLEMENT_SERVICE(GdiGetTextCharsetInfo);
    IMPLEMENT_SERVICE(UserSelectPalette);
    IMPLEMENT_SERVICE(UserTrackPopupMenuEx);
    IMPLEMENT_SERVICE(GdiGetDeviceGammaRamp);
    IMPLEMENT_SERVICE(UserGetKeyboardLayoutName);
    IMPLEMENT_SERVICE(UserLoadKeyboardLayoutEx);
    IMPLEMENT_SERVICE(UserSetImeHotKey);
    IMPLEMENT_SERVICE(UserGetKeyboardLayoutList);
    IMPLEMENT_SERVICE(UserEnumDisplayDevices);
    IMPLEMENT_SERVICE(UserEnumDisplayMonitors);
    IMPLEMENT_SERVICE(GdiGetFontFamilyInfo);
    IMPLEMENT_SERVICE(GdiModifyWorldTransform);
    IMPLEMENT_SERVICE(GdiGetGlyphOutline);
    IMPLEMENT_SERVICE(GdiGetRegionData);
    IMPLEMENT_SERVICE(UserWaitMessage);
    IMPLEMENT_SERVICE(UserWaitForInputIdle);
    IMPLEMENT_SERVICE(GdiOffsetRgn);
    IMPLEMENT_SERVICE(UserGetUpdateRect);
    IMPLEMENT_SERVICE(GdiCombineRgn);
    IMPLEMENT_SERVICE(GdiSetBrushOrg);
    IMPLEMENT_SERVICE(UserGetCaretBlinkTime);
    IMPLEMENT_SERVICE(UserGetGUIThreadInfo);
    IMPLEMENT_SERVICE(UserSetKeyboardState);
    IMPLEMENT_SERVICE(UserFlashWindowEx);
    IMPLEMENT_SERVICE(UserGetUpdateRgn);
    IMPLEMENT_SERVICE(UserUnregisterClass);
    IMPLEMENT_SERVICE(UserDestroyAcceleratorTable);
    IMPLEMENT_SERVICE(UserGetSystemMenu);
    IMPLEMENT_SERVICE(UserGetForegroundWindow);
    IMPLEMENT_SERVICE(UserSetThreadState);
    IMPLEMENT_SERVICE(UserGetComboBoxInfo);
    IMPLEMENT_SERVICE(UserGetWindowDC);
    IMPLEMENT_SERVICE(GdiGetCharSet);
    IMPLEMENT_SERVICE(GdiExtCreateRegion);
    IMPLEMENT_SERVICE(GdiExtCreatePen);
    IMPLEMENT_SERVICE(UserUnhookWindowsHookEx);
    IMPLEMENT_SERVICE(GdiAddFontMemResourceEx);
    IMPLEMENT_SERVICE(UserUnregisterHotKey);
    IMPLEMENT_SERVICE(UserUnhookWinEvent);
    IMPLEMENT_SERVICE(UserUpdateLayeredWindow);
    IMPLEMENT_SERVICE(UserQueryInputContext);
    IMPLEMENT_SERVICE(UserUpdateInputContext);
    IMPLEMENT_SERVICE(UserValidateHandleSecure);
    IMPLEMENT_SERVICE(UserNotifyIMEStatus);
    IMPLEMENT_SERVICE(UserSetImeOwnerWindow);
    IMPLEMENT_SERVICE(GdiAbortDoc);
    IMPLEMENT_SERVICE(GdiAbortPath);
    IMPLEMENT_SERVICE(GdiAddFontResourceW);
    IMPLEMENT_SERVICE(GdiAngleArc);
    IMPLEMENT_SERVICE(GdiArcInternal);
    IMPLEMENT_SERVICE(GdiBeginPath);
    IMPLEMENT_SERVICE(GdiCloseFigure);
    IMPLEMENT_SERVICE(GdiComputeXformCoefficients);
    IMPLEMENT_SERVICE(GdiCreateClientObj);
    IMPLEMENT_SERVICE(GdiCreateDIBBrush);
    IMPLEMENT_SERVICE(GdiCreateEllipticRgn);
    IMPLEMENT_SERVICE(GdiCreateHalftonePalette);
    IMPLEMENT_SERVICE(GdiCreateHatchBrushInternal);
    IMPLEMENT_SERVICE(GdiCreateMetafileDC);
    IMPLEMENT_SERVICE(GdiCreatePaletteInternal);
    IMPLEMENT_SERVICE(GdiCreateRoundRectRgn);
    IMPLEMENT_SERVICE(GdiDeleteClientObj);
    IMPLEMENT_SERVICE(GdiDoPalette);
    IMPLEMENT_SERVICE(GdiDrawStream);
    IMPLEMENT_SERVICE(GdiEndDoc);
    IMPLEMENT_SERVICE(GdiEndPage);
    IMPLEMENT_SERVICE(GdiEndPath);
    IMPLEMENT_SERVICE(GdiEqualRgn);
    IMPLEMENT_SERVICE(GdiFillPath);
    IMPLEMENT_SERVICE(GdiFillRgn);
    IMPLEMENT_SERVICE(GdiFlattenPath);
    IMPLEMENT_SERVICE(GdiFontIsLinked);
    IMPLEMENT_SERVICE(GdiFrameRgn);
    IMPLEMENT_SERVICE(GdiGetAndSetDCDword);
    IMPLEMENT_SERVICE(GdiGetBitmapBits);
    IMPLEMENT_SERVICE(GdiGetBitmapDimension);
    IMPLEMENT_SERVICE(GdiGetBoundsRect);
    IMPLEMENT_SERVICE(GdiGetCharWidthInfo);
    IMPLEMENT_SERVICE(GdiGetColorAdjustment);
    IMPLEMENT_SERVICE(GdiGetDCPoint);
    IMPLEMENT_SERVICE(GdiGetFontUnicodeRanges);
    IMPLEMENT_SERVICE(GdiGetKerningPairs);
    IMPLEMENT_SERVICE(GdiGetNearestColor);
    IMPLEMENT_SERVICE(GdiGetNearestPaletteIndex);
    IMPLEMENT_SERVICE(GdiGetPath);
    IMPLEMENT_SERVICE(GdiGetRasterizerCaps);
    IMPLEMENT_SERVICE(GdiGetRgnBox);
    IMPLEMENT_SERVICE(GdiGetSpoolMessage);
    IMPLEMENT_SERVICE(GdiGetSystemPaletteUse);
    IMPLEMENT_SERVICE(GdiGetTextFaceW);
    IMPLEMENT_SERVICE(GdiGradientFill);
    IMPLEMENT_SERVICE(GdiIcmBrushInfo);
    IMPLEMENT_SERVICE(GdiInitSpool);
    IMPLEMENT_SERVICE(GdiInvertRgn);
    IMPLEMENT_SERVICE(GdiMoveTo);
    IMPLEMENT_SERVICE(GdiOffsetClipRgn);
    IMPLEMENT_SERVICE(GdiPathToRegion);
    IMPLEMENT_SERVICE(GdiPlgBlt);
    IMPLEMENT_SERVICE(GdiPolyDraw);
    IMPLEMENT_SERVICE(GdiPtInRegion);
    IMPLEMENT_SERVICE(GdiPtVisible);
    IMPLEMENT_SERVICE(GdiRectInRegion);
    IMPLEMENT_SERVICE(GdiRemoveFontMemResourceEx);
    IMPLEMENT_SERVICE(GdiRemoveFontResourceW);
    IMPLEMENT_SERVICE(GdiResizePalette);
    IMPLEMENT_SERVICE(GdiRoundRect);
    IMPLEMENT_SERVICE(GdiScaleViewportExtEx);
    IMPLEMENT_SERVICE(GdiScaleWindowExtEx);
    IMPLEMENT_SERVICE(GdiSelectBrush);
    IMPLEMENT_SERVICE(GdiSelectClipPath);
    IMPLEMENT_SERVICE(GdiSelectPen);
    IMPLEMENT_SERVICE(GdiSetBitmapBits);
    IMPLEMENT_SERVICE(GdiSetBitmapDimension);
    IMPLEMENT_SERVICE(GdiSetBoundsRect);
    IMPLEMENT_SERVICE(GdiSetColorAdjustment);
    IMPLEMENT_SERVICE(GdiSetDeviceGammaRamp);
    IMPLEMENT_SERVICE(GdiSetMagicColors);
    IMPLEMENT_SERVICE(GdiSetMetaRgn);
    IMPLEMENT_SERVICE(GdiSetRectRgn);
    IMPLEMENT_SERVICE(GdiSetSystemPaletteUse);
    IMPLEMENT_SERVICE(GdiSetTextJustification);
    IMPLEMENT_SERVICE(GdiSetVirtualResolution);
    IMPLEMENT_SERVICE(GdiStartDoc);
    IMPLEMENT_SERVICE(GdiStartPage);
    IMPLEMENT_SERVICE(GdiStrokeAndFillPath);
    IMPLEMENT_SERVICE(GdiStrokePath);
    IMPLEMENT_SERVICE(GdiUnrealizeObject);
    IMPLEMENT_SERVICE(GdiUpdateColors);
    IMPLEMENT_SERVICE(GdiWidenPath);
    IMPLEMENT_SERVICE(GdiGetDeviceCapsAll);
    IMPLEMENT_SERVICE(GdiGetMiterLimit);
    IMPLEMENT_SERVICE(GdiSetMiterLimit);
    IMPLEMENT_SERVICE(GdiResetDC);
    IMPLEMENT_SERVICE(UserValidateRect);
    IMPLEMENT_SERVICE(GdiDdDDICreateDCFromMemory);
    IMPLEMENT_SERVICE(GdiDdDDIDestroyDCFromMemory);
    IMPLEMENT_SERVICE(GdiDdDDICheckExclusiveOwnership);
    IMPLEMENT_SERVICE(GdiDdDDICreateAllocation);
    IMPLEMENT_SERVICE(GdiDdDDICheckMonitorPowerState);
    IMPLEMENT_SERVICE(GdiDdDDICheckOcclusion);
    IMPLEMENT_SERVICE(GdiDdDDICloseAdapter);
    IMPLEMENT_SERVICE(GdiDdDDICreateContext);
    IMPLEMENT_SERVICE(GdiDdDDICreateDevice);
    IMPLEMENT_SERVICE(GdiDdDDICreateOverlay);
    IMPLEMENT_SERVICE(GdiDdDDICreateSynchronizationObject);
    IMPLEMENT_SERVICE(GdiDdDDIWaitForVerticalBlankEvent);
    IMPLEMENT_SERVICE(GdiDdDDIWaitForIdle);
    IMPLEMENT_SERVICE(GdiDdDDIUpdateOverlay);
    IMPLEMENT_SERVICE(GdiDdDDIUnlock);
    IMPLEMENT_SERVICE(GdiDdDDIDestroyAllocation);
    IMPLEMENT_SERVICE(GdiDdDDIDestroyContext);
    IMPLEMENT_SERVICE(GdiDdDDIDestroyDevice);
    IMPLEMENT_SERVICE(GdiDdDDIDestroyOverlay);
    IMPLEMENT_SERVICE(GdiDdDDIDestroySynchronizationObject);
    IMPLEMENT_SERVICE(GdiDdDDIEscape);
    IMPLEMENT_SERVICE(GdiDdDDIFlipOverlay);
    IMPLEMENT_SERVICE(GdiDdDDIGetContextSchedulingPriority);
    IMPLEMENT_SERVICE(GdiDdDDIGetDeviceState);
    IMPLEMENT_SERVICE(GdiDdDDIGetDisplayModeList);
    IMPLEMENT_SERVICE(GdiDdDDIGetMultisampleMethodList);
    IMPLEMENT_SERVICE(GdiDdDDIGetPresentHistory);
    IMPLEMENT_SERVICE(GdiDdDDIGetProcessSchedulingPriorityClass);
    IMPLEMENT_SERVICE(GdiDdDDIGetRuntimeData);
    IMPLEMENT_SERVICE(GdiDdDDIGetScanLine);
    IMPLEMENT_SERVICE(GdiDdDDIGetSharedPrimaryHandle);
    IMPLEMENT_SERVICE(GdiDdDDIInvalidateActiveVidPn);
    IMPLEMENT_SERVICE(GdiDdDDILock);
    IMPLEMENT_SERVICE(GdiDdDDIOpenAdapterFromDeviceName);
    IMPLEMENT_SERVICE(GdiDdDDIOpenAdapterFromGdiDisplayName);
    IMPLEMENT_SERVICE(GdiDdDDIOpenAdapterFromHdc);
    IMPLEMENT_SERVICE(GdiDdDDIOpenResource);
    IMPLEMENT_SERVICE(GdiDdDDIPollDisplayChildren);
    IMPLEMENT_SERVICE(GdiDdDDIPresent);
    IMPLEMENT_SERVICE(GdiDdDDIQueryAdapterInfo);
    IMPLEMENT_SERVICE(GdiDdDDIQueryAllocationResidency);
    IMPLEMENT_SERVICE(GdiDdDDIQueryResourceInfo);
    IMPLEMENT_SERVICE(GdiDdDDIQueryStatistics);
    IMPLEMENT_SERVICE(GdiDdDDIReleaseProcessVidPnSourceOwners);
    IMPLEMENT_SERVICE(GdiDdDDIRender);
    IMPLEMENT_SERVICE(GdiDdDDISetAllocationPriority);
    IMPLEMENT_SERVICE(GdiDdDDISetContextSchedulingPriority);
    IMPLEMENT_SERVICE(GdiDdDDISetDisplayMode);
    IMPLEMENT_SERVICE(GdiDdDDISetDisplayPrivateDriverFormat);
    IMPLEMENT_SERVICE(GdiDdDDISetGammaRamp);
    IMPLEMENT_SERVICE(GdiDdDDISetProcessSchedulingPriorityClass);
    IMPLEMENT_SERVICE(GdiDdDDISetQueuedLimit);
    IMPLEMENT_SERVICE(GdiDdDDISetVidPnSourceOwner);
    IMPLEMENT_SERVICE(GdiDdDDISharedPrimaryLockNotification);
    IMPLEMENT_SERVICE(GdiDdDDISharedPrimaryUnLockNotification);
    IMPLEMENT_SERVICE(GdiDdDDISignalSynchronizationObject);
    IMPLEMENT_SERVICE(GdiDdDDIWaitForSynchronizationObject);
    IMPLEMENT_SERVICE(GdiDdDDICreateSynchronizationObject2);
    IMPLEMENT_SERVICE(GdiDdDDIWaitForSynchronizationObject2);
    IMPLEMENT_SERVICE(GdiDdDDISignalSynchronizationObject2);
    IMPLEMENT_SERVICE(GdiDdDDIMakeResident);
    IMPLEMENT_SERVICE(GdiDdDDIEvict);
    IMPLEMENT_SERVICE(GdiDdDDIQueryVideoMemoryInfo);
    IMPLEMENT_SERVICE(GdiDdDDICreatePagingQueue);
    IMPLEMENT_SERVICE(GdiDdDDIDestroyPagingQueue);
    IMPLEMENT_SERVICE(GdiDdDDIOfferAllocations);
    IMPLEMENT_SERVICE(GdiDdDDIReclaimAllocations);
    IMPLEMENT_SERVICE(GdiDdDDIReserveGpuVirtualAddress);
    IMPLEMENT_SERVICE(GdiDdDDIMapGpuVirtualAddress);
    IMPLEMENT_SERVICE(GdiDdDDIFreeGpuVirtualAddress);
    IMPLEMENT_SERVICE(GdiDdDDIUpdateGpuVirtualAddress);
    IMPLEMENT_SERVICE(GdiDdDDIWaitForSynchronizationObjectFromCpu);
    IMPLEMENT_SERVICE(GdiDdDDISignalSynchronizationObjectFromCpu);
    IMPLEMENT_SERVICE(GdiDdDDISetVidPnSourceOwner1);
    IMPLEMENT_SERVICE(GdiDdDDIWaitForVerticalBlankEvent2);
    IMPLEMENT_SERVICE(GdiDdDDICheckVidPnExclusiveOwnership);
    IMPLEMENT_SERVICE(GdiDdDDIEnumAdapters);
    IMPLEMENT_SERVICE(GdiDdDDIOpenAdapterFromLuid);
    IMPLEMENT_SERVICE(GdiDdDDICreateAllocation2);
    IMPLEMENT_SERVICE(GdiDdDDIOpenResource2);
    IMPLEMENT_SERVICE(GdiDdDDIOpenSynchronizationObject);
    IMPLEMENT_SERVICE(GdiDdDDICreateKeyedMutex);
    IMPLEMENT_SERVICE(GdiDdDDIOpenKeyedMutex);
    IMPLEMENT_SERVICE(GdiDdDDIDestroyKeyedMutex);
    IMPLEMENT_SERVICE(GdiDdDDIAcquireKeyedMutex);
    IMPLEMENT_SERVICE(GdiDdDDIReleaseKeyedMutex);
    IMPLEMENT_SERVICE(GdiDdDDIGetOverlayState);
    IMPLEMENT_SERVICE(GdiDdDDICheckSharedResourceAccess);
    IMPLEMENT_SERVICE(GdiDdDDIEnumAdapters2);
    IMPLEMENT_SERVICE(GdiDdDDIDestroyAllocation2);
    IMPLEMENT_SERVICE(GdiDdDDILock2);
    IMPLEMENT_SERVICE(GdiDdDDIUnlock2);
    IMPLEMENT_SERVICE(GdiDdDDICreateHwQueue);
    IMPLEMENT_SERVICE(GdiDdDDIDestroyHwQueue);
    IMPLEMENT_SERVICE(GdiDdDDISubmitCommandToHwQueue);
    IMPLEMENT_SERVICE(GdiDdDDISubmitCommand);
    IMPLEMENT_SERVICE(GdiDdDDIGetAllocationPriority);
    IMPLEMENT_SERVICE(GdiDdDDIUpdateAllocationProperty);
    IMPLEMENT_SERVICE(GdiDdDDIChangeVideoMemoryReservation);
    IMPLEMENT_SERVICE(GdiDdDDISetStablePowerState);
    IMPLEMENT_SERVICE(GdiDdDDIQueryClockCalibration);
    IMPLEMENT_SERVICE(GdiDdDDISetContextInProcessSchedulingPriority);
    IMPLEMENT_SERVICE(GdiDdDDIGetContextInProcessSchedulingPriority);
    IMPLEMENT_SERVICE(GdiDdDDIRegisterTrimNotification);
    IMPLEMENT_SERVICE(GdiDdDDIUnregisterTrimNotification);
    IMPLEMENT_SERVICE(GdiDdDDIRegisterBudgetChangeNotification);
    IMPLEMENT_SERVICE(GdiDdDDIUnregisterBudgetChangeNotification);
    IMPLEMENT_SERVICE(GdiDdDDIInvalidateCache);
    IMPLEMENT_SERVICE(GdiDdDDIGetSharedResourceAdapterLuid);
    IMPLEMENT_SERVICE(GdiDdDDIOpenResourceFromNtHandle);
    IMPLEMENT_SERVICE(GdiDdDDIQueryResourceInfoFromNtHandle);
    IMPLEMENT_SERVICE(GdiDdDDIOpenSyncObjectFromNtHandle);
    IMPLEMENT_SERVICE(GdiDdDDIOpenSyncObjectFromNtHandle2);
    IMPLEMENT_SERVICE(GdiDdDDIOpenSyncObjectNtHandleFromName);
    IMPLEMENT_SERVICE(GdiDdDDIOpenNtHandleFromName);
    IMPLEMENT_SERVICE(GdiDdDDICreateOutputDupl);
    IMPLEMENT_SERVICE(GdiDdDDIDestroyOutputDupl);
    IMPLEMENT_SERVICE(GdiDdDDIOutputDuplGetFrameInfo);
    IMPLEMENT_SERVICE(GdiDdDDIOutputDuplGetMetaData);
    IMPLEMENT_SERVICE(GdiDdDDIOutputDuplGetPointerShapeData);
    IMPLEMENT_SERVICE(GdiDdDDIOutputDuplPresent);
    IMPLEMENT_SERVICE(GdiDdDDIOutputDuplReleaseFrame);
    IMPLEMENT_SERVICE(GdiDdDDIPresentMultiPlaneOverlay);
    IMPLEMENT_SERVICE(GdiDdDDICheckMultiPlaneOverlaySupport);
    IMPLEMENT_SERVICE(GdiDdDDIEnumAdapters3);
    IMPLEMENT_SERVICE(GdiDdDDIAcquireKeyedMutex2);
    IMPLEMENT_SERVICE(GdiDdDDICreateKeyedMutex2);
    IMPLEMENT_SERVICE(GdiDdDDIOpenKeyedMutex2);
    IMPLEMENT_SERVICE(GdiDdDDIReleaseKeyedMutex2);
    IMPLEMENT_SERVICE(GdiDdDDICancelPresents);
    IMPLEMENT_SERVICE(GdiDdDDICreateContextVirtual);
    IMPLEMENT_SERVICE(GdiDdDDIGetDWMVerticalBlankEvent);
    IMPLEMENT_SERVICE(GdiDdDDIGetMultiPlaneOverlayCaps);
    IMPLEMENT_SERVICE(GdiDdDDIQueryVidPnExclusiveOwnership);
    IMPLEMENT_SERVICE(GdiDdDDISetSyncRefreshCountWaitTarget);
    IMPLEMENT_SERVICE(GdiDdDDISetVidPnSourceOwner2);
    IMPLEMENT_SERVICE(GdiDdDDISignalSynchronizationObjectFromGpu);
    IMPLEMENT_SERVICE(GdiDdDDICheckMultiPlaneOverlaySupport2);
    IMPLEMENT_SERVICE(GdiDdDDICheckMultiPlaneOverlaySupport3);
    IMPLEMENT_SERVICE(GdiDdDDIPresentMultiPlaneOverlay2);
    IMPLEMENT_SERVICE(GdiDdDDIPresentMultiPlaneOverlay3);
    IMPLEMENT_SERVICE(GdiDdDDIGetPresentQueueEvent);
    IMPLEMENT_SERVICE(GdiDdDDIShareObjects);
    IMPLEMENT_SERVICE(GdiDdDDIWaitForSynchronizationObjectFromGpu);
    IMPLEMENT_SERVICE(UserActivateKeyboardLayout);
    IMPLEMENT_SERVICE(UserAssociateInputContext);
    IMPLEMENT_SERVICE(UserAttachThreadInput);
    IMPLEMENT_SERVICE(UserBuildHimcList);
    IMPLEMENT_SERVICE(UserCallMsgFilter);
    IMPLEMENT_SERVICE(UserCallNextHookEx);
    IMPLEMENT_SERVICE(UserChangeClipboardChain);
    IMPLEMENT_SERVICE(UserChangeDisplaySettings);
    IMPLEMENT_SERVICE(UserChildWindowFromPointEx);
    IMPLEMENT_SERVICE(UserCopyAcceleratorTable);
    IMPLEMENT_SERVICE(UserCountClipboardFormats);
    IMPLEMENT_SERVICE(UserCreateInputContext);
    IMPLEMENT_SERVICE(UserCreateWindowStation);
    IMPLEMENT_SERVICE(UserDestroyInputContext);
    IMPLEMENT_SERVICE(UserDisableThreadIme);
    IMPLEMENT_SERVICE(UserExcludeUpdateRgn);
    IMPLEMENT_SERVICE(UserGetCaretPos);
    IMPLEMENT_SERVICE(UserGetClipboardFormatName);
    IMPLEMENT_SERVICE(UserGetClipboardOwner);
    IMPLEMENT_SERVICE(UserGetClipboardSequenceNumber);
    IMPLEMENT_SERVICE(UserGetClipboardViewer);
    IMPLEMENT_SERVICE(UserGetCursorFrameInfo);
    IMPLEMENT_SERVICE(UserGetCursorInfo);
    IMPLEMENT_SERVICE(UserGetInternalWindowPos);
    IMPLEMENT_SERVICE(UserGetKeyNameText);
    IMPLEMENT_SERVICE(UserGetMenuBarInfo);
    IMPLEMENT_SERVICE(UserGetMenuItemRect);
    IMPLEMENT_SERVICE(UserGetMouseMovePointsEx);
    IMPLEMENT_SERVICE(UserGetObjectInformation);
    IMPLEMENT_SERVICE(UserGetOpenClipboardWindow);
    IMPLEMENT_SERVICE(UserGetPriorityClipboardFormat);
    IMPLEMENT_SERVICE(UserGetProcessWindowStation);
    IMPLEMENT_SERVICE(UserGetRawInputBuffer);
    IMPLEMENT_SERVICE(UserGetRawInputData);
    IMPLEMENT_SERVICE(UserGetRawInputDeviceInfo);
    IMPLEMENT_SERVICE(UserGetRawInputDeviceList);
    IMPLEMENT_SERVICE(UserGetRegisteredRawInputDevices);
    IMPLEMENT_SERVICE(UserGetThreadDesktop);
    IMPLEMENT_SERVICE(UserGetTitleBarInfo);
    IMPLEMENT_SERVICE(UserLockWindowUpdate);
    IMPLEMENT_SERVICE(UserMenuItemFromPoint);
    IMPLEMENT_SERVICE(UserNotifyWinEvent);
    IMPLEMENT_SERVICE(UserOpenDesktop);
    IMPLEMENT_SERVICE(UserOpenInputDesktop);
    IMPLEMENT_SERVICE(UserOpenWindowStation);
    IMPLEMENT_SERVICE(UserRealChildWindowFromPoint);
    IMPLEMENT_SERVICE(UserRegisterHotKey);
    IMPLEMENT_SERVICE(UserRegisterRawInputDevices);
    IMPLEMENT_SERVICE(UserScrollDC);
    IMPLEMENT_SERVICE(UserSendInput);
    IMPLEMENT_SERVICE(UserSetClipboardViewer);
    IMPLEMENT_SERVICE(UserSetInternalWindowPos);
    IMPLEMENT_SERVICE(UserSetMenuContextHelpId);
    IMPLEMENT_SERVICE(UserSetMenuDefaultItem);
    IMPLEMENT_SERVICE(UserSetObjectInformation);
    IMPLEMENT_SERVICE(UserSetProcessWindowStation);
    IMPLEMENT_SERVICE(UserSetShellWindowEx);
    IMPLEMENT_SERVICE(UserSetSysColors);
    IMPLEMENT_SERVICE(UserSetSystemMenu);
    IMPLEMENT_SERVICE(UserSetSystemTimer);
    IMPLEMENT_SERVICE(UserSetThreadDesktop);
    IMPLEMENT_SERVICE(UserSetWindowsHookEx);
    IMPLEMENT_SERVICE(UserSetWindowWord);
    IMPLEMENT_SERVICE(UserSetWinEventHook);
    IMPLEMENT_SERVICE(UserSwitchDesktop);
    IMPLEMENT_SERVICE(UserThunkedMenuInfo);
    IMPLEMENT_SERVICE(UserGetLayeredWindowAttributes);
    IMPLEMENT_SERVICE(UserSetLayeredWindowAttributes);
    IMPLEMENT_SERVICE(UserVkKeyScanEx);
    IMPLEMENT_SERVICE(UserAddClipboardFormatListener);
    IMPLEMENT_SERVICE(UserRemoveClipboardFormatListener);
    IMPLEMENT_SERVICE(UserGetUpdatedClipboardFormats);
    IMPLEMENT_SERVICE(UserGetQueueStatus);
#undef IMPLEMENT_SERVICE
}

#endif

BOOL WINAPI DllMain( HINSTANCE inst, DWORD reason, void *reserved )
{
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
#ifndef __REACTOS__
    LdrDisableThreadCalloutsForDll( inst );
    NtCurrentTeb()->Peb->KernelCallbackTable = user_callbacks;
#else
    NtCurrentPeb()->KernelCallbackTable = UserCallbacks;
    InitServiceTable();
#endif
    return TRUE;
}
