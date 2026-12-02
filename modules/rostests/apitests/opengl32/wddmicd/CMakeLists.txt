
spec2def(wddmicd.dll wddmicd.spec)

add_library(wddmicd MODULE
    wddmicd.c
    ${CMAKE_CURRENT_BINARY_DIR}/wddmicd.def)
set_module_type(wddmicd win32dll ENTRYPOINT 0)
add_importlibs(wddmicd msvcrt kernel32)
add_rostests_file(TARGET wddmicd)
