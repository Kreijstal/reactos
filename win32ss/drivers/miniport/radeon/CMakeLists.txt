
list(APPEND SOURCE
    atom.c
    radeon.c
    dma.c
    aruba.c
    radeon_atombios.c
    radeon_bios.c
    radeon_modeset.c
    radeon.h)

add_library(radeonfb MODULE ${SOURCE} radeonfb.rc)
set_module_type(radeonfb kernelmodedriver)
add_importlibs(radeonfb ntoskrnl videoprt)
target_link_libraries(radeonfb libcntpr)
add_cd_file(TARGET radeonfb DESTINATION reactos/system32/drivers FOR all)
add_framebuf_driver_inf(radeonfb "${ENABLE_RADEON_MESA}")

if(NOT MSVC)
    # atom.c is imported near-verbatim from the Linux radeon driver
    target_compile_options(radeonfb PRIVATE -Wno-unused-function -Wno-pointer-arith)
endif()

# RADEON_ARUBA_FIRMWARE_DIR (win32ss/drivers) opts into a one-shot X550DP
# test. Normal builds neither fetch nor embed firmware, nor touch the CP.
if(RADEON_ARUBA_FIRMWARE_DIR)
    if(NOT ARCH STREQUAL "amd64")
        message(FATAL_ERROR "The Aruba graphics probe requires amd64")
    endif()
    include(aruba_firmware.cmake)
    target_sources(radeonfb PRIVATE aruba_gfx.c)
    target_compile_definitions(radeonfb PRIVATE RADEON_ARUBA_GFX_PROBE)
endif()
