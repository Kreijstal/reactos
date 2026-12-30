
#define STANDALONE
#include <apitest.h>

extern void func_AttachThreadInput(void);
extern void func_BadArguments(void);
extern void func_CallbackUnwind(void);
extern void func_CharFuncs(void);
extern void func_ClipboardBitmap(void);
extern void func_CloseWindow(void);
extern void func_ConsoleDesktop(void);
extern void func_CopyImage(void);
extern void func_CreateDialog(void);
extern void func_CreateIconFromResourceEx(void);
extern void func_CreateWindowEx(void);
extern void func_DeferWindowPos(void);
extern void func_DesktopWindowMessages(void);
extern void func_DestroyCursorIcon(void);
extern void func_DestroyWindow(void);
extern void func_DM_REPOSITION(void);
extern void func_DrawIconEx(void);
extern void func_DrawText(void);
extern void func_desktop(void);
extern void func_EmptyClipboard(void);
extern void func_DisplayMonitors(void);
extern void func_EndPaint(void);
extern void func_EnumDisplaySettings(void);
extern void func_GetClassInfo(void);
extern void func_GetDCEx(void);
extern void func_GetIconInfo(void);
extern void func_GetKeyState(void);
extern void func_GetMessageTime(void);
extern void func_GetPeekMessage(void);
extern void func_GetSetWindowInt(void);
extern void func_GetSystemMetrics(void);
extern void func_GetUserObjectInformation(void);
extern void func_GetWindowPlacement(void);
extern void func_GW_ENABLEDPOPUP(void);
extern void func_InitializeLpkHooks(void);
extern void func_IsHungAppWindow(void);
extern void func_IsServerSideWindow(void);
extern void func_KbdLayout(void);
extern void func_keybd_event(void);
extern void func_LoadImage(void);
extern void func_LoadImageGCC(void);
extern void func_LoadKeyboardLayout(void);
extern void func_LookupIconIdFromDirectoryEx(void);
extern void func_MenuUI(void);
extern void func_MessageStateAnalyzer(void);
extern void func_MultiDisplayChange(void);
extern void func_MultiMonitorWindows(void);
extern void func_NcCaptionPaint(void);
extern void func_NcPaintRgn(void);
extern void func_NextDlgItem(void);
extern void func_NoForeground(void);
extern void func_NtUserProbe(void);
extern void func_PngIcon(void);
extern void func_PrivateExtractIcons(void);
extern void func_RawInput(void);
extern void func_RealGetWindowClass(void);
extern void func_RedrawWindow(void);
extern void func_RegisterHotKey(void);
extern void func_RegisterPowerSettingNotification(void);
extern void func_RegisterClassEx(void);
extern void func_ScrollBarRedraw(void);
extern void func_ScrollBarWndExtra(void);
extern void func_ScrollDC(void);
extern void func_ScrollWindowEx(void);
extern void func_SendMessageDestroy(void);
extern void func_SendMessageTimeout(void);
extern void func_InSendMessageEx(void);
extern void func_SetActiveWindow(void);
extern void func_SetClassLongPtr(void);
extern void func_SetCursorPos(void);
extern void func_SetFocus(void);
extern void func_SetParent(void);
extern void func_SetProp(void);
extern void func_SetScrollInfo(void);
extern void func_SetScrollRange(void);
extern void func_SetTimer(void);
extern void func_SetWindowPlacement(void);
extern void func_ShellHookWindow(void);
extern void func_ShowWindow(void);
extern void func_SwitchToThisWindow(void);
extern void func_SystemParametersInfo(void);
extern void func_ThreadCleanup(void);
extern void func_SystemMenu(void);
extern void func_TrackMouseEvent(void);
extern void func_TrackPopupMenuEx(void);
extern void func_UserHandleGrantAccess(void);
extern void func_UserHandleLimit(void);
extern void func_VirtualKey(void);
extern void func_NoRedirectionBitmap(void);
extern void func_UpdateLayeredWindow(void);
extern void func_WndProc(void);
extern void func_wsprintfApi(void);

