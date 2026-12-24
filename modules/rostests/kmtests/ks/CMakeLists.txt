include_directories(../include)

#
# Ks
#
list(APPEND KS_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    Ks_drv.c
    KsPin_drv.c
    KsRequest_drv.c)

add_library(ks_drv MODULE ${KS_DRV_SOURCE})
set_module_type(ks_drv kernelmodedriver)
target_link_libraries(ks_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ks_drv ks ntoskrnl hal)
target_compile_definitions(ks_drv PRIVATE KMT_STANDALONE_DRIVER)
add_rostests_file(TARGET ks_drv)
