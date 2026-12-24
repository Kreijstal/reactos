
include_directories(../include)

#
# Serialized NDIS 5 miniport and the NDIS 5 protocol that tests it
#
add_library(ndis5loop_drv MODULE Ndis5Loop_drv.c)
set_module_type(ndis5loop_drv kernelmodedriver)
add_importlibs(ndis5loop_drv ndis ntoskrnl hal)
target_compile_definitions(ndis5loop_drv PRIVATE
    NDIS_MINIPORT_DRIVER
    NDIS51_MINIPORT
    NDIS51
    NDIS_LEGACY_DRIVER=1
    NDIS_LEGACY_MINIPORT=1
    NDIS_LEGACY_PROTOCOL=1)
add_rostests_file(TARGET ndis5loop_drv)

#
# NDIS 6 miniport and the NDIS 5 protocol that resets it
#
add_library(ndis6reset_drv MODULE Ndis6Reset_drv.c)
set_module_type(ndis6reset_drv kernelmodedriver)
add_importlibs(ndis6reset_drv ndis ntoskrnl hal)
target_compile_definitions(ndis6reset_drv PRIVATE
    NDIS_MINIPORT_DRIVER
    NDIS60_MINIPORT
    NDIS60
    NDIS_LEGACY_DRIVER=1
    NDIS_LEGACY_PROTOCOL=1
    _WIN32_WINNT=${REACTOS_TARGET_NT})
if(REACTOS_TARGET_NTDDI LESS 0x06000000)
    target_compile_definitions(ndis6reset_drv PRIVATE NTDDI_VERSION=0x06000000)
endif()
add_rostests_file(TARGET ndis6reset_drv)
