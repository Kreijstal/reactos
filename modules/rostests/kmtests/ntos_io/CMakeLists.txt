
include_directories(../include)

#
# IoCreateFile
#
list(APPEND IOCREATEFILE_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    IoCreateFile_drv.c)

add_library(iocreatefile_drv MODULE ${IOCREATEFILE_DRV_SOURCE})
set_module_type(iocreatefile_drv kernelmodedriver)
target_link_libraries(iocreatefile_drv kmtest_printf ${PSEH_LIB})
add_importlibs(iocreatefile_drv ntoskrnl hal)
target_compile_definitions(iocreatefile_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(iocreatefile_drv ../include/kmt_test.h)
add_rostests_file(TARGET iocreatefile_drv)

#
# IoDeviceFailedAdd
#
add_library(iofailedadd_drv MODULE IoDeviceFailedAdd_drv.c)
set_module_type(iofailedadd_drv kernelmodedriver)
add_importlibs(iofailedadd_drv ntoskrnl hal)
add_rostests_file(TARGET iofailedadd_drv)

#
# IoRemovedChild
#
add_library(ioremovedchild_drv MODULE IoRemovedChild_drv.c)
set_module_type(ioremovedchild_drv kernelmodedriver)
add_importlibs(ioremovedchild_drv ntoskrnl hal)
add_rostests_file(TARGET ioremovedchild_drv)

#
# IoDeviceObject
#
list(APPEND IODEVICEOBJECT_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    IoDeviceObject_drv.c)

add_library(iodeviceobject_drv MODULE ${IODEVICEOBJECT_DRV_SOURCE})
set_module_type(iodeviceobject_drv kernelmodedriver)
target_link_libraries(iodeviceobject_drv kmtest_printf ${PSEH_LIB})
add_importlibs(iodeviceobject_drv ntoskrnl hal)
target_compile_definitions(iodeviceobject_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(iodeviceobject_drv ../include/kmt_test.h)
add_rostests_file(TARGET iodeviceobject_drv)

#
# IoHelper
#
list(APPEND IOHELPER_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    IoHelper_drv.c)

add_library(iohelper_drv MODULE ${IOHELPER_DRV_SOURCE})
set_module_type(iohelper_drv kernelmodedriver)
target_link_libraries(iohelper_drv kmtest_printf ${PSEH_LIB})
add_importlibs(iohelper_drv ntoskrnl hal)
target_compile_definitions(iohelper_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(iohelper_drv ../include/kmt_test.h)
add_rostests_file(TARGET iohelper_drv)

#
# IoReadWrite
#
list(APPEND IOREADWRITE_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    IoReadWrite_drv.c)

add_library(ioreadwrite_drv MODULE ${IOREADWRITE_DRV_SOURCE})
set_module_type(ioreadwrite_drv kernelmodedriver)
target_link_libraries(ioreadwrite_drv kmtest_printf ${PSEH_LIB})
add_importlibs(ioreadwrite_drv ntoskrnl hal)
target_compile_definitions(ioreadwrite_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(ioreadwrite_drv ../include/kmt_test.h)
add_rostests_file(TARGET ioreadwrite_drv)

#
# IoSecurity
#
list(APPEND IOSECURITY_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    IoSecurity_drv.c)

add_library(iosecurity_drv MODULE ${IOSECURITY_DRV_SOURCE})
set_module_type(iosecurity_drv kernelmodedriver)
target_link_libraries(iosecurity_drv kmtest_printf ${PSEH_LIB})
add_importlibs(iosecurity_drv ntoskrnl hal)
target_compile_definitions(iosecurity_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(iosecurity_drv ../include/kmt_test.h)
add_rostests_file(TARGET iosecurity_drv)
