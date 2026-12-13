
list(APPEND SOURCE
    framebuffer.c
    uefifb.c
    uefifb.h)

add_library(uefifb MODULE ${SOURCE} uefifb.rc)
set_module_type(uefifb kernelmodedriver)
add_importlibs(uefifb ntoskrnl videoprt)
target_link_libraries(uefifb libcntpr)
add_cd_file(TARGET uefifb DESTINATION reactos/system32/drivers FOR all)
add_framebuf_driver_inf(uefifb "${ENABLE_UEFIFB_MESA}")

# Win32k can load the legacy GOP service before PnP installs uefifb.inf.
# Populate Device0 before the first desktop.
if(ENABLE_UEFIFB_MESA)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS uefifb_reg.inf)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/uefifb_reg.inf" reg)
    string(REPLACE "\"framebuf\"" "\"mesafb\"" reg "${reg}")
    set(boot_inf "${CMAKE_CURRENT_BINARY_DIR}/uefifb_mesa_reg.inf")
    file(CONFIGURE OUTPUT "${boot_inf}" CONTENT "@reg@\n" @ONLY)
    add_registry_inf("${boot_inf}")
else()
    add_registry_inf(uefifb_reg.inf)
endif()
