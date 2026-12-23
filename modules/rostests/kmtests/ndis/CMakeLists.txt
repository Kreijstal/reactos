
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
