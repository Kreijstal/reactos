
list(APPEND SOURCE
    framebuffer.c
    uefifb.c
    uefifb.h)

add_library(uefifb MODULE ${SOURCE} uefifb.rc)
set_module_type(uefifb kernelmodedriver)
add_importlibs(uefifb ntoskrnl videoprt)
target_link_libraries(uefifb libcntpr)
add_cd_file(TARGET uefifb DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(uefifb uefifb.inf)

# Win32k can load the legacy GOP service before PnP installs uefifb.inf.
# Populate Device0 before the first desktop.
add_registry_inf(uefifb_reg.inf)
