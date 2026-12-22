
spec2def(userenv.dll userenv.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    appcontainer.c
    desktop.c
    directory.c
    environment.c
    gpolicy.c
    misc.c
    profile.c
    registry.c
    setup.c
    sid.c
    userenv.c)

list(APPEND PCH_SKIP_SOURCE
    ${CMAKE_CURRENT_BINARY_DIR}/userenv_stubs.c)

add_library(userenv MODULE
    ${SOURCE}
    ${PCH_SKIP_SOURCE}
    userenv.rc
    ${CMAKE_CURRENT_BINARY_DIR}/userenv.def)

set_module_type(userenv win32dll)
target_link_libraries(userenv uuid pathcch_static)
target_compile_definitions(userenv PRIVATE STATIC_PATHCCH)
add_importlibs(userenv advapi32 advapi32_vista msvcrt kernel32 ntdll)
# user32 is only needed for the profile error dialog; services.exe and the
# other system processes load userenv.dll also when there is no Windows GUI.
add_delay_importlibs(userenv user32)
if(DLL_EXPORT_VERSION GREATER_EQUAL 0x602)
    add_delay_importlibs(userenv bcrypt)
endif()
add_pch(userenv precomp.h "${PCH_SKIP_SOURCE}")
add_cd_file(TARGET userenv DESTINATION reactos/system32 FOR all)
