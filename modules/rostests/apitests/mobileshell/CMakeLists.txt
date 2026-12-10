
list(APPEND SOURCE
    launcher.c
    phoneom.c
    testlist.c)

add_executable(mobileshell_apitest ${SOURCE})
set_module_type(mobileshell_apitest win32cui)
add_importlibs(mobileshell_apitest advapi32 user32 msvcrt kernel32)
add_rostests_file(TARGET mobileshell_apitest)
