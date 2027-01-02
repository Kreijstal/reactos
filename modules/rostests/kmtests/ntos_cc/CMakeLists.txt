
include_directories(../include)

#
# CcCopyRead
#
list(APPEND CCCOPYREAD_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcCopyRead_drv.c)

add_library(cccopyread_drv MODULE ${CCCOPYREAD_DRV_SOURCE})
set_module_type(cccopyread_drv kernelmodedriver)
target_link_libraries(cccopyread_drv kmtest_printf ${PSEH_LIB})
add_importlibs(cccopyread_drv ntoskrnl hal)
target_compile_definitions(cccopyread_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(cccopyread_drv ../include/kmt_test.h)
add_rostests_file(TARGET cccopyread_drv)

#
# CcCopyWrite
#
list(APPEND CCCOPYWRITE_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcCopyWrite_drv.c)

add_library(cccopywrite_drv MODULE ${CCCOPYWRITE_DRV_SOURCE})
set_module_type(cccopywrite_drv kernelmodedriver)
target_link_libraries(cccopywrite_drv kmtest_printf ${PSEH_LIB})
add_importlibs(cccopywrite_drv ntoskrnl hal)
target_compile_definitions(cccopywrite_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(cccopywrite_drv ../include/kmt_test.h)
add_rostests_file(TARGET cccopywrite_drv)

#
# CcLazyWriteRace
#
list(APPEND CCLAZYWRITERACE_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcLazyWriteRace_drv.c)

add_library(cclazywriterace_drv MODULE ${CCLAZYWRITERACE_DRV_SOURCE})
set_module_type(cclazywriterace_drv kernelmodedriver)
target_link_libraries(cclazywriterace_drv kmtest_printf ${PSEH_LIB})
add_importlibs(cclazywriterace_drv ntoskrnl hal)
target_compile_definitions(cclazywriterace_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(cclazywriterace_drv ../include/kmt_test.h)
add_rostests_file(TARGET cclazywriterace_drv)

#
# CcFastWriteRace
#
list(APPEND CCFASTWRITERACE_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcFastWriteRace_drv.c)

add_library(ccfastwriterace_drv MODULE ${CCFASTWRITERACE_DRV_SOURCE})
set_module_type(ccfastwriterace_drv kernelmodedriver)
target_link_libraries(ccfastwriterace_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ccfastwriterace_drv ntoskrnl hal)
target_compile_definitions(ccfastwriterace_drv PRIVATE KMT_STANDALONE_DRIVER)
add_rostests_file(TARGET ccfastwriterace_drv)

#
# CcFlushPinned
#
list(APPEND CCFLUSHPINNED_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcFlushPinned_drv.c)

add_library(ccflushpinned_drv MODULE ${CCFLUSHPINNED_DRV_SOURCE})
set_module_type(ccflushpinned_drv kernelmodedriver)
target_link_libraries(ccflushpinned_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ccflushpinned_drv ntoskrnl hal)
target_compile_definitions(ccflushpinned_drv PRIVATE KMT_STANDALONE_DRIVER)
add_rostests_file(TARGET ccflushpinned_drv)

#
# CcPinnedDirty
#
list(APPEND CCPINNEDDIRTY_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcPinnedDirty_drv.c)

add_library(ccpinneddirty_drv MODULE ${CCPINNEDDIRTY_DRV_SOURCE})
set_module_type(ccpinneddirty_drv kernelmodedriver)
target_link_libraries(ccpinneddirty_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ccpinneddirty_drv ntoskrnl hal)
target_compile_definitions(ccpinneddirty_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(ccpinneddirty_drv ../include/kmt_test.h)
add_rostests_file(TARGET ccpinneddirty_drv)

#
# CcLazyWriteRefuse
#
list(APPEND CCLAZYWRITEREFUSE_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcLazyWriteRefuse_drv.c)

add_library(cclazywriterefuse_drv MODULE ${CCLAZYWRITEREFUSE_DRV_SOURCE})
set_module_type(cclazywriterefuse_drv kernelmodedriver)
target_link_libraries(cclazywriterefuse_drv kmtest_printf ${PSEH_LIB})
add_importlibs(cclazywriterefuse_drv ntoskrnl hal)
target_compile_definitions(cclazywriterefuse_drv PRIVATE KMT_STANDALONE_DRIVER)
add_rostests_file(TARGET cclazywriterefuse_drv)

#
# CcMapData
#
list(APPEND CCMAPDATA_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcMapData_drv.c)

add_library(ccmapdata_drv MODULE ${CCMAPDATA_DRV_SOURCE})
set_module_type(ccmapdata_drv kernelmodedriver)
target_link_libraries(ccmapdata_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ccmapdata_drv ntoskrnl hal)
target_compile_definitions(ccmapdata_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(ccmapdata_drv ../include/kmt_test.h)
add_rostests_file(TARGET ccmapdata_drv)

#
# CcPinMappedData
#
list(APPEND CCPINMAPPEDDATA_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcPinMappedData_drv.c)

add_library(ccpinmappeddata_drv MODULE ${CCPINMAPPEDDATA_DRV_SOURCE})
set_module_type(ccpinmappeddata_drv kernelmodedriver)
target_link_libraries(ccpinmappeddata_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ccpinmappeddata_drv ntoskrnl hal)
target_compile_definitions(ccpinmappeddata_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(ccpinmappeddata_drv ../include/kmt_test.h)
add_rostests_file(TARGET ccpinmappeddata_drv)

#
# CcPinRead
#
list(APPEND CCPINREAD_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcPinRead_drv.c)

add_library(ccpinread_drv MODULE ${CCPINREAD_DRV_SOURCE})
set_module_type(ccpinread_drv kernelmodedriver)
target_link_libraries(ccpinread_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ccpinread_drv ntoskrnl hal)
target_compile_definitions(ccpinread_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(ccpinread_drv ../include/kmt_test.h)
add_rostests_file(TARGET ccpinread_drv)

#
# CcSetFileSizes
#
list(APPEND CCSETFILESIZES_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcSetFileSizes_drv.c)

add_library(ccsetfilesizes_drv MODULE ${CCSETFILESIZES_DRV_SOURCE})
set_module_type(ccsetfilesizes_drv kernelmodedriver)
target_link_libraries(ccsetfilesizes_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ccsetfilesizes_drv ntoskrnl hal)
target_compile_definitions(ccsetfilesizes_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(ccsetfilesizes_drv ../include/kmt_test.h)
add_rostests_file(TARGET ccsetfilesizes_drv)

#
# CcPurgeSparse
#
list(APPEND CCPURGESPARSE_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcPurgeSparse_drv.c)

add_library(ccpurgesparse_drv MODULE ${CCPURGESPARSE_DRV_SOURCE})
set_module_type(ccpurgesparse_drv kernelmodedriver)
target_link_libraries(ccpurgesparse_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ccpurgesparse_drv ntoskrnl hal)
target_compile_definitions(ccpurgesparse_drv PRIVATE KMT_STANDALONE_DRIVER)
add_rostests_file(TARGET ccpurgesparse_drv)

#
# CcTrimPinned
#
list(APPEND CCTRIMPINNED_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    CcTrimPinned_drv.c)

add_library(cctrimpinned_drv MODULE ${CCTRIMPINNED_DRV_SOURCE})
set_module_type(cctrimpinned_drv kernelmodedriver)
target_link_libraries(cctrimpinned_drv kmtest_printf ${PSEH_LIB})
add_importlibs(cctrimpinned_drv ntoskrnl hal)
target_compile_definitions(cctrimpinned_drv PRIVATE KMT_STANDALONE_DRIVER)
add_rostests_file(TARGET cctrimpinned_drv)
