add_library(uvc_payload STATIC payload.c)
add_executable(uvc_payload_test test.c)
target_link_libraries(uvc_payload_test uvc_payload)
set_module_type(uvc_payload_test win32cui)
add_importlibs(uvc_payload_test msvcrt kernel32)

list(APPEND SOURCE
    control.c
    descriptor.c
    filter.c
    guid.c
    pin.c
    still.c
    lntuvc.c)

add_library(lntuvc MODULE
    ${SOURCE}
    lntuvc.rc)

target_link_libraries(lntuvc
    libcntpr
    ${PSEH_LIB})

set_module_type(lntuvc kernelmodedriver)
add_importlibs(lntuvc ks ntoskrnl hal usbd)

if(LIBERNT_UVC)
    add_cd_file(TARGET lntuvc DESTINATION reactos/system32/drivers NO_CAB FOR all)
    add_driver_inf(lntuvc lntuvc.inf)
endif()
