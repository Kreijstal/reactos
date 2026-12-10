
# KDNET extensibility module for Intel 8254x/8257x/igb adapters.  FreeLoader
# loads it in place of kdstub.dll when the debug NIC's PCI vendor is 8086.
# Like Microsoft's modules it has one export and no imports: every kernel
# routine it calls comes from the KDNET import table.

spec2def(kd_02_8086.dll kd_02_8086.spec)

list(APPEND SOURCE
    e8086.c
    kdext.c)

add_library(kd_02_8086 MODULE
    ${SOURCE}
    kd_02_8086.rc
    ${CMAKE_CURRENT_BINARY_DIR}/kd_02_8086.def)

target_compile_definitions(kd_02_8086 PRIVATE _KDNET_EXTENSION_MACROS_)
set_module_type(kd_02_8086 kerneldll ENTRYPOINT 0)
# Compilers emit memset/memcpy for structure and buffer clears; take them
# from the static kernel CRT, since the module may not import them.
target_link_libraries(kd_02_8086 libcntpr)
add_dependencies(kd_02_8086 psdk bugcodes)

add_cd_file(TARGET kd_02_8086 DESTINATION reactos/system32 NO_CAB FOR all)
add_cd_file(TARGET kd_02_8086 DESTINATION ${ARCH}/system32 NO_CAB FOR bootcd regtest)
