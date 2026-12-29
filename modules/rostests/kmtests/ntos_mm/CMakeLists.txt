
include_directories(../include)

#
# NtCreateSection
#
list(APPEND NTCREATESECTION_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    NtCreateSection_drv.c)

add_library(ntcreatesection_drv MODULE ${NTCREATESECTION_DRV_SOURCE})
set_module_type(ntcreatesection_drv kernelmodedriver)
target_link_libraries(ntcreatesection_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ntcreatesection_drv ntoskrnl hal)
target_compile_definitions(ntcreatesection_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(ntcreatesection_drv ../include/kmt_test.h)
add_rostests_file(TARGET ntcreatesection_drv)

#
# MmMapLockedPagesSpecifyCache
#
list(APPEND MMMAPLOCKEDPAGESSPECIFYCACHE_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    MmMapLockedPagesSpecifyCache_drv.c)

add_library(mmmaplockedpagesspecifycache_drv MODULE ${MMMAPLOCKEDPAGESSPECIFYCACHE_DRV_SOURCE})
set_module_type(mmmaplockedpagesspecifycache_drv kernelmodedriver)
target_link_libraries(mmmaplockedpagesspecifycache_drv kmtest_printf ${PSEH_LIB})
add_importlibs(mmmaplockedpagesspecifycache_drv ntoskrnl hal)
target_compile_definitions(mmmaplockedpagesspecifycache_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(mmmaplockedpagesspecifycache_drv ../include/kmt_test.h)
add_rostests_file(TARGET mmmaplockedpagesspecifycache_drv)

#
# MmImportSearch
#
spec2def(mmimportlib.sys mmimportlib.spec ADD_IMPORTLIB)
add_library(mmimportlib MODULE
    MmImportSearch_lib.c
    ${CMAKE_CURRENT_BINARY_DIR}/mmimportlib.def)
set_module_type(mmimportlib kernelmodedriver)
add_importlibs(mmimportlib ntoskrnl hal)
add_rostests_file(TARGET mmimportlib)

add_library(mmimportsearch_drv MODULE MmImportSearch_drv.c)
set_module_type(mmimportsearch_drv kernelmodedriver)
add_importlibs(mmimportsearch_drv mmimportlib ntoskrnl hal)
add_rostests_file(TARGET mmimportsearch_drv)

#
# MmLockedExit
#
list(APPEND MMLOCKEDEXIT_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    MmLockedExit_drv.c)

add_library(mmlockedexit_drv MODULE ${MMLOCKEDEXIT_DRV_SOURCE})
set_module_type(mmlockedexit_drv kernelmodedriver)
target_link_libraries(mmlockedexit_drv kmtest_printf ${PSEH_LIB})
add_importlibs(mmlockedexit_drv ntoskrnl hal)
target_compile_definitions(mmlockedexit_drv PRIVATE KMT_STANDALONE_DRIVER)
add_rostests_file(TARGET mmlockedexit_drv)

#
# MmPageoutSysView
#
list(APPEND MMPAGEOUTSYSVIEW_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    MmPageoutSysView_drv.c)

add_library(mmpageoutsysview_drv MODULE ${MMPAGEOUTSYSVIEW_DRV_SOURCE})
set_module_type(mmpageoutsysview_drv kernelmodedriver)
target_link_libraries(mmpageoutsysview_drv kmtest_printf ${PSEH_LIB})
add_importlibs(mmpageoutsysview_drv ntoskrnl hal)
target_compile_definitions(mmpageoutsysview_drv PRIVATE KMT_STANDALONE_DRIVER)
add_rostests_file(TARGET mmpageoutsysview_drv)
