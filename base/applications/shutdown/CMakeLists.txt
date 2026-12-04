
list(APPEND SOURCE
    gui.c
    misc.c
    shutdown.c
    precomp.h)

add_executable(shutdown ${SOURCE} shutdown.rc)
add_pch(shutdown precomp.h SOURCE)
set_module_type(shutdown win32cui UNICODE)
target_link_libraries(shutdown conutils)
# user32 only for the dialog and the logoff: shutting down and restarting
# also work without the Windows GUI subsystem
add_delay_importlibs(shutdown user32)
add_importlibs(shutdown advapi32 powrprof msvcrt kernel32)
add_cd_file(TARGET shutdown DESTINATION reactos/system32 FOR all)
