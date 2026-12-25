add_definitions(-D_WOW64_)
spec2def(wow64.dll def/wow64.spec ADD_IMPORTLIB)

if(ARCH STREQUAL "arm64")
    set(wow64_cpu_sources arm64/fex.c)
else()
    add_asm_files(wow64_asm srasm.S exception.S)
    set(wow64_cpu_sources entrypoint.c exception.c ${wow64_asm})
endif()
add_library(wow64 MODULE
    ${wow64_cpu_sources}
    thunks.c
    wow64.c
    wine/registry.c
    wine/struct32.h
    wine/file.c
    wine/security.c
    wine/system.c
    wine/syscall.c
    wine/sync.c
    wine/process.c
    wine/virtual.c
    ros_wow64_private.h
    entrypoint.h
    ${CMAKE_CURRENT_BINARY_DIR}/wow64.def
    ${CMAKE_CURRENT_BINARY_DIR}/wow64_stubs.c)

set_module_type(wow64 win32dll UNICODE ENTRYPOINT DllMain 12)
#############################################
## HACK FOR MSVC COMPILATION WITH win32dll ##
set_subsystem(wow64 console)
################# END  HACK #################

# FIXME: force a base address below 4 GiB, this one was chosen arbitrarily
set_image_base(wow64 0xFF000000)
target_link_libraries(wow64 wow64reg ${PSEH_LIB})
if(DLL_EXPORT_VERSION LESS 0x600)
    # NtGetNlsSectionPtr and NtInitializeNlsFiles
    add_importlibs(wow64 ntdll_vista)
endif()
add_importlibs(wow64 ntdll)

add_cd_file(TARGET wow64 DESTINATION reactos/system32 FOR all)
