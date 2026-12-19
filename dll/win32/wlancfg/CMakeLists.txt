
spec2def(wlancfg.dll wlancfg.spec)

list(APPEND SOURCE
    wlancfg.c
    ${CMAKE_CURRENT_BINARY_DIR}/wlancfg.def)

add_library(wlancfg MODULE ${SOURCE} wlancfg.rc)
set_module_type(wlancfg win32dll UNICODE)
add_importlibs(wlancfg netsh wlanapi iphlpapi msvcrt kernel32 ntdll)
add_cd_file(TARGET wlancfg DESTINATION reactos/system32 FOR all)
