remove_definitions(-D_WIN32_WINNT=${REACTOS_TARGET_NT} -DWINVER=${REACTOS_TARGET_NT})
add_definitions(-DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A000000)

add_executable(win10_apitest core.c windowprops.c security.c tokeninfo.c restart.c patchimage.c loopwake.c c99math.c chromeapi.c testlist.c)
set_module_type(win10_apitest win32cui)
target_link_libraries(win10_apitest uuid)
add_importlibs(win10_apitest advapi32 ole32 gdi32 user32 ws2_32 iphlpapi version winmm msvcrt kernel32 ntdll)
add_rostests_file(TARGET win10_apitest)
