
spec2def(kdusb.dll kdusb.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    kdusb.c
    ${REACTOS_SOURCE_DIR}/drivers/base/kdcom/kddll.c
    ${REACTOS_SOURCE_DIR}/drivers/base/kdcom/kdserial.c)

add_library(kdusb MODULE
    ${SOURCE}
    kdusb.rc
    ${CMAKE_CURRENT_BINARY_DIR}/kdusb.def)

set_module_type(kdusb kerneldll ENTRYPOINT 0)
set_subsystem(kdusb native)
add_importlibs(kdusb ntoskrnl hal)
target_link_libraries(kdusb cportlib strtol)
add_dependencies(kdusb psdk bugcodes)
add_cd_file(TARGET kdusb DESTINATION reactos/system32 NO_CAB FOR all)
add_cd_file(TARGET kdusb DESTINATION ${ARCH}/system32 NO_CAB FOR bootcd regtest)
