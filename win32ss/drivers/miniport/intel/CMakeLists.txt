
list(APPEND SOURCE
    intelfb.c
    intel_display.c
    intel_dp.c
    intel_drm.c
    intel_exec.c
    intel_gt.c
    intel_vbt.c
    drm/idrm_core.c
    drm/idrm_lrc.c
    intel.h
    intel_regs.h)

add_library(intelfb MODULE ${SOURCE} intelfb.rc)
set_module_type(intelfb kernelmodedriver)
add_importlibs(intelfb ntoskrnl hal videoprt)
target_link_libraries(intelfb libcntpr ${PSEH_LIB})
add_cd_file(TARGET intelfb DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(intelfb intelfb.inf)
add_registry_inf(intelfb_reg.inf)

if(NOT MSVC)
    # The tree builds with -Wno-format; this driver's DbgPrint formats are checked
    target_compile_options(intelfb PRIVATE -Wformat)
endif()
