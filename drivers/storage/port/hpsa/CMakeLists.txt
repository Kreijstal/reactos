
remove_definitions(-D_WIN32_WINNT=${REACTOS_TARGET_NT})
add_definitions(
    -D_WIN32_WINNT=0x602
    -DNTDDI_VERSION=0x06020000) # NTDDI_WIN8: extended SRBs

list(APPEND SOURCE
    hpsa.c
    hpsactl.c
    hpsaio.c)

add_library(hpsa MODULE ${SOURCE} hpsa.rc)

set_module_type(hpsa kernelmodedriver)
target_link_libraries(hpsa libcntpr)
add_importlibs(hpsa storport ntoskrnl hal)
add_cd_file(TARGET hpsa DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_registry_inf(hpsa_reg.inf)
