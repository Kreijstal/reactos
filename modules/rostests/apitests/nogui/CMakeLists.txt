
list(APPEND SOURCE
    DelayLoadActCtx.c
    LoadWithoutGui.c
    testlist.c)

# No user32 and no gdi32: the test checks that they are not loaded
add_executable(nogui_apitest ${SOURCE})
set_module_type(nogui_apitest win32cui)
target_link_libraries(nogui_apitest winetestlib)
add_importlibs(nogui_apitest setupapi advapi32 psapi msvcrt kernel32 ntdll)
add_rostests_file(TARGET nogui_apitest)
