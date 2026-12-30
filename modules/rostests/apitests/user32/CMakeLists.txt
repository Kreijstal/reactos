add_subdirectory(makeimg)

include_directories(${REACTOS_SOURCE_DIR}/win32ss/include)

list(APPEND SOURCE
    AttachThreadInput.c
    ../include/msgtrace.c
    BadArguments.c
    CallbackUnwind.c
    CharFuncs.c
    ClipboardBitmap.c
    CloseWindow.c
    ConsoleDesktop.c
    CopyImage.c
    CreateDialog.c
    CreateIconFromResourceEx.c
    CreateWindowEx.c
    DeferWindowPos.c
    DesktopWindowMessages.c
    DestroyCursorIcon.c
    DestroyWindow.c
    DM_REPOSITION.c
    DrawIconEx.c
    DrawText.c
    desktop.c
    EmptyClipboard.c
    DisplayMonitors.c
    EndPaint.c
    EnumDisplaySettings.c
    GetClassInfo.c
    GetDCEx.c
    GetIconInfo.c
    GetKeyState.c
    GetMessageTime.c
    GetPeekMessage.c
    GetSetWindowInt.c
    GetSystemMetrics.c
    GetUserObjectInformation.c
    GetWindowPlacement.c
    GW_ENABLEDPOPUP.c
    InitializeLpkHooks.c
    IsHungAppWindow.c
    IsServerSideWindow.c
    KbdLayout.c
    keybd_event.c
    LoadImage.c
    LoadImageGCC.c
    LoadKeyboardLayout.c
    LookupIconIdFromDirectoryEx.c
    MenuUI.c
    MessageStateAnalyzer.c
    MultiDisplayChange.c
    MultiMonitorWindows.c
    NcCaptionPaint.c
    NcPaintRgn.c
    NextDlgItem.c
    NoForeground.c
    PngIcon.c
    PrivateExtractIcons.c
    RawInput.c
    RealGetWindowClass.c
    RedrawWindow.c
    RegisterClassEx.c
    RegisterHotKey.c
    RegisterPowerSettingNotification.c
    ScrollBarRedraw.c
    ScrollBarWndExtra.c
    ScrollDC.c
    ScrollWindowEx.c
    SendMessageDestroy.c
    SendMessageTimeout.c
    InSendMessageEx.c
    SetActiveWindow.c
    SetClassLongPtr.c
    SetCursorPos.c
    SetFocus.c
    SetParent.c
    SetProp.c
    SetScrollInfo.c
    SetScrollRange.c
    SetTimer.c
    SetWindowPlacement.c
    ShellHookWindow.c
    ShowWindow.c
    SwitchToThisWindow.c
    SystemMenu.c
    SystemParametersInfo.c
    ThreadCleanup.c
    TrackMouseEvent.c
    TrackPopupMenuEx.c
    UserHandleGrantAccess.c
    UserHandleLimit.c
    VirtualKey.c
    NoRedirectionBitmap.c
    UpdateLayeredWindow.c
    WndProc.c
    wsprintf.c)

list(APPEND PCH_SKIP_SOURCE
    NtUserProbe.c
    testlist.c)

add_executable(user32_apitest
    ${SOURCE}
    ${PCH_SKIP_SOURCE}
    user32_apitest.rc
    user32_apitest_1bpp.rc)

target_link_libraries(user32_apitest wine ${PSEH_LIB} win32ksys)
set_module_type(user32_apitest win32cui)
add_importlibs(user32_apitest advapi32 imm32 gdi32 user32 msvcrt kernel32 ntdll)
add_pch(user32_apitest precomp.h "${PCH_SKIP_SOURCE}")
add_rostests_file(TARGET user32_apitest)

add_executable(user32_apitest_menuui user32_apitest_menuui.c)
set_module_type(user32_apitest_menuui win32gui UNICODE)
add_importlibs(user32_apitest_menuui user32 msvcrt kernel32)
add_rostests_file(TARGET user32_apitest_menuui)
add_dependencies(user32_apitest user32_apitest_menuui)

add_rostests_file(FILE "${CMAKE_CURRENT_SOURCE_DIR}/verclasstest1.manifest")
add_rostests_file(FILE "${CMAKE_CURRENT_SOURCE_DIR}/verclasstest2.manifest")
