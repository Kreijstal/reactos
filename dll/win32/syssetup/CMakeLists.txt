
spec2def(syssetup.dll syssetup.spec)

list(APPEND SOURCE
    addons.c
    answerfile.c
    classinst.c
    dllmain.c
    install.c
    logfile.c
    netinstall.c
    plugins.c
    proppage.c
    security.c
    wizard.c
    precomp.h
    ${CMAKE_CURRENT_BINARY_DIR}/syssetup_stubs.c)

add_library(syssetup MODULE
    ${SOURCE}
    syssetup.rc
    ${CMAKE_CURRENT_BINARY_DIR}/syssetup.def)
add_pch(syssetup precomp.h SOURCE)

set_module_type(syssetup win32dll UNICODE)
target_link_libraries(syssetup uuid wine tzlib unattxml ${PSEH_LIB})
# The class installers and co-installers also run on systems without the
# Windows GUI subsystem (drvinst.exe on a headless system): the GUI is needed
# only by the setup wizard and the property pages
add_delay_importlibs(syssetup gdi32 user32 comctl32 shell32 shlwapi)
add_importlibs(syssetup advapi32 samlib userenv setupapi rpcrt4 ole32 fmifs netapi32 msvcrt kernel32 kernel32_vista ntdll)
add_cd_file(TARGET syssetup DESTINATION reactos/system32 FOR all)
