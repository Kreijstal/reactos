
# KDNET extensibility module for the Realtek RTL8168/8111 family.  FreeLoader
# loads it in place of kdstub.dll when the debug NIC's PCI vendor is 10ec.
# The chip code is the NDIS miniport's, built without NDIS (RTL8168_EARLY) and
# with every kernel routine routed through the KDNET import table.

spec2def(kd_02_10ec.dll kd_02_10ec.spec)

set(RTL8168_DIR ${REACTOS_SOURCE_DIR}/drivers/network/dd/rtl8168)

add_library(kd_02_10ec MODULE
    kd10ec.c
    ${RTL8168_DIR}/hardware.c
    ${RTL8168_DIR}/indirect.c
    ${RTL8168_DIR}/chipinit.c
    ${RTL8168_DIR}/phy.c
    kd_02_10ec.rc
    ${CMAKE_CURRENT_BINARY_DIR}/kd_02_10ec.def)

target_compile_definitions(kd_02_10ec PRIVATE RTL8168_EARLY _KDNET_EXTENSION_MACROS_)
target_include_directories(kd_02_10ec PRIVATE ${RTL8168_DIR})

set_module_type(kd_02_10ec kerneldll ENTRYPOINT 0)
# Compilers emit memset/memcpy for structure and buffer clears; take them
# from the static kernel CRT, since the module may not import them.
target_link_libraries(kd_02_10ec libcntpr)
add_dependencies(kd_02_10ec psdk bugcodes)

add_cd_file(TARGET kd_02_10ec DESTINATION reactos/system32 NO_CAB FOR all)
add_cd_file(TARGET kd_02_10ec DESTINATION ${ARCH}/system32 NO_CAB FOR bootcd regtest)
