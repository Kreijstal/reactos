
list(APPEND SOURCE
    enable.c
    palette.c
    pointer.c
    present.c
    screen.c
    shadow.c
    surface.c
    upload.c
    framebuf.h)

add_library(framebuf MODULE
    ${SOURCE}
    framebuf.rc)

set_module_type(framebuf kerneldll ENTRYPOINT DrvEnableDriver 12)
add_pch(framebuf framebuf.h SOURCE)
target_link_libraries(framebuf libcntpr)
add_importlibs(framebuf win32k)
add_dependencies(framebuf psdk)
add_cd_file(TARGET framebuf DESTINATION reactos/system32 FOR all)

# Only adapters explicitly configured for Mesa advertise the ICD.
if(FRAMEBUF_MESA_DLL)
    add_library(mesafb MODULE EXCLUDE_FROM_ALL ${SOURCE} mesafb.rc)
    target_compile_definitions(mesafb PRIVATE FRAMEBUF_MESA)
    set_module_type(mesafb kerneldll ENTRYPOINT DrvEnableDriver 12)
    target_link_libraries(mesafb libcntpr)
    add_importlibs(mesafb win32k)
    add_dependencies(mesafb psdk)
    if(ENABLE_NOUVEAU OR ENABLE_RADEON_MESA OR ENABLE_UEFIFB_MESA)
        add_cd_file(TARGET mesafb DESTINATION reactos/system32 FOR all)
    endif()
endif()
