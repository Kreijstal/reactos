
list(APPEND SOURCE
    atom.c
    radeon.c
    dma.c
    aruba.c
    aruba_gfx.c
    aruba_cp.c
    radeon_drm.c
    gart.c
    drm/rdrm.c
    drm/rdrm_info.c
    drm/evergreen_cs.c
    drm/radeon_cs_util.c
    radeon_atombios.c
    radeon_bios.c
    radeon_modeset.c
    radeon.h)

add_library(radeonfb MODULE ${SOURCE} radeonfb.rc)
set_module_type(radeonfb kernelmodedriver)
add_importlibs(radeonfb ntoskrnl videoprt)
target_link_libraries(radeonfb libcntpr ${PSEH_LIB})
add_cd_file(TARGET radeonfb DESTINATION reactos/system32/drivers FOR all)
add_framebuf_driver_inf(radeonfb "${ENABLE_RADEON_MESA}")
add_framebuf_registry_inf(radeonfb_reg.inf "${ENABLE_RADEON_MESA}")
include(firmware/firmware.cmake)

if(NOT MSVC)
    # atom.c is imported near-verbatim from the Linux radeon driver
    target_compile_options(radeonfb PRIVATE -Wno-unused-function -Wno-pointer-arith)
    # The tree builds with -Wno-format; this driver's DbgPrint and RcsLog
    # formats are checked (RcsLog carries the printf attribute).
    target_compile_options(radeonfb PRIVATE -Wformat)
endif()

