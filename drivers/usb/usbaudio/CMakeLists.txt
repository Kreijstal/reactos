

remove_definitions(-D_WIN32_WINNT=${REACTOS_TARGET_NT} -DWINVER=${REACTOS_TARGET_NT})
add_definitions(-D_WIN32_WINNT=0x600)

list(APPEND SOURCE
    usbaudio.c
    pool.c
    descriptor.c
    filter.c
    pin.c
    guid.c)

add_library(usbaudio MODULE
    ${SOURCE}
    usbaudio.rc)

target_link_libraries(usbaudio
    libcntpr
    ${PSEH_LIB})

set_module_type(usbaudio kernelmodedriver)
add_importlibs(usbaudio ntoskrnl hal usbd ks)

add_cd_file(TARGET usbaudio DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(usbaudio usbaudio.inf)