const struct test winetest_testlist[] =
{
    { "AttachThreadInput", func_AttachThreadInput },
    { "BadArguments", func_BadArguments },
    { "CallbackUnwind", func_CallbackUnwind },
    { "CharFuncs", func_CharFuncs },
    { "ClipboardBitmap", func_ClipboardBitmap },
    { "CloseWindow", func_CloseWindow },
    { "ConsoleDesktop", func_ConsoleDesktop },
    { "CopyImage", func_CopyImage },
    { "CreateDialog", func_CreateDialog },
    { "CreateIconFromResourceEx", func_CreateIconFromResourceEx },
    { "CreateWindowEx", func_CreateWindowEx },
    { "DeferWindowPos", func_DeferWindowPos },
    { "DesktopWindowMessages", func_DesktopWindowMessages },
    { "DestroyCursorIcon", func_DestroyCursorIcon },
    { "DestroyWindow", func_DestroyWindow },
    { "DM_REPOSITION", func_DM_REPOSITION },
    { "DrawIconEx", func_DrawIconEx },
    { "DrawText", func_DrawText },
    { "desktop", func_desktop },
    { "EmptyClipboard", func_EmptyClipboard },
    { "DisplayMonitors", func_DisplayMonitors },
    { "EndPaint", func_EndPaint },
    { "EnumDisplaySettings", func_EnumDisplaySettings },
    { "GetClassInfo", func_GetClassInfo },
    { "GetDCEx", func_GetDCEx },
    { "GetIconInfo", func_GetIconInfo },
    { "GetKeyState", func_GetKeyState },
    { "GetMessageTime", func_GetMessageTime },
    { "GetPeekMessage", func_GetPeekMessage },
    { "GetSetWindowInt", func_GetSetWindowInt },
    { "GetSystemMetrics", func_GetSystemMetrics },
    { "GetUserObjectInformation", func_GetUserObjectInformation },
    { "GetWindowPlacement", func_GetWindowPlacement },
    { "GW_ENABLEDPOPUP", func_GW_ENABLEDPOPUP },
    { "InitializeLpkHooks", func_InitializeLpkHooks },
    { "IsHungAppWindow", func_IsHungAppWindow },
    { "IsServerSideWindow", func_IsServerSideWindow },
    { "KbdLayout", func_KbdLayout },
    { "keybd_event", func_keybd_event },
    { "LoadImage", func_LoadImage },
    { "LoadImageGCC", func_LoadImageGCC },
    { "LoadKeyboardLayout", func_LoadKeyboardLayout },
    { "LookupIconIdFromDirectoryEx", func_LookupIconIdFromDirectoryEx },
    { "MenuUI", func_MenuUI },
    { "MessageStateAnalyzer", func_MessageStateAnalyzer },
    { "MultiDisplayChange", func_MultiDisplayChange },
    { "MultiMonitorWindows", func_MultiMonitorWindows },
    { "NcCaptionPaint", func_NcCaptionPaint },
    { "NcPaintRgn", func_NcPaintRgn },
    { "NextDlgItem", func_NextDlgItem },
    { "NoForeground", func_NoForeground },
    { "NtUserProbe", func_NtUserProbe },
    { "PngIcon", func_PngIcon },
    { "PrivateExtractIcons", func_PrivateExtractIcons },
    { "RawInput", func_RawInput },
    { "RealGetWindowClass", func_RealGetWindowClass },
    { "RedrawWindow", func_RedrawWindow },
    { "RegisterHotKey", func_RegisterHotKey },
    { "RegisterPowerSettingNotification", func_RegisterPowerSettingNotification },
    { "RegisterClassEx", func_RegisterClassEx },
    { "ScrollBarRedraw", func_ScrollBarRedraw },
    { "ScrollBarWndExtra", func_ScrollBarWndExtra },
    { "ScrollDC", func_ScrollDC },
    { "ScrollWindowEx", func_ScrollWindowEx },
    { "SendMessageDestroy", func_SendMessageDestroy },
    { "SendMessageTimeout", func_SendMessageTimeout },
    { "InSendMessageEx", func_InSendMessageEx },
    { "SetActiveWindow", func_SetActiveWindow },
    { "SetClassLongPtr", func_SetClassLongPtr },
    { "SetCursorPos", func_SetCursorPos },
    { "SetFocus", func_SetFocus },
    { "SetParent", func_SetParent },
    { "SetProp", func_SetProp },
    { "SetScrollInfo", func_SetScrollInfo },
    { "SetScrollRange", func_SetScrollRange },
    { "SetTimer", func_SetTimer },
    { "SetWindowPlacement", func_SetWindowPlacement },
    { "ShellHookWindow", func_ShellHookWindow },
    { "ShowWindow", func_ShowWindow },
    { "SwitchToThisWindow", func_SwitchToThisWindow },
    { "SystemMenu", func_SystemMenu },
    { "SystemParametersInfo", func_SystemParametersInfo },
    { "ThreadCleanup", func_ThreadCleanup },
    { "TrackMouseEvent", func_TrackMouseEvent },
    { "TrackPopupMenuEx", func_TrackPopupMenuEx },
    { "UserHandleGrantAccess", func_UserHandleGrantAccess },
    { "UserHandleLimit", func_UserHandleLimit },
    { "VirtualKey", func_VirtualKey },
    { "NoRedirectionBitmap", func_NoRedirectionBitmap },
    { "UpdateLayeredWindow", func_UpdateLayeredWindow },
    { "WndProc", func_WndProc },
    { "wsprintfApi", func_wsprintfApi },
    { 0, 0 }
};

