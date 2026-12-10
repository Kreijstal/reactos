spec2def(kdnet.dll kdnet.spec ADD_IMPORTLIB)

# The adapter is driven by a KDNET extensibility module, imported as
# kdstub.dll: FreeLoader loads the module matching the debug NIC under that
# name (see boot/freeldr/freeldr/ntldr/winldr.c).
add_library(kdnet MODULE
    kdnet.c
    kdnet.rc
    ${CMAKE_CURRENT_BINARY_DIR}/kdnet.def)

target_link_libraries(kdnet kdnetprotocol)

set_module_type(kdnet kerneldll ENTRYPOINT 0)
set_subsystem(kdnet native)
add_importlibs(kdnet ntoskrnl hal kdstub)
add_dependencies(kdnet psdk bugcodes)

add_cd_file(TARGET kdnet DESTINATION reactos/system32 NO_CAB FOR all)
add_cd_file(TARGET kdnet DESTINATION ${ARCH}/system32 NO_CAB FOR bootcd regtest)
